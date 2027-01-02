// SPDX-License-Identifier: MIT
#include "pocketxp/compat/ruby18_rewriter.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pocketxp::compat {
namespace {

enum class TokKind {
    Ident,
    Number,
    Punct,
    Space,
    Newline,
    Literal,
    Comment,
};

struct Token {
    TokKind kind = TokKind::Punct;
    std::string_view text;
    std::size_t pos = 0;
    std::size_t line = 1;
};

bool is_ident_start(char c) {
    const auto uc = static_cast<unsigned char>(c);
    return std::isalpha(uc) != 0 || c == '_';
}

bool is_ident_char(char c) {
    const auto uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '_';
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

bool starts_with_at(std::string_view src, std::size_t pos, std::string_view text) {
    return pos + text.size() <= src.size() &&
           src.compare(pos, text.size(), text) == 0;
}

struct PendingHeredoc {
    std::string terminator;
    bool allow_indent = false;
};

class Lexer {
public:
    explicit Lexer(std::string_view source) : src_(source) {}

    std::vector<Token> run() {
        while (i_ < src_.size()) {
            const char c = src_[i_];
            if (c == ' ' || c == '\t' || c == '\r') {
                scan_space();
            } else if (c == '\n') {
                scan_newline();
            } else if (c == '#') {
                scan_comment();
            } else if (at_line_start() && starts_with_at(src_, i_, "=begin") &&
                       block_comment_boundary(i_ + 6)) {
                scan_block_comment();
            } else if (c == '\'' || c == '"' || c == '`') {
                scan_quoted_literal(c);
            } else if (c == '/' && regex_allowed()) {
                scan_regex();
            } else if (c == '%') {
                scan_percent_or_punct();
            } else if (c == '?' && char_literal_allowed()) {
                scan_char_literal();
            } else if (c == '<' && try_heredoc()) {
                // Heredoc opener consumed and pending list updated.
            } else if (is_ident_start(c) || c == '@' || c == '$') {
                scan_ident();
            } else if (is_digit(c)) {
                scan_number();
            } else {
                scan_operator();
            }
        }
        return std::move(tokens_);
    }

private:
    bool at_line_start() const {
        return i_ == 0 || src_[i_ - 1] == '\n';
    }

    bool block_comment_boundary(std::size_t pos) const {
        return pos >= src_.size() || src_[pos] == ' ' || src_[pos] == '\t' ||
               src_[pos] == '\n' || src_[pos] == '\r';
    }

    const Token* last_sig() const {
        return has_last_sig_ ? &last_sig_storage_ : nullptr;
    }

    void push(TokKind kind, std::size_t start, std::size_t end, std::size_t line) {
        Token token;
        token.kind = kind;
        token.text = src_.substr(start, end - start);
        token.pos = start;
        token.line = line;
        if (kind != TokKind::Space && kind != TokKind::Comment) {
            has_last_sig_ = true;
            last_sig_storage_ = token;
        }
        tokens_.push_back(std::move(token));
    }

    bool regex_allowed() const {
        const Token* last = last_sig();
        if (last == nullptr) {
            return true;
        }
        if (last->kind == TokKind::Newline) {
            return true;
        }
        if (last->kind == TokKind::Punct) {
            const std::string_view t = last->text;
            return t != ")" && t != "]" && t != "}" && t != "?";
        }
        if (last->kind == TokKind::Ident) {
            static const char* const kRegexKeywords[] = {
                "return", "when", "if",   "unless", "while", "until", "and",
                "or",     "not",  "then", "do",     "else",  "elsif", "case",
                "in",     "rescue", "match", "gsub", "sub", "split", "scan",
            };
            for (const char* keyword : kRegexKeywords) {
                if (last->text == keyword) {
                    return true;
                }
            }
            // Method argument regex (`gsub /re/, ''`) vs. division (`a / b`,
            // `num/2`). A regex literal requires whitespace before `/` and no
            // whitespace or `=` immediately after it; otherwise `/` is the
            // division operator following the identifier.
            if (i_ > 0 && (src_[i_ - 1] == ' ' || src_[i_ - 1] == '\t') &&
                i_ + 1 < src_.size() && src_[i_ + 1] != ' ' &&
                src_[i_ + 1] != '\t' && src_[i_ + 1] != '\n' &&
                src_[i_ + 1] != '=') {
                return true;
            }
            return false;
        }
        return false;
    }

    bool char_literal_allowed() const {
        const Token* last = last_sig();
        if (last == nullptr) {
            return true;
        }
        if (last->kind == TokKind::Newline) {
            return true;
        }
        if (last->kind == TokKind::Punct) {
            const std::string_view t = last->text;
            return t != ")" && t != "]" && t != "}";
        }
        if (last->kind == TokKind::Ident) {
            static const char* const kKeywords[] = {
                "return", "when", "if", "unless", "while", "until", "and",
                "or",     "not",  "then", "do",   "else",  "elsif",
            };
            for (const char* keyword : kKeywords) {
                if (last->text == keyword) {
                    return true;
                }
            }
        }
        return false;
    }

    void scan_space() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        while (i_ < src_.size() &&
               (src_[i_] == ' ' || src_[i_] == '\t' || src_[i_] == '\r')) {
            ++i_;
        }
        push(TokKind::Space, start, i_, line);
    }

    void scan_newline() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        ++i_;
        push(TokKind::Newline, start, i_, line);
        ++line_;
        consume_pending_heredocs();
    }

