// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "pocketxp/compat/rgss1_preload.hpp"
#include "pocketxp/compat/ruby18_rewriter.hpp"
#include "pocketxp/compat/win32_shim.hpp"
#include "pocketxp/host/cli_args.hpp"
#include "pocketxp/pal/input.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s (%s)\n", message, expr);
        ++g_failures;
    }
}

using pocketxp::compat::Win32Arg;
using pocketxp::compat::Win32CallResult;
using pocketxp::compat::Win32ShimDispatcher;
using pocketxp::compat::Win32ShimHost;
using pocketxp::pal::Button;
using pocketxp::pal::IInputBackend;
using pocketxp::pal::PointerState;
using pocketxp::pal::TouchMouseMode;

class FakeInput final : public IInputBackend {
public:
    std::set<std::uint32_t> pressed;
    PointerState pointer_state;

    bool init() override { return true; }
    void shutdown() override {}
    void update() override {}
    bool press(Button) const override { return false; }
    bool trigger(Button) const override { return false; }
    bool repeat(Button) const override { return false; }
    int dir4() const override { return 0; }
    int dir8() const override { return 0; }
    bool pressex(std::uint32_t key_code) const override {
        return pressed.count(key_code) != 0;
    }
    bool triggerex(std::uint32_t) const override { return false; }
    bool repeatex(std::uint32_t) const override { return false; }
    bool release(Button) const override { return false; }
    bool releaseex(std::uint32_t) const override { return false; }
    std::uint64_t time_us(std::uint32_t) const override { return 0; }
    PointerState pointer() const override { return pointer_state; }
    void set_touch_mouse_mode(TouchMouseMode) override {}
    TouchMouseMode touch_mouse_mode() const override {
        return TouchMouseMode::Absolute;
    }
    void set_virtual_resolution(std::uint32_t, std::uint32_t) override {}
    bool request_text_input(const std::string&, const std::string&,
                            std::size_t, std::string&) override {
        return false;
    }
};

Win32Arg I(std::int64_t value) { return Win32Arg::from_int(value); }
Win32Arg B(std::string* buffer) { return Win32Arg::from_buffer(buffer); }
Win32Arg S(std::string_view text) { return Win32Arg::from_string(text); }

std::int32_t read_i32_le(const std::string& data, std::size_t offset) {
    const auto b0 = static_cast<std::uint8_t>(data[offset + 0]);
    const auto b1 = static_cast<std::uint8_t>(data[offset + 1]);
    const auto b2 = static_cast<std::uint8_t>(data[offset + 2]);
    const auto b3 = static_cast<std::uint8_t>(data[offset + 3]);
    const std::uint32_t value = static_cast<std::uint32_t>(b0) |
                                (static_cast<std::uint32_t>(b1) << 8) |
                                (static_cast<std::uint32_t>(b2) << 16) |
                                (static_cast<std::uint32_t>(b3) << 24);
    return static_cast<std::int32_t>(value);
}

std::uint16_t read_u16_le(const std::string& data, std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint8_t>(data[offset]) |
        (static_cast<std::uint16_t>(static_cast<std::uint8_t>(data[offset + 1]))
         << 8));
}

struct TempFileGuard {
    std::string path;
    ~TempFileGuard() {
        if (!path.empty()) {
            std::remove(path.c_str());
        }
    }
};

