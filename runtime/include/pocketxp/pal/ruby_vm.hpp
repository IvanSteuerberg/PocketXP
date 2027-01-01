// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

namespace pocketxp::pal {

struct RubyEvalResult {
    bool ok = false;
    std::string output;
    std::string error_class;
    std::string error_message;
    std::vector<std::string> backtrace;
};

class IRubyVm {
public:
    virtual ~IRubyVm() = default;

    virtual bool init(int argc, char** argv) = 0;
    virtual void shutdown() = 0;
    virtual RubyEvalResult eval(const std::string& source,
                                const std::string& filename = "(eval)",
                                int line = 1) = 0;
    virtual RubyEvalResult eval_file(const std::string& path) = 0;
    virtual void add_load_path(const std::string& path) = 0;
    virtual void run_gc() = 0;
    virtual bool initialized() const = 0;
};

}  // namespace pocketxp::pal
