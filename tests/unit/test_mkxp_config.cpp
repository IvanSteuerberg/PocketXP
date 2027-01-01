// SPDX-License-Identifier: MIT
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

#include "pocketxp/config/mkxp_config.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s (%s)\n", message, expr);
        ++g_failures;
    }
}

struct TempFileGuard {
    std::string path;
    ~TempFileGuard() {
        if (!path.empty()) {
            std::remove(path.c_str());
        }
    }
};

void test_json_parser() {
    using pocketxp::config::JsonValue;
    using pocketxp::config::parse_json;

    const char* sample =
        "\xEF\xBB\xBF"
        "// leading comment\n"
        "{\n"
        "  /* block\n"
        "     comment */ \"url\": \"http://example.invalid/a/*b*/\",\n"
        "  \"escaped\": \"\\\"\\\\\\/\\b\\f\\n\\r\\t\\u0041\\u00E9\\uD83D\\uDE00\",\n"
        "  \"nums\": [0, -0, 42, -123, 3.14, 1.5e-2, 2E+3,],\n"
        "  \"bools\": [true, false, null],\n"
        "} // trailing comment without newline";

    JsonValue root;
    std::string err;
    check(parse_json(sample, root, &err), err.c_str(), "Valid JSON with BOM/comments");
    check(root.is_object(), "root object", "JSON root type");
    check(root.object_value.at("url").string_value == "http://example.invalid/a/*b*/",
          "url verbatim", "Comment tokens inside string preserved");
    const std::string expected_escaped =
        std::string("\"\\/\b\f\n\r\tA") + "\xC3\xA9" + "\xF0\x9F\x98\x80";
    check(root.object_value.at("escaped").string_value == expected_escaped,
          "escaped string", "JSON escapes and surrogate pair UTF-8");

    const auto& nums = root.object_value.at("nums").array_value;
    check(nums.size() == 7 &&
              nums[0].number_value == 0.0 &&
              nums[1].number_value == 0.0 &&
              nums[2].number_value == 42.0 &&
              nums[3].number_value == -123.0 &&
              std::fabs(nums[4].number_value - 3.14) < 1e-12 &&
              std::fabs(nums[5].number_value - 0.015) < 1e-12 &&
              nums[6].number_value == 2000.0,
          "numbers", "JSON number parsing");

    const auto& bools = root.object_value.at("bools").array_value;
    check(bools.size() == 3 && bools[0].is_bool() && bools[0].bool_value &&
              bools[1].is_bool() && !bools[1].bool_value && bools[2].is_null(),
          "bools/null", "JSON literals");

    // UTF-8 BOM + comments + trailing commas in objects/arrays with CRLF.
    JsonValue bom_root;
    check(parse_json("\xEF\xBB\xBF{/* block */ \"a\": [1, 2, ], // line\r\n \"b\": {\"c\": true,},\r\n}",
                     bom_root, &err),
          err.c_str(), "BOM/comments/trailing commas");
    check(bom_root.is_object() && bom_root.object_value.at("a").array_value.size() == 2 &&
              bom_root.object_value.at("b").object_value.at("c").bool_value,
          "BOM parsed values", "BOM JSON values");

    // Negative cases.
    JsonValue out;
    check(!parse_json("", out, &err), "empty", "Reject empty JSON");
    check(!parse_json("/* unterminated", out, &err), "unterminated comment", "Reject comment");
    check(!parse_json("// comment only", out, &err), "comment-only", "Reject comment-only JSON");
    check(!parse_json("/* block */", out, &err), "block-only", "Reject block-only JSON");
    check(!parse_json("\"abc", out, &err), "unterminated string", "Reject string");
    check(!parse_json("\"line\nbreak\"", out, &err), "control char", "Reject raw newline");
    check(!parse_json("\"\\x20\"", out, &err), "bad escape", "Reject \\x escape");
    check(!parse_json("\"\\u12G4\"", out, &err), "bad unicode hex", "Reject bad \\u digits");
    check(!parse_json("\"\\uD83D\"", out, &err), "lone high surrogate", "Reject lone surrogate");
    check(!parse_json("\"\\uDE00\"", out, &err), "lone low surrogate", "Reject lone surrogate");
    check(!parse_json("[1,,2]", out, &err), "double comma", "Reject double comma");
    check(!parse_json("[,1]", out, &err), "leading comma", "Reject leading comma");
    check(!parse_json("{\"a\": 1,,}", out, &err), "double comma obj", "Reject double comma obj");
    check(!parse_json("{\"a\" 1}", out, &err), "missing colon", "Reject missing colon");
    check(!parse_json("{\"a\": }", out, &err), "missing value", "Reject missing value");
    check(!parse_json("{\"a\": 1", out, &err), "unterminated object", "Reject unterminated object");
    check(!parse_json("[1, 2", out, &err), "unterminated array", "Reject unterminated array");
    check(!parse_json("[1 2]", out, &err), "missing comma", "Reject missing comma");
    check(!parse_json("{1: 2}", out, &err), "non-string key", "Reject non-string key");
    check(!parse_json("tru", out, &err), "bad true literal", "Reject truncated true");
    check(!parse_json("nul", out, &err), "bad null literal", "Reject truncated null");
    check(!parse_json("-", out, &err), "lone minus", "Reject lone minus");
    check(!parse_json("1.", out, &err), "bad fraction", "Reject 1.");
    check(!parse_json("1e", out, &err), "bad exponent", "Reject 1e");
    check(!parse_json("01", out, &err), "leading zero", "Reject leading zero");
    check(!parse_json("{} trailing", out, &err), "trailing garbage", "Reject trailing content");

    std::string deep(80, '[');
    deep.append(80, ']');
    check(!parse_json(deep, out, &err), "max depth", "Reject deeply nested JSON");
}