    void consume_pending_heredocs() {
        while (!pending_heredocs_.empty()) {
            const PendingHeredoc heredoc = pending_heredocs_.front();
            pending_heredocs_.erase(pending_heredocs_.begin());
            const std::size_t body_start = i_;
            const std::size_t body_line = line_;
            while (i_ < src_.size()) {
                const std::size_t line_start = i_;
                std::size_t line_end = i_;
                while (line_end < src_.size() && src_[line_end] != '\n') {
                    ++line_end;
                }
                std::string_view content =
                    src_.substr(line_start, line_end - line_start);
                if (!content.empty() && content.back() == '\r') {
                    content.remove_suffix(1);
                }
                if (heredoc.allow_indent) {
                    std::size_t trim = 0;
                    while (trim < content.size() &&
                           (content[trim] == ' ' || content[trim] == '\t')) {
                        ++trim;
                    }
                    content.remove_prefix(trim);
                }
                const bool is_terminator = content == heredoc.terminator;
                if (line_end < src_.size()) {
                    i_ = line_end + 1;
                    ++line_;
                } else {
                    i_ = line_end;
                }
                if (is_terminator) {
                    break;
                }
            }
            if (i_ > body_start) {
                Token token;
                token.kind = TokKind::Literal;
                token.text = src_.substr(body_start, i_ - body_start);
                token.pos = body_start;
                token.line = body_line;
                tokens_.push_back(std::move(token));
                has_last_sig_ = true;
                last_sig_storage_.kind = TokKind::Newline;
                last_sig_storage_.text = "\n";
                last_sig_storage_.pos = i_;
                last_sig_storage_.line = line_;
                Token newline_token;
                newline_token.kind = TokKind::Newline;
                newline_token.text = "\n";
                newline_token.pos = i_;
                newline_token.line = line_;
                tokens_.push_back(std::move(newline_token));
            }
        }
    }

