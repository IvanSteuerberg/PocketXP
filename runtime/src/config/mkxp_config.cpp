// SPDX-License-Identifier: MIT
#include "pocketxp/config/mkxp_config.hpp"

#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <utility>

namespace pocketxp::config {

namespace {

constexpr int kMaxJsonDepth = 64;

void set_error(std::string* out_error, const std::string& message) {
    if (out_error != nullptr) {
        *out_error = message;
    }
}

void strip_utf8_bom(std::string_view& text) noexcept {
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3);
    }
}

bool is_ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

char to_lower_ascii(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch + ('a' - 'A'));
    }
    return ch;
}

std::string lowercase_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(to_lower_ascii(ch));
    }
    return out;
}

std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

void append_utf8(std::string& out, std::uint32_t codepoint) {
    if (codepoint <= 0x7Fu) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) noexcept : input_(input) {
        strip_utf8_bom(input_);
    }

    bool parse_root(JsonValue& out, std::string& error) {
        if (!skip_ws_and_comments(error)) {
            return false;
        }
        if (pos_ >= input_.size()) {
            error = "Unexpected end of JSON input";
            return false;
        }
        if (!parse_value(out, 0, error)) {
            return false;
        }
        if (!skip_ws_and_comments(error)) {
            return false;
        }
        if (pos_ != input_.size()) {
            error = "Unexpected trailing content at offset " + std::to_string(pos_);
            return false;
        }
        return true;
    }

