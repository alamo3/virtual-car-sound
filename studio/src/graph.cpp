// The graph view: the patch's nodes and their wiring, edited in place (imnodes). Drag from a
// node's out to another's input to wire them; drag a wire off to cut it; right-click to add;
// Delete removes what's selected. Positions are kept in each node's "ui".
#include <algorithm>
#include <cmath>
#include <functional>

#include "imnodes.h"
#include "studio.h"

namespace {

constexpr int OUT_PIN = 31;

struct LinkRef { std::string src, dst; int port; bool sound; };

std::vector<std::string> portIds(const Value& n, const char* port) { return wiredTo(n, port); }

// "a -6 dB + b + c", cut to fit a card
std::string joined(const Value& n, const char* port, const std::vector<std::string>& ids, size_t room) {
    std::string j;
    for (auto& i : ids) j += (j.empty() ? "" : " + ") + wireLabel(n, port, i);
    if (j.size() > room) j = j.substr(0, room - 3) + "...";
    return j;
}

void setPortIds(Value& n, const char* port, const std::vector<std::string>& ids) { setWired(n, port, ids); }

// does `from` (through its inputs) depend on `on`?
bool dependsOn(Document& doc, const std::string& from, const std::string& on) {
    std::vector<std::string> stack{from};
    std::unordered_set<std::string> seen;
    while (!stack.empty()) {
        std::string id = stack.back();
        stack.pop_back();
        if (id == on) return true;
        if (!seen.insert(id).second) continue;
        Value* n = doc.node(id);
        const sc::PatchType* t = n ? nodeType(typeOf(*n)) : nullptr;
        if (!t) continue;
        for (const char* p : t->inputs) for (auto& s : portIds(*n, p)) stack.push_back(s);
    }
    return false;
}

std::string summary(const Value& v) {
    std::string s = v.isObj() || v.isStr() ? describeExpr(v) : sc::json::write(v);
    if (v.isStr() && s.find('"') == std::string::npos) s = v.str;
    return s.size() > 34 ? s.substr(0, 32) + "..." : s;
}

}  // namespace

