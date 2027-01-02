// SPDX-License-Identifier: MIT
#include "pocketxp/compat/win32_shim.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace pocketxp::compat {
namespace {

constexpr std::int64_t kSyntheticWindowHandle = 0x00010001;
constexpr std::int64_t kSyntheticRegistryHandle = 0x00030001;
constexpr std::uint32_t kSyntheticAllocBase = 0x00040000u;
constexpr std::uint32_t kSyntheticAllocLimit = 0x70000000u;
constexpr std::size_t kMaxSyntheticAllocs = 64u;
constexpr std::int64_t kHResultFail = -2147467259LL;        // 0x80004005 (E_FAIL)
constexpr std::int64_t kHResultInvalidArg = -2147024809LL;  // 0x80070057 (E_INVALIDARG)
constexpr std::int64_t kDefaultLangId = 0x0409;
constexpr std::int64_t kErrorSuccess = 0;
constexpr std::int64_t kErrorFileNotFound = 2;
constexpr std::int64_t kPressedReturn = 0x8001;
constexpr std::size_t kMaxRtlMoveMemoryBytes = 16u * 1024u * 1024u;

char to_lower_ascii(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        out.push_back(to_lower_ascii(c));
    }
    return out;
}

bool equals_ignore_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (to_lower_ascii(a[i]) != to_lower_ascii(b[i])) {
            return false;
        }
    }
    return true;
}

std::string trim_ascii(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end &&
           (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) {
        ++begin;
    }
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::int64_t arg_int(const std::vector<Win32Arg>& args, std::size_t index,
                     std::int64_t fallback = 0) {
    if (index >= args.size()) {
        return fallback;
    }
    return args[index].integer;
}

bool is_null_arg(const std::vector<Win32Arg>& args, std::size_t index) {
    if (index >= args.size()) {
        return true;
    }
    const Win32Arg& arg = args[index];
    return arg.mutable_buffer == nullptr && arg.const_string.empty() &&
           arg.integer == 0;
}

std::string_view text_arg(const std::vector<Win32Arg>& args, std::size_t index) {
    if (index >= args.size()) {
        return {};
    }
    const Win32Arg& arg = args[index];
    if (!arg.const_string.empty()) {
        return arg.const_string;
    }
    if (arg.mutable_buffer != nullptr) {
        return *arg.mutable_buffer;
    }
    return arg.const_string;
}

std::string* buffer_arg(const std::vector<Win32Arg>& args, std::size_t index) {
    if (index >= args.size()) {
        return nullptr;
    }
    return args[index].mutable_buffer;
}

void write_le32(std::string* buffer, std::size_t offset, std::uint32_t value) {
    if (buffer == nullptr) {
        return;
    }
    if (buffer->size() < offset + 4) {
        buffer->resize(offset + 4, '\0');
    }
    (*buffer)[offset + 0] = static_cast<char>(value & 0xFFu);
    (*buffer)[offset + 1] = static_cast<char>((value >> 8) & 0xFFu);
    (*buffer)[offset + 2] = static_cast<char>((value >> 16) & 0xFFu);
    (*buffer)[offset + 3] = static_cast<char>((value >> 24) & 0xFFu);
}

void write_le16(std::string* buffer, std::size_t offset, std::uint16_t value) {
    if (buffer == nullptr) {
        return;
    }
    if (buffer->size() < offset + 2) {
        buffer->resize(offset + 2, '\0');
    }
    (*buffer)[offset + 0] = static_cast<char>(value & 0xFFu);
    (*buffer)[offset + 1] = static_cast<char>((value >> 8) & 0xFFu);
}

bool vk_is_down(const Win32ShimHost& host, std::int64_t vk) {
    if (vk == 0x01 || vk == 0x02) {
        if (host.input == nullptr) {
            return false;
        }
        const auto pointer = host.input->pointer();
        return vk == 0x01 ? pointer.left_down : pointer.right_down;
    }
    if (host.input == nullptr) {
        return false;
    }
    if (vk < 0 || vk > 0xFFFF) {
        return false;
    }
    return host.input->pressex(static_cast<std::uint32_t>(vk));
}

// --- INI helpers -----------------------------------------------------------

std::string sanitize_ini_field(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\r' || c == '\n' || c == '\0') {
            continue;
        }
        out.push_back(c);
    }
    return out;
}

bool is_absolute_path(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    return path.size() >= 2 &&
           std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
           path[1] == ':';
}

std::string to_forward_slashes(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (char c : path) {
        out.push_back(c == '\\' ? '/' : c);
    }
    return out;
}