    void scan_comment() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        while (i_ < src_.size() && src_[i_] != '\n') {
            ++i_;
        }
        push(TokKind::Comment, start, i_, line);
    }

    void scan_block_comment() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        while (i_ < src_.size()) {
            const std::size_t line_start = i_;
            std::size_t line_end = i_;
            while (line_end < src_.size() && src_[line_end] != '\n') {
                ++line_end;
            }
            const bool is_end = starts_with_at(src_, line_start, "=end") &&
                                block_comment_boundary(line_start + 4);
            if (line_end < src_.size()) {
                i_ = line_end + 1;
                ++line_;
            } else {
                i_ = line_end;
            }
            if (is_end) {
                break;
            }
        }
        push(TokKind::Literal, start, i_, line);
    }

    std::size_t skip_quoted_simple(std::size_t start, char quote) {
        std::size_t j = start + 1;
        while (j < src_.size()) {
            const char c = src_[j];
            if (c == '\\') {
                if (j + 1 < src_.size() && src_[j + 1] == '\n') {
                    ++line_;
                }
                j += 2;
                continue;
            }
            if (c == quote) {
                return j + 1;
            }
            if (c == '\n') {
                ++line_;
            }
            ++j;
        }
        return j;
    }

    std::size_t skip_interpolation(std::size_t start) {
        std::size_t j = start;
        int depth = 1;
        while (j < src_.size() && depth > 0) {
            const char c = src_[j];
            if (c == '{') {
                ++depth;
                ++j;
            } else if (c == '}') {
                --depth;
                ++j;
            } else if (c == '\'' || c == '"' || c == '`') {
                j = skip_quoted_simple(j, c);
            } else if (c == '\\') {
                if (j + 1 < src_.size() && src_[j + 1] == '\n') {
                    ++line_;
                }
                j += 2;
            } else {
                if (c == '\n') {
                    ++line_;
                }
                ++j;
            }
        }
        return std::min(j, src_.size());
    }

    void scan_quoted_literal(char quote) {
        const std::size_t start = i_;
        const std::size_t start_line = line_;
        std::size_t j = i_ + 1;
        while (j < src_.size()) {
            const char c = src_[j];
            if (c == '\\') {
                if (j + 1 < src_.size()) {
                    if (src_[j + 1] == '\n') {
                        ++line_;
                    }
                    j += 2;
                } else {
                    ++j;
                }
                continue;
            }
            if (c == quote) {
                ++j;
                break;
            }
            if (quote != '\'' && c == '#' && j + 1 < src_.size() &&
                src_[j + 1] == '{') {
                j = skip_interpolation(j + 2);
                continue;
            }
            if (c == '\n') {
                ++line_;
            }
            ++j;
        }
        i_ = j;
        push(TokKind::Literal, start, i_, start_line);
    }

    void scan_regex() {
        const std::size_t start = i_;
        const std::size_t start_line = line_;
        std::size_t j = i_ + 1;
        bool in_class = false;
        while (j < src_.size()) {
            const char c = src_[j];
            if (c == '\\') {
                if (j + 1 < src_.size() && src_[j + 1] == '\n') {
                    ++line_;
                }
                j += 2;
                continue;
            }
            if (c == '[') {
                in_class = true;
            } else if (c == ']') {
                in_class = false;
            } else if (c == '/' && !in_class) {
                ++j;
                while (j < src_.size() &&
                       std::isalpha(static_cast<unsigned char>(src_[j])) != 0) {
                    ++j;
                }
                break;
            } else if (c == '\n') {
                ++line_;
            }
            ++j;
        }
        i_ = std::min(j, src_.size());
        push(TokKind::Literal, start, i_, start_line);
    }

    void scan_percent_or_punct() {
        const std::size_t start = i_;
        const std::size_t start_line = line_;
        std::size_t j = start + 1;
        bool interpolating = true;
        bool regex_type = false;
        if (j < src_.size() &&
            std::isalpha(static_cast<unsigned char>(src_[j])) != 0) {
            const char type = src_[j];
            if (type == 'q' || type == 'w' || type == 'i' || type == 's') {
                interpolating = false;
            } else if (type != 'Q' && type != 'W' && type != 'I' &&
                       type != 'r' && type != 'x') {
                i_ = start + 1;
                push(TokKind::Punct, start, i_, start_line);
                return;
            }
            regex_type = type == 'r';
            ++j;
        }
        if (j >= src_.size()) {
            i_ = start + 1;
            push(TokKind::Punct, start, i_, start_line);
            return;
        }
        const char open = src_[j];
        if (std::isalnum(static_cast<unsigned char>(open)) != 0 ||
            open == ' ' || open == '\t' || open == '\n' || open == '=') {
            i_ = start + 1;
            push(TokKind::Punct, start, i_, start_line);
            return;
        }
        char close = open;
        if (open == '(') {
            close = ')';
        } else if (open == '[') {
            close = ']';
        } else if (open == '{') {
            close = '}';
        } else if (open == '<') {
            close = '>';
        }
        if (open == '/') {
            regex_type = true;
        }
        ++j;
        int depth = 1;
        while (j < src_.size()) {
            const char c = src_[j];
            if (c == '\\') {
                if (j + 1 < src_.size() && src_[j + 1] == '\n') {
                    ++line_;
                }
                j += 2;
                continue;
            }
            if (interpolating && c == '#' && j + 1 < src_.size() &&
                src_[j + 1] == '{') {
                j = skip_interpolation(j + 2);
                continue;
            }
            if (open != close && c == open) {
                ++depth;
                ++j;
                continue;
            }
            if (c == close) {
                --depth;
                ++j;
                if (depth == 0) {
                    if (regex_type) {
                        while (j < src_.size() &&
                               std::isalpha(
                                   static_cast<unsigned char>(src_[j])) != 0) {
                            ++j;
                        }
                    }
                    break;
                }
                continue;
            }
            if (c == '\n') {
                ++line_;
            }
            ++j;
        }
        i_ = std::min(j, src_.size());
        push(TokKind::Literal, start, i_, start_line);
    }

    void scan_char_literal() {
        const std::size_t start = i_;
        const std::size_t start_line = line_;
        std::size_t j = start + 1;
        if (j < src_.size()) {
            if (src_[j] == '\\') {
                j += 1;
                if (j < src_.size()) {
                    if (src_[j] == '\n') {
                        ++line_;
                    }
                    j += 1;
                }
            } else {
                if (src_[j] == '\n') {
                    ++line_;
                }
                j += 1;
            }
        }
        i_ = std::min(j, src_.size());
        push(TokKind::Literal, start, i_, start_line);
    }

    bool try_heredoc() {
        const std::size_t start = i_;
        if (start + 2 > src_.size() || src_[start] != '<' ||
            src_[start + 1] != '<') {
            return false;
        }
        std::size_t j = start + 2;
        bool allow_indent = false;
        if (j < src_.size() && (src_[j] == '-' || src_[j] == '~')) {
            allow_indent = true;
            ++j;
        }
        if (j >= src_.size()) {
            return false;
        }
        std::string terminator;
        const char c = src_[j];
        if (c == '\'' || c == '"' || c == '`') {
            const std::size_t close = src_.find(c, j + 1);
            if (close == std::string_view::npos) {
                return false;
            }
            terminator.assign(src_.substr(j + 1, close - (j + 1)));
            j = close + 1;
        } else if (is_ident_start(c)) {
            const std::size_t tag_start = j;
            ++j;
            while (j < src_.size() && is_ident_char(src_[j])) {
                ++j;
            }
            terminator.assign(src_.substr(tag_start, j - tag_start));
        } else {
            return false;
        }
        if (terminator.empty()) {
            return false;
        }
        pending_heredocs_.push_back(PendingHeredoc{terminator, allow_indent});
        i_ = j;
        push(TokKind::Literal, start, i_, line_);
        return true;
    }

    void scan_ident() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        const char c = src_[i_];
        std::size_t j = i_;
        if (c == '@') {
            j = i_ + 1;
            if (j < src_.size() && src_[j] == '@') {
                ++j;
            }
            if (j < src_.size() && is_ident_start(src_[j])) {
                ++j;
                while (j < src_.size() && is_ident_char(src_[j])) {
                    ++j;
                }
            } else {
                i_ = i_ + 1;
                push(TokKind::Punct, start, i_, line);
                return;
            }
        } else if (c == '$') {
            j = i_ + 1;
            if (j < src_.size()) {
                if (is_ident_start(src_[j])) {
                    ++j;
                    while (j < src_.size() && is_ident_char(src_[j])) {
                        ++j;
                    }
                } else {
                    ++j;
                }
            }
        } else {
            j = i_ + 1;
            while (j < src_.size() && is_ident_char(src_[j])) {
                ++j;
            }
            if (j < src_.size() && (src_[j] == '?' || src_[j] == '!')) {
                if (!(j + 1 < src_.size() && src_[j + 1] == '=')) {
                    ++j;
                }
            }
        }
        i_ = j;
        push(TokKind::Ident, start, i_, line);
    }

    void scan_number() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        std::size_t j = i_;
        if (src_[j] == '0' && j + 1 < src_.size() &&
            (src_[j + 1] == 'x' || src_[j + 1] == 'X')) {
            j += 2;
            while (j < src_.size() &&
                   (std::isxdigit(static_cast<unsigned char>(src_[j])) != 0 ||
                    src_[j] == '_')) {
                ++j;
            }
        } else {
            while (j < src_.size() && (is_digit(src_[j]) || src_[j] == '_')) {
                ++j;
            }
            if (j + 1 < src_.size() && src_[j] == '.' && is_digit(src_[j + 1])) {
                ++j;
                while (j < src_.size() &&
                       (is_digit(src_[j]) || src_[j] == '_')) {
                    ++j;
                }
            }
            if (j < src_.size() && (src_[j] == 'e' || src_[j] == 'E')) {
                std::size_t k = j + 1;
                if (k < src_.size() && (src_[k] == '+' || src_[k] == '-')) {
                    ++k;
                }
                if (k < src_.size() && is_digit(src_[k])) {
                    j = k + 1;
                    while (j < src_.size() && is_digit(src_[j])) {
                        ++j;
                    }
                }
            }
            if (j < src_.size() && (src_[j] == 'r' || src_[j] == 'i')) {
                ++j;
            }
        }
        i_ = j;
        push(TokKind::Number, start, i_, line);
    }

    void scan_operator() {
        const std::size_t start = i_;
        const std::size_t line = line_;
        static const char* const kOps3[] = {
            "<=>", "...", "===", "**=", "<<=", ">>=", "&&=", "||=",
        };
        static const char* const kOps2[] = {
            "::", "=>", "==", "!=", "<=", ">=", "&&", "||", "=~", "!~",
            "**", "<<", ">>", "..", "+=", "-=", "*=", "/=", "%=", "|=",
            "&=", "^=", "->",
        };
        std::size_t length = 1;
        for (const char* op : kOps3) {
            if (starts_with_at(src_, i_, op)) {
                length = 3;
                break;
            }
        }
        if (length == 1) {
            for (const char* op : kOps2) {
                if (starts_with_at(src_, i_, op)) {
                    length = 2;
                    break;
                }
            }
        }
        i_ = std::min(i_ + length, src_.size());
        push(TokKind::Punct, start, i_, line);
    }

    std::string_view src_;
    std::size_t i_ = 0;
    std::size_t line_ = 1;
    std::vector<Token> tokens_;
    std::vector<PendingHeredoc> pending_heredocs_;
    bool has_last_sig_ = false;
    Token last_sig_storage_;
};

