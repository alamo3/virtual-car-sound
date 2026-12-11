// A small JSON reader for patch files: no dependencies, so it builds everywhere the sound core
// does (the Pi, Open Blue's NDK build, the studio). Reads standard JSON, plus // line comments
// so patches can explain themselves.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace sc::json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;   // in file order

    bool isNum() const { return type == Number; }
    bool isStr() const { return type == String; }
    bool isArr() const { return type == Array; }
    bool isObj() const { return type == Object; }
    const Value* get(const std::string& key) const {
        for (auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

namespace detail {
class Parser {
public:
    Parser(const std::string& s, std::string* err) : s_(s), err_(err) {}
    bool parse(Value& out) {
        if (!value(out)) return false;
        ws();
        if (i_ != s_.size()) return fail("unexpected text after the end");
        return true;
    }
private:
    bool fail(const std::string& why) {
        if (err_) {
            int line = 1, col = 1;
            for (size_t k = 0; k < i_ && k < s_.size(); ++k) { if (s_[k] == '\n') { line++; col = 1; } else col++; }
            *err_ = "line " + std::to_string(line) + ":" + std::to_string(col) + ": " + why;
        }
        return false;
    }
    void ws() {
        for (;;) {
            while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) i_++;
            if (i_ + 1 < s_.size() && s_[i_] == '/' && s_[i_ + 1] == '/') { while (i_ < s_.size() && s_[i_] != '\n') i_++; continue; }
            return;
        }
    }
    bool lit(const char* w) {
        size_t n = 0;
        while (w[n]) n++;
        if (s_.compare(i_, n, w) != 0) return false;
        i_ += n;
        return true;
    }
    bool value(Value& v) {
        if (++depth_ > 64) return fail("nested too deeply");
        ws();
        if (i_ >= s_.size()) return fail("unexpected end");
        char c = s_[i_];
        bool ok;
        if (c == '{') ok = object(v);
        else if (c == '[') ok = array(v);
        else if (c == '"') { v.type = Value::String; ok = string(v.str); }
        else if (lit("true")) { v.type = Value::Bool; v.b = true; ok = true; }
        else if (lit("false")) { v.type = Value::Bool; v.b = false; ok = true; }
        else if (lit("null")) { v.type = Value::Null; ok = true; }
        else ok = number(v);
        depth_--;
        return ok;
    }
    bool number(Value& v) {
        const char* start = s_.c_str() + i_;
        char* end = nullptr;
        double d = std::strtod(start, &end);
        if (end == start) return fail(std::string("unexpected '") + s_[i_] + "'");
        i_ += end - start;
        v.type = Value::Number;
        v.num = d;
        return true;
    }
    bool string(std::string& out) {
        i_++;   // opening quote
        while (i_ < s_.size() && s_[i_] != '"') {
            char c = s_[i_++];
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) break;
            char e = s_[i_++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (i_ + 4 > s_.size()) return fail("bad \\u escape");
                    unsigned cp = (unsigned)std::strtoul(s_.substr(i_, 4).c_str(), nullptr, 16);
                    i_ += 4;
                    if (cp < 0x80) out += (char)cp;
                    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
                    else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += e;
            }
        }
        if (i_ >= s_.size()) return fail("unterminated string");
        i_++;
        return true;
    }
    bool array(Value& v) {
        v.type = Value::Array;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == ']') { i_++; return true; }
        for (;;) {
            v.arr.emplace_back();
            if (!value(v.arr.back())) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') { i_++; ws(); if (i_ < s_.size() && s_[i_] == ']') { i_++; return true; } continue; }
            if (i_ < s_.size() && s_[i_] == ']') { i_++; return true; }
            return fail("expected ',' or ']'");
        }
    }
    bool object(Value& v) {
        v.type = Value::Object;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == '}') { i_++; return true; }
        for (;;) {
            ws();
            if (i_ >= s_.size() || s_[i_] != '"') return fail("expected a quoted key");
            std::string key;
            if (!string(key)) return false;
            ws();
            if (i_ >= s_.size() || s_[i_] != ':') return fail("expected ':'");
            i_++;
            v.obj.emplace_back(std::move(key), Value());
            if (!value(v.obj.back().second)) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') { i_++; ws(); if (i_ < s_.size() && s_[i_] == '}') { i_++; return true; } continue; }
            if (i_ < s_.size() && s_[i_] == '}') { i_++; return true; }
            return fail("expected ',' or '}'");
        }
    }
    const std::string& s_;
    std::string* err_;
    size_t i_ = 0;
    int depth_ = 0;
};
}  // namespace detail

// writes v as compact JSON (", " and ": " between items); numbers as the shortest of %.6g
inline void write(const Value& v, std::string& out) {
    switch (v.type) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += v.b ? "true" : "false"; break;
        case Value::Number: {
            char b[32];
            std::snprintf(b, sizeof b, "%.6g", v.num);
            out += b;
            break;
        }
        case Value::String:
            out += '"';
            for (char c : v.str) {
                if (c == '"' || c == '\\') { out += '\\'; out += c; }
                else if (c == '\n') out += "\\n";
                else if (c == '\t') out += "\\t";
                else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
                else out += c;
            }
            out += '"';
            break;
        case Value::Array:
            out += '[';
            for (size_t i = 0; i < v.arr.size(); ++i) { if (i) out += ", "; write(v.arr[i], out); }
            out += ']';
            break;
        case Value::Object:
            out += '{';
            for (size_t i = 0; i < v.obj.size(); ++i) {
                if (i) out += ", ";
                write(Value{Value::String, false, 0, v.obj[i].first, {}, {}}, out);
                out += ": ";
                write(v.obj[i].second, out);
            }
            out += '}';
            break;
    }
}
inline std::string write(const Value& v) { std::string s; write(v, s); return s; }

// parses text into out; false (with a line:column message in err) if it isn't JSON
inline bool parse(const std::string& text, Value& out, std::string* err = nullptr) {
    out = Value();
    return detail::Parser(text, err).parse(out);
}

}  // namespace sc::json
