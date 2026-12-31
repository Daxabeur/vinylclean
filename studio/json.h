// VinylClean Studio — small JSON document (objects, arrays, text, numbers).
// Original work. Objects keep the order of their keys.
#pragma once

#include "../desktop/json.h"   // jsonEscape

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace vcs {

class Json {
public:
    enum Type { Null, Bool, Number, String, Array, Object };
    Json() = default;
    Json(bool b) : t_(Bool), n_(b ? 1 : 0) {}
    Json(int v) : t_(Number), n_(v) {}
    Json(unsigned v) : t_(Number), n_(v) {}
    Json(int64_t v) : t_(Number), n_(double(v)) {}
    Json(uint64_t v) : t_(Number), n_(double(v)) {}
    Json(double v) : t_(Number), n_(v) {}
    Json(const char* s) : t_(String), s_(s) {}
    Json(const std::string& s) : t_(String), s_(s) {}
    static Json array() { Json j; j.t_ = Array; return j; }
    static Json object() { Json j; j.t_ = Object; return j; }

    Type type() const { return t_; }
    bool isNull() const { return t_ == Null; }
    bool isArray() const { return t_ == Array; }
    bool isObject() const { return t_ == Object; }
    double num(double def = 0) const { return (t_ == Number || t_ == Bool) && std::isfinite(n_) ? n_ : def; }
    int64_t i64(int64_t def = 0) const { const double v = num(double(def)); return std::fabs(v) < 9e15 ? int64_t(std::llround(v)) : def; }
    bool b(bool def = false) const { return t_ == Bool || t_ == Number ? n_ != 0 : def; }
    const std::string& str() const { static const std::string none; return t_ == String ? s_ : none; }
    std::string str(const std::string& def) const { return t_ == String ? s_ : def; }

    size_t size() const { return a_.size(); }
    // Missing keys and indexes give a null value (never an error).
    const Json& operator[](const char* k) const { for (auto& p : a_) if (t_ == Object && p.first == k) return p.second; return none(); }
    const Json& operator[](size_t i) const { return i < a_.size() ? a_[i].second : none(); }
    const Json& operator[](int i) const { return (*this)[size_t(i)]; }
    const std::string& key(size_t i) const { return a_[i].first; }
    bool has(const char* k) const { return t_ == Object && !(*this)[k].isNull(); }

    Json& set(const std::string& k, Json v) {
        t_ = Object;
        for (auto& p : a_) if (p.first == k) { p.second = std::move(v); return *this; }
        a_.emplace_back(k, std::move(v));
        return *this;
    }
    Json& at(const std::string& k) { t_ = Object; for (auto& p : a_) if (p.first == k) return p.second; a_.emplace_back(k, Json()); return a_.back().second; }
    Json& at(size_t i) { return a_[i].second; }
    Json& push(Json v) { t_ = Array; a_.emplace_back(std::string(), std::move(v)); return *this; }

    std::string dump() const { std::string o; write(o); return o; }
    static bool parse(const std::string& s, Json& out) {
        size_t i = 0;
        if (!value(s, i, out, 0)) return false;
        ws(s, i);
        return i == s.size();
    }

private:
    static const Json& none() { static const Json j; return j; }
    void write(std::string& o) const {
        switch (t_) {
        case Null: o += "null"; break;
        case Bool: o += n_ != 0 ? "true" : "false"; break;
        case Number: {
            char b[40];
            if (!std::isfinite(n_)) { o += "null"; break; }
            if (n_ == std::floor(n_) && std::fabs(n_) < 9e15) std::snprintf(b, sizeof b, "%lld", (long long)n_);
            else std::snprintf(b, sizeof b, "%.12g", n_);
            o += b;
            break;
        }
        case String: o += '"'; o += vcd::jsonEscape(s_); o += '"'; break;
        case Array: o += '['; for (size_t i = 0; i < a_.size(); ++i) { if (i) o += ','; a_[i].second.write(o); } o += ']'; break;
        case Object: o += '{'; for (size_t i = 0; i < a_.size(); ++i) { if (i) o += ','; o += '"'; o += vcd::jsonEscape(a_[i].first); o += "\":"; a_[i].second.write(o); } o += '}'; break;
        }
    }
    static void ws(const std::string& s, size_t& i) { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }
    static void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 63)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
    }
    static bool text(const std::string& s, size_t& i, std::string& o) {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        auto hex4 = [&](size_t at, unsigned& v) {
            if (at + 4 > s.size()) return false;
            v = 0;
            for (size_t k = 0; k < 4; ++k) {
                const char c = s[at + k];
                const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (d < 0) return false;
                v = v * 16 + unsigned(d);
            }
            return true;
        };
        for (; i < s.size() && s[i] != '"'; ++i) {
            if (s[i] != '\\') { o += s[i]; continue; }
            if (++i >= s.size()) return false;
            switch (s[i]) {
            case 'n': o += '\n'; break;
            case 't': o += '\t'; break;
            case 'r': o += '\r'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'u': {
                unsigned cp = 0, lo = 0;
                if (!hex4(i + 1, cp)) return false;
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 2 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u' && hex4(i + 3, lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                } else if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
                utf8(o, cp);
                break;
            }
            default: o += s[i];
            }
        }
        if (i >= s.size()) return false;
        ++i;
        return true;
    }
    static bool value(const std::string& s, size_t& i, Json& out, int depth) {
        if (depth > 60) return false;
        ws(s, i);
        if (i >= s.size()) return false;
        out = Json();
        const char c = s[i];
        if (c == '{' || c == '[') {
            const bool obj = c == '{';
            out.t_ = obj ? Object : Array;
            ++i; ws(s, i);
            if (i < s.size() && s[i] == (obj ? '}' : ']')) { ++i; return true; }
            for (;;) {
                std::string k;
                ws(s, i);
                if (obj) {
                    if (!text(s, i, k)) return false;
                    ws(s, i);
                    if (i >= s.size() || s[i] != ':') return false;
                    ++i;
                }
                out.a_.emplace_back(std::move(k), Json());
                if (!value(s, i, out.a_.back().second, depth + 1)) return false;
                ws(s, i);
                if (i >= s.size()) return false;
                if (s[i] == ',') { ++i; continue; }
                if (s[i] == (obj ? '}' : ']')) { ++i; return true; }
                return false;
            }
        }
        if (c == '"') { out.t_ = String; return text(s, i, out.s_); }
        if (s.compare(i, 4, "true") == 0) { i += 4; out = Json(true); return true; }
        if (s.compare(i, 5, "false") == 0) { i += 5; out = Json(false); return true; }
        if (s.compare(i, 4, "null") == 0) { i += 4; return true; }
        if (c != '-' && (c < '0' || c > '9')) return false;
        char* e = nullptr;
        const double v = std::strtod(s.c_str() + i, &e);
        if (e == s.c_str() + i) return false;
        i = size_t(e - s.c_str());
        out = Json(v);
        return true;
    }

    Type t_ = Null;
    double n_ = 0;
    std::string s_;
    std::vector<std::pair<std::string, Json>> a_;
};

} // namespace vcs