struct Edit {
    std::size_t start = 0;
    std::size_t end = 0;
    std::string replacement;
};

bool is_header_keyword(std::string_view text) {
    return text == "if" || text == "elsif" || text == "unless" ||
           text == "while" || text == "until" || text == "for" ||
           text == "when";
}

bool is_always_header_keyword(std::string_view text) {
    return text == "elsif" || text == "when";
}

bool header_start_allowed(const Token* prev) {
    if (prev == nullptr) {
        return true;
    }
    if (prev->kind == TokKind::Newline) {
        return true;
    }
    if (prev->kind == TokKind::Punct) {
        const std::string_view t = prev->text;
        return t != ")" && t != "]" && t != "}" && t != "?" && t != ":";
    }
    if (prev->kind == TokKind::Ident) {
        static const char* const kKeywords[] = {
            "then", "do", "else", "elsif", "when", "begin",
            "rescue", "ensure", "and", "or", "not", "case", "in",
        };
        for (const char* keyword : kKeywords) {
            if (prev->text == keyword) {
                return true;
            }
        }
    }
    return false;
}

bool is_integer_number(const Token& token) {
    return token.kind == TokKind::Number &&
           token.text.find('.') == std::string_view::npos &&
           token.text.find('e') == std::string_view::npos &&
           token.text.find('E') == std::string_view::npos;
}