// Collapses duplicate separators, "." and ".." components. Relative paths
// that try to escape above their starting point are rejected.
bool normalize_path(std::string_view raw, std::string& out) {
    if (raw.empty()) {
        return false;
    }
    const std::string path = to_forward_slashes(raw);
    std::string prefix;
    std::size_t start = 0;
    bool absolute = false;
    if (path.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
        path[1] == ':') {
        prefix = path.substr(0, 2) + "/";
        start = 2;
        absolute = true;
        if (start < path.size() && path[start] == '/') {
            ++start;
        }
    } else if (path[0] == '/') {
        prefix = "/";
        start = 1;
        absolute = true;
    }
    std::vector<std::string> parts;
    std::size_t i = start;
    while (i <= path.size()) {
        std::size_t j = path.find('/', i);
        if (j == std::string::npos) {
            j = path.size();
        }
        const std::string_view part(path.data() + i, j - i);
        if (part.empty() || part == ".") {
            // Skip redundant components.
        } else if (part == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            } else if (!absolute) {
                return false;
            }
        } else {
            parts.emplace_back(part);
        }
        if (j == path.size()) {
            break;
        }
        i = j + 1;
    }
    out = prefix;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) {
            out += '/';
        }
        out += parts[k];
    }
    if (out.empty()) {
        out = ".";
    }
    return true;
}

bool path_is_within(std::string_view path, std::string_view root) {
    if (root.empty() || path.size() < root.size()) {
        return false;
    }
    if (path.compare(0, root.size(), root) != 0) {
        return false;
    }
    if (path.size() == root.size() || root.back() == '/') {
        return true;
    }
    return path[root.size()] == '/';
}

// Resolves an INI path. When save_directory or game_directory is configured
// the shim is sandboxed: absolute paths outside those roots and `..` escapes
// are rejected, and relative paths are resolved inside save_directory (when
// set) or game_directory.
bool resolve_ini_path(const Win32ShimHost& host, std::string_view requested,
                      std::string& resolved) {
    if (requested.empty()) {
        return false;
    }
    for (char c : requested) {
        if (c == '\r' || c == '\n' || c == '\0') {
            return false;
        }
    }
    const std::string req = to_forward_slashes(requested);
    const bool sandboxed =
        !host.save_directory.empty() || !host.game_directory.empty();
    if (!sandboxed) {
        resolved = req;
        return true;
    }
    if (is_absolute_path(req)) {
        std::string normalized_req;
        if (!normalize_path(req, normalized_req)) {
            return false;
        }
        const std::string* directories[] = {&host.game_directory,
                                            &host.save_directory};
        for (const std::string* directory : directories) {
            if (directory->empty()) {
                continue;
            }
            std::string root;
            if (!normalize_path(*directory, root)) {
                continue;
            }
            if (path_is_within(normalized_req, root)) {
                resolved = normalized_req;
                return true;
            }
        }
        return false;
    }
    std::string base;
    if (!host.save_directory.empty()) {
        if (!normalize_path(host.save_directory, base)) {
            return false;
        }
    } else if (!normalize_path(host.game_directory, base)) {
        return false;
    }
    std::string joined = base;
    if (!joined.empty() && joined.back() != '/') {
        joined += '/';
    }
    joined += req;
    std::string normalized_joined;
    if (!normalize_path(joined, normalized_joined)) {
        return false;
    }
    if (!path_is_within(normalized_joined, base)) {
        return false;
    }
    resolved = normalized_joined;
    return true;
}

bool ini_read_value(const std::string& path, std::string_view section,
                    std::string_view key, std::string& out_value) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::string current_section;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string trimmed = trim_ascii(line);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
            continue;
        }
        if (trimmed.front() == '[') {
            const std::size_t close = trimmed.find(']');
            if (close != std::string::npos) {
                current_section = trim_ascii(std::string_view(trimmed).substr(1, close - 1));
            }
            continue;
        }
        if (!equals_ignore_case(current_section, section)) {
            continue;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string name = trim_ascii(std::string_view(trimmed).substr(0, eq));
        if (!equals_ignore_case(name, key)) {
            continue;
        }
        std::string value = trim_ascii(std::string_view(trimmed).substr(eq + 1));
        if (value.size() >= 2 &&
            ((value.front() == '"' && value.back() == '"') ||
             (value.front() == '\'' && value.back() == '\''))) {
            value = value.substr(1, value.size() - 2);
        }
        out_value = value;
        return true;
    }
    return false;
}