void test_mkxp_json() {
    using pocketxp::config::MkxpConfig;
    using pocketxp::config::parse_mkxp_json;
    using pocketxp::config::load_mkxp_json_file;

    // Empty object keeps defaults.
    MkxpConfig defaults;
    std::string err;
    check(parse_mkxp_json("{}", defaults, &err), err.c_str(), "Empty mkxp.json");
    check(defaults.rgss_version == 1 && defaults.game_folder == "." &&
              defaults.def_screen_w == 640 && defaults.def_screen_h == 480 &&
              defaults.fixed_aspect_ratio && defaults.se_cache_count == 16 &&
              defaults.raw_config.empty(),
          "defaults", "Default MkxpConfig values");

    const char* config_json = R"({
        // Synthetic mkxp.json fixture
        "rgssVersion": 1,
        "gameFolder": "GameData",
        "RTP": ["BaseAssets", "AudioPack"],
        "preloadScript": ["compat/ruby18_shim.rb", "compat/patch.rb"],
        "fixedAspectRatio": false,
        "smoothScaling": true,
        "frameSkip": true,
        "anyAltToggleFS": true,
        "bindingNames": {
            "a": "Shift",
            "b": "Escape",
            "c": "Confirm"
        },
        "windowTitle": "Synthetic Sample App",
        "defScreenW": 512,
        "defScreenH": 384,
        "solidFonts": true,
        "subImageFix": true,
        "midiSoundFont": "soundfont.sf2",
        "SECacheCount": 18,
        /* Unknown custom option preserved in raw_config */
        "customFlag": true,
        "customNested": { "level": 3 }
    })";

    MkxpConfig cfg;
    check(parse_mkxp_json(config_json, cfg, &err), err.c_str(), "Full synthetic mkxp.json");
    check(cfg.rgss_version == 1, "rgssVersion", "rgssVersion");
    check(cfg.game_folder == "GameData", "gameFolder", "gameFolder");
    check(cfg.rtp.size() == 2 && cfg.rtp[0] == "BaseAssets" && cfg.rtp[1] == "AudioPack",
          "RTP", "RTP array");
    check(cfg.preload_script.size() == 2 && cfg.preload_script[0] == "compat/ruby18_shim.rb" &&
              cfg.preload_script[1] == "compat/patch.rb",
          "preloadScript", "preloadScript array");
    check(!cfg.fixed_aspect_ratio && cfg.smooth_scaling && cfg.frame_skip && cfg.any_alt_toggle_fs,
          "bool flags", "mkxp bool flags");
    check(cfg.binding_names.size() == 3 && cfg.binding_names.at("c") == "Confirm",
          "bindingNames", "bindingNames map");
    check(cfg.window_title == "Synthetic Sample App", "windowTitle", "windowTitle");
    check(cfg.def_screen_w == 512 && cfg.def_screen_h == 384, "screen dims", "defScreenW/H");
    check(cfg.solid_fonts && cfg.sub_image_fix, "font/subimage flags", "solidFonts/subImageFix");
    check(cfg.midi_sound_font == "soundfont.sf2", "midiSoundFont", "midiSoundFont");
    check(cfg.se_cache_count == 18, "SECacheCount", "SECacheCount");
    check(cfg.raw_config.count("customFlag") == 1 && cfg.raw_config.at("customFlag").bool_value &&
              cfg.raw_config.count("customNested") == 1 &&
              cfg.raw_config.at("customNested").object_value.at("level").number_value == 3.0,
          "raw_config", "raw_config preserves unknown keys");

    // Validation failures do not mutate output.
    MkxpConfig sentinel = cfg;
    check(!parse_mkxp_json("[]", sentinel, &err), "root array", "Reject non-object root");
    check(!parse_mkxp_json("{\"rgssVersion\": \"1\"}", sentinel, &err),
          "rgssVersion string", "Reject bad rgssVersion type");
    check(!parse_mkxp_json("{\"rgssVersion\": 1.5}", sentinel, &err),
          "rgssVersion float", "Reject non-integer rgssVersion");
    check(!parse_mkxp_json("{\"rgssVersion\": 9}", sentinel, &err),
          "rgssVersion range", "Reject out-of-range rgssVersion");
    check(!parse_mkxp_json("{\"RTP\": [123]}", sentinel, &err),
          "RTP element int", "Reject non-string RTP element");
    check(!parse_mkxp_json("{\"bindingNames\": {\"a\": 1}}", sentinel, &err),
          "bindingNames val", "Reject non-string binding name");
    check(!parse_mkxp_json("{\"defScreenW\": 0}", sentinel, &err),
          "defScreenW zero", "Reject zero width");
    check(!parse_mkxp_json("{\"SECacheCount\": -1}", sentinel, &err),
          "SECacheCount negative", "Reject negative cache count");
    check(sentinel.window_title == "Synthetic Sample App" && sentinel.def_screen_w == 512,
          "sentinel untouched", "parse_mkxp_json failure safety");

    // File loading round-trip.
    TempFileGuard tmp{"pocketxp_test_mkxp.json"};
    {
        std::ofstream ofs(tmp.path, std::ios::out | std::ios::binary | std::ios::trunc);
        ofs << config_json;
    }
    MkxpConfig from_file;
    check(load_mkxp_json_file(tmp.path, from_file, &err), err.c_str(), "load_mkxp_json_file");
    check(from_file.window_title == "Synthetic Sample App" && from_file.se_cache_count == 18,
          "file contents", "load_mkxp_json_file values");
    check(!load_mkxp_json_file("nonexistent_pocketxp_config_12345.json", from_file, &err),
          "missing file", "load_mkxp_json_file missing");
}