// True when a `:` token starts a symbol literal (`:foo`, `:"foo"`, `:foo?`)
// rather than acting as a ternary separator. A symbol colon is immediately
// followed by an identifier/quote character and is preceded by whitespace or
// an operator (not by an expression-ending token).
bool is_symbol_colon(const Token& colon, std::string_view source) {
    const std::size_t after = colon.pos + colon.text.size();
    if (after >= source.size()) {
        return false;
    }
    const char next = source[after];
    const bool starts_symbol = is_ident_start(next) || next == '@' ||
                               next == '$' || next == '"' || next == '\'';
    if (!starts_symbol) {
        return false;
    }
    if (colon.pos == 0) {
        return true;
    }
    const char prev = source[colon.pos - 1];
    if (prev == ' ' || prev == '\t' || prev == '\n' || prev == '\r') {
        return true;
    }
    return !is_ident_char(prev) && !is_digit(prev) && prev != ')' &&
           prev != ']' && prev != '}';
}

}  // namespace

Ruby18Rewriter::Ruby18Rewriter(RewriteOptions options) : options_(options) {}

RewriteResult Ruby18Rewriter::rewrite(std::string_view source) const {
    RewriteResult result;
    Lexer lexer(source);
    const std::vector<Token> tokens = lexer.run();

    const int count = static_cast<int>(tokens.size());
    std::vector<int> prev_sig(static_cast<std::size_t>(count), -1);
    std::vector<int> next_sig(static_cast<std::size_t>(count), -1);
    int last = -1;
    for (int i = 0; i < count; ++i) {
        prev_sig[static_cast<std::size_t>(i)] = last;
        if (tokens[static_cast<std::size_t>(i)].kind != TokKind::Space &&
            tokens[static_cast<std::size_t>(i)].kind != TokKind::Comment) {
            last = i;
        }
    }
    last = -1;
    for (int i = count - 1; i >= 0; --i) {
        next_sig[static_cast<std::size_t>(i)] = last;
        if (tokens[static_cast<std::size_t>(i)].kind != TokKind::Space &&
            tokens[static_cast<std::size_t>(i)].kind != TokKind::Comment) {
            last = i;
        }
    }

    std::vector<Edit> edits;

    auto add_diagnostic = [&](std::size_t line, RewriteDiagnosticKind kind,
                              std::string message) {
        RewriteDiagnostic diagnostic;
        diagnostic.line = line;
        diagnostic.kind = kind;
        diagnostic.message = std::move(message);
        result.diagnostics.push_back(std::move(diagnostic));
    };

    // 1. Ruby 1.8 header colons: `if x:` / `when y:` / `while z:` etc.
    if (options_.rewrite_header_colons) {
        for (int i = 0; i < count; ++i) {
            const Token& token = tokens[static_cast<std::size_t>(i)];
            if (token.kind != TokKind::Ident ||
                !is_header_keyword(token.text)) {
                continue;
            }
            const Token* prev = prev_sig[static_cast<std::size_t>(i)] >= 0
                                    ? &tokens[static_cast<std::size_t>(
                                          prev_sig[static_cast<std::size_t>(i)])]
                                    : nullptr;
            if (!is_always_header_keyword(token.text) &&
                !header_start_allowed(prev)) {
                continue;
            }
            int depth = 0;
            int ternary = 0;
            const bool wants_do = token.text == "while" ||
                                  token.text == "until" ||
                                  token.text == "for";
            for (int j = i + 1; j < count; ++j) {
                const Token& current = tokens[static_cast<std::size_t>(j)];
                if (current.kind == TokKind::Space ||
                    current.kind == TokKind::Comment) {
                    continue;
                }
                if (current.kind == TokKind::Newline) {
                    if (depth > 0) {
                        continue;
                    }
                    const int p = prev_sig[static_cast<std::size_t>(j)];
                    bool continuation = false;
                    if (p >= 0) {
                        const Token& pt = tokens[static_cast<std::size_t>(p)];
                        if (pt.kind == TokKind::Punct &&
                            (pt.text == "," || pt.text == "&&" ||
                             pt.text == "||" || pt.text == "\\")) {
                            continuation = true;
                        }
                        if (pt.kind == TokKind::Ident &&
                            (pt.text == "and" || pt.text == "or" ||
                             pt.text == "not")) {
                            continuation = true;
                        }
                    }
                    if (continuation) {
                        continue;
                    }
                    break;
                }
                if (current.kind == TokKind::Ident && depth == 0) {
                    if (current.text == "then" || current.text == "do" ||
                        current.text == "end") {
                        break;
                    }
                }
                if (current.kind != TokKind::Punct) {
                    continue;
                }
                const std::string_view text = current.text;
                if (text == "(" || text == "[" || text == "{") {
                    ++depth;
                    continue;
                }
                if (text == ")" || text == "]" || text == "}") {
                    if (depth == 0) {
                        break;
                    }
                    --depth;
                    continue;
                }
                if (depth != 0) {
                    continue;
                }
                if (text == ";") {
                    break;
                }
                if (text == "?") {
                    ++ternary;
                    continue;
                }
                if (text != ":") {
                    continue;
                }
                if (ternary > 0) {
                    // A symbol literal inside a ternary (`cond ? :a : b`) is
                    // not the ternary separator; keep the ternary depth.
                    if (is_symbol_colon(current, source)) {
                        continue;
                    }
                    --ternary;
                    continue;
                }
                const int p = prev_sig[static_cast<std::size_t>(j)];
                if (p <= i) {
                    // Colon directly after the keyword is a hash label
                    // (e.g. `{ if: 1 }`), not a Ruby 1.8 header separator.
                    break;
                }
                const std::size_t after = current.pos + current.text.size();
                if (after < source.size()) {
                    const char next_char = source[after];
                    if (next_char == ':' || is_ident_char(next_char)) {
                        continue;
                    }
                }
                const std::string replacement = wants_do ? " do" : " then";
                edits.push_back(Edit{current.pos, after, replacement});
                ++result.transformations;
                add_diagnostic(
                    current.line, RewriteDiagnosticKind::Info,
                    "rewrote Ruby 1.8 '" + std::string(token.text) +
                        " ...:' separator to '" +
                        (wants_do ? "do" : "then") + "'");
                break;
            }
        }
    }

    // 2. Block parameters with instance variables: `{ |@a, @b|` / `do |@a|`.
    if (options_.rewrite_block_ivars) {
        for (int i = 0; i < count; ++i) {
            const Token& open_bar = tokens[static_cast<std::size_t>(i)];
            if (open_bar.kind != TokKind::Punct || open_bar.text != "|") {
                continue;
            }
            const int p = prev_sig[static_cast<std::size_t>(i)];
            if (p < 0) {
                continue;
            }
            const Token& prev = tokens[static_cast<std::size_t>(p)];
            const bool block_context =
                (prev.kind == TokKind::Punct && prev.text == "{") ||
                (prev.kind == TokKind::Ident && prev.text == "do");
            if (!block_context) {
                continue;
            }
            std::vector<int> ivars;
            int close_bar = -1;
            for (int j = i + 1; j < count; ++j) {
                const Token& current = tokens[static_cast<std::size_t>(j)];
                if (current.kind == TokKind::Space ||
                    current.kind == TokKind::Comment) {
                    continue;
                }
                if (current.kind == TokKind::Newline) {
                    break;
                }
                if (current.kind == TokKind::Punct && current.text == "|") {
                    close_bar = j;
                    break;
                }
                if (current.kind == TokKind::Ident && current.text.size() > 1 &&
                    current.text[0] == '@' && current.text[1] != '@') {
                    ivars.push_back(j);
                }
            }
            if (close_bar < 0 || ivars.empty()) {
                continue;
            }
            std::string insertion;
            for (std::size_t k = 0; k < ivars.size(); ++k) {
                const Token& ivar = tokens[static_cast<std::size_t>(ivars[k])];
                const std::string local =
                    "__pxp_iv" + std::to_string(k);
                edits.push_back(Edit{ivar.pos, ivar.pos + ivar.text.size(), local});
                insertion += " ";
                insertion.append(ivar.text.data(), ivar.text.size());
                insertion += " = ";
                insertion += local;
                insertion += ";";
            }
            const Token& close = tokens[static_cast<std::size_t>(close_bar)];
            edits.push_back(Edit{close.pos + close.text.size(),
                                 close.pos + close.text.size(), insertion});
            ++result.transformations;
            add_diagnostic(open_bar.line, RewriteDiagnosticKind::Info,
                           "rewrote instance-variable block parameters to "
                           "temporary locals");
            i = close_bar;
        }
    }

    // 3b. Ruby 1.8 top-level `proc { return ... }` -> `lambda { return ... }`.
    // In Ruby 1.8 Kernel#proc behaved like lambda (local return). In Ruby 3.x
    // a top-level `proc` containing a bare `return` always raises LocalJumpError.
    // Rewriting only when outside any `def` fixes legacy RGSS1 DSLs without
    // altering valid Ruby 3.x non-local returns inside methods or arity rules.
    if (options_.rewrite_toplevel_proc_return) {
        enum class EndKind : std::uint8_t { Other = 0, Def = 1 };
        auto is_member_or_sym_prev = [&](int idx) -> bool {
            const int p = prev_sig[static_cast<std::size_t>(idx)];
            if (p < 0) return false;
            const Token& pt = tokens[static_cast<std::size_t>(p)];
            return pt.kind == TokKind::Punct &&
                   (pt.text == "." || pt.text == "::" || pt.text == "&.");
        };
        auto is_hash_label_next = [&](int idx) -> bool {
            const int n = next_sig[static_cast<std::size_t>(idx)];
            if (n < 0) return false;
            const Token& nt = tokens[static_cast<std::size_t>(n)];
            return nt.kind == TokKind::Punct && nt.text == ":" &&
                   nt.pos == tokens[static_cast<std::size_t>(idx)].pos +
                                 tokens[static_cast<std::size_t>(idx)].text.size();
        };
        auto is_block_opener = [&](int idx, EndKind& out_kind) -> bool {
            const Token& tok = tokens[static_cast<std::size_t>(idx)];
            if (tok.kind != TokKind::Ident || is_member_or_sym_prev(idx) ||
                is_hash_label_next(idx)) {
                return false;
            }
            const int p = prev_sig[static_cast<std::size_t>(idx)];
            const Token* prev = (p >= 0) ? &tokens[static_cast<std::size_t>(p)] : nullptr;
            if (prev && prev->kind == TokKind::Ident && prev->text == "def") {
                return false;
            }
            if (tok.text == "def") {
                out_kind = EndKind::Def;
                return true;
            }
            if (tok.text == "class" || tok.text == "module" ||
                tok.text == "do" || tok.text == "begin" || tok.text == "case") {
                out_kind = EndKind::Other;
                return true;
            }
            if (tok.text == "if" || tok.text == "unless" ||
                tok.text == "while" || tok.text == "until" || tok.text == "for") {
                if (header_start_allowed(prev)) {
                    out_kind = EndKind::Other;
                    return true;
                }
            }
            return false;
        };

        std::vector<EndKind> end_stack;
        int def_depth = 0;
        bool in_loop_header = false;
        int loop_header_depth = 0;
        auto advance_loop_header = [&](int idx, bool& header_flag, int& header_depth) -> bool {
            const Token& t = tokens[static_cast<std::size_t>(idx)];
            if (!header_flag) return false;
            if (t.kind == TokKind::Space || t.kind == TokKind::Comment) return false;
            if (t.kind == TokKind::Punct) {
                if (t.text == "(" || t.text == "[" || t.text == "{") {
                    ++header_depth;
                    return false;
                }
                if (t.text == ")" || t.text == "]" || t.text == "}") {
                    if (header_depth > 0) --header_depth;
                    return false;
                }
                if (header_depth == 0 && t.text == ";") {
                    header_flag = false;
                    return false;
                }
                return false;
            }
            if (t.kind == TokKind::Newline) {
                if (header_depth == 0) {
                    const int p = prev_sig[static_cast<std::size_t>(idx)];
                    bool cont = false;
                    if (p >= 0) {
                        const Token& pt = tokens[static_cast<std::size_t>(p)];
                        if (pt.kind == TokKind::Punct &&
                            (pt.text == "," || pt.text == "&&" ||
                             pt.text == "||" || pt.text == "\\")) {
                            cont = true;
                        }
                        if (pt.kind == TokKind::Ident &&
                            (pt.text == "and" || pt.text == "or" || pt.text == "not")) {
                            cont = true;
                        }
                    }
                    if (!cont) header_flag = false;
                }
                return false;
            }
            if (header_depth == 0 && t.kind == TokKind::Ident && t.text == "do" &&
                !is_member_or_sym_prev(idx) && !is_hash_label_next(idx)) {
                // `while/until/for ... do` shares the single `end` opened by the loop keyword.
                header_flag = false;
                return true;
            }
            return false;
        };

        for (int i = 0; i < count; ++i) {
            const Token& tok = tokens[static_cast<std::size_t>(i)];
            if (advance_loop_header(i, in_loop_header, loop_header_depth)) {
                continue;
            }
            if (tok.kind == TokKind::Ident && tok.text == "end" &&
                !is_member_or_sym_prev(i) && !is_hash_label_next(i)) {
                if (!end_stack.empty()) {
                    if (end_stack.back() == EndKind::Def && def_depth > 0) {
                        --def_depth;
                    }
                    end_stack.pop_back();
                }
                continue;
            }
            EndKind opened = EndKind::Other;
            if (is_block_opener(i, opened)) {
                end_stack.push_back(opened);
                if (opened == EndKind::Def) {
                    ++def_depth;
                }
                if (tok.text == "while" || tok.text == "until" || tok.text == "for") {
                    in_loop_header = true;
                    loop_header_depth = 0;
                }
                continue;
            }
            if (def_depth != 0 || tok.kind != TokKind::Ident ||
                tok.text != "proc" || is_member_or_sym_prev(i) ||
                is_hash_label_next(i)) {
                continue;
            }
            const int n = next_sig[static_cast<std::size_t>(i)];
            if (n < 0) continue;
            const Token& opener = tokens[static_cast<std::size_t>(n)];
            const bool is_brace = (opener.kind == TokKind::Punct && opener.text == "{");
            const bool is_do = (opener.kind == TokKind::Ident && opener.text == "do");
            if (!is_brace && !is_do) continue;

            std::vector<EndKind> inner_stack;
            int inner_def_depth = 0;
            int brace_depth = is_brace ? 1 : 0;
            bool inner_loop_header = false;
            int inner_loop_depth = 0;
            if (is_do) inner_stack.push_back(EndKind::Other);
            bool has_local_return = false;

            for (int j = n + 1; j < count; ++j) {
                const Token& cur = tokens[static_cast<std::size_t>(j)];
                if (advance_loop_header(j, inner_loop_header, inner_loop_depth)) {
                    continue;
                }
                if (is_brace) {
                    if (cur.kind == TokKind::Punct && cur.text == "{") {
                        ++brace_depth;
                        continue;
                    }
                    if (cur.kind == TokKind::Punct && cur.text == "}") {
                        --brace_depth;
                        if (brace_depth == 0) break;
                        continue;
                    }
                }
                if (cur.kind == TokKind::Ident && cur.text == "end" &&
                    !is_member_or_sym_prev(j) && !is_hash_label_next(j)) {
                    if (!inner_stack.empty()) {
                        if (inner_stack.back() == EndKind::Def && inner_def_depth > 0) {
                            --inner_def_depth;
                        }
                        inner_stack.pop_back();
                        if (is_do && inner_stack.empty()) break;
                    }
                    continue;
                }
                EndKind inner_open = EndKind::Other;
                if (is_block_opener(j, inner_open)) {
                    inner_stack.push_back(inner_open);
                    if (inner_open == EndKind::Def) {
                        ++inner_def_depth;
                    }
                    if (cur.text == "while" || cur.text == "until" || cur.text == "for") {
                        inner_loop_header = true;
                        inner_loop_depth = 0;
                    }
                    continue;
                }
                if (inner_def_depth == 0 && cur.kind == TokKind::Ident &&
                    cur.text == "return" && !is_member_or_sym_prev(j) &&
                    !is_hash_label_next(j)) {
                    has_local_return = true;
                }
            }

            if (has_local_return) {
                edits.push_back(Edit{tok.pos, tok.pos + tok.text.size(), "lambda"});
                ++result.transformations;
                add_diagnostic(tok.line, RewriteDiagnosticKind::Info,
                               "rewrote top-level 'proc { ... return ... }' to 'lambda'");
            }
        }
    }

    // 3. Diagnostics for legacy String#[] integer comparisons.
    if (options_.warn_legacy_string_index) {
        for (int i = 0; i < count; ++i) {
            const Token& token = tokens[static_cast<std::size_t>(i)];
            const bool string_literal =
                token.kind == TokKind::Literal && !token.text.empty() &&
                (token.text[0] == '"' || token.text[0] == '\'');
            if (token.kind != TokKind::Ident && !string_literal) {
                continue;
            }
            const int j1 = next_sig[static_cast<std::size_t>(i)];
            if (j1 < 0) {
                continue;
            }
            const Token& t1 = tokens[static_cast<std::size_t>(j1)];
            if (t1.kind != TokKind::Punct || t1.text != "[") {
                continue;
            }
            const int j2 = next_sig[static_cast<std::size_t>(j1)];
            if (j2 < 0 || !is_integer_number(tokens[static_cast<std::size_t>(j2)])) {
                continue;
            }
            const int j3 = next_sig[static_cast<std::size_t>(j2)];
            if (j3 < 0) {
                continue;
            }
            const Token& t3 = tokens[static_cast<std::size_t>(j3)];
            if (t3.kind != TokKind::Punct || t3.text != "]") {
                continue;
            }
            const int j4 = next_sig[static_cast<std::size_t>(j3)];
            if (j4 < 0) {
                continue;
            }
            const Token& t4 = tokens[static_cast<std::size_t>(j4)];
            if (t4.kind != TokKind::Punct ||
                (t4.text != "==" && t4.text != "!=")) {
                continue;
            }
            const int j5 = next_sig[static_cast<std::size_t>(j4)];
            if (j5 < 0 ||
                !is_integer_number(tokens[static_cast<std::size_t>(j5)])) {
                continue;
            }
            add_diagnostic(
                token.line, RewriteDiagnosticKind::Warning,
                "possible legacy String#[] integer indexing: Ruby 3.x returns "
                "a String for str[0]; use getbyte(0) or [0].ord");
        }
    }

    std::sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) {
        if (a.start != b.start) {
            return a.start < b.start;
        }
        return a.end < b.end;
    });

    std::string output;
    output.reserve(source.size() + edits.size() * 8);
    std::size_t cursor = 0;
    for (const Edit& edit : edits) {
        if (edit.start < cursor) {
            continue;
        }
        output.append(source.data() + cursor, edit.start - cursor);
        output.append(edit.replacement);
        cursor = edit.end;
    }
    output.append(source.data() + cursor, source.size() - cursor);

    result.code = std::move(output);
    result.modified = !edits.empty();
    return result;
}

}  // namespace pocketxp::compat
