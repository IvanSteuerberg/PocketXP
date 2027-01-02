// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pocketxp/pal/input.hpp"

namespace pocketxp::compat {

// Host services injected into the Win32 shim dispatcher. All callbacks are
// optional; missing callbacks degrade gracefully to safe defaults.
struct Win32ShimHost {
    const pocketxp::pal::IInputBackend* input = nullptr;
    std::uint32_t screen_width = 640;
    std::uint32_t screen_height = 480;
    std::string save_directory;
    std::string game_directory;
    std::string window_title;
    std::function<std::uint64_t()> uptime_ms;
    std::function<bool(const std::string&)> on_add_font;
    std::function<void(const std::string&)> on_remove_font;
    std::function<void(const std::string&)> on_set_window_title;
    std::function<void(const std::string&)> on_log_warning;
};

// Generic argument slot for a shimmed Win32 call. Scripts may pass integers,
// mutable byte buffers (output parameters) or read-only string constants.
struct Win32Arg {
    std::int64_t integer = 0;
    std::string* mutable_buffer = nullptr;
    std::string_view const_string;

    static Win32Arg from_int(std::int64_t value) {
        Win32Arg arg;
        arg.integer = value;
        return arg;
    }

    static Win32Arg from_buffer(std::string* buffer) {
        Win32Arg arg;
        arg.mutable_buffer = buffer;
        return arg;
    }

    static Win32Arg from_string(std::string_view text) {
        Win32Arg arg;
        arg.const_string = text;
        return arg;
    }
};

struct Win32CallResult {
    std::int64_t ret_int = 0;
    std::string ret_str;
    bool matched_shim = false;
};

// Native dispatcher for Win32API / MiniFFI calls. All behavior is implemented
// on top of injected host services; no dynamic libraries are loaded.
class Win32ShimDispatcher {
public:
    explicit Win32ShimDispatcher(Win32ShimHost& host);

    Win32ShimHost& host() noexcept { return *host_; }
    const Win32ShimHost& host() const noexcept { return *host_; }

    // Lowercases the DLL name, strips directories (both separators) and a
    // trailing ".dll" suffix.
    static std::string normalize_dll_name(std::string_view dll_name);

    Win32CallResult dispatch(std::string_view dll_name,
                             std::string_view func_name,
                             const std::vector<Win32Arg>& args);

private:
    struct SyntheticAlloc {
        std::uint32_t base = 0;
        std::string bytes;
    };

    Win32ShimHost* host_;
    std::set<std::string> warned_keys_;
    std::vector<SyntheticAlloc> synthetic_allocs_;
    std::uint32_t next_synthetic_alloc_ = 0x00040000u;
};

}  // namespace pocketxp::compat
