// The per-world record Save\world_<name>.ascent: one `key = value` line each, or the difficulty's name alone. Ascent and
// LovelyOptions each move their own lines into Kyubu's world options. No game or loader access: this part is tested.
#pragma once
#include <string>
#include <string_view>

namespace ascent_record {

// A world option of the importing mod, and the text world_option_store takes.
struct Option {
    std::string key, value;
};

inline std::string_view trimmed(std::string_view text) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    while (!text.empty() && blank(text.back())) text.remove_suffix(1);
    return text;
}

// Offers each line to `convert(name, value, option)`, true for a line of the calling mod that it understands, and then to
// `store(option)`, true when it is kept. Returns the record without the lines stored, every other line as it was; empty when
// nothing but blank lines is left. A record without any '=' is the difficulty's name, one line named "difficulty".
template <typename Convert, typename Store>
std::string take_lines(std::string_view record, Convert convert, Store store) {
    const bool name_alone = record.find('=') == std::string_view::npos;
    std::string rest;
    bool left = false;
    while (!record.empty()) {
        const std::size_t eol = record.find('\n');
        const std::string_view whole = record.substr(0, eol == std::string_view::npos ? record.size() : eol + 1);
        record.remove_prefix(whole.size());
        const std::string_view line = trimmed(whole);
        std::string_view name, value;
        if (!line.empty() && line.front() != '#') {
            const std::size_t eq = line.find('=');
            if (name_alone) {
                name = "difficulty";
                value = line;
            } else if (eq != std::string_view::npos) {
                name = trimmed(line.substr(0, eq));
                value = trimmed(line.substr(eq + 1));
            }
        }
        Option option;
        if (!name.empty() && convert(name, value, option) && store(option)) continue;
        rest.append(whole);
        left = left || !line.empty();
    }
    return left ? rest : std::string();
}

}  // namespace ascent_record