bool ini_write_value(const std::string& path, std::string_view section,
                     std::string_view key, bool has_value,
                     std::string_view value) {
    if (path.empty()) {
        return false;
    }
    std::vector<std::string> lines;
    {
        std::ifstream file(path, std::ios::binary);
        std::string line;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
        }
    }

    auto section_matches = [&](std::size_t index, bool& is_section) {
        const std::string trimmed = trim_ascii(lines[index]);
        is_section = false;
        if (trimmed.empty() || trimmed.front() != '[') {
            return false;
        }
        const std::size_t close = trimmed.find(']');
        if (close == std::string::npos) {
            return false;
        }
        is_section = true;
        return equals_ignore_case(
            trim_ascii(std::string_view(trimmed).substr(1, close - 1)), section);
    };

    std::size_t section_start = lines.size();
    std::size_t section_end = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        bool is_section = false;
        if (section_matches(i, is_section)) {
            section_start = i;
            section_end = lines.size();
            for (std::size_t j = i + 1; j < lines.size(); ++j) {
                bool next_is_section = false;
                if (section_matches(j, next_is_section)) {
                    section_end = j;
                    break;
                }
            }
            break;
        }
    }

    if (section_start < lines.size()) {
        for (std::size_t i = section_start + 1; i < section_end; ++i) {
            const std::string trimmed = trim_ascii(lines[i]);
            const std::size_t eq = trimmed.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            const std::string name = trim_ascii(std::string_view(trimmed).substr(0, eq));
            if (!equals_ignore_case(name, key)) {
                continue;
            }
            if (has_value) {
                lines[i] = std::string(key) + "=" + std::string(value);
            } else {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
            }
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out) {
                return false;
            }
            for (const std::string& entry : lines) {
                out << entry << '\n';
            }
            return static_cast<bool>(out);
        }
        if (has_value) {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(section_end),
                         std::string(key) + "=" + std::string(value));
        }
    } else if (has_value) {
        if (!lines.empty() && !trim_ascii(lines.back()).empty()) {
            lines.emplace_back();
        }
        lines.push_back("[" + std::string(section) + "]");
        lines.push_back(std::string(key) + "=" + std::string(value));
    } else {
        return true;
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    for (const std::string& entry : lines) {
        out << entry << '\n';
    }
    return static_cast<bool>(out);
}

// --- UTF-8 / UTF-16LE helpers ----------------------------------------------

