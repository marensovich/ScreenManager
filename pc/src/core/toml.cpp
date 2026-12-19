#include "toml.h"

#include <cctype>
#include <charconv>
#include <cstdio>
#include <sstream>

namespace td::toml {

namespace {

struct Cursor {
    const std::string& s;
    size_t i = 0;
    bool eof() const { return i >= s.size(); }
    char peek() const { return eof() ? '\0' : s[i]; }
    void skip_ws() {
        while (!eof() && (s[i] == ' ' || s[i] == '\t')) ++i;
    }
};

bool is_bare(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }

bool parse_basic_string(Cursor& c, std::string& out, std::string& err) {
    // c at opening quote
    char q = c.s[c.i++];
    while (!c.eof() && c.peek() != q) {
        char ch = c.s[c.i++];
        if (q == '"' && ch == '\\') {
            if (c.eof()) break;
            char e = c.s[c.i++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case '\\': out += '\\'; break;
                case '"': out += '"'; break;
                default: out += e; break;
            }
        } else if (ch == '\n') {
            err = "newline in string";
            return false;
        } else {
            out += ch;
        }
    }
    if (c.eof()) {
        err = "unterminated string";
        return false;
    }
    ++c.i;  // closing quote
    return true;
}

bool parse_key(Cursor& c, std::string& out, std::string& err) {
    c.skip_ws();
    if (c.peek() == '"' || c.peek() == '\'') return parse_basic_string(c, out, err);
    size_t st = c.i;
    while (!c.eof() && is_bare(c.peek())) ++c.i;
    if (st == c.i) {
        err = "expected key";
        return false;
    }
    out = c.s.substr(st, c.i - st);
    return true;
}

std::string escape(const std::string& s) {
    std::string o = "\"";
    for (char ch : s) {
        switch (ch) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            default: o += ch;
        }
    }
    return o + "\"";
}

std::string key_str(const std::string& k) {
    bool bare = !k.empty();
    for (char ch : k)
        if (!is_bare(ch)) bare = false;
    return bare ? k : escape(k);
}

}  // namespace

std::optional<Document> Document::parse(const std::string& text, std::string* error) {
    Document d;
    std::vector<std::string> table;
    d.tables_[table];
    std::string err;
    size_t line_no = 0;
    std::istringstream in(text);
    std::string line;
    auto fail = [&](const std::string& m) -> std::optional<Document> {
        if (error) *error = "line " + std::to_string(line_no) + ": " + m;
        return std::nullopt;
    };
    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Cursor c{line};
        c.skip_ws();
        if (c.eof() || c.peek() == '#') continue;
        if (c.peek() == '[') {
            ++c.i;
            table.clear();
            while (true) {
                std::string part;
                if (!parse_key(c, part, err)) return fail(err);
                table.push_back(part);
                c.skip_ws();
                if (c.peek() == '.') {
                    ++c.i;
                    continue;
                }
                if (c.peek() == ']') {
                    ++c.i;
                    break;
                }
                return fail("bad table header");
            }
            d.tables_[table];
            continue;
        }
        std::string key;
        if (!parse_key(c, key, err)) return fail(err);
        c.skip_ws();
        if (c.peek() != '=') return fail("expected '='");
        ++c.i;
        c.skip_ws();
        Value v;
        char p = c.peek();
        if (p == '"' || p == '\'') {
            std::string s;
            if (!parse_basic_string(c, s, err)) return fail(err);
            v = s;
        } else {
            size_t st = c.i;
            while (!c.eof() && c.peek() != '#' && c.peek() != ' ' && c.peek() != '\t') ++c.i;
            std::string tok = line.substr(st, c.i - st);
            if (tok == "true") v = true;
            else if (tok == "false") v = false;
            else {
                std::string clean;
                for (char ch : tok)
                    if (ch != '_') clean += ch;
                bool is_float = clean.find_first_of(".eE") != std::string::npos;
                if (is_float) {
                    try {
                        size_t used = 0;
                        double dv = std::stod(clean, &used);
                        if (used != clean.size()) return fail("bad number");
                        v = dv;
                    } catch (...) {
                        return fail("bad number");
                    }
                } else {
                    int64_t iv = 0;
                    auto r = std::from_chars(clean.data(), clean.data() + clean.size(), iv);
                    if (r.ec != std::errc{} || r.ptr != clean.data() + clean.size() || clean.empty())
                        return fail("bad value '" + tok + "'");
                    v = iv;
                }
            }
        }
        c.skip_ws();
        if (!c.eof() && c.peek() != '#') return fail("trailing characters");
        d.set(table, key, v);
    }
    return d;
}

std::string Document::serialize() const {
    std::ostringstream o;
    auto write_kv = [&](const std::vector<std::pair<std::string, Value>>& kvs) {
        for (auto& [k, v] : kvs) {
            o << key_str(k) << " = ";
            if (auto s = std::get_if<std::string>(&v)) o << escape(*s);
            else if (auto i = std::get_if<int64_t>(&v)) o << *i;
            else if (auto b = std::get_if<bool>(&v)) o << (*b ? "true" : "false");
            else if (auto f = std::get_if<double>(&v)) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "%.6g", *f);
                std::string num = buf;
                if (num.find_first_of(".eE") == std::string::npos) num += ".0";
                o << num;
            }
            o << "\n";
        }
    };
    auto root = tables_.find({});
    if (root != tables_.end()) write_kv(root->second);
    for (auto& [path, kvs] : tables_) {
        if (path.empty()) continue;
        o << "\n[";
        for (size_t i = 0; i < path.size(); ++i) o << (i ? "." : "") << key_str(path[i]);
        o << "]\n";
        write_kv(kvs);
    }
    return o.str();
}

void Document::set(const std::vector<std::string>& t, const std::string& k, Value v) {
    auto& kvs = tables_[t];
    for (auto& kv : kvs)
        if (kv.first == k) {
            kv.second = std::move(v);
            return;
        }
    kvs.emplace_back(k, std::move(v));
}

const Value* Document::get(const std::vector<std::string>& t, const std::string& k) const {
    auto it = tables_.find(t);
    if (it == tables_.end()) return nullptr;
    for (auto& kv : it->second)
        if (kv.first == k) return &kv.second;
    return nullptr;
}

std::string Document::get_string(const std::vector<std::string>& t, const std::string& k, std::string def) const {
    if (auto v = get(t, k))
        if (auto s = std::get_if<std::string>(v)) return *s;
    return def;
}

int64_t Document::get_int(const std::vector<std::string>& t, const std::string& k, int64_t def) const {
    if (auto v = get(t, k)) {
        if (auto i = std::get_if<int64_t>(v)) return *i;
        if (auto f = std::get_if<double>(v)) return static_cast<int64_t>(*f);
    }
    return def;
}

double Document::get_double(const std::vector<std::string>& t, const std::string& k, double def) const {
    if (auto v = get(t, k)) {
        if (auto f = std::get_if<double>(v)) return *f;
        if (auto i = std::get_if<int64_t>(v)) return double(*i);
    }
    return def;
}

bool Document::get_bool(const std::vector<std::string>& t, const std::string& k, bool def) const {
    if (auto v = get(t, k))
        if (auto b = std::get_if<bool>(v)) return *b;
    return def;
}

std::vector<std::vector<std::string>> Document::tables() const {
    std::vector<std::vector<std::string>> out;
    for (auto& [p, _] : tables_)
        if (!p.empty()) out.push_back(p);
    return out;
}

void Document::erase_table(const std::vector<std::string>& t) { tables_.erase(t); }

}  // namespace td::toml
