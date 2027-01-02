// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pocketxp::compat {

enum class RewriteDiagnosticKind : std::uint8_t {
    Info = 0,
    Warning = 1,
};

struct RewriteDiagnostic {
    std::size_t line = 0;  // 1-based source line
    RewriteDiagnosticKind kind = RewriteDiagnosticKind::Info;
    std::string message;
};

struct RewriteOptions {
    bool rewrite_header_colons = true;
    bool rewrite_block_ivars = true;
    bool warn_legacy_string_index = true;
    bool rewrite_toplevel_proc_return = true;
};

struct RewriteResult {
    std::string code;
    bool modified = false;
    std::size_t transformations = 0;
    std::vector<RewriteDiagnostic> diagnostics;
};

// Lexer-aware, non-destructive Ruby 1.8 -> Ruby 3.x source rewriter.
// String literals, comments, regular expressions and heredocs are copied
// verbatim; only code tokens are transformed.
class Ruby18Rewriter {
public:
    explicit Ruby18Rewriter(RewriteOptions options = {});

    RewriteResult rewrite(std::string_view source) const;

private:
    RewriteOptions options_;
};

}  // namespace pocketxp::compat