private:
    bool skip_ws_and_comments(std::string& error) noexcept {
        while (pos_ < input_.size()) {
            const char ch = input_[pos_];
            if (is_ascii_space(ch)) {
                ++pos_;
                continue;
            }
            if (ch == '/' && (pos_ + 1) < input_.size()) {
                const char next = input_[pos_ + 1];
                if (next == '/') {
                    pos_ += 2;
                    while (pos_ < input_.size() && input_[pos_] != '\n') {
                        ++pos_;
                    }
                    continue;
                }
                if (next == '*') {
                    pos_ += 2;
                    bool closed = false;
                    while ((pos_ + 1) < input_.size()) {
                        if (input_[pos_] == '*' && input_[pos_ + 1] == '/') {
                            pos_ += 2;
                            closed = true;
                            break;
                        }
                        ++pos_;
                    }
                    if (!closed) {
                        error = "Unterminated block comment";
                        return false;
                    }
                    continue;
                }
            }
            break;
        }
        return true;
    }

    bool parse_value(JsonValue& out, int depth, std::string& error) {
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeded";
            return false;
        }
        if (!skip_ws_and_comments(error)) {
            return false;
        }
        if (pos_ >= input_.size()) {
            error = "Unexpected end of JSON value";
            return false;
        }

        const char ch = input_[pos_];
        if (ch == '{') {
            return parse_object(out, depth + 1, error);
        }
        if (ch == '[') {
            return parse_array(out, depth + 1, error);
        }
        if (ch == '"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return parse_string(out.string_value, error);
        }
        if (ch == 't') {
            return parse_literal("true", JsonValue::Type::Bool, true, out, error);
        }
        if (ch == 'f') {
            return parse_literal("false", JsonValue::Type::Bool, false, out, error);
        }
        if (ch == 'n') {
            return parse_literal("null", JsonValue::Type::Null, false, out, error);
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            return parse_number(out, error);
        }

        error = "Unexpected character at offset " + std::to_string(pos_);
        return false;
    }

    bool parse_literal(std::string_view literal,
                       JsonValue::Type type,
                       bool bool_val,
                       JsonValue& out,
                       std::string& error) {
        if (input_.substr(pos_, literal.size()) != literal) {
            error = "Invalid literal at offset " + std::to_string(pos_);
            return false;
        }
        pos_ += literal.size();
        out = JsonValue{};
        out.type = type;
        out.bool_value = bool_val;
        return true;
    }

    bool parse_hex4(std::uint32_t& out_val, std::string& error) {
        if ((pos_ + 4) > input_.size()) {
            error = "Incomplete \\u escape at offset " + std::to_string(pos_);
            return false;
        }
        std::uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = input_[pos_ + static_cast<std::size_t>(i)];
            val <<= 4;
            if (ch >= '0' && ch <= '9') {
                val |= static_cast<std::uint32_t>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                val |= static_cast<std::uint32_t>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                val |= static_cast<std::uint32_t>(ch - 'A' + 10);
            } else {
                error = "Invalid hex digit in \\u escape at offset " +
                        std::to_string(pos_ + static_cast<std::size_t>(i));
                return false;
            }
        }
        pos_ += 4;
        out_val = val;
        return true;
    }

    bool parse_string(std::string& out, std::string& error) {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            error = "Expected '\"' at offset " + std::to_string(pos_);
            return false;
        }
        ++pos_;
        out.clear();

        while (pos_ < input_.size()) {
            const unsigned char uch = static_cast<unsigned char>(input_[pos_]);
            if (uch == '"') {
                ++pos_;
                return true;
            }
            if (uch < 0x20u) {
                error = "Unescaped control character in string at offset " + std::to_string(pos_);
                return false;
            }
            if (uch != '\\') {
                out.push_back(static_cast<char>(uch));
                ++pos_;
                continue;
            }

            ++pos_;
            if (pos_ >= input_.size()) {
                error = "Unterminated escape sequence in string";
                return false;
            }
            const char esc = input_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t code = 0;
                    if (!parse_hex4(code, error)) {
                        return false;
                    }
                    if (code >= 0xD800u && code <= 0xDBFFu) {
                        if ((pos_ + 2) > input_.size() ||
                            input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                            error = "Missing low surrogate after high surrogate";
                            return false;
                        }
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (!parse_hex4(low, error)) {
                            return false;
                        }
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            error = "Invalid low surrogate code unit";
                            return false;
                        }
                        code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (code >= 0xDC00u && code <= 0xDFFFu) {
                        error = "Unexpected lone low surrogate";
                        return false;
                    }
                    append_utf8(out, code);
                    break;
                }
                default:
                    error = "Invalid escape sequence '\\" + std::string(1, esc) + "'";
                    return false;
            }
        }

        error = "Unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& error) {
        const std::size_t start = pos_;
        if (input_[pos_] == '-') {
            ++pos_;
            if (pos_ >= input_.size()) {
                error = "Invalid number at offset " + std::to_string(start);
                return false;
            }
        }

        if (input_[pos_] == '0') {
            ++pos_;
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            error = "Invalid number at offset " + std::to_string(start);
            return false;
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                error = "Invalid fractional part in number at offset " + std::to_string(start);
                return false;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }

        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                error = "Invalid exponent in number at offset " + std::to_string(start);
                return false;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }

        const std::string token(input_.substr(start, pos_ - start));
        std::istringstream iss(token);
        iss.imbue(std::locale::classic());
        double value = 0.0;
        if (!(iss >> value) || !std::isfinite(value)) {
            error = "Number out of range at offset " + std::to_string(start);
            return false;
        }

        out = JsonValue{};
        out.type = JsonValue::Type::Number;
        out.number_value = value;
        return true;
    }

    bool parse_array(JsonValue& out, int depth, std::string& error) {
        ++pos_;  // '['
        out = JsonValue{};
        out.type = JsonValue::Type::Array;

        if (!skip_ws_and_comments(error)) {
            return false;
        }
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            return true;
        }

        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth, error)) {
                return false;
            }
            out.array_value.push_back(std::move(elem));

            if (!skip_ws_and_comments(error)) {
                return false;
            }
            if (pos_ >= input_.size()) {
                error = "Unterminated JSON array";
                return false;
            }
            const char ch = input_[pos_++];
            if (ch == ']') {
                return true;
            }
            if (ch != ',') {
                error = "Expected ',' or ']' in JSON array at offset " + std::to_string(pos_ - 1);
                return false;
            }
            if (!skip_ws_and_comments(error)) {
                return false;
            }
            if (pos_ < input_.size() && input_[pos_] == ']') {
                ++pos_;
                return true;
            }
        }
    }

    bool parse_object(JsonValue& out, int depth, std::string& error) {
        ++pos_;  // '{'
        out = JsonValue{};
        out.type = JsonValue::Type::Object;

        if (!skip_ws_and_comments(error)) {
            return false;
        }
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            return true;
        }

        while (true) {
            if (!skip_ws_and_comments(error)) {
                return false;
            }
            std::string key;
            if (!parse_string(key, error)) {
                return false;
            }
            if (!skip_ws_and_comments(error)) {
                return false;
            }
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                error = "Expected ':' after object key at offset " + std::to_string(pos_);
                return false;
            }
            ++pos_;

            JsonValue val;
            if (!parse_value(val, depth, error)) {
                return false;
            }
            out.object_value[std::move(key)] = std::move(val);

            if (!skip_ws_and_comments(error)) {
                return false;
            }
            if (pos_ >= input_.size()) {
                error = "Unterminated JSON object";
                return false;
            }
            const char ch = input_[pos_++];
            if (ch == '}') {
                return true;
            }
            if (ch != ',') {
                error = "Expected ',' or '}' in JSON object at offset " + std::to_string(pos_ - 1);
                return false;
            }
            if (!skip_ws_and_comments(error)) {
                return false;
            }
            if (pos_ < input_.size() && input_[pos_] == '}') {
                ++pos_;
                return true;
            }
        }
    }

    std::string_view input_;
    std::size_t pos_ = 0;
};

