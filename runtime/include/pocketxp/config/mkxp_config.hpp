// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pocketxp::config {

struct JsonValue {
    enum class Type : std::uint8_t {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool bool_value = false;
    double number_value = 0.0;
    std::string string_value;
    std::vector<JsonValue> array_value;
    std::map<std::string, JsonValue> object_value;

    bool is_null() const noexcept { return type == Type::Null; }
    bool is_bool() const noexcept { return type == Type::Bool; }
    bool is_number() const noexcept { return type == Type::Number; }
    bool is_string() const noexcept { return type == Type::String; }
    bool is_array() const noexcept { return type == Type::Array; }
    bool is_object() const noexcept { return type == Type::Object; }
};

struct MkxpConfig {
    int rgss_version = 1;
    std::string game_folder = ".";
    std::vector<std::string> rtp;
    std::vector<std::string> preload_script;
    bool fixed_aspect_ratio = true;
    bool smooth_scaling = false;
    bool frame_skip = false;
    bool any_alt_toggle_fs = false;
    std::map<std::string, std::string> binding_names;
    std::string window_title;
    int def_screen_w = 640;
    int def_screen_h = 480;
    bool solid_fonts = false;
    bool sub_image_fix = false;
    std::string midi_sound_font;
    int se_cache_count = 16;
    // Full top-level key/value map preserved for System::CONFIG.
    std::map<std::string, JsonValue> raw_config;
};

struct GameIni {
    std::string title;
    std::string scripts;
    std::string library;
    std::array<std::string, 3> rtp{};
};

// Parses JSON supporting // line comments and /* */ block comments (mkxp.json style).
bool parse_json(std::string_view input, JsonValue& out, std::string* out_error = nullptr);

bool parse_mkxp_json(std::string_view json_text,
                     MkxpConfig& out,
                     std::string* out_error = nullptr);
bool load_mkxp_json_file(const std::string& path,
                         MkxpConfig& out,
                         std::string* out_error = nullptr);

bool parse_game_ini(std::string_view ini_text,
                    GameIni& out,
                    std::string* out_error = nullptr);
bool load_game_ini_file(const std::string& path,
                        GameIni& out,
                        std::string* out_error = nullptr);

}  // namespace pocketxp::config
