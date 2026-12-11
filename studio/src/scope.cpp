// What's coming out: the waveform, the spectrum (log frequency, with a slow peak hold), and a
// scrolling spectrogram -- where harshness, aliasing (lines that fall as the revs rise) and
// noise show up at a glance.
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <vector>

#include "studio.h"

void scopeFft(std::vector<std::complex<float>>& a);

namespace {

constexpr int N = SCOPE_FFT;           // FFT size (~85 ms)
constexpr int COLS = 600, ROWS = 256;
constexpr float FMIN = 20.f, FMAX = 20000.f, DBMIN = -100.f, DBMAX = -10.f;


// a magma-like ramp, 0..1
ImU32 heat(float t) {
    t = std::clamp(t, 0.f, 1.f);
    float r = std::clamp(1.6f * t, 0.f, 1.f), g = std::clamp(1.8f * t - 0.6f, 0.f, 1.f), b = std::clamp(t < 0.5f ? 0.15f + 1.1f * t : 1.6f - 1.8f * t + 0.6f * (t > 0.85f ? (t - 0.85f) * 6 : 0), 0.f, 1.f);
    return IM_COL32((int)(r * 255), (int)(g * 255), (int)(b * 255), 255);
}

float freqAt(float x01) { return FMIN * std::pow(FMAX / FMIN, x01); }

}  // namespace