bool read_file_to_string(const std::string& path, std::string& out, std::string* out_error) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        set_error(out_error, "Failed to open file: " + path);
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file.good() && !file.eof()) {
        set_error(out_error, "Failed to read file: " + path);
        return false;
    }
    out = buffer.str();
    return true;
}

bool extract_int(const JsonValue& val,
                 const char* field,
                 int min_val,
                 int max_val,
                 int& out,
                 std::string* out_error) {
    if (!val.is_number() || !std::isfinite(val.number_value) ||
        std::floor(val.number_value) != val.number_value ||
        val.number_value < static_cast<double>(min_val) ||
        val.number_value > static_cast<double>(max_val)) {
        set_error(out_error, std::string("Invalid integer value for field '") + field + "'");
        return false;
    }
    out = static_cast<int>(val.number_value);
    return true;
}

bool extract_bool(const JsonValue& val,
                  const char* field,
                  bool& out,
                  std::string* out_error) {
    if (!val.is_bool()) {
        set_error(out_error, std::string("Expected boolean for field '") + field + "'");
        return false;
    }
    out = val.bool_value;
    return true;
}

bool extract_string(const JsonValue& val,
                    const char* field,
                    std::string& out,
                    std::string* out_error) {
    if (!val.is_string()) {
        set_error(out_error, std::string("Expected string for field '") + field + "'");
        return false;
    }
    out = val.string_value;
    return true;
}

bool extract_string_array(const JsonValue& val,
                          const char* field,
                          std::vector<std::string>& out,
                          std::string* out_error) {
    if (!val.is_array()) {
        set_error(out_error, std::string("Expected array of strings for field '") + field + "'");
        return false;
    }
    std::vector<std::string> items;
    items.reserve(val.array_value.size());
    for (const JsonValue& elem : val.array_value) {
        if (!elem.is_string()) {
            set_error(out_error,
                      std::string("Expected string element in array field '") + field + "'");
            return false;
        }
        items.push_back(elem.string_value);
    }
    out = std::move(items);
    return true;
}

}  // namespace

bool parse_json(std::string_view input, JsonValue& out, std::string* out_error) {
    JsonParser parser(input);
    JsonValue parsed;
    std::string error;
    if (!parser.parse_root(parsed, error)) {
        set_error(out_error, error);
        return false;
    }
    out = std::move(parsed);
    return true;
}

