// the runtime's own catalogue of blocks, controls and sources, as JSON (for the guide)
#include <cstdio>
#include <string>
#include "patch.h"
using namespace sc;
static std::string esc(const char* s) { std::string o; for (; s && *s; ++s) { if (*s == '"' || *s == '\\') o += '\\'; o += *s; } return o; }
static void types(const char* name, const std::vector<PatchType>& ts, bool last) {
    std::printf("\"%s\": [", name);
    for (size_t i = 0; i < ts.size(); ++i) {
        auto& t = ts[i];
        std::printf("%s{\"type\": \"%s\", \"help\": \"%s\", \"inputs\": [", i ? "," : "", t.type, esc(t.help).c_str());
        for (size_t k = 0; k < t.inputs.size(); ++k) std::printf("%s\"%s\"", k ? "," : "", t.inputs[k]);
        std::printf("], \"fields\": [");
        static const char* kinds[] = {"expression", "number", "choice", "on / off", "numbers", "events", "text", "recordings"};
        for (size_t k = 0; k < t.fields.size(); ++k) {
            auto& f = t.fields[k];
            std::string def = f.kind == PatchField::CHOICE ? std::string(f.choices).substr(0, std::string(f.choices).find('|'))
                            : (f.choices ? f.choices : "");
            if (def.empty() && (f.kind == PatchField::EXPR || f.kind == PatchField::NUMBER)) { char b[32]; std::snprintf(b, sizeof b, "%g", f.def); def = b; }
            if (f.kind == PatchField::FLAG) def = f.def ? "on" : "off";
            std::string choices = f.kind == PatchField::CHOICE ? f.choices : "";
            std::printf("%s{\"name\": \"%s\", \"kind\": \"%s\", \"default\": \"%s\", \"choices\": \"%s\", \"help\": \"%s\"}", k ? "," : "", f.name, kinds[f.kind],
                        esc(def.c_str()).c_str(), esc(choices.c_str()).c_str(), esc(f.help).c_str());
        }
        std::printf("]}");
    }
    std::printf("]%s\n", last ? "" : ",");
}
int main() {
    std::printf("{");
    types("nodes", patchNodeTypes(), false);
    types("controls", patchControlTypes(), false);
    std::printf("\"sources\": [");
    auto& s = patchSources();
    for (size_t i = 0; i < s.size(); ++i) std::printf("%s{\"name\": \"%s\", \"help\": \"%s\"}", i ? "," : "", s[i].name, esc(s[i].help).c_str());
    std::printf("], \"events\": [");
    auto& e = patchEvents();
    for (size_t i = 0; i < e.size(); ++i) std::printf("%s\"%s\"", i ? "," : "", e[i]);
    std::printf("]}\n");
}
