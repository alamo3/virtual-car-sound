// each stage of a patch's chain, tapped at fixed revs and load: 50 ms of each node's signal (CSV)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "patch.h"
using namespace sc;
int main(int argc, char** argv) {
    std::ifstream f(argv[1]); std::stringstream ss; ss << f.rdbuf();
    float rpm = std::stof(argv[2]), load = std::stof(argv[3]), overrun = std::stof(argv[4]);
    std::FILE* out = std::fopen(argv[5], "w");
    std::vector<std::vector<float>> cols;
    std::vector<std::string> ids(argv + 6, argv + argc);
    for (auto& id : ids) {
        std::string err;
        auto v = compilePatch(ss.str(), 48000, "soundcore/patches", &err);
        if (!v) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        v->volume = 1;
        if (!v->setTap(id)) { std::fprintf(stderr, "can't tap %s\n", id.c_str()); return 1; }
        EngineState st; st.rpm = rpm; st.load = load; st.throttle = load; st.overrun = overrun; st.gear = 3; st.engaged = overrun == 0; st.speedKmh = 60;
        std::vector<float> x; float l[256], r[256];
        for (int i = 0; i < 2 * 48000 / 256; ++i) {
            v->set(st, load, 0, 0); v->render(l, r, 256);
            int n; const float* t = v->tapped(&n);
            if (i >= 48000 / 256) x.insert(x.end(), t, t + n);
        }
        cols.push_back(x);
    }
    for (size_t i = 0; i < ids.size(); ++i) std::fprintf(out, "%s%s", i ? "," : "", ids[i].c_str());
    std::fprintf(out, "\n");
    for (size_t k = 0; k < cols[0].size(); ++k) {
        for (size_t i = 0; i < cols.size(); ++i) std::fprintf(out, "%s%.6g", i ? "," : "", cols[i][k]);
        std::fprintf(out, "\n");
    }
    std::fclose(out);
}