bool parse_mkxp_json(std::string_view json_text,
                     MkxpConfig& out,
                     std::string* out_error) {
    JsonValue root;
    if (!parse_json(json_text, root, out_error)) {
        return false;
    }
    if (!root.is_object()) {
        set_error(out_error, "mkxp.json root value must be a JSON object");
        return false;
    }

    MkxpConfig cfg;
    for (const auto& entry : root.object_value) {
        const std::string& key = entry.first;
        const JsonValue& val = entry.second;

        if (key == "rgssVersion") {
            if (!extract_int(val, "rgssVersion", 0, 3, cfg.rgss_version, out_error)) {
                return false;
            }
        } else if (key == "gameFolder") {
            if (!extract_string(val, "gameFolder", cfg.game_folder, out_error)) {
                return false;
            }
        } else if (key == "RTP") {
            if (!extract_string_array(val, "RTP", cfg.rtp, out_error)) {
                return false;
            }
        } else if (key == "preloadScript") {
            if (!extract_string_array(val, "preloadScript", cfg.preload_script, out_error)) {
                return false;
            }
        } else if (key == "fixedAspectRatio") {
            if (!extract_bool(val, "fixedAspectRatio", cfg.fixed_aspect_ratio, out_error)) {
                return false;
            }
        } else if (key == "smoothScaling") {
            if (!extract_bool(val, "smoothScaling", cfg.smooth_scaling, out_error)) {
                return false;
            }
        } else if (key == "frameSkip") {
            if (!extract_bool(val, "frameSkip", cfg.frame_skip, out_error)) {
                return false;
            }
        } else if (key == "anyAltToggleFS") {
            if (!extract_bool(val, "anyAltToggleFS", cfg.any_alt_toggle_fs, out_error)) {
                return false;
            }
        } else if (key == "bindingNames") {
            if (!val.is_object()) {
                set_error(out_error, "Expected object for field 'bindingNames'");
                return false;
            }
            std::map<std::string, std::string> names;
            for (const auto& b : val.object_value) {
                if (!b.second.is_string()) {
                    set_error(out_error,
                              "Expected string value for bindingNames entry '" + b.first + "'");
                    return false;
                }
                names[b.first] = b.second.string_value;
            }
            cfg.binding_names = std::move(names);
        } else if (key == "windowTitle") {
            if (!extract_string(val, "windowTitle", cfg.window_title, out_error)) {
                return false;
            }
        } else if (key == "defScreenW") {
            if (!extract_int(val, "defScreenW", 1, 16384, cfg.def_screen_w, out_error)) {
                return false;
            }
        } else if (key == "defScreenH") {
            if (!extract_int(val, "defScreenH", 1, 16384, cfg.def_screen_h, out_error)) {
                return false;
            }
        } else if (key == "solidFonts") {
            if (!extract_bool(val, "solidFonts", cfg.solid_fonts, out_error)) {
                return false;
            }
        } else if (key == "subImageFix") {
            if (!extract_bool(val, "subImageFix", cfg.sub_image_fix, out_error)) {
                return false;
            }
        } else if (key == "midiSoundFont") {
            if (!extract_string(val, "midiSoundFont", cfg.midi_sound_font, out_error)) {
                return false;
            }
        } else if (key == "SECacheCount") {
            if (!extract_int(val, "SECacheCount", 0, 1024, cfg.se_cache_count, out_error)) {
                return false;
            }
        }
    }

    cfg.raw_config = std::move(root.object_value);
    out = std::move(cfg);
    return true;
}

bool load_mkxp_json_file(const std::string& path,
                         MkxpConfig& out,
                         std::string* out_error) {
    std::string contents;
    if (!read_file_to_string(path, contents, out_error)) {
        return false;
    }
    return parse_mkxp_json(contents, out, out_error);
}

bool parse_game_ini(std::string_view ini_text,
                    GameIni& out,
                    std::string* out_error) {
    strip_utf8_bom(ini_text);

    GameIni parsed;
    bool in_game_section = true;

    std::size_t line_start = 0;
    while (line_start <= ini_text.size()) {
        std::size_t line_end = line_start;
        while (line_end < ini_text.size() &&
               ini_text[line_end] != '\n' &&
               ini_text[line_end] != '\r') {
            ++line_end;
        }

        const std::string_view raw_line = ini_text.substr(line_start, line_end - line_start);
        const std::string_view line = trim_ascii(raw_line);

        if (!line.empty() && line.front() != ';' && line.front() != '#') {
            if (line.front() == '[') {
                if (line.back() != ']') {
                    set_error(out_error, "Malformed section header in Game.ini");
                    return false;
                }
                const std::string section =
                    lowercase_ascii(trim_ascii(line.substr(1, line.size() - 2)));
                in_game_section = (section == "game");
            } else if (in_game_section) {
                const std::size_t eq_pos = line.find('=');
                if (eq_pos == std::string_view::npos) {
                    set_error(out_error, "Malformed key=value line in Game.ini");
                    return false;
                }
                const std::string key = lowercase_ascii(trim_ascii(line.substr(0, eq_pos)));
                const std::string_view value = trim_ascii(line.substr(eq_pos + 1));

                if (key == "title") {
                    parsed.title.assign(value);
                } else if (key == "scripts") {
                    parsed.scripts.assign(value);
                } else if (key == "library") {
                    parsed.library.assign(value);
                } else if (key == "rtp1") {
                    parsed.rtp[0].assign(value);
                } else if (key == "rtp2") {
                    parsed.rtp[1].assign(value);
                } else if (key == "rtp3") {
                    parsed.rtp[2].assign(value);
                }
            }
        }

        if (line_end >= ini_text.size()) {
            break;
        }
        if (ini_text[line_end] == '\r' &&
            (line_end + 1) < ini_text.size() &&
            ini_text[line_end + 1] == '\n') {
            line_start = line_end + 2;
        } else {
            line_start = line_end + 1;
        }
    }

    out = std::move(parsed);
    return true;
}

bool load_game_ini_file(const std::string& path,
                        GameIni& out,
                        std::string* out_error) {
    std::string contents;
    if (!read_file_to_string(path, contents, out_error)) {
        return false;
    }
    return parse_game_ini(contents, out, out_error);
}

}  // namespace pocketxp::config
