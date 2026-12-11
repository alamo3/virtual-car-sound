#include "document.h"

#include <fstream>
#include <sstream>

#include "patch.h"

Value jnum(double x) { Value v; v.type = Value::Number; v.num = x; return v; }
Value jstr(const std::string& s) { Value v; v.type = Value::String; v.str = s; return v; }
Value jbool(bool b) { Value v; v.type = Value::Bool; v.b = b; return v; }
Value jarr() { Value v; v.type = Value::Array; return v; }
Value jobj() { Value v; v.type = Value::Object; return v; }

Value* jget(Value& obj, const std::string& key) {
    for (auto& kv : obj.obj) if (kv.first == key) return &kv.second;
    return nullptr;
}

void jset(Value& obj, const std::string& key, Value v) {
    if (obj.type != Value::Object) obj = jobj();
    if (Value* x = jget(obj, key)) { *x = std::move(v); return; }
    obj.obj.emplace_back(key, std::move(v));
}

void jerase(Value& obj, const std::string& key) {
    for (size_t i = 0; i < obj.obj.size(); ++i) if (obj.obj[i].first == key) { obj.obj.erase(obj.obj.begin() + i); return; }
}

namespace {
// the // comment block before the opening brace, and how many // comments there are after it
void splitComments(const std::string& text, std::string& header, int& inlineCount) {
    header.clear();
    inlineCount = 0;
    size_t i = 0;
    while (i < text.size()) {
        size_t eol = text.find('\n', i);
        std::string line = text.substr(i, eol == std::string::npos ? std::string::npos : eol - i);
        size_t s = line.find_first_not_of(" \t\r");
        if (s != std::string::npos && line.compare(s, 2, "//") == 0) { header += line.substr(s) + "\n"; i = eol == std::string::npos ? text.size() : eol + 1; continue; }
        if (s == std::string::npos && eol != std::string::npos) { i = eol + 1; continue; }
        break;
    }
    bool inStr = false;
    for (size_t k = i; k + 1 < text.size(); ++k) {
        char c = text[k];
        if (inStr) { if (c == '\\') k++; else if (c == '"') inStr = false; continue; }
        if (c == '"') inStr = true;
        else if (c == '/' && text[k + 1] == '/') { inlineCount++; while (k < text.size() && text[k] != '\n') k++; }
    }
}
}  // namespace

bool Document::loadText(const std::string& text, std::string* err) {
    Value v;
    if (!sc::json::parse(text, v, err)) return false;
    if (!v.isObj()) { if (err) *err = "a patch is a JSON object"; return false; }
    root = std::move(v);
    splitComments(text, header_, inlineComments);
    undo_.clear();
    redo_.clear();
    dirty = false;
    return true;
}

bool Document::load(const std::string& p, std::string* err) {
    std::ifstream f(p);
    if (!f) { if (err) *err = "can't open " + p; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    if (!loadText(ss.str(), err)) { if (err) *err = p + ": " + *err; return false; }
    path = p;
    stamp();
    return true;
}

bool Document::save(std::string* err) {
    if (path.empty()) { if (err) *err = "no file name yet"; return false; }
    std::ofstream f(path);
    if (!f) { if (err) *err = "can't write " + path; return false; }
    f << text();
    f.close();
    if (!f) { if (err) *err = "couldn't finish writing " + path; return false; }
    dirty = false;
    inlineComments = 0;
    stamp();
    return true;
}

// the layout patches are written in by hand: settings a line each, one control / node per line
std::string Document::text() const {
    std::string o = header_;
    o += "{\n";
    const size_t n = root.obj.size();
    for (size_t i = 0; i < n; ++i) {
        const std::string& k = root.obj[i].first;
        const Value& v = root.obj[i].second;
        o += "  " + sc::json::write(jstr(k)) + ": ";
        if ((k == "nodes" || k == "controls") && v.isArr() && !v.arr.empty()) {
            o += "[\n";
            for (size_t j = 0; j < v.arr.size(); ++j) o += "    " + sc::json::write(v.arr[j]) + (j + 1 < v.arr.size() ? ",\n" : "\n");
            o += "  ]";
        } else if (k == "knobs" && v.isObj() && !v.obj.empty()) {
            o += "{\n";
            for (size_t j = 0; j < v.obj.size(); ++j)
                o += "    " + sc::json::write(jstr(v.obj[j].first)) + ": " + sc::json::write(v.obj[j].second) + (j + 1 < v.obj.size() ? ",\n" : "\n");
            o += "  }";
        } else {
            o += sc::json::write(v);
        }
        o += i + 1 < n ? ",\n" : "\n";
    }
    o += "}\n";
    return o;
}

std::string Document::dir() const {
    if (path.empty()) return STUDIO_PATCH_DIR;
    return std::filesystem::path(path).parent_path().string();
}

std::string Document::name() const {
    for (auto& kv : root.obj) if (kv.first == "name" && kv.second.isStr() && !kv.second.str.empty()) return kv.second.str;
    return path.empty() ? "untitled" : std::filesystem::path(path).stem().string();
}

void Document::checkpoint() {
    undo_.push_back(text());
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
    dirty = true;
}

bool Document::undo() {
    if (undo_.empty()) return false;
    redo_.push_back(text());
    Value v;
    sc::json::parse(undo_.back(), v);
    undo_.pop_back();
    root = std::move(v);
    dirty = true;
    return true;
}

bool Document::redo() {
    if (redo_.empty()) return false;
    undo_.push_back(text());
    Value v;
    sc::json::parse(redo_.back(), v);
    redo_.pop_back();
    root = std::move(v);
    dirty = true;
    return true;
}

Value& Document::nodes() {
    Value* v = jget(root, "nodes");
    if (!v || !v->isArr()) { jset(root, "nodes", jarr()); v = jget(root, "nodes"); }
    return *v;
}

Value& Document::controls() {
    Value* v = jget(root, "controls");
    if (!v || !v->isArr()) {
        // controls go before the nodes, as they're written by hand
        Value c = jarr();
        size_t at = root.obj.size();
        for (size_t i = 0; i < root.obj.size(); ++i) if (root.obj[i].first == "nodes") at = i;
        if (v) jerase(root, "controls");
        root.obj.insert(root.obj.begin() + (long)at, {"controls", c});
        v = jget(root, "controls");
    }
    return *v;
}

static Value* byId(Value& list, const std::string& id) {
    for (auto& x : list.arr) {
        Value* i = jget(x, "id");
        if (i && i->isStr() && i->str == id) return &x;
    }
    return nullptr;
}

Value* Document::node(const std::string& id) { return byId(nodes(), id); }
Value* Document::control(const std::string& id) { return byId(controls(), id); }

bool Document::idTaken(const std::string& id) const {
    Document& d = const_cast<Document&>(*this);
    if (d.node(id) || d.control(id)) return true;
    for (auto& s : sc::patchSources()) if (id == s.name) return true;
    if (Value* k = jget(d.root, "knobs"); k && k->isObj() && jget(*k, id)) return true;
    return false;
}

std::string Document::freshId(const std::string& stem) const {
    for (int i = 1;; ++i) {
        std::string id = stem + std::to_string(i);
        if (!idTaken(id)) return id;
    }
}

void Document::stamp() {
    std::error_code ec;
    if (!path.empty()) mtime_ = std::filesystem::last_write_time(path, ec);
}

bool Document::changedOnDisk() {
    if (path.empty()) return false;
    std::error_code ec;
    auto t = std::filesystem::last_write_time(path, ec);
    return !ec && t != mtime_;
}