struct TempDirGuard {
    std::string path;
    ~TempDirGuard() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

void test_user32(Win32ShimHost& host, FakeInput& input,
                 Win32ShimDispatcher& dispatcher) {
    FakeInput& in = input;
    in.pressed = {0x41};
    in.pointer_state.x = 321;
    in.pointer_state.y = -12;
    in.pointer_state.in_window = true;
    in.pointer_state.left_down = true;
    in.pointer_state.right_down = false;

    auto r = dispatcher.dispatch("USER32.DLL", "GetKeyState", {I(0x41)});
    check(r.matched_shim && r.ret_int == 0x8001, "GetKeyState(0x41)",
          "GetKeyState returns 0x8001 for pressed key");
    r = dispatcher.dispatch("user32", "GetAsyncKeyState", {I(0x42)});
    check(r.matched_shim && r.ret_int == 0, "GetAsyncKeyState(0x42)",
          "GetAsyncKeyState returns 0 for released key");
    r = dispatcher.dispatch("user32", "GetKeyState", {I(0x01)});
    check(r.ret_int == 0x8001, "GetKeyState(VK_LBUTTON)",
          "VK 0x01 maps to pointer left_down");
    r = dispatcher.dispatch("user32", "GetKeyState", {I(0x02)});
    check(r.ret_int == 0, "GetKeyState(VK_RBUTTON)",
          "VK 0x02 maps to pointer right_down");

    std::string keys(256, '\0');
    r = dispatcher.dispatch("user32", "GetKeyboardState", {B(&keys)});
    check(r.matched_shim && r.ret_int == 1 && keys.size() == 256,
          "GetKeyboardState", "GetKeyboardState succeeds with 256 bytes");
    check(static_cast<unsigned char>(keys[0x41]) == 0x80 &&
              static_cast<unsigned char>(keys[0x42]) == 0 &&
              static_cast<unsigned char>(keys[0x01]) == 0x80 &&
              static_cast<unsigned char>(keys[0x02]) == 0,
          "GetKeyboardState contents", "Keyboard buffer marks active VKs");

    std::string point;
    r = dispatcher.dispatch("user32", "GetCursorPos", {B(&point)});
    check(r.matched_shim && r.ret_int == 1 && point.size() == 8,
          "GetCursorPos", "GetCursorPos writes 8 bytes");
    check(read_i32_le(point, 0) == 321 && read_i32_le(point, 4) == -12,
          "GetCursorPos values", "Cursor coordinates encoded as int32 LE");

    in.pointer_state.in_window = false;
    r = dispatcher.dispatch("user32", "GetCursorPos", {B(&point)});
    check(r.matched_shim && r.ret_int == 1 &&
              read_i32_le(point, 0) == -1 && read_i32_le(point, 4) == -1,
          "GetCursorPos out-of-window", "Reports (-1,-1) when pointer is not in window");
    in.pointer_state.in_window = true;

    std::string client_point = "abcd";
    r = dispatcher.dispatch("user32", "ScreenToClient",
                            {I(0), B(&client_point)});
    check(r.matched_shim && r.ret_int == 1 && client_point == "abcd",
          "ScreenToClient", "ScreenToClient preserves virtual coordinates");

    host.screen_width = 800;
    host.screen_height = 600;
    std::string rect;
    r = dispatcher.dispatch("user32", "GetClientRect", {I(0), B(&rect)});
    check(r.matched_shim && r.ret_int == 1 && rect.size() == 16 &&
              read_i32_le(rect, 0) == 0 && read_i32_le(rect, 4) == 0 &&
              read_i32_le(rect, 8) == 800 && read_i32_le(rect, 12) == 600,
          "GetClientRect", "GetClientRect returns screen-size rectangle");
    std::string wrect;
    r = dispatcher.dispatch("user32", "GetWindowRect", {I(0), B(&wrect)});
    check(r.matched_shim && r.ret_int == 1 && wrect == rect,
          "GetWindowRect", "GetWindowRect mirrors virtual viewport bounds");

    check(dispatcher.dispatch("user32", "GetSystemMetrics", {I(0)}).ret_int ==
              800,
          "GetSystemMetrics(0)", "SM_CXSCREEN returns screen width");
    check(dispatcher.dispatch("user32", "GetSystemMetrics", {I(1)}).ret_int ==
              600,
          "GetSystemMetrics(1)", "SM_CYSCREEN returns screen height");
    check(dispatcher.dispatch("user32", "GetSystemMetrics", {I(99)}).ret_int ==
              0,
          "GetSystemMetrics(99)", "Unknown metric returns 0");

    for (const char* fn : {"FindWindow", "FindWindowA", "FindWindowEx",
                           "FindWindowExA", "GetActiveWindow",
                           "GetForegroundWindow"}) {
        r = dispatcher.dispatch("user32", fn, {});
        check(r.matched_shim && r.ret_int == 0x00010001, fn,
              "Window lookup returns synthetic handle");
    }

    std::string pid;
    r = dispatcher.dispatch("user32", "GetWindowThreadProcessId",
                            {I(0), B(&pid)});
    check(r.matched_shim && r.ret_int == 1 && pid.size() == 4 &&
              read_i32_le(pid, 0) == 1,
          "GetWindowThreadProcessId", "Writes synthetic process id");
    r = dispatcher.dispatch("user32", "GetWindowThreadProcessId", {I(0)});
    check(r.matched_shim && r.ret_int == 1, "GetWindowThreadProcessId(null)",
          "Optional pid buffer may be omitted");

    for (const char* fn : {"ShowCursor", "ShowWindow", "SetWindowPos",
                           "SetWindowLong"}) {
        r = dispatcher.dispatch("user32", fn, {});
        check(r.matched_shim && r.ret_int == 1, fn,
              "Safe no-op window call returns 1");
    }

    host.window_title = "old";
    std::string title_cb;
    host.on_set_window_title = [&](const std::string& title) {
        title_cb = title;
    };
    r = dispatcher.dispatch("user32", "SetWindowText",
                            {I(0x00010001), S("New Title")});
    check(r.matched_shim && r.ret_int == 1 &&
              host.window_title == "New Title" && title_cb == "New Title",
          "SetWindowText", "Updates window title and invokes callback");
    std::string mutable_title = "From Buffer";
    r = dispatcher.dispatch("user32", "SetWindowTextA",
                            {I(0x00010001), B(&mutable_title)});
    check(r.matched_shim && host.window_title == "From Buffer" &&
              title_cb == "From Buffer",
          "SetWindowTextA", "Uses mutable buffer string argument");

    check(dispatcher.dispatch("user32", "MapVirtualKey", {I('A'), I(2)})
                  .ret_int == 'A',
          "MapVirtualKey('A',2)", "Basic ASCII virtual key mapping");
    check(dispatcher.dispatch("user32", "MapVirtualKey", {I(1), I(0)}).ret_int ==
              0,
          "MapVirtualKey(1,0)", "Unknown mapping returns 0");

    std::string wide;
    r = dispatcher.dispatch("user32", "ToUnicode",
                            {I('A'), I(0), I(0), B(&wide), I(16), I(0)});
    check(r.matched_shim && r.ret_int == 1 && wide.size() == 2 &&
              read_u16_le(wide, 0) == 'A',
          "ToUnicode", "Basic ASCII ToUnicode writes UTF-16LE");
    r = dispatcher.dispatch("user32", "ToUnicode",
                            {I(1), I(0), I(0), B(&wide), I(16), I(0)});
    check(r.matched_shim && r.ret_int == 0, "ToUnicode(control)",
          "Non-printable virtual key returns 0");
}

void test_kernel32(Win32ShimHost& host, Win32ShimDispatcher& dispatcher) {
    std::vector<std::string> warnings;
    host.on_log_warning = [&](const std::string& message) {
        warnings.push_back(message);
    };
    TempFileGuard guard;
    guard.path = "pocketxp_compat_test.ini";
    std::remove(guard.path.c_str());

    std::string out;
    auto r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileString",
        {S("Section"), S("Key"), S("Default"), B(&out), I(64), S(guard.path)});
    check(r.matched_shim && r.ret_int == 7 && out == std::string("Default\0", 8),
          "GetPrivateProfileString default",
          "Missing file returns default value null-terminated");