void drawScope(Studio& s) {
    static std::vector<float> buf(N), window(N), spec(N / 2), peak(N / 2, -200.f);
    static std::vector<std::complex<float>> a(N);
    static std::vector<ImU32> pixels(COLS * ROWS, IM_COL32(0, 0, 0, 255));
    static GLuint tex = 0;
    static long long lastPos = 0;
    static bool frozen = false, averages = true;
    static std::vector<float> avgP(N / 2, 0.f), avgDb(N / 2, -200.f);   // the patch's spectrum, averaged over ~3 s (power)
    static double lastT = 0;
    if (window[1] == 0) for (int i = 0; i < N; ++i) window[i] = 0.5f - 0.5f * std::cos(2 * (float)M_PI * i / (N - 1));

    ImGui::Checkbox("freeze", &frozen);
    ImGui::SameLine();
    ImGui::Checkbox("averages", &averages);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("the patch's spectrum averaged over the last ~3 s (blue), and the reference's over its whole file\n(orange, at the level it plays at): the shape to match");
    ImGui::SameLine();
    const bool tapped = s.audio.scopeTap && !s.tap.empty();
    const bool hearingRef = s.audio.refListen && s.audio.reference();
    if (tapped) ImGui::TextColored(ImVec4(0.45f, 0.75f, 1, 1), "showing node '%s' (before its output's gain), not what's heard", s.tap.c_str());
    else if (hearingRef) ImGui::TextColored(ImVec4(1, 0.7f, 0.35f, 1), "showing the reference");
    else ImGui::TextDisabled("spectrogram: newest on the right; 20 Hz at the bottom, 20 kHz at the top");

    long long pos = s.audio.written();
    bool fresh = !frozen && pos != lastPos;
    if (fresh) {
        lastPos = pos;
        s.audio.scope(buf.data(), N);
        for (int i = 0; i < N; ++i) a[i] = buf[i] * window[i];
        scopeFft(a);
        const float norm = 2.f / (N * 0.5f);
        double t = ImGui::GetTime();
        float k3 = 1.f - std::exp(-(float)std::min(0.5, t - lastT) / 3.f);
        lastT = t;
        const bool patchOnly = !hearingRef && !tapped;   // the average is of the patch as heard
        for (int k = 0; k < N / 2; ++k) {
            float mag = std::abs(a[k]) * norm;
            float db = 20.f * std::log10(mag + 1e-9f);
            spec[k] = db;
            peak[k] = std::max(db, peak[k] - 0.4f);
            if (patchOnly) { avgP[k] += (mag * mag - avgP[k]) * k3; avgDb[k] = 10.f * std::log10(avgP[k] + 1e-18f); }
        }
        // one more column of the spectrogram
        for (int r = 0; r < COLS * ROWS; r += COLS) std::memmove(&pixels[r], &pixels[r + 1], (COLS - 1) * sizeof(ImU32));
        for (int y = 0; y < ROWS; ++y) {
            float f0 = freqAt((float)(ROWS - 1 - y) / ROWS), f1 = freqAt((float)(ROWS - y) / ROWS);
            int k0 = std::clamp((int)(f0 * N / AudioHost::SR), 1, N / 2 - 1), k1 = std::clamp((int)(f1 * N / AudioHost::SR), k0, N / 2 - 1);
            float m = -200;
            for (int k = k0; k <= k1; ++k) m = std::max(m, spec[k]);
            pixels[y * COLS + COLS - 1] = heat((m - DBMIN) / (DBMAX - DBMIN));
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float h = std::max(60.f, (avail.y - ImGui::GetStyle().ItemSpacing.y * 2) / 3.f);

    // waveform: the last ~40 ms, held still at an upward zero crossing
    {
        ImVec2 p = ImGui::GetCursorScreenPos(), sz(avail.x, h * 0.8f);
        ImGui::InvisibleButton("wave", sz);
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), IM_COL32(18, 18, 22, 255));
        int span = 2048, start = N - span - 1;
        for (int i = N - span - 1; i > N - span - 1 - 1500 && i > 0; --i) if (buf[i - 1] < 0 && buf[i] >= 0) { start = i; break; }
        float peakAbs = 0;
        for (int i = N - span; i < N; ++i) peakAbs = std::max(peakAbs, std::fabs(buf[i]));
        float yscale = sz.y * 0.48f / std::max(0.05f, peakAbs);
        ImVec2 prev;
        for (int i = 0; i < span && start + i < N; i += 2) {
            ImVec2 q(p.x + sz.x * i / span, p.y + sz.y * 0.5f - buf[start + i] * yscale);
            if (i) dl->AddLine(prev, q, IM_COL32(120, 220, 160, 255));
            prev = q;
        }
        char b[48];
        std::snprintf(b, sizeof b, "peak %.2f (%.1f dBFS)", peakAbs, 20 * std::log10(peakAbs + 1e-9f));
        dl->AddText(ImVec2(p.x + 4, p.y + 2), IM_COL32(200, 200, 200, 200), b);
    }

    // spectrum
    {
        ImVec2 p = ImGui::GetCursorScreenPos(), sz(avail.x, h);
        ImGui::InvisibleButton("spectrum", sz);
        dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), IM_COL32(18, 18, 22, 255));
        auto X = [&](float f) { return p.x + sz.x * std::log(f / FMIN) / std::log(FMAX / FMIN); };
        auto Y = [&](float db) { return p.y + sz.y * (1.f - std::clamp((db - DBMIN) / (DBMAX - DBMIN), 0.f, 1.f)); };
        for (float f : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f}) {
            dl->AddLine(ImVec2(X(f), p.y), ImVec2(X(f), p.y + sz.y), IM_COL32(60, 60, 70, 255));
            char b[16];
            std::snprintf(b, sizeof b, f >= 1000 ? "%.0fk" : "%.0f", f >= 1000 ? f / 1000 : f);
            dl->AddText(ImVec2(X(f) + 2, p.y + sz.y - ImGui::GetFontSize()), IM_COL32(140, 140, 150, 255), b);
        }
        for (float db = -90; db <= -20; db += 20) dl->AddLine(ImVec2(p.x, Y(db)), ImVec2(p.x + sz.x, Y(db)), IM_COL32(45, 45, 55, 255));
        auto curve = [&](const std::vector<float>& v, ImU32 col) {
            ImVec2 prev;
            bool first = true;
            for (int px = 0; px < (int)sz.x; px += 2) {
                float f0 = freqAt(px / sz.x), f1 = freqAt((px + 2) / sz.x);
                int k0 = std::clamp((int)(f0 * N / AudioHost::SR), 1, N / 2 - 1), k1 = std::clamp((int)(f1 * N / AudioHost::SR), k0, N / 2 - 1);
                float m = -200;
                for (int k = k0; k <= k1; ++k) m = std::max(m, v[k]);
                ImVec2 q(p.x + px, Y(m));
                if (!first) dl->AddLine(prev, q, col, 1.5f);
                prev = q;
                first = false;
            }
        };
        static std::vector<float> refShown;
        const bool haveRef = averages && s.audio.reference() && (int)s.refSpec.size() == N / 2;
        if (haveRef) {   // at the level it plays at
            refShown.resize(N / 2);
            float g = s.audio.refGainDb;
            for (int k = 0; k < N / 2; ++k) refShown[k] = s.refSpec[k] + g;
        }
        if (averages) {
            if (haveRef) curve(refShown, IM_COL32(255, 150, 50, 235));
            curve(avgDb, IM_COL32(90, 160, 255, 235));
            curve(spec, IM_COL32(150, 200, 255, 90));
        } else {
            curve(peak, IM_COL32(220, 160, 60, 110));
            curve(spec, IM_COL32(110, 190, 255, 255));
        }
        if (ImGui::IsItemHovered()) {
            float mx = ImGui::GetMousePos().x;
            float f = freqAt((mx - p.x) / sz.x);
            int k = std::clamp((int)(f * N / AudioHost::SR), 1, N / 2 - 1);
            if (haveRef) ImGui::SetTooltip("%.0f Hz:  now %.1f dB  |  patch (avg) %.1f  |  reference %.1f  (%+.1f dB)", f, spec[k], avgDb[k], refShown[k], avgDb[k] - refShown[k]);
            else if (averages) ImGui::SetTooltip("%.0f Hz:  now %.1f dB  |  average %.1f dB", f, spec[k], avgDb[k]);
            else ImGui::SetTooltip("%.0f Hz: %.1f dB", f, spec[k]);
        }
    }

    // spectrogram
    {
        if (!tex) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, COLS, ROWS, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        } else if (fresh) {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, COLS, ROWS, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
        ImVec2 sz(avail.x, std::max(40.f, ImGui::GetContentRegionAvail().y));
        ImGui::Image(ImTextureRef((ImTextureID)(intptr_t)tex), sz);
        if (ImGui::IsItemHovered()) {
            ImVec2 p = ImGui::GetItemRectMin();
            float f = freqAt(1.f - (ImGui::GetMousePos().y - p.y) / sz.y);
            ImGui::SetTooltip("%.0f Hz", f);
        }
    }
}

// in-place radix-2 FFT (forward), shared with the reference's spectrum
void scopeFft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        float ang = -2.f * (float)M_PI / (float)len;
        std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}