void drawGraph(Studio& s) {
    Document& doc = s.doc;
    Value& nodes = doc.nodes();
    ImGuiIO& io = ImGui::GetIO();

    if (ImGui::Button("Arrange")) {
        doc.checkpoint();
        for (auto& n : nodes.arr) jerase(n, "ui");
        s.placed.clear();
        doc.dirty = true;
    }
    ImGui::SameLine();
    bool addButton = ImGui::Button("+ block");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("add a block (or drag one in from the Blocks window, or right-click the graph)");
    ImGui::SameLine();
    ImGui::TextDisabled("drag out -> in: wire  |  Del: remove  |  right-click: add here  |  Ctrl+Z / Ctrl+Shift+Z");

    // where new nodes go when they have no "ui": columns by how far they are from a source
    std::unordered_map<std::string, int> depth;
    std::function<int(const std::string&, int)> depthOf = [&](const std::string& id, int guard) -> int {
        if (auto it = depth.find(id); it != depth.end()) return it->second;
        Value* n = doc.node(id);
        const sc::PatchType* t = n ? nodeType(typeOf(*n)) : nullptr;
        int d = 0;
        if (t && guard < 64) for (const char* p : t->inputs) for (auto& src : portIds(*n, p)) d = std::max(d, depthOf(src, guard + 1) + 1);
        depth[id] = d;
        return d;
    };
    std::map<int, int> rowsInColumn;

    static std::unordered_map<int, ImVec2> known;   // where each node was last put by code or saved
    ImNodes::BeginNodeEditor();
    if (s.resetView) { ImNodes::EditorContextResetPanning(ImVec2(0, 0)); s.resetView = false; }
    std::vector<LinkRef> links;
    for (auto& n : nodes.arr) {
        std::string id = idOf(n), type = typeOf(n);
        const sc::PatchType* t = nodeType(type);
        int u = s.uid(id);
        if (!s.placed.count(u)) {
            ImVec2 p;
            Value* ui = jget(n, "ui");
            Value *x = ui ? jget(*ui, "x") : nullptr, *y = ui ? jget(*ui, "y") : nullptr;
            if (auto it = s.placeAt.find(u); it != s.placeAt.end()) {
                ImNodes::SetNodeScreenSpacePos(u, it->second);
                s.placeAt.erase(it);
                p = ImNodes::GetNodeGridSpacePos(u);
                jset(n, "ui", [&] { Value o = jobj(); jset(o, "x", jnum(std::round(p.x))); jset(o, "y", jnum(std::round(p.y))); return o; }());
            } else {
                if (x && y && x->isNum() && y->isNum()) p = ImVec2((float)x->num, (float)y->num);
                else { int c = depthOf(id, 0); p = ImVec2(40.f + c * 340.f, 40.f + rowsInColumn[c]++ * 190.f); }
                ImNodes::SetNodeGridSpacePos(u, p);
            }
            known[u] = p;
            s.placed.insert(u);
        }

        ImU32 c = categoryColor(type);
        const bool soloed = s.solo == id;
        if (soloed) c = IM_COL32(245, 205, 40, 255);                       // soloed: bright yellow, dark text
        else if (s.muted.count(id)) c = IM_COL32(70, 70, 75, 220);         // muted: grey
        else if (s.bypassed.count(id)) c = IM_COL32(120, 80, 40, 200);     // bypassed: dull orange
        ImNodes::PushColorStyle(ImNodesCol_TitleBar, c);
        ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, c | 0xFF000000);
        ImNodes::PushColorStyle(ImNodesCol_TitleBarSelected, c | 0xFF000000);
        ImNodes::BeginNode(u);
        ImNodes::BeginNodeTitleBar();
        if (soloed) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(20, 20, 20, 255));
        ImGui::TextUnformatted(id.c_str());
        ImGui::SameLine();
        if (soloed) ImGui::TextUnformatted("SOLO");
        else if (s.bypassed.count(id)) ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "BYPASS");
        else ImGui::TextDisabled("%s", type.c_str());
        if (soloed) ImGui::PopStyleColor();
        ImGui::SameLine();
        drawMonitorButtons(s, id, true);
        ImNodes::EndNodeTitleBar();
        if (!t) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "unknown type");
        // a few of its settings, to read the graph at a glance
        int shown = 0;
        if (t) for (auto& f : t->fields) {
            Value* v = jget(n, f.name);
            if (!v || shown >= 3) continue;
            if (f.kind == sc::PatchField::LOOPS && v->isArr()) {   // "5 recordings, 1000-7500 rpm"
                float lo = 1e9f, hi = 0;
                for (auto& e : v->arr) if (const Value* r = e.isObj() ? e.get("rpm") : nullptr; r && r->isNum()) { lo = std::fmin(lo, (float)r->num); hi = std::fmax(hi, (float)r->num); }
                ImGui::TextDisabled("%-8s %zu, %.0f-%.0f rpm", f.name, v->arr.size(), hi > 0 ? lo : 0.f, hi);
            } else ImGui::TextDisabled("%-8s %s", f.name, summary(*v).c_str());
            shown++;
        }
        // each input: its name, what it does, and what's wired to it -- several wires into one input
        // are added together (a mix), which the card says
        if (t) for (size_t p = 0; p < t->inputs.size(); ++p) {
            const PortRole role = portRole(type, t->inputs[p]);
            auto srcs = portIds(n, t->inputs[p]);
            std::string missing;
            for (auto it = srcs.begin(); it != srcs.end();)
                if (!doc.node(*it)) { missing += (missing.empty() ? "" : ", ") + *it; it = srcs.erase(it); } else ++it;
            ImNodes::BeginInputAttribute(u * 32 + (int)p, role.isSound ? ImNodesPinShape_CircleFilled : ImNodesPinShape_TriangleFilled);
            if (!missing.empty()) {
                ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s: no %s (deleted?)", t->inputs[p], missing.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("wired from a block that isn't there, so the patch can't compile:\nselect this block and rewire or clear the input");
            } else {
            if (role.isSound) ImGui::TextUnformatted(t->inputs[p]);
            else ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.35f, 1), "%s", t->inputs[p]);
            ImGui::SameLine();
            if (srcs.size() > 1) ImGui::TextColored(ImVec4(0.55f, 0.85f, 1, 1), "%s  (mixed)", joined(n, t->inputs[p], srcs, 30).c_str());
            else if (srcs.size() == 1 && std::fabs(wireGain(n, t->inputs[p], srcs[0]) - 1.f) > 1e-4f)
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1, 1), "%s", joined(n, t->inputs[p], srcs, 30).c_str());
            else if (role.isSound) ImGui::TextDisabled("%s", srcs.empty() ? "(nothing in)" : role.shortText);
            else ImGui::TextDisabled("%s", role.shortText);
            }
            ImNodes::EndInputAttribute();
            for (auto& src : srcs) links.push_back({src, id, (int)p, role.isSound});
        }
        if (!t || t->hasOutput) {
            ImNodes::BeginOutputAttribute(u * 32 + OUT_PIN);
            ImGui::Indent(90);
            ImGui::TextUnformatted("out");
            ImNodes::EndOutputAttribute();
        }
        ImNodes::EndNode();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
    }
    for (size_t i = 0; i < links.size(); ++i) {
        if (!doc.node(links[i].src)) continue;   // wired to a node that isn't there: the compiler says so
        // wires that act on a sound (mod, fm) in orange, so they don't read as more of the sound
        if (!links[i].sound) {
            ImNodes::PushColorStyle(ImNodesCol_Link, IM_COL32(230, 160, 60, 255));
            ImNodes::PushColorStyle(ImNodesCol_LinkHovered, IM_COL32(255, 195, 100, 255));
            ImNodes::PushColorStyle(ImNodesCol_LinkSelected, IM_COL32(255, 195, 100, 255));
        }
        ImNodes::Link((int)i + 1, s.uid(links[i].src) * 32 + OUT_PIN, s.uid(links[i].dst) * 32 + links[i].port);
        if (!links[i].sound) { ImNodes::PopColorStyle(); ImNodes::PopColorStyle(); ImNodes::PopColorStyle(); }
    }
    ImNodes::MiniMap(0.15f, ImNodesMiniMapLocation_BottomRight);
    ImNodes::EndNodeEditor();
    const ImVec2 edMin = ImGui::GetItemRectMin(), edMax = ImGui::GetItemRectMax();
    s.graphCenter = ImVec2((edMin.x + edMax.x) * 0.5f - 120.f, (edMin.y + edMax.y) * 0.5f - 60.f);
    // a block dragged in from the Blocks window: put where it's dropped
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("BLOCK")) addNode(s, (const char*)p->Data, ImGui::GetMousePos());
        ImGui::EndDragDropTarget();
    }
    // not compiling: what you hear is the last version that did -- say so where you're looking
    if (!s.compileError.empty()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fs = ImGui::GetFontSize(), pad = fs * 0.5f;
        const char* head = "This patch doesn't compile, so you're hearing the last version that did.";
        const ImVec2 a(edMin.x + 8, edMin.y + 8), b(edMax.x - 8, edMin.y + 8 + pad * 2 + fs * 2.3f);
        dl->AddRectFilled(a, b, IM_COL32(90, 30, 30, 235), 4.f);
        dl->AddText(ImVec2(a.x + pad, a.y + pad), IM_COL32(255, 190, 180, 255), head);
        dl->PushClipRect(a, b, true);
        dl->AddText(ImVec2(a.x + pad, a.y + pad + fs * 1.3f), IM_COL32(240, 240, 240, 255), s.compileError.c_str());
        dl->PopClipRect();
    }

    auto idForUid = [&](int u) -> std::string {
        for (auto& kv : s.uids) if (kv.second == u) return kv.first;
        return "";
    };

    // hover help: an input says what it does with what's wired to it; a node what it is
    int hovered, pin;
    if (ImNodes::IsPinHovered(&pin) && pin % 32 != OUT_PIN) {
        Value* n = doc.node(idForUid(pin / 32));
        const sc::PatchType* t = n ? nodeType(typeOf(*n)) : nullptr;
        if (t && pin % 32 < (int)t->inputs.size() && ImGui::BeginTooltip()) {
            const char* port = t->inputs[pin % 32];
            const PortRole role = portRole(t->type, port);
            const auto srcs = portIds(*n, port);
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
            ImGui::Text("%s: %s", port, role.longText);
            if (srcs.empty()) ImGui::TextDisabled("Nothing wired in. Drag from a block's out to here.");
            else if (srcs.size() == 1) ImGui::TextDisabled("From %s.", srcs[0].c_str());
            else ImGui::TextDisabled("%s are added together (mixed) before %s. Set each wire's level in the Inspector "
                                     "(select this block: inputs).", joined(*n, port, srcs, 200).c_str(), t->inputs.size() > 1 ? "this input is used" : "the block works on them");
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    } else if (ImNodes::IsNodeHovered(&hovered)) {
        Value* n = doc.node(idForUid(hovered));
        const sc::PatchType* t = n ? nodeType(typeOf(*n)) : nullptr;
        if (t && ImGui::BeginTooltip()) {
            const BlockInfo* b = blockInfo(t->type);
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
            if (b) { ImGui::TextUnformatted(b->what); ImGui::TextDisabled("%s", b->more); }
            else ImGui::TextUnformatted(t->help);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }

    // wiring
    int a, b;
    if (ImNodes::IsLinkCreated(&a, &b)) {
        if (a % 32 != OUT_PIN) std::swap(a, b);
        std::string src = idForUid(a / 32), dst = idForUid(b / 32);
        Value* dn = doc.node(dst);
        const sc::PatchType* t = dn ? nodeType(typeOf(*dn)) : nullptr;
        int port = b % 32;
        if (a % 32 != OUT_PIN || b % 32 == OUT_PIN || !t || port >= (int)t->inputs.size()) s.say("wire a node's out to another's input");
        else if (src == dst || dependsOn(doc, src, dst)) s.say("that would loop back on itself: feedback goes through a delay's feedback");
        else {
            auto ids = portIds(*dn, t->inputs[port]);
            if (std::find(ids.begin(), ids.end(), src) == ids.end()) {
                doc.checkpoint();
                ids.push_back(src);
                setPortIds(*dn, t->inputs[port], ids);
                s.edited();
            }
        }
    }
    auto unwire = [&](const LinkRef& l) {
        Value* dn = doc.node(l.dst);
        const sc::PatchType* t = dn ? nodeType(typeOf(*dn)) : nullptr;
        if (!t) return;
        auto ids = portIds(*dn, t->inputs[l.port]);
        ids.erase(std::remove(ids.begin(), ids.end(), l.src), ids.end());
        setPortIds(*dn, t->inputs[l.port], ids);
    };
    int dropped;
    if (ImNodes::IsLinkDestroyed(&dropped) && dropped >= 1 && dropped <= (int)links.size()) {
        doc.checkpoint();
        unwire(links[dropped - 1]);
        s.edited();
    }

    auto removeNode = [&](const std::string& id) {
        deleteNode(doc.root, id);
        if (s.sel.kind == Selection::NODE && s.sel.id == id) s.sel = {};
    };

    // delete what's selected
    bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (focused && !io.WantTextInput && (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        int nl = ImNodes::NumSelectedLinks(), nn = ImNodes::NumSelectedNodes();
        if (nl + nn > 0) {
            doc.checkpoint();
            std::vector<int> ls(nl), ns(nn);
            if (nl) ImNodes::GetSelectedLinks(ls.data());
            if (nn) ImNodes::GetSelectedNodes(ns.data());
            for (int l : ls) if (l >= 1 && l <= (int)links.size()) unwire(links[l - 1]);
            for (int nu : ns) removeNode(idForUid(nu));
            ImNodes::ClearLinkSelection();
            ImNodes::ClearNodeSelection();
            s.edited();
        }
    }

    // selection follows a click on a node
    static int lastSel = -1;
    if (ImNodes::NumSelectedNodes() == 1) {
        int u;
        ImNodes::GetSelectedNodes(&u);
        if (u != lastSel) { s.sel = {Selection::NODE, idForUid(u)}; lastSel = u; }
    } else {
        lastSel = -1;
    }

    // moved nodes: remember where (no undo step, no recompile)
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        for (auto& n : nodes.arr) {
            int u = s.uid(idOf(n));
            if (!s.placed.count(u)) continue;
            ImVec2 p = ImNodes::GetNodeGridSpacePos(u);
            ImVec2 k = known.count(u) ? known[u] : ImVec2(-1e9f, -1e9f);
            if (std::fabs(p.x - k.x) > 0.5f || std::fabs(p.y - k.y) > 0.5f) {
                Value o = jobj();
                jset(o, "x", jnum(std::round(p.x)));
                jset(o, "y", jnum(std::round(p.y)));
                jset(n, "ui", o);
                known[u] = p;
                doc.dirty = true;
            }
        }
    }

    // right-click: add a node here, or act on the one under the mouse
    static ImVec2 menuAt;
    static int menuNode = -1;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
        menuAt = ImGui::GetMousePos();
        int hn;
        menuNode = ImNodes::IsNodeHovered(&hn) ? hn : -1;
        ImGui::OpenPopup(menuNode >= 0 ? "node menu" : "add node");
    }
    if (addButton) { menuAt = s.graphCenter; ImGui::OpenPopup("add node"); }
    if (ImGui::BeginPopup("add node")) {
        ImGui::TextDisabled("add");
        static const char* groups[][9] = {{"sources", "osc", "stack", "noise", "sample", "loops", nullptr},
                                          {"shaping", "filter", "resonator", "shaper", "delay", "amp", "follow", "space", nullptr},
                                          {"combustion", "firings", "misfire", "pops", "burst", nullptr},
                                          {"out", "output", nullptr}};
        for (auto& g : groups) {
            ImGui::SeparatorText(g[0]);
            for (int i = 1; i < 9 && g[i]; ++i) {
                const BlockInfo* b = blockInfo(g[i]);
                if (ImGui::MenuItem(g[i], b ? b->what : nullptr)) addNode(s, g[i], menuAt);
                if (b && ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
                    ImGui::TextUnformatted(b->more);
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
            }
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("node menu")) {
        std::string id = idForUid(menuNode);
        ImGui::TextDisabled("%s", id.c_str());
        if (ImGui::MenuItem("Duplicate")) {
            if (Value* n = doc.node(id)) {
                doc.checkpoint();
                Value c = *n;
                std::string nid = doc.freshId(typeOf(c));
                jset(c, "id", jstr(nid));
                jerase(c, "ui");
                nodes.arr.push_back(c);
                s.placeAt[s.uid(nid)] = ImVec2(menuAt.x + 30, menuAt.y + 30);
                s.sel = {Selection::NODE, nid};
                s.edited();
            }
        }
        if (ImGui::MenuItem("Delete")) { doc.checkpoint(); removeNode(id); s.edited(); }
        ImGui::EndPopup();
    }
}