    r = dispatcher.dispatch(
        "kernel32", "WritePrivateProfileString",
        {S("Section"), S("Key"), S("Value"), S(guard.path)});
    check(r.matched_shim && r.ret_int == 1, "WritePrivateProfileString",
          "Creates/updates ini key");
    out.clear();
    r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileStringA",
        {S("section"), S("KEY"), S("Default"), B(&out), I(64), S(guard.path)});
    check(r.matched_shim && r.ret_int == 5 &&
              out == std::string("Value\0", 6),
          "GetPrivateProfileString read",
          "Case-insensitive section/key read returns stored value");

    r = dispatcher.dispatch(
        "kernel32", "WritePrivateProfileStringA",
        {S("section"), S("key"), S("Updated"), S(guard.path)});
    check(r.ret_int == 1, "WritePrivateProfileString update", "Updates key");
    out.clear();
    r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileString",
        {S("Section"), S("Key"), S("Default"), B(&out), I(64), S(guard.path)});
    check(r.ret_int == 7 && out == std::string("Updated\0", 8),
          "GetPrivateProfileString updated", "Reads updated value");

    r = dispatcher.dispatch(
        "kernel32", "WritePrivateProfileString",
        {S("Other"), S("K2"), S("V2"), S(guard.path)});
    check(r.ret_int == 1, "WritePrivateProfileString second section",
          "Adds second section");
    out.clear();
    r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileString",
        {S("Section"), S("Key"), S("Default"), B(&out), I(64), S(guard.path)});
    check(r.ret_int == 7 && out == std::string("Updated\0", 8),
          "GetPrivateProfileString preserved",
          "Second section preserved first section");
    out.clear();
    r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileString",
        {S("Other"), S("K2"), S("Default"), B(&out), I(64), S(guard.path)});
    check(r.ret_int == 2 && out == std::string("V2\0", 3),
          "GetPrivateProfileString second section", "Reads second section");

    out.clear();
    r = dispatcher.dispatch(
        "kernel32", "GetPrivateProfileString",
        {S("Section"), S("Key"), S("Default"), B(&out), I(4), S(guard.path)});
    check(r.ret_int == 3 && out == std::string("Upd\0", 4),
          "GetPrivateProfileString truncation",
          "Buffer size limits copied characters and null-terminates");

    const std::size_t warnings_before_rtl = warnings.size();
    std::string mem = "0123456789";
    std::string src = "ABCDEF";
    r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                            {B(&mem), B(&src), I(4)});
    check(r.matched_shim && mem == "ABCD456789", "RtlMoveMemory copy",
          "Copies min(len, sizes) bytes");
    check(warnings.size() == warnings_before_rtl,
          "RtlMoveMemory no warning when source is long enough",
          "No warning when source covers requested length");

    std::string small = "xy";
    r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                            {B(&small), S("abcdef"), I(10)});
    check(r.matched_shim && small == "abcdef", "RtlMoveMemory grows dest",
          "Destination resizes to copy_len instead of truncating silently");
    check(warnings.size() == warnings_before_rtl + 1 &&
              warnings.back().find("RtlMoveMemory") != std::string::npos,
          "RtlMoveMemory short source warning",
          "Warns when source is shorter than requested length");

    std::string dest = "0123456789";
    std::string short_src = "AB";
    r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                            {B(&dest), B(&short_src), I(5)});
    check(dest == "AB23456789", "RtlMoveMemory source bound",
          "Bounds copy to source size");
    check(warnings.size() == warnings_before_rtl + 2,
          "RtlMoveMemory second short source warning",
          "Warns on each short source copy");

    std::string padded = "xy";
    r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                            {B(&padded), S("ABCDEF"), I(4)});
    check(r.matched_shim && padded == "ABCD", "RtlMoveMemory resize to length",
          "Resizes a short destination up to the copied byte count");
    check(warnings.size() == warnings_before_rtl + 2,
          "RtlMoveMemory resize no warning",
          "No warning when requested length is within source");
    host.on_log_warning = nullptr;

    const std::string utf8 = "A\xC3\xA9";
    r = dispatcher.dispatch("kernel32", "MultiByteToWideChar",
                            {I(65001), I(0), S(utf8), I(-1), B(nullptr), I(0)});
    check(r.matched_shim && r.ret_int == 3, "MultiByteToWideChar query",
          "Returns required UTF-16 units including terminator");
    std::string wide;
    r = dispatcher.dispatch("kernel32", "MultiByteToWideChar",
                            {I(65001), I(0), S(utf8), I(-1), B(&wide), I(3)});
    check(r.matched_shim && r.ret_int == 3 && wide.size() == 6 &&
              read_u16_le(wide, 0) == 'A' &&
              read_u16_le(wide, 2) == 0x00E9 && read_u16_le(wide, 4) == 0,
          "MultiByteToWideChar convert", "Converts UTF-8 to UTF-16LE");
    r = dispatcher.dispatch("kernel32", "MultiByteToWideChar",
                            {I(65001), I(0), S(utf8), I(-1), B(&wide), I(2)});
    check(r.ret_int == 0, "MultiByteToWideChar too small",
          "Returns 0 when destination is too small");

    std::string back;
    r = dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                            {I(65001), I(0), S(wide), I(-1), B(nullptr), I(0),
                             I(0), I(0)});
    check(r.matched_shim && r.ret_int == 4, "WideCharToMultiByte query",
          "Returns required UTF-8 bytes including terminator");
    r = dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                            {I(65001), I(0), S(wide), I(-1), B(&back), I(16),
                             I(0), I(0)});
    check(r.matched_shim && r.ret_int == 4 &&
              back == std::string("A\xC3\xA9\0", 4),
          "WideCharToMultiByte convert", "Converts UTF-16LE to UTF-8");

    const std::string emoji_utf8 = "\xF0\x9F\x98\x80";
    std::string emoji_wide;
    r = dispatcher.dispatch("kernel32", "MultiByteToWideChar",
                            {I(65001), I(0), S(emoji_utf8), I(4),
                             B(&emoji_wide), I(2)});
    check(r.ret_int == 2 && emoji_wide.size() == 4 &&
              read_u16_le(emoji_wide, 0) == 0xD83D &&
              read_u16_le(emoji_wide, 2) == 0xDE00,
          "MultiByteToWideChar surrogate pair",
          "Encodes supplementary code point as UTF-16 surrogate pair");
    std::string emoji_back;
    r = dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                            {I(65001), I(0), S(emoji_wide), I(2),
                             B(&emoji_back), I(8), I(0), I(0)});
    check(r.ret_int == 4 && emoji_back == emoji_utf8,
          "WideCharToMultiByte surrogate pair",
          "Decodes UTF-16 surrogate pair to UTF-8");

    check(dispatcher.dispatch("kernel32", "GetCurrentThreadId", {})
                  .matched_shim,
          "GetCurrentThreadId", "Thread id stub is matched");
    for (const char* fn : {"GetModuleHandle", "LoadLibrary", "AllocConsole",
                           "CreateConsoleScreenBuffer",
                           "SetConsoleActiveScreenBuffer", "WriteConsole",
                           "ReadConsole"}) {
        r = dispatcher.dispatch("kernel32", fn, {});
        check(r.matched_shim, fn, "Console/module stub does not crash");
    }
}

