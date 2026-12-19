// Minimal TOML subset reader/writer for config.toml:
//   [table] / [table."quoted.key"] headers, key = "string" | integer | float | true/false, # comments.
// Arrays, inline tables and multi-line strings are not supported (not needed by the config).
#pragma once

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace td::toml {

using Value = std::variant<std::string, int64_t, double, bool>;

// Tables are addressed by path segments, so quoted keys containing dots (serial numbers) round-trip.
class Document {
public:
    static std::optional<Document> parse(const std::string& text, std::string* error = nullptr);
    std::string serialize() const;

    // table: e.g. {"tablet", "R52N1234"}; empty for root
    void set(const std::vector<std::string>& table, const std::string& key, Value v);
    const Value* get(const std::vector<std::string>& table, const std::string& key) const;

    std::string get_string(const std::vector<std::string>& t, const std::string& k, std::string def = {}) const;
    int64_t get_int(const std::vector<std::string>& t, const std::string& k, int64_t def = 0) const;
    double get_double(const std::vector<std::string>& t, const std::string& k, double def = 0) const;
    bool get_bool(const std::vector<std::string>& t, const std::string& k, bool def = false) const;

    std::vector<std::vector<std::string>> tables() const;  // all table paths present
    void erase_table(const std::vector<std::string>& t);

private:
    // table path -> ordered key/value list
    std::map<std::vector<std::string>, std::vector<std::pair<std::string, Value>>> tables_;
};

}  // namespace td::toml