void test_game_ini() {
    using pocketxp::config::GameIni;
    using pocketxp::config::load_game_ini_file;
    using pocketxp::config::parse_game_ini;

    const char* ini_text =
        "\xEF\xBB\xBF"
        "; synthetic Game.ini\r\n"
        "# alternate comment\n"
        "[game]\r\n"
        "Title = Synthetic Demo Title  \r\n"
        "Scripts = Data\\Scripts.dat\r"
        "library = RuntimeLib.dll\n"
        "RTP1 = CorePack\n"
        "rtp2 = ExtraPack\n"
        "RTP3 = \n"
        "[OtherSection]\n"
        "Title = Ignored Title\n";

    GameIni ini;
    std::string err;
    check(parse_game_ini(ini_text, ini, &err), err.c_str(), "parse_game_ini");
    check(ini.title == "Synthetic Demo Title", "Title", "GameIni title trimmed");
    check(ini.scripts == "Data\\Scripts.dat", "Scripts", "GameIni scripts");
    check(ini.library == "RuntimeLib.dll", "Library", "GameIni library");
    check(ini.rtp[0] == "CorePack" && ini.rtp[1] == "ExtraPack" && ini.rtp[2].empty(),
          "RTP1..3", "GameIni RTP slots");

    // Pure CRLF Game.ini with UTF-8 BOM parses identically.
    GameIni crlf_ini;
    check(parse_game_ini("\xEF\xBB\xBF[Game]\r\nTitle = CRLF Demo\r\nScripts = Data\\Scripts.dat\r\nRTP1 = PackA\r\n",
                         crlf_ini, &err),
          err.c_str(), "parse_game_ini CRLF");
    check(crlf_ini.title == "CRLF Demo" && crlf_ini.scripts == "Data\\Scripts.dat" &&
              crlf_ini.library.empty() && crlf_ini.rtp[0] == "PackA",
          "CRLF values", "GameIni CRLF values");

    GameIni sentinel = ini;
    check(!parse_game_ini("[Game\nTitle=Oops\n", sentinel, &err),
          "malformed section", "Reject malformed section");
    check(!parse_game_ini("[Game]\nNoEqualsHere\n", sentinel, &err),
          "malformed line", "Reject line without '='");
    check(sentinel.title == "Synthetic Demo Title",
          "sentinel untouched", "parse_game_ini failure safety");

    TempFileGuard tmp{"pocketxp_test_game.ini"};
    {
        std::ofstream ofs(tmp.path, std::ios::out | std::ios::binary | std::ios::trunc);
        ofs << ini_text;
    }
    GameIni from_file;
    check(load_game_ini_file(tmp.path, from_file, &err), err.c_str(), "load_game_ini_file");
    check(from_file.title == "Synthetic Demo Title" && from_file.rtp[1] == "ExtraPack",
          "file contents", "load_game_ini_file values");
    check(!load_game_ini_file("nonexistent_pocketxp_12345.ini", from_file, &err),
          "missing file", "load_game_ini_file missing");
}

}  // namespace

int main() {
    test_json_parser();
    test_mkxp_json();
    test_game_ini();

    if (g_failures > 0) {
        std::fprintf(stderr, "Config tests failed with %d error(s).\n", g_failures);
        return 1;
    }

    std::printf("PASS: JSON, mkxp.json, and Game.ini config tests\n");
    return 0;
}