void test_other_dlls(Win32ShimHost& host, Win32ShimDispatcher& dispatcher) {
    std::vector<std::string> added;
    std::vector<std::string> removed;
    host.on_add_font = [&](const std::string& path) {
        added.push_back(path);
        return true;
    };
    host.on_remove_font = [&](const std::string& path) {
        removed.push_back(path);
    };
    auto r = dispatcher.dispatch("gdi32", "AddFontResource", {S("fonts/a.ttf")});
    check(r.matched_shim && r.ret_int == 1 && added.size() == 1 &&
              added[0] == "fonts/a.ttf",
          "AddFontResource", "Invokes on_add_font and returns 1");
    r = dispatcher.dispatch("GDI32.DLL", "AddFontResourceA",
                            {S("fonts/b.ttf")});
    check(r.ret_int == 1 && added.size() == 2 && added[1] == "fonts/b.ttf",
          "AddFontResourceA", "Alias dispatches to AddFontResource");
    r = dispatcher.dispatch("gdi32", "RemoveFontResource",
                            {S("fonts/a.ttf")});
    check(r.matched_shim && r.ret_int == 1 && removed.size() == 1 &&
              removed[0] == "fonts/a.ttf",
          "RemoveFontResource", "Invokes on_remove_font and returns 1");

    host.uptime_ms = []() { return std::uint64_t{123456789}; };
    r = dispatcher.dispatch("winmm", "timeGetTime", {});
    check(r.matched_shim && r.ret_int == 123456789, "timeGetTime",
          "Returns injected uptime in milliseconds");
    host.uptime_ms = nullptr;
    r = dispatcher.dispatch("winmm.dll", "timeGetTime", {});
    check(r.matched_shim && r.ret_int == 0, "timeGetTime unset",
          "Returns 0 without uptime callback");
    r = dispatcher.dispatch("winmm", "mciSendString", {S("close all")});
    check(r.matched_shim && r.ret_int == 0, "mciSendString",
          "Safe no-op returns 0");
    r = dispatcher.dispatch("winmm", "waveOutClose", {I(0)});
    check(r.matched_shim && r.ret_int == 0, "waveOutClose",
          "Safe no-op returns 0");

    host.save_directory = "/sdmc/pocketxp/saves";
    std::string path_buf;
    r = dispatcher.dispatch("shell32", "SHGetFolderPath",
                            {I(0), I(0), I(0), I(0), B(&path_buf)});
    check(r.matched_shim && r.ret_int == 0 &&
              !path_buf.empty() && path_buf.back() == '\0' &&
              std::string(path_buf.c_str()) == "/sdmc/pocketxp/saves",
          "SHGetFolderPath", "Writes NUL-terminated save directory and returns S_OK");
    path_buf.clear();
    r = dispatcher.dispatch("SHELL32.DLL", "SHGetFolderPathA",
                            {I(0), I(0), I(0), I(0), B(&path_buf)});
    check(r.ret_int == 0 && !path_buf.empty() && path_buf.back() == '\0' &&
              std::string(path_buf.c_str()) == "/sdmc/pocketxp/saves",
          "SHGetFolderPathA", "Alias writes NUL-terminated save directory");

    r = dispatcher.dispatch("user32", "RegisterHotKey", {I(0), I(1), I(0), I(0x70)});
    check(r.matched_shim && r.ret_int == 1, "RegisterHotKey", "Safe stub returns 1");

    std::string wide_folder;
    r = dispatcher.dispatch("SHELL32.DLL", "SHGetFolderPathW",
                            {I(0), I(0), I(0), I(0), B(&wide_folder)});
    check(r.matched_shim && r.ret_int == 0 && wide_folder.size() >= 2 &&
              read_u16_le(wide_folder, wide_folder.size() - 2) == 0,
          "SHGetFolderPathW", "Writes UTF-16LE NUL-terminated save directory");
    std::string wide_decoded;
    r = dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                            {I(65001), I(0), S(wide_folder), I(-1),
                             B(&wide_decoded), I(128), I(0), I(0)});
    check(r.ret_int > 0 &&
              std::string(wide_decoded.c_str()) == "/sdmc/pocketxp/saves",
          "SHGetFolderPathW contents", "Decoded UTF-16LE matches save directory");

    // SHGetKnownFolderPath returns a 32-bit synthetic handle readable via RtlMoveMemory.
    host.save_directory = "/tmp/pxp_caf\xC3\xA9";
    std::string known_ptr(4, '\0');
    r = dispatcher.dispatch("shell32", "SHGetKnownFolderPath",
                            {S("guid"), I(0), I(0), B(&known_ptr)});
    const std::uint32_t handle = static_cast<std::uint32_t>(read_i32_le(known_ptr, 0));
    check(r.matched_shim && r.ret_int == 0 && handle != 0,
          "SHGetKnownFolderPath", "Returns S_OK and non-zero synthetic handle");
    std::string known_wide;
    for (std::uint32_t off = 0; off < 256; off += 2) {
        std::string word(2, '\0');
        r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                                {B(&word), I(static_cast<std::int64_t>(handle + off)), I(2)});
        check(r.matched_shim, "RtlMoveMemory(known handle)", "Reads synthetic UTF-16LE word");
        const std::uint16_t unit = read_u16_le(word, 0);
        if (unit == 0) {
            known_wide.push_back('\0');
            known_wide.push_back('\0');
            break;
        }
        known_wide.append(word, 0, 2);
    }
    std::string known_utf8;
    r = dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                            {I(65001), I(0), S(known_wide), I(-1),
                             B(&known_utf8), I(128), I(0), I(0)});
    check(r.ret_int > 0 && std::string(known_utf8.c_str()) == "/tmp/pxp_caf\xC3\xA9",
          "SHGetKnownFolderPath UTF-8 round-trip", "Decoded path preserves UTF-8 characters");

    r = dispatcher.dispatch("ole32", "CoTaskMemFree", {I(handle)});
    check(r.matched_shim && r.ret_int == 0, "CoTaskMemFree", "Frees synthetic handle");
    std::string after_free = "ZZ";
    r = dispatcher.dispatch("kernel32", "RtlMoveMemory",
                            {B(&after_free), I(handle), I(2)});
    check(after_free == "ZZ", "RtlMoveMemory after CoTaskMemFree",
          "Freed synthetic handle is no longer readable");

    std::string known_ptr64(8, '\x7F');
    r = dispatcher.dispatch("shell32", "SHGetKnownFolderPath",
                            {S("guid"), I(0), I(0), B(&known_ptr64)});
    check(r.ret_int == 0 && read_i32_le(known_ptr64, 0) != 0 &&
              read_i32_le(known_ptr64, 4) == 0,
          "SHGetKnownFolderPath 8-byte out ptr", "Upper 32 bits zeroed cleanly");
    dispatcher.dispatch("ole32", "CoTaskMemFree",
                        {I(static_cast<std::uint32_t>(read_i32_le(known_ptr64, 0)))});

    host.save_directory.clear();
    std::string empty_ptr(4, '\x7F');
    r = dispatcher.dispatch("shell32", "SHGetKnownFolderPath",
                            {S("guid"), I(0), I(0), B(&empty_ptr)});
    check(r.matched_shim && r.ret_int != 0 && read_i32_le(empty_ptr, 0) == 0,
          "SHGetKnownFolderPath empty save_dir", "Returns E_FAIL and zeroes out pointer");
    r = dispatcher.dispatch("shell32", "SHGetKnownFolderPath",
                            {S("guid"), I(0), I(0), B(nullptr)});
    check(r.matched_shim && r.ret_int != 0,
          "SHGetKnownFolderPath null out ptr", "Returns E_INVALIDARG");
    host.save_directory = "/sdmc/pocketxp/saves";

    std::string buf;
    r = dispatcher.dispatch("msvcrt", "_read", {I(0), B(&buf), I(16)});
    check(r.matched_shim && r.ret_int == 0, "_read", "Safe stub returns 0");
    r = dispatcher.dispatch("msvcrt.dll", "_write", {I(1), S("x"), I(1)});
    check(r.matched_shim && r.ret_int == 0, "_write", "Safe stub returns 0");

    // Process / locale / registry / GDI / power / message compatibility stubs.
    r = dispatcher.dispatch("kernel32", "GetCurrentProcess", {});
    check(r.matched_shim && r.ret_int == -1, "GetCurrentProcess",
          "Returns Windows current-process pseudo-handle (-1)");
    r = dispatcher.dispatch("kernel32", "SetPriorityClass", {I(-1), I(0x80)});
    check(r.matched_shim && r.ret_int == 1, "SetPriorityClass",
          "Safe no-op returns TRUE");
    r = dispatcher.dispatch("kernel32", "GetUserDefaultLangID", {});
    check(r.matched_shim && r.ret_int == 0x0409, "GetUserDefaultLangID",
          "Returns default LANGID 0x0409");
    r = dispatcher.dispatch("kernel32", "FormatMessageA", {});
    check(r.matched_shim && r.ret_int == 0, "FormatMessageA",
          "Safe no-op returns 0");
    r = dispatcher.dispatch("kernel32", "WriteProfileString", {S("s"), S("k"), S("v")});
    check(r.matched_shim && r.ret_int == 1, "WriteProfileString",
          "Safe no-op returns 1");
    std::string pwr;
    r = dispatcher.dispatch("kernel32", "GetSystemPowerStatus", {B(&pwr)});
    check(r.matched_shim && r.ret_int == 1 && pwr.size() == 12 &&
              static_cast<unsigned char>(pwr[0]) == 1 &&
              static_cast<unsigned char>(pwr[2]) == 100,
          "GetSystemPowerStatus", "Writes online/100% power struct");

    std::string hkey;
    r = dispatcher.dispatch("advapi32.dll", "RegOpenKeyExA",
                            {I(0x80000002), S("Software\\Test"), I(0), I(0x20019), B(&hkey)});
    check(r.matched_shim && r.ret_int == 0 && hkey.size() == 4 &&
              read_i32_le(hkey, 0) == 0x00030001,
          "RegOpenKeyExA", "Returns ERROR_SUCCESS and writes synthetic handle");
    r = dispatcher.dispatch("advapi32.dll", "RegQueryValueExA",
                            {I(0x00030001), S("Missing"), I(0), I(0), I(0), I(0)});
    check(r.matched_shim && r.ret_int == 2, "RegQueryValueExA",
          "Returns ERROR_FILE_NOT_FOUND for synthetic registry");
    r = dispatcher.dispatch("advapi32.dll", "RegCloseKey", {I(0x00030001)});
    check(r.matched_shim && r.ret_int == 0, "RegCloseKey",
          "Returns ERROR_SUCCESS");

    std::string user_buf(64, '\0');
    std::string user_len(4, '\0');
    user_len[0] = static_cast<char>(user_buf.size() & 0xFFu);
    r = dispatcher.dispatch("advapi32.dll", "GetUserNameA",
                            {B(&user_buf), B(&user_len)});
    check(r.matched_shim && r.ret_int == 1 &&
              std::string(user_buf.c_str()) == "Player" &&
              read_i32_le(user_len, 0) == 7,
          "GetUserNameA", "Returns synthetic user name and length including NUL");
    std::string small_user(2, '\0');
    std::string small_len(4, '\0');
    small_len[0] = 2;
    r = dispatcher.dispatch("advapi32.dll", "GetUserNameA",
                            {B(&small_user), B(&small_len)});
    check(r.matched_shim && r.ret_int == 0 && read_i32_le(small_len, 0) == 7,
          "GetUserNameA small buffer", "Fails cleanly and reports required length");
    std::string wuser_buf(64, '\0');
    std::string wuser_len(4, '\0');
    wuser_len[0] = 32;
    r = dispatcher.dispatch("advapi32.dll", "GetUserNameW",
                            {B(&wuser_buf), B(&wuser_len)});
    std::string wuser_utf8;
    dispatcher.dispatch("kernel32", "WideCharToMultiByte",
                        {I(65001), I(0), S(wuser_buf), I(-1),
                         B(&wuser_utf8), I(64), I(0), I(0)});
    check(r.matched_shim && r.ret_int == 1 &&
              std::string(wuser_utf8.c_str()) == "Player",
          "GetUserNameW", "Writes UTF-16LE user name");

    check(dispatcher.dispatch("user32", "GetDC", {I(0)}).matched_shim &&
              dispatcher.dispatch("user32", "GetDC", {I(0)}).ret_int != 0,
          "GetDC", "Returns synthetic HDC");
    check(dispatcher.dispatch("user32", "ReleaseDC", {I(0), I(1)}).ret_int == 1,
          "ReleaseDC", "Safe no-op returns 1");
    check(dispatcher.dispatch("user32", "PostMessage", {I(0), I(0), I(0), I(0)}).ret_int == 1,
          "PostMessage", "Safe no-op returns 1");
    check(dispatcher.dispatch("user32", "SendMessage", {I(0), I(0), I(0), I(0)}).matched_shim,
          "SendMessage", "Matched stub returns 0");
    check(dispatcher.dispatch("user32", "SetCapture", {I(0)}).ret_int == 1 &&
              dispatcher.dispatch("user32", "ReleaseCapture", {}).ret_int == 1,
          "SetCapture/ReleaseCapture", "Safe no-op returns 1");

    for (const char* fn : {"CreateCompatibleDC", "CreateCompatibleBitmap",
                           "SelectObject", "BitBlt", "GetDIBits",
                           "DeleteObject", "DeleteDC"}) {
        r = dispatcher.dispatch("gdi32", fn, {});
        check(r.matched_shim, fn, "GDI stub is matched");
    }
}

