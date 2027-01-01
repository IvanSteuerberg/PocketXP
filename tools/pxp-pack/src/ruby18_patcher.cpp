// SPDX-License-Identifier: MIT
#include "ruby18_patcher.hpp"

#include <cctype>
#include <string_view>

namespace pxp_pack {
namespace {

bool is_ident_char(char ch) noexcept {
    const unsigned char u = static_cast<unsigned char>(ch);
    return std::isalnum(u) != 0 || ch == '_';
}

bool match_token_at(std::string_view src, std::size_t pos, std::string_view tok) noexcept {
    if (pos + tok.size() > src.size()) {
        return false;
    }
    if (src.substr(pos, tok.size()) != tok) {
        return false;
    }
    if (pos > 0 && is_ident_char(src[pos - 1])) {
        return false;
    }
    if (pos + tok.size() < src.size() && is_ident_char(src[pos + tok.size()])) {
        return false;
    }
    return true;
}

}  // namespace

Ruby18PatchResult rewrite_ruby18_source(const std::string& input) {
    Ruby18PatchResult res;
    res.source.reserve(input.size() + 32);

    const std::string_view src(input);
    std::size_t i = 0;
    bool in_single = false;
    bool in_double = false;
    bool in_comment = false;
    bool at_line_start = true;
    bool in_when_header = false;
    int ternary_depth = 0;
    int paren_depth = 0;
    int bracket_depth = 0;
    int brace_depth = 0;

    while (i < src.size()) {
        const char ch = src[i];

        if (in_comment) {
            res.source.push_back(ch);
            if (ch == '\n') {
                in_comment = false;
                at_line_start = true;
                in_when_header = false;
                ternary_depth = 0;
            }
            ++i;
            continue;
        }

        if (in_single) {
            res.source.push_back(ch);
            if (ch == '\\' && i + 1 < src.size()) {
                res.source.push_back(src[i + 1]);
                i += 2;
                continue;
            }
            if (ch == '\'') {
                in_single = false;
            }
            ++i;
            continue;
        }

        if (in_double) {
            res.source.push_back(ch);
            if (ch == '\\' && i + 1 < src.size()) {
                res.source.push_back(src[i + 1]);
                i += 2;
                continue;
            }
            if (ch == '"') {
                in_double = false;
            }
            ++i;
            continue;
        }

        if (ch == '#') {
            in_comment = true;
            res.source.push_back(ch);
            ++i;
            continue;
        }
        if (ch == '\'') {
            in_single = true;
            at_line_start = false;
            res.source.push_back(ch);
            ++i;
            continue;
        }
        if (ch == '"') {
            in_double = true;
            at_line_start = false;
            res.source.push_back(ch);
            ++i;
            continue;
        }

        if (ch == '(') {
            ++paren_depth;
        } else if (ch == ')' && paren_depth > 0) {
            --paren_depth;
        } else if (ch == '[') {
            ++bracket_depth;
        } else if (ch == ']' && bracket_depth > 0) {
            --bracket_depth;
        } else if (ch == '{') {
            ++brace_depth;
        } else if (ch == '}' && brace_depth > 0) {
            --brace_depth;
        }

        if (ch == '\n') {
            at_line_start = true;
            in_when_header = false;
            ternary_depth = 0;
            res.source.push_back(ch);
            ++i;
            continue;
        }

        if (match_token_at(src, i, "File.exists?")) {
            res.source += "File.exist?";
            i += 12;
            ++res.rewrite_count;
            at_line_start = false;
            continue;
        }
        if (match_token_at(src, i, "Dir.exists?")) {
            res.source += "Dir.exist?";
            i += 11;
            ++res.rewrite_count;
            at_line_start = false;
            continue;
        }

        if (at_line_start && match_token_at(src, i, "when")) {
            in_when_header = true;
            ternary_depth = 0;
            at_line_start = false;
            res.source += "when";
            i += 4;
            continue;
        }

        if (in_when_header && paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
            if (ch == ';') {
                in_when_header = false;
                ternary_depth = 0;
            } else if (ch == '?') {
                ++ternary_depth;
            } else if (ch == ':' && ternary_depth > 0 &&
                       (i + 1 >= src.size() || src[i + 1] != ':') &&
                       (i == 0 || src[i - 1] != ':')) {
                --ternary_depth;
            } else if (ch == ':' && ternary_depth == 0 &&
                       (i + 1 >= src.size() || src[i + 1] != ':') &&
                       (i == 0 || src[i - 1] != ':')) {
                const char next = (i + 1 < src.size()) ? src[i + 1] : '\n';
                if (next == ' ' || next == '\t' || next == '\r' || next == '\n' || next == '#') {
                    res.source += " then";
                    in_when_header = false;
                    ++res.rewrite_count;
                    ++i;
                    continue;
                }
            }
        }

        if (ch != ' ' && ch != '\t' && ch != '\r') {
            at_line_start = false;
        }
        res.source.push_back(ch);
        ++i;
    }

    return res;
}

}  // namespace pxp_pack