std::vector<std::uint32_t> decode_utf8(std::string_view text) {
    std::vector<std::uint32_t> codepoints;
    std::size_t i = 0;
    while (i < text.size()) {
        const auto b0 = static_cast<std::uint8_t>(text[i]);
        std::uint32_t cp = 0xFFFD;
        std::size_t advance = 1;
        if (b0 < 0x80) {
            cp = b0;
            advance = 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < text.size()) {
            const auto b1 = static_cast<std::uint8_t>(text[i + 1]);
            if ((b1 & 0xC0) == 0x80) {
                const std::uint32_t value =
                    ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (value >= 0x80) {
                    cp = value;
                    advance = 2;
                }
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < text.size()) {
            const auto b1 = static_cast<std::uint8_t>(text[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(text[i + 2]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                const std::uint32_t value = ((b0 & 0x0Fu) << 12) |
                                            ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (value >= 0x800 && !(value >= 0xD800 && value <= 0xDFFF)) {
                    cp = value;
                    advance = 3;
                }
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < text.size()) {
            const auto b1 = static_cast<std::uint8_t>(text[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(text[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(text[i + 3]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 &&
                (b3 & 0xC0) == 0x80) {
                const std::uint32_t value = ((b0 & 0x07u) << 18) |
                                            ((b1 & 0x3Fu) << 12) |
                                            ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (value >= 0x10000 && value <= 0x10FFFF) {
                    cp = value;
                    advance = 4;
                }
            }
        }
        codepoints.push_back(cp);
        i += advance;
    }
    return codepoints;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::vector<std::uint16_t> utf8_to_utf16_units(std::string_view text) {
    std::vector<std::uint16_t> units;
    for (std::uint32_t cp : decode_utf8(text)) {
        if (cp <= 0xFFFF) {
            units.push_back(static_cast<std::uint16_t>(cp));
        } else {
            const std::uint32_t v = cp - 0x10000;
            units.push_back(static_cast<std::uint16_t>(0xD800 + (v >> 10)));
            units.push_back(static_cast<std::uint16_t>(0xDC00 + (v & 0x3FF)));
        }
    }
    return units;
}

std::string utf16_units_to_utf8(const std::vector<std::uint16_t>& units) {
    std::string out;
    std::size_t i = 0;
    while (i < units.size()) {
        const std::uint16_t u = units[i];
        std::uint32_t cp = u;
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units.size()) {
            const std::uint16_t low = units[i + 1];
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((static_cast<std::uint32_t>(u - 0xD800) << 10) |
                                static_cast<std::uint32_t>(low - 0xDC00));
                ++i;
            } else {
                cp = 0xFFFD;
            }
        } else if (u >= 0xDC00 && u <= 0xDFFF) {
            cp = 0xFFFD;
        }
        if (cp == 0) {
            out.push_back('\0');
        } else {
            append_utf8(out, cp);
        }
        ++i;
    }
    return out;
}

}  // namespace

Win32ShimDispatcher::Win32ShimDispatcher(Win32ShimHost& host) : host_(&host) {}

std::string Win32ShimDispatcher::normalize_dll_name(std::string_view dll_name) {
    std::size_t begin = 0;
    for (std::size_t i = 0; i < dll_name.size(); ++i) {
        if (dll_name[i] == '/' || dll_name[i] == '\\') {
            begin = i + 1;
        }
    }
    std::string name = to_lower_ascii(dll_name.substr(begin));
    if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".dll") == 0) {
        name.erase(name.size() - 4);
    }
    return name;
}

Win32CallResult Win32ShimDispatcher::dispatch(
    std::string_view dll_name, std::string_view func_name,
    const std::vector<Win32Arg>& args) {
    const std::string dll = normalize_dll_name(dll_name);
    std::string func(func_name);

    auto make_result = [](std::int64_t value, bool matched) {
        Win32CallResult result;
        result.ret_int = value;
        result.matched_shim = matched;
        return result;
    };

    // Resolve A/W aliases for shimmed functions only.
    auto is_known_function = [](const std::string& name) {
        static const char* const kKnown[] = {
            "GetKeyState",          "GetAsyncKeyState",
            "GetKeyboardState",     "GetCursorPos",
            "ScreenToClient",       "GetClientRect",
            "GetWindowRect",        "GetSystemMetrics",
            "FindWindow",           "FindWindowA",
            "FindWindowEx",         "FindWindowExA",
            "GetActiveWindow",      "GetForegroundWindow",
            "GetWindowThreadProcessId", "ShowCursor",
            "ShowWindow",           "SetWindowPos",
            "SetWindowLong",        "SetWindowText",
            "SetWindowTextA",       "MapVirtualKey",
            "ToUnicode",            "GetPrivateProfileString",
            "GetPrivateProfileStringA", "WritePrivateProfileString",
            "WritePrivateProfileStringA", "RtlMoveMemory",
            "MultiByteToWideChar",  "WideCharToMultiByte",
            "GetCurrentThreadId",   "GetCurrentProcess",
            "GetCurrentProcessId",  "SetPriorityClass",
            "GetUserDefaultLangID", "GetSystemDefaultLangID",
            "GetUserDefaultLCID",   "GetSystemDefaultLCID",
            "GetUserDefaultUILanguage", "GetSystemDefaultUILanguage",
            "RegOpenKey",           "RegOpenKeyEx",
            "RegQueryValueEx",      "RegCloseKey",
            "GetUserName",          "GetUserNameA",
            "GetModuleHandle",      "LoadLibrary",
            "AllocConsole",
            "CreateConsoleScreenBuffer", "SetConsoleActiveScreenBuffer",
            "WriteConsole",         "ReadConsole",
            "AddFontResource",      "AddFontResourceA",
            "RemoveFontResource",   "RemoveFontResourceA",
            "timeGetTime",          "mciSendString",
            "waveOutClose",         "SHGetFolderPath",
            "SHGetFolderPathA",     "SHGetKnownFolderPath",
            "RegisterHotKey",       "UnregisterHotKey",
            "GetDC",                "ReleaseDC",
            "CreateCompatibleDC",   "CreateCompatibleBitmap",
            "SelectObject",         "BitBlt",
            "GetDIBits",            "DeleteObject",
            "DeleteDC",             "GetSystemPowerStatus",
            "FormatMessage",        "FormatMessageA",
            "WriteProfileString",   "PostMessage",
            "SendMessage",          "SetCapture",
            "ReleaseCapture",       "CoTaskMemFree",
            "_read",                "_write",
        };
        for (const char* known : kKnown) {
            if (name == known) {
                return true;
            }
        }
        return false;
    };
    bool is_wide_call = false;
    if (func.size() > 1 && (func.back() == 'A' || func.back() == 'W')) {
        const std::string base = func.substr(0, func.size() - 1);
        if (is_known_function(base)) {
            is_wide_call = (func.back() == 'W');
            func = base;
        }
    }

    if (dll == "user32") {
        if (func == "GetKeyState" || func == "GetAsyncKeyState") {
            const std::int64_t vk = arg_int(args, 0);
            return make_result(vk_is_down(*host_, vk) ? kPressedReturn : 0, true);
        }
        if (func == "GetKeyboardState") {
            std::string* buffer = buffer_arg(args, 0);
            if (buffer != nullptr) {
                buffer->assign(256, '\0');
                for (std::int64_t vk = 0; vk < 256; ++vk) {
                    if (vk_is_down(*host_, vk)) {
                        (*buffer)[static_cast<std::size_t>(vk)] =
                            static_cast<char>(0x80);
                    }
                }
            }
            return make_result(1, true);
        }
        if (func == "GetCursorPos") {
            std::string* buffer = buffer_arg(args, 0);
            std::int32_t x = -1;
            std::int32_t y = -1;
            if (host_->input != nullptr) {
                const auto pointer = host_->input->pointer();
                if (pointer.in_window) {
                    x = pointer.x;
                    y = pointer.y;
                }
            }
            if (buffer != nullptr) {
                buffer->assign(8, '\0');
                write_le32(buffer, 0, static_cast<std::uint32_t>(x));
                write_le32(buffer, 4, static_cast<std::uint32_t>(y));
            }
            return make_result(1, true);
        }
        if (func == "ScreenToClient") {
            // Coordinates are already client-relative in the virtual viewport.
            return make_result(1, true);
        }
        if (func == "GetClientRect" || func == "GetWindowRect") {
            std::string* buffer = buffer_arg(args, 1);
            if (buffer != nullptr) {
                buffer->assign(16, '\0');
                write_le32(buffer, 0, 0);
                write_le32(buffer, 4, 0);
                write_le32(buffer, 8, host_->screen_width);
                write_le32(buffer, 12, host_->screen_height);
            }
            return make_result(1, true);
        }
        if (func == "GetSystemMetrics") {
            const std::int64_t index = arg_int(args, 0);
            if (index == 0) {
                return make_result(static_cast<std::int64_t>(host_->screen_width), true);
            }
            if (index == 1) {
                return make_result(static_cast<std::int64_t>(host_->screen_height), true);
            }
            return make_result(0, true);
        }
        if (func == "FindWindow" || func == "FindWindowEx" ||
            func == "GetActiveWindow" || func == "GetForegroundWindow") {
            return make_result(kSyntheticWindowHandle, true);
        }
        if (func == "GetWindowThreadProcessId") {
            std::string* buffer = buffer_arg(args, 1);
            if (buffer != nullptr) {
                buffer->assign(4, '\0');
                write_le32(buffer, 0, 1);
            }
            return make_result(1, true);
        }
        if (func == "ShowCursor" || func == "ShowWindow" ||
            func == "SetWindowPos" || func == "SetWindowLong" ||
            func == "RegisterHotKey" || func == "UnregisterHotKey" ||
            func == "ReleaseDC" || func == "PostMessage" ||
            func == "SetCapture" || func == "ReleaseCapture") {
            return make_result(1, true);
        }
        if (func == "SendMessage") {
            return make_result(0, true);
        }
        if (func == "GetDC") {
            return make_result(0x00020001, true);
        }
        if (func == "SetWindowText") {
            std::string title;
            if (!is_null_arg(args, 1)) {
                title = std::string(text_arg(args, 1));
            }
            host_->window_title = title;
            if (host_->on_set_window_title) {
                host_->on_set_window_title(title);
            }
            return make_result(1, true);
        }
        if (func == "MapVirtualKey") {
            const std::int64_t code = arg_int(args, 0);
            if (code >= 0x20 && code <= 0x7E) {
                return make_result(code, true);
            }
            return make_result(0, true);
        }
        if (func == "ToUnicode") {
            const std::int64_t vk = arg_int(args, 0);
            std::string* buffer = buffer_arg(args, 3);
            const std::int64_t capacity = arg_int(args, 4);
            if (buffer == nullptr || capacity <= 0 || vk < 0x20 || vk > 0x7E) {
                return make_result(0, true);
            }
            buffer->assign(2, '\0');
            write_le16(buffer, 0, static_cast<std::uint16_t>(vk));
            return make_result(1, true);
        }
    } else if (dll == "kernel32") {
        if (func == "GetPrivateProfileString") {
            const std::string section(text_arg(args, 0));
            const std::string key(text_arg(args, 1));
            std::string value(text_arg(args, 2));
            std::string* out_buffer = buffer_arg(args, 3);
            const std::int64_t buffer_size = arg_int(args, 4);
            const std::string path(text_arg(args, 5));
            std::string stored;
            std::string resolved_path;
            if (!path.empty() && resolve_ini_path(*host_, path, resolved_path) &&
                ini_read_value(resolved_path, section, key, stored)) {
                value = stored;
            }
            std::size_t copied = 0;
            if (out_buffer != nullptr && buffer_size > 0) {
                const auto limit = static_cast<std::size_t>(buffer_size);
                if (value.size() + 1 <= limit) {
                    out_buffer->assign(value);
                    out_buffer->push_back('\0');
                    copied = value.size();
                } else {
                    copied = limit - 1;
                    out_buffer->assign(value.data(), copied);
                    out_buffer->push_back('\0');
                }
            }
            return make_result(static_cast<std::int64_t>(copied), true);
        }
        if (func == "WritePrivateProfileString") {
            const std::string section = sanitize_ini_field(text_arg(args, 0));
            const std::string key = sanitize_ini_field(text_arg(args, 1));
            const bool has_value = !is_null_arg(args, 2);
            const std::string value = sanitize_ini_field(text_arg(args, 2));
            const std::string path(text_arg(args, 3));
            std::string resolved_path;
            const bool ok = resolve_ini_path(*host_, path, resolved_path) &&
                            ini_write_value(resolved_path, section, key,
                                            has_value, value);
            return make_result(ok ? 1 : 0, true);
        }
        if (func == "RtlMoveMemory") {
            std::string* dest = buffer_arg(args, 0);
            std::string_view source;
            if (args.size() > 1) {
                if (args[1].mutable_buffer != nullptr) {
                    source = *args[1].mutable_buffer;
                } else if (!args[1].const_string.empty()) {
                    source = args[1].const_string;
                } else if (args[1].integer > 0 && args[1].integer <= 0xFFFFFFFFLL) {
                    const auto src_addr = static_cast<std::uint64_t>(args[1].integer);
                    for (const auto& alloc : synthetic_allocs_) {
                        const auto start = static_cast<std::uint64_t>(alloc.base);
                        const auto end = start + alloc.bytes.size();
                        if (src_addr >= start && src_addr < end) {
                            source = std::string_view(alloc.bytes).substr(
                                static_cast<std::size_t>(src_addr - start));
                            break;
                        }
                    }
                }
            }
            const std::int64_t raw_length = arg_int(args, 2);
            if (dest != nullptr && raw_length > 0) {
                const auto requested = static_cast<std::size_t>(raw_length);
                if (source.size() < requested && host_->on_log_warning) {
                    host_->on_log_warning(
                        "Win32Shim: RtlMoveMemory source shorter than "
                        "requested length");
                }
                const std::size_t copy_len = std::min(
                    {requested, source.size(), kMaxRtlMoveMemoryBytes});
                if (dest->size() < copy_len) {
                    dest->resize(copy_len, '\0');
                }
                const std::string tmp(source.substr(0, copy_len));
                dest->replace(0, copy_len, tmp);
            }
            return make_result(0, true);
        }
        if (func == "MultiByteToWideChar") {
            const std::string_view source = text_arg(args, 2);
            const std::int64_t source_length = arg_int(args, 3);
            const bool null_terminated = source_length < 0;
            std::string_view slice = source;
            if (!null_terminated) {
                const auto limit = static_cast<std::size_t>(source_length);
                if (slice.size() > limit) {
                    slice = slice.substr(0, limit);
                }
            }
            if (!null_terminated && source_length == 0) {
                return make_result(0, true);
            }
            std::vector<std::uint16_t> units = utf8_to_utf16_units(slice);
            if (null_terminated) {
                units.push_back(0);
            }
            std::string* dest = buffer_arg(args, 4);
            const std::int64_t dest_capacity = arg_int(args, 5);
            const auto needed = units.size();
            if (dest == nullptr || dest_capacity <= 0) {
                return make_result(static_cast<std::int64_t>(needed), true);
            }
            if (static_cast<std::size_t>(dest_capacity) < needed) {
                return make_result(0, true);
            }
            dest->assign(needed * 2, '\0');
            for (std::size_t i = 0; i < needed; ++i) {
                write_le16(dest, i * 2, units[i]);
            }
            return make_result(static_cast<std::int64_t>(needed), true);
        }
        if (func == "WideCharToMultiByte") {
            const std::string_view source = text_arg(args, 2);
            const std::int64_t source_length = arg_int(args, 3);
            const bool null_terminated = source_length < 0;
            std::vector<std::uint16_t> units;
            const std::size_t available = source.size() / 2;
            if (!null_terminated) {
                const auto limit = static_cast<std::size_t>(source_length);
                if (limit == 0) {
                    return make_result(0, true);
                }
                const std::size_t count = std::min(limit, available);
                units.reserve(count);
                for (std::size_t i = 0; i < count; ++i) {
                    units.push_back(static_cast<std::uint16_t>(
                        static_cast<std::uint8_t>(source[i * 2]) |
                        (static_cast<std::uint16_t>(
                             static_cast<std::uint8_t>(source[i * 2 + 1]))
                         << 8)));
                }
            } else {
                for (std::size_t i = 0; i < available; ++i) {
                    const std::uint16_t unit = static_cast<std::uint16_t>(
                        static_cast<std::uint8_t>(source[i * 2]) |
                        (static_cast<std::uint16_t>(
                             static_cast<std::uint8_t>(source[i * 2 + 1]))
                         << 8));
                    if (unit == 0) {
                        break;
                    }
                    units.push_back(unit);
                }
            }
            std::string encoded = utf16_units_to_utf8(units);
            if (null_terminated) {
                encoded.push_back('\0');
            }
            std::string* dest = buffer_arg(args, 4);
            const std::int64_t dest_capacity = arg_int(args, 5);
            const auto needed = encoded.size();
            if (dest == nullptr || dest_capacity <= 0) {
                return make_result(static_cast<std::int64_t>(needed), true);
            }
            if (static_cast<std::size_t>(dest_capacity) < needed) {
                return make_result(0, true);
            }
            dest->assign(encoded);
            return make_result(static_cast<std::int64_t>(needed), true);
        }
        if (func == "GetCurrentThreadId" || func == "GetCurrentProcessId") {
            return make_result(1, true);
        }
        if (func == "GetCurrentProcess") {
            // Windows pseudo-handle for the current process is (HANDLE)-1.
            return make_result(-1, true);
        }
        if (func == "SetPriorityClass") {
            return make_result(1, true);
        }
        if (func == "GetUserDefaultLangID" ||
            func == "GetSystemDefaultLangID" ||
            func == "GetUserDefaultUILanguage" ||
            func == "GetSystemDefaultUILanguage") {
            return make_result(kDefaultLangId, true);
        }
        if (func == "GetUserDefaultLCID" ||
            func == "GetSystemDefaultLCID") {
            return make_result(kDefaultLangId, true);
        }
        if (func == "GetModuleHandle") {
            return make_result(0x00010002, true);
        }
        if (func == "LoadLibrary") {
            return make_result(0x00010003, true);
        }
        if (func == "AllocConsole") {
            return make_result(1, true);
        }
        if (func == "CreateConsoleScreenBuffer") {
            return make_result(0x00010010, true);
        }
        if (func == "SetConsoleActiveScreenBuffer") {
            return make_result(1, true);
        }
        if (func == "WriteConsole") {
            return make_result(1, true);
        }
        if (func == "ReadConsole") {
            return make_result(0, true);
        }
        if (func == "GetSystemPowerStatus") {
            std::string* out_status = buffer_arg(args, 0);
            if (out_status != nullptr) {
                const std::size_t target_len = out_status->empty() ? 12U : out_status->size();
                out_status->assign(target_len, '\0');
                if (target_len >= 1) (*out_status)[0] = 1;                    // ACLineStatus: online
                if (target_len >= 2) (*out_status)[1] = static_cast<char>(128);  // BatteryFlag: no battery
                if (target_len >= 3) (*out_status)[2] = 100;                  // BatteryLifePercent: 100%
            }
            return make_result(1, true);
        }
        if (func == "FormatMessage") {
            return make_result(0, true);
        }
        if (func == "WriteProfileString") {
            return make_result(1, true);
        }
    } else if (dll == "gdi32") {
        if (func == "AddFontResource") {
            const std::string path(text_arg(args, 0));
            if (host_->on_add_font) {
                (void)host_->on_add_font(path);
            }
            return make_result(1, true);
        }
        if (func == "RemoveFontResource") {
            const std::string path(text_arg(args, 0));
            if (host_->on_remove_font) {
                host_->on_remove_font(path);
            }
            return make_result(1, true);
        }
        if (func == "CreateCompatibleDC") {
            return make_result(0x00020002, true);
        }
        if (func == "CreateCompatibleBitmap") {
            return make_result(0x00020003, true);
        }
        if (func == "SelectObject") {
            return make_result(0x00020004, true);
        }
        if (func == "BitBlt" || func == "GetDIBits") {
            return make_result(0, true);
        }
        if (func == "DeleteObject" || func == "DeleteDC") {
            return make_result(1, true);
        }
    } else if (dll == "winmm") {
        if (func == "timeGetTime") {
            const std::uint64_t value =
                host_->uptime_ms ? host_->uptime_ms() : 0;
            return make_result(static_cast<std::int64_t>(value), true);
        }
        if (func == "mciSendString" || func == "waveOutClose") {
            return make_result(0, true);
        }
    } else if (dll == "shell32") {
        if (func == "SHGetFolderPath") {
            std::string* buffer = buffer_arg(args, 4);
            if (buffer != nullptr) {
                if (is_wide_call) {
                    std::vector<std::uint16_t> units =
                        utf8_to_utf16_units(host_->save_directory);
                    units.push_back(0);
                    buffer->assign(units.size() * 2, '\0');
                    for (std::size_t i = 0; i < units.size(); ++i) {
                        write_le16(buffer, i * 2, units[i]);
                    }
                } else {
                    buffer->assign(host_->save_directory);
                    buffer->push_back('\0');
                }
            }
            return make_result(0, true);
        }
        if (func == "SHGetKnownFolderPath") {
            std::string* out_ptr = buffer_arg(args, 3);
            if (out_ptr == nullptr) {
                return make_result(kHResultInvalidArg, true);
            }
            if (out_ptr->size() >= 8) {
                std::fill(out_ptr->begin(), out_ptr->begin() + 8, '\0');
            } else if (out_ptr->size() >= 4) {
                std::fill(out_ptr->begin(), out_ptr->begin() + 4, '\0');
            }
            if (host_->save_directory.empty()) {
                return make_result(kHResultFail, true);
            }
            std::vector<std::uint16_t> units =
                utf8_to_utf16_units(host_->save_directory);
            units.push_back(0);
            std::string wide_bytes(units.size() * 2, '\0');
            for (std::size_t i = 0; i < units.size(); ++i) {
                write_le16(&wide_bytes, i * 2, units[i]);
            }
            const std::uint32_t stride = std::max<std::uint32_t>(
                4u, (static_cast<std::uint32_t>(wide_bytes.size()) + 3u) & ~3u);
            if (synthetic_allocs_.size() >= kMaxSyntheticAllocs) {
                synthetic_allocs_.erase(synthetic_allocs_.begin());
            }
            if (next_synthetic_alloc_ < kSyntheticAllocBase ||
                stride >= kSyntheticAllocLimit ||
                next_synthetic_alloc_ > kSyntheticAllocLimit - stride) {
                synthetic_allocs_.clear();
                next_synthetic_alloc_ = kSyntheticAllocBase;
            }
            const std::uint32_t handle = next_synthetic_alloc_;
            next_synthetic_alloc_ += stride;
            synthetic_allocs_.push_back(SyntheticAlloc{handle, std::move(wide_bytes)});
            write_le32(out_ptr, 0, handle);
            return make_result(0, true);
        }
    } else if (dll == "ole32") {
        if (func == "CoTaskMemFree") {
            const std::int64_t addr = arg_int(args, 0);
            if (addr > 0 && addr <= 0xFFFFFFFFLL) {
                const auto handle = static_cast<std::uint32_t>(addr);
                synthetic_allocs_.erase(
                    std::remove_if(synthetic_allocs_.begin(),
                                   synthetic_allocs_.end(),
                                   [handle](const SyntheticAlloc& a) {
                                       return a.base == handle;
                                   }),
                    synthetic_allocs_.end());
            }
            return make_result(0, true);
        }
    } else if (dll == "advapi32") {
        if (func == "RegOpenKey" || func == "RegOpenKeyEx") {
            const std::size_t handle_index = (func == "RegOpenKey") ? 2 : 4;
            std::string* out_handle = buffer_arg(args, handle_index);
            if (out_handle != nullptr) {
                write_le32(out_handle, 0,
                           static_cast<std::uint32_t>(kSyntheticRegistryHandle));
            }
            return make_result(kErrorSuccess, true);
        }
        if (func == "RegQueryValueEx") {
            // The synthetic in-memory registry holds no values so scripts
            // take their existing fallback paths instead of crashing.
            return make_result(kErrorFileNotFound, true);
        }
        if (func == "RegCloseKey") {
            return make_result(kErrorSuccess, true);
        }
        if (func == "GetUserName") {
            static constexpr const char kUser[] = "Player";
            std::string* out_buf = buffer_arg(args, 0);
            std::string* out_len = buffer_arg(args, 1);
            std::uint32_t cap = 0;
            if (out_len != nullptr && out_len->size() >= 4) {
                cap = static_cast<std::uint32_t>(static_cast<std::uint8_t>((*out_len)[0])) |
                      (static_cast<std::uint32_t>(static_cast<std::uint8_t>((*out_len)[1])) << 8) |
                      (static_cast<std::uint32_t>(static_cast<std::uint8_t>((*out_len)[2])) << 16) |
                      (static_cast<std::uint32_t>(static_cast<std::uint8_t>((*out_len)[3])) << 24);
            }
            const std::uint32_t needed = static_cast<std::uint32_t>(sizeof(kUser));  // includes NUL
            if (out_len != nullptr) {
                write_le32(out_len, 0, needed);
            }
            if (out_buf == nullptr || (cap > 0 && cap < needed)) {
                return make_result(0, true);
            }
            if (is_wide_call) {
                std::vector<std::uint16_t> units = utf8_to_utf16_units(kUser);
                units.push_back(0);
                out_buf->assign(units.size() * 2, '\0');
                for (std::size_t i = 0; i < units.size(); ++i) {
                    write_le16(out_buf, i * 2, units[i]);
                }
            } else {
                out_buf->assign(kUser, sizeof(kUser));
            }
            return make_result(1, true);
        }
    } else if (dll == "msvcrt") {
        if (func == "_read" || func == "_write") {
            return make_result(0, true);
        }
    }

    const std::string key = dll + "!" + func;
    if (warned_keys_.insert(key).second && host_->on_log_warning) {
        host_->on_log_warning("Win32Shim: unsupported call " + key);
    }
    return make_result(0, false);
}

}  // namespace pocketxp::compat