void test_unknown_calls(Win32ShimHost& host,
                        Win32ShimDispatcher& dispatcher) {
    std::vector<std::string> warnings;
    host.on_log_warning = [&](const std::string& message) {
        warnings.push_back(message);
    };
    auto r = dispatcher.dispatch("mystery.dll", "DoThing", {});
    check(!r.matched_shim && r.ret_int == 0,
          "Unknown DLL returns 0", "Unmatched call yields ret 0");
    check(warnings.size() == 1 &&
              warnings[0].find("mystery!DoThing") != std::string::npos,
          "Unknown DLL warns", "Warning logged once with dll!func");
    r = dispatcher.dispatch("C:\\Windows\\mystery.DLL", "DoThing", {});
    check(!r.matched_shim && warnings.size() == 1,
          "Unknown DLL dedup", "Repeated unknown call logs only once");
    r = dispatcher.dispatch("mystery", "OtherThing", {});
    check(!r.matched_shim && warnings.size() == 2,
          "Unknown function dedup", "Distinct unknown call logs once");
    r = dispatcher.dispatch("user32", "NotARealFunction", {});
    check(!r.matched_shim && warnings.size() == 3,
          "Unknown user32 function", "Unknown symbol in known DLL warns once");
}

void test_dll_normalization() {
    check(Win32ShimDispatcher::normalize_dll_name("USER32.DLL") == "user32",
          "normalize USER32.DLL", "Lowercases and strips .dll");
    check(Win32ShimDispatcher::normalize_dll_name(
              "C:\\Windows\\System32\\Kernel32.dll") == "kernel32",
          "normalize windows path", "Takes basename after backslash");
    check(Win32ShimDispatcher::normalize_dll_name("/usr/lib/libUSER32.dll") ==
              "libuser32",
          "normalize unix path", "Takes basename after slash");
    check(Win32ShimDispatcher::normalize_dll_name("winmm") == "winmm",
          "normalize bare", "Bare name without suffix preserved");
}

bool rewrite_eq(const std::string& input, const std::string& expected,
                const char* message) {
    pocketxp::compat::Ruby18Rewriter rewriter;
    const auto result = rewriter.rewrite(input);
    check(result.code == expected, message, "Rewritten code matches");
    return result.code == expected;
}

void test_rewriter() {
    using pocketxp::compat::RewriteDiagnosticKind;
    using pocketxp::compat::Ruby18Rewriter;

    rewrite_eq(
        "if cond:\n  x = 1\nelsif other:\n  x = 2\nelse\n  x = 3\nend\n",
        "if cond then\n  x = 1\nelsif other then\n  x = 2\nelse\n  x = 3\nend\n",
        "if/elsif header colons");
    rewrite_eq("unless done:\n  work\nend\n",
               "unless done then\n  work\nend\n",
               "unless header colon");
    rewrite_eq(
        "while running:\n  step\nend\nuntil done:\n  wait\nend\n"
        "for item in items:\n  use(item)\nend\n",
        "while running do\n  step\nend\nuntil done do\n  wait\nend\n"
        "for item in items do\n  use(item)\nend\n",
        "while/until/for header colons");
    rewrite_eq(
        "case value\nwhen 1:\n  first\nwhen 2, 3:\n  second\nelse\n  third\nend\n",
        "case value\nwhen 1 then\n  first\nwhen 2, 3 then\n  second\nelse\n  third\nend\n",
        "when header colons");
    rewrite_eq("if cond: @x = 1\n", "if cond then @x = 1\n",
               "inline header separator consumes one space");

    const std::string literal_input =
        "# if x: comment\n"
        "text = \"if x:\"\n"
        "single = 'when 1:'\n"
        "pattern = /when 1:/\n"
        "heredoc = <<~TEXT\n"
        "  if x:\n"
        "  when 1:\n"
        "TEXT\n"
        "if real:\n"
        "  puts \"#{text} if x:\"\n"
        "end\n";
    const std::string literal_expected =
        "# if x: comment\n"
        "text = \"if x:\"\n"
        "single = 'when 1:'\n"
        "pattern = /when 1:/\n"
        "heredoc = <<~TEXT\n"
        "  if x:\n"
        "  when 1:\n"
        "TEXT\n"
        "if real then\n"
        "  puts \"#{text} if x:\"\n"
        "end\n";
    rewrite_eq(literal_input, literal_expected,
               "strings/comments/regex/heredoc preserved");
    {
        Ruby18Rewriter rewriter;
        const auto result = rewriter.rewrite(literal_input);
        check(result.modified && result.transformations == 1,
              "literal sample stats",
              "Only the real header is rewritten");
    }

    const std::string untouched =
        "if flag ? a : b\n  puts :foo\nend\n"
        "opts = { if: 1, when: 2 }\n"
        "a.each { |x| x }\n"
        "hash.each_pair { |k, v| k }\n";
    {
        Ruby18Rewriter rewriter;
        const auto result = rewriter.rewrite(untouched);
        check(result.code == untouched && !result.modified &&
                  result.transformations == 0,
              "ternary/symbol/label/block untouched",
              "Non-1.8 constructs are preserved");
    }

    rewrite_eq("items.each { |@a, @b| @a + @b }\n",
               "items.each { |__pxp_iv0, __pxp_iv1| @a = __pxp_iv0; "
               "@b = __pxp_iv1; @a + @b }\n",
               "brace block ivar parameters");
    rewrite_eq("loop do |@x, y|\n  @x\nend\n",
               "loop do |__pxp_iv0, y| @x = __pxp_iv0;\n  @x\nend\n",
               "do block ivar parameters");

    rewrite_eq("cb = proc { return true }\n",
               "cb = lambda { return true }\n",
               "top-level proc brace with return rewritten to lambda");
    rewrite_eq("cb = proc do |x|\n  return x if x > 0\n  0\nend\n",
               "cb = lambda do |x|\n  return x if x > 0\n  0\nend\n",
               "top-level proc do with return rewritten to lambda");
    rewrite_eq("if flag\n  f = proc { return 1 }\nend\n",
               "if flag\n  f = lambda { return 1 }\nend\n",
               "proc inside top-level if rewritten to lambda");
    rewrite_eq("def helper\n  p = proc { return 42 }\n  p.call\nend\n"
               "after = proc { return 7 }\n",
               "def helper\n  p = proc { return 42 }\n  p.call\nend\n"
               "after = lambda { return 7 }\n",
               "proc inside def preserved while proc after def rewritten");
    rewrite_eq("def loop_fn(n)\n  while n > 0 do\n    n -= 1\n  end\n  return n\nend\n"
               "after = proc { return 9 }\n",
               "def loop_fn(n)\n  while n > 0 do\n    n -= 1\n  end\n  return n\nend\n"
               "after = lambda { return 9 }\n",
               "while...do inside def keeps stack balanced for later top-level proc");
    {
        const std::string keep_proc =
            "a = proc { |x| next x }\n"
            "b = obj.proc { return 1 }\n"
            "c = proc { def inner; return 1; end; 2 }\n"
            "d = proc { { return: 1 } }\n"
            "e = proc do\n  for x in [1, 2] do\n    x\n  end\nend\n"
            "def f; return 1; end\n";
        Ruby18Rewriter rewriter;
        const auto res = rewriter.rewrite(keep_proc);
        check(res.code == keep_proc && !res.modified,
              "non-local-jump procs untouched",
              "Leaves next, receiver.proc, nested def, hash label, and for...do procs intact");
    }

    {
        Ruby18Rewriter rewriter;
        const auto r1 = rewriter.rewrite("value = str[0] == 65\n");
        bool warned = false;
        for (const auto& diagnostic : r1.diagnostics) {
            if (diagnostic.kind == RewriteDiagnosticKind::Warning &&
                diagnostic.line == 1) {
                warned = true;
            }
        }
        check(warned && !r1.modified, "str[0] == 65 warning",
              "Legacy string indexing pattern emits warning");
        const auto r2 = rewriter.rewrite("x = 1\ny = str[0] == 65\n");
        bool line2 = false;
        for (const auto& diagnostic : r2.diagnostics) {
            if (diagnostic.kind == RewriteDiagnosticKind::Warning &&
                diagnostic.line == 2) {
                line2 = true;
            }
        }
        check(line2, "str[0] warning line", "Warning reports 1-based line");
        const auto r3 = rewriter.rewrite("value = str[0] == 65\n");
        check(r3.diagnostics.size() == 1, "str[0] warning count",
              "Single warning for single pattern");
        const auto r4 = rewriter.rewrite("x = 1\n");
        check(r4.diagnostics.empty() && !r4.modified, "clean source",
              "Clean source produces no diagnostics");
    }

    {
        Ruby18Rewriter rewriter;
        const auto result = rewriter.rewrite(
            "if a:\n  b\nelsif c:\n  d\nend\n");
        std::size_t info_count = 0;
        for (const auto& diagnostic : result.diagnostics) {
            if (diagnostic.kind == RewriteDiagnosticKind::Info) {
                ++info_count;
            }
        }
        check(info_count == result.transformations &&
                  result.transformations == 2,
              "transform diagnostics count",
              "Info diagnostics count transformations");
    }
}

void dump_rewritten_samples() {
    const char* dir = std::getenv("POCKETXP_COMPAT_DUMP_DIR");
    if (dir == nullptr || *dir == '\0') {
        return;
    }
    const std::string base(dir);
    const std::vector<std::string> samples = {
        "class Sample\n"
        "  def run(items, flag)\n"
        "    total = 0\n"
        "    items.each { |item| total += item }\n"
        "    if flag:\n"
        "      case total\n"
        "      when 0:\n"
        "        total = 1\n"
        "      when 1, 2:\n"
        "        total = 2\n"
        "      else\n"
        "        total = 3\n"
        "      end\n"
        "    elsif total > 10:\n"
        "      total = 10\n"
        "    end\n"
        "    for i in 0...3:\n"
        "      total += i\n"
        "    end\n"
        "    a = 0\n"
        "    until a >= 3:\n"
        "      a += 1\n"
        "    end\n"
        "    while a > 0:\n"
        "      a -= 1\n"
        "    end\n"
        "    list = [1, nil, 2]\n"
        "    list.each do |@last|\n"
        "      @last = @last\n"
        "    end\n"
        "    total\n"
        "  end\n"
        "end\n",
        "# if x: comment\n"
        "text = \"if x:\"\n"
        "single = 'when 1:'\n"
        "pattern = /when 1:/\n"
        "heredoc = <<~TEXT\n"
        "  if x:\n"
        "  when 1:\n"
        "TEXT\n"
        "if real:\n"
        "  puts \"#{text} if x:\"\n"
        "end\n"
        "opts = { if: 1, when: 2 }\n"
        "x = (1 < 2) ? 3 : 4\n",
    };
    pocketxp::compat::Ruby18Rewriter rewriter;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto result = rewriter.rewrite(samples[i]);
        const std::string path = base + "/sample_" + std::to_string(i) + ".rb";
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << result.code;
    }
}

std::string find_preload_script_path() {
    const std::string file = __FILE__;
    const char* markers[] = {
        "/tests/unit/test_compat.cpp",
        "\\tests\\unit\\test_compat.cpp",
    };
    for (const char* marker : markers) {
        const std::size_t pos = file.find(marker);
        if (pos != std::string::npos) {
            return file.substr(0, pos) + "/runtime/scripts/rgss1_preload.rb";
        }
    }
    return "runtime/scripts/rgss1_preload.rb";
}

void test_preload_header_sync() {
    const std::string path = find_preload_script_path();
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        check(false, path.c_str(), "Can open rgss1_preload.rb");
        return;
    }
    std::string contents((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
    const std::string_view embedded =
        pocketxp::compat::kRgss1PreloadScript;
    check(embedded == contents, "kRgss1PreloadScript == preload file",
          "Embedded preload constant matches runtime/scripts/rgss1_preload.rb");
    check(embedded.find("module MKXP") !=
                  std::string_view::npos &&
              embedded.find("MiniFFI = Win32API") != std::string_view::npos &&
              embedded.find("Fixnum = Integer") != std::string_view::npos &&
              embedded.find("def nitems") != std::string_view::npos &&
              embedded.find("class RPG::Map") != std::string_view::npos &&
              embedded.find("class RPG::Event::Page::Condition") !=
                  std::string_view::npos &&
              embedded.find("module Warning") != std::string_view::npos &&
              embedded.find("__pxp_orig_getc") != std::string_view::npos &&
              embedded.find("class PocketXP::LegacyByte") !=
                  std::string_view::npos &&
              embedded.find("__pxp_orig_aref") != std::string_view::npos &&
              embedded.find("module RPG::Cache") != std::string_view::npos &&
              embedded.find("__pxp_orig_include") != std::string_view::npos &&
              embedded.find("ENV['TEMP']") != std::string_view::npos,
          "preload content markers", "Preload defines required shims/classes");
}

void test_host_cli_specs() {
    using pocketxp::host::PressEvent;
    using pocketxp::host::TextEvent;
    using pocketxp::host::parse_press_spec;
    using pocketxp::host::parse_text_spec;

    PressEvent ev{};
    check(parse_press_spec("120:DOWN", ev) && ev.valid &&
              ev.start_frame == 120 && ev.end_frame == 120 &&
              ev.button == Button::Down,
          "parse_press_spec single", "Parses single-frame press");
    check(parse_press_spec("0:cancel", ev) &&
              ev.start_frame == 0 && ev.end_frame == 0 &&
              ev.button == Button::B,
          "parse_press_spec alias", "Parses lowercase button alias");
    check(parse_press_spec("1200-1240:DOWN", ev) && ev.valid &&
              ev.start_frame == 1200 && ev.end_frame == 1240 &&
              ev.button == Button::Down,
          "parse_press_spec range", "Parses inclusive start-end hold range");
    check(parse_press_spec("42-42:action", ev) &&
              ev.start_frame == 42 && ev.end_frame == 42 &&
              ev.button == Button::C,
          "parse_press_spec equal range", "Accepts single-frame range");

    for (const char* bad : {"", "abc:DOWN", "-5:DOWN", "10-:DOWN",
                            "10-5:DOWN", "1-2-3:DOWN", "10:", ":DOWN",
                            "10:NOPE", "10:DOWN:X", "10-20:NOPE"}) {
        PressEvent invalid{};
        check(!parse_press_spec(bad, invalid), bad,
              "Rejects malformed --press spec");
    }

    TextEvent tv{};
    check(parse_text_spec("5:SyntheticHero", tv) && tv.valid &&
              tv.frame == 5 && tv.text == "SyntheticHero",
          "parse_text_spec simple", "Parses frame:text spec");
    check(parse_text_spec("10:a:b:c", tv) &&
              tv.frame == 10 && tv.text == "a:b:c",
          "parse_text_spec colons", "Preserves colons in text payload");
    for (const char* bad : {"", "5:", ":abc", "abc:def", "-1:hi"}) {
        TextEvent invalid{};
        check(!parse_text_spec(bad, invalid), bad,
              "Rejects malformed --text spec");
    }
}

}  // namespace

int main() {
    test_dll_normalization();

    FakeInput input;
    Win32ShimHost host;
    host.input = &input;
    Win32ShimDispatcher dispatcher(host);

    test_user32(host, input, dispatcher);
    test_kernel32(host, dispatcher);
    test_other_dlls(host, dispatcher);
    test_unknown_calls(host, dispatcher);
    test_rewriter();
    test_preload_header_sync();
    test_host_cli_specs();
    dump_rewritten_samples();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d compatibility test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("compat tests passed\n");
    return 0;
}
