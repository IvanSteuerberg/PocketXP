// SPDX-License-Identifier: MIT
#pragma once

#include <string_view>

namespace pocketxp::compat {

// Must remain byte-for-byte identical to runtime/scripts/rgss1_preload.rb
// (verified by tests/unit/test_compat.cpp).
inline constexpr std::string_view kRgss1PreloadScript = R"PXP_PRELOAD(# SPDX-License-Identifier: MIT
# PocketXP RGSS1 compatibility preload script for CRuby 3.1+.
# Loaded before Scripts.rxdata; every definition is guarded so loading this
# file more than once is safe and user-defined RPG classes are preserved.

MKXP = true unless defined?(MKXP)
MiniFFI = Win32API if defined?(Win32API) && !defined?(MiniFFI)

# --- Removed class/module predicates ---------------------------------------
if File.respond_to?(:exist?) && !File.respond_to?(:exists?)
  File.singleton_class.send(:alias_method, :exists?, :exist?)
end
if Dir.respond_to?(:exist?) && !Dir.respond_to?(:exists?)
  Dir.singleton_class.send(:alias_method, :exists?, :exist?)
end

# --- Removed top-level constants -------------------------------------------
Fixnum = Integer unless defined?(Fixnum)
Bignum = Integer unless defined?(Bignum)
TRUE = true unless defined?(TRUE)
FALSE = false unless defined?(FALSE)
NIL = nil unless defined?(NIL)
Config = RbConfig if defined?(RbConfig) && !defined?(Config)

# --- Removed core methods ---------------------------------------------------
class String
  unless method_defined?(:each)
    alias_method :each, :each_line
  end
  unless method_defined?(:to_a)
    def to_a
      lines
    end
  end
end

class Array
  unless method_defined?(:nitems)
    def nitems
      count { |item| !item.nil? }
    end
  end
end

module Kernel
  unless method_defined?(:id)
    def id
      object_id
    end
  end
end

class Object
  unless method_defined?(:type)
    def type
      self.class
    end
  end
end

# --- Baseline RPG data classes ---------------------------------------------
module RPG
end unless defined?(RPG)

unless defined?(RPG::Map)
  class RPG::Map
    attr_accessor :display_name, :tileset_id, :width, :height,
                  :autoplay_bgm, :bgm, :autoplay_bgs, :bgs,
                  :encounter_list, :encounter_step, :data, :events
  end
end

unless defined?(RPG::MapInfo)
  class RPG::MapInfo
    attr_accessor :name, :parent_id, :order, :expanded,
                  :scroll_x, :scroll_y
  end
end

unless defined?(RPG::Event)
  class RPG::Event
    attr_accessor :id, :name, :x, :y, :pages
  end
end

unless defined?(RPG::Event::Page)
  class RPG::Event::Page
    attr_accessor :condition, :graphic, :direction_fix, :through,
                  :always_on_top, :walk_anime, :step_anime, :turn_ahead,
                  :move_type, :move_speed, :move_frequency, :move_route,
                  :trigger, :list
  end
end

unless defined?(RPG::Event::Page::Condition)
  class RPG::Event::Page::Condition
    attr_accessor :switch1_valid, :switch2_valid, :variable_valid,
                  :self_switch_valid, :switch1_id, :switch2_id,
                  :variable_id, :variable_value, :self_switch_ch
  end
end

unless defined?(RPG::Event::Page::Graphic)
  class RPG::Event::Page::Graphic
    attr_accessor :tile_id, :character_name, :character_hue,
                  :direction, :pattern, :opacity, :blend_type
  end
end

unless defined?(RPG::EventCommand)
  class RPG::EventCommand
    attr_accessor :code, :indent, :parameters
  end
end

unless defined?(RPG::MoveRoute)
  class RPG::MoveRoute
    attr_accessor :repeat, :skippable, :list
  end
end

unless defined?(RPG::MoveCommand)
  class RPG::MoveCommand
    attr_accessor :code, :parameters
  end
end

unless defined?(RPG::Tileset)
  class RPG::Tileset
    attr_accessor :id, :name, :tileset_name, :autotile_names,
                  :panorama_name, :panorama_hue, :fog_name, :fog_hue,
                  :fog_opacity, :fog_blend_type, :fog_zoom,
                  :battleback_name, :passages, :priorities, :terrain_tags
  end
end

unless defined?(RPG::CommonEvent)
  class RPG::CommonEvent
    attr_accessor :id, :name, :trigger, :switch_id, :list
  end
end

unless defined?(RPG::AudioFile)
  class RPG::AudioFile
    attr_accessor :name, :volume, :pitch
  end
end

unless defined?(RPG::System)
  class RPG::System
    attr_accessor :magic_number, :party_members, :elements,
                  :switches, :variables, :windowskin_name,
                  :title_name, :gameover_name, :battle_transition,
                  :terms, :title_bgm, :battle_bgm, :battle_end_me,
                  :gameover_me, :sounds, :start_map_id, :start_x,
                  :start_y, :test_battlers, :test_troop_id,
                  :start_party_members, :start_gold, :start_items,
                  :start_weapons, :start_armors
  end
end

unless defined?(RPG::Animation)
  class RPG::Animation
    attr_accessor :id, :name, :animation_name, :animation_hue,
                  :position, :frame_max, :frames, :timings
  end
end

unless defined?(RPG::Actor)
  class RPG::Actor
    attr_accessor :id, :name, :class_id, :initial_level, :final_level,
                  :exp_basis, :exp_inflation, :character_name,
                  :character_hue, :battler_name, :battler_hue,
                  :parameters, :weapon_id, :armor1_id, :armor2_id,
                  :armor3_id, :armor4_id, :weapon_fix, :armor1_fix,
                  :armor2_fix, :armor3_fix, :armor4_fix
  end
end

unless defined?(RPG::Class)
  class RPG::Class
    attr_accessor :id, :name, :position, :weapon_set, :armor_set,
                  :element_ranks, :state_ranks, :learnings
  end
end

unless defined?(RPG::Skill)
  class RPG::Skill
    attr_accessor :id, :name, :icon_name, :description,
                  :scope, :occasion, :animation1_id, :animation2_id,
                  :menu_sound, :common_event_id, :sp_cost, :power,
                  :atk_f, :eva_f, :str_f, :dex_f, :agi_f, :int_f,
                  :hit, :pdef_f, :mdef_f, :variance, :element_set,
                  :plus_state_set, :minus_state_set
  end
end

unless defined?(RPG::Item)
  class RPG::Item
    attr_accessor :id, :name, :icon_name, :description, :scope,
                  :occasion, :animation1_id, :animation2_id,
                  :menu_sound, :common_event_id, :price,
                  :consumable, :element_set, :plus_state_set,
                  :minus_state_set, :max_num, :parameter_type,
                  :parameter_points, :recover_rate, :hit, :pdef_f,
                  :mdef_f, :variance
  end
end

unless defined?(RPG::Weapon)
  class RPG::Weapon
    attr_accessor :id, :name, :icon_name, :description,
                  :animation1_id, :animation2_id, :price,
                  :element_set, :plus_state_set, :minus_state_set,
                  :atk, :pdef, :mdef, :str_plus, :dex_plus, :agi_plus,
                  :int_plus
  end
end

unless defined?(RPG::Armor)
  class RPG::Armor
    attr_accessor :id, :name, :icon_name, :description, :kind,
                  :auto_state_id, :price, :pdef, :mdef, :eva,
                  :str_plus, :dex_plus, :agi_plus, :int_plus,
                  :guard_element_set, :plus_state_set,
                  :minus_state_set
  end
end

unless defined?(RPG::Enemy)
  class RPG::Enemy
    attr_accessor :id, :name, :battler_name, :battler_hue,
                  :maxhp, :maxsp, :atk, :dex, :agi, :int, :eva,
                  :animation1_id, :animation2_id, :element_rates,
                  :exp, :gold, :drop_item_id, :drop_item_kind,
                  :treasure_prob, :hit_ratio
  end
end

unless defined?(RPG::Troop)
  class RPG::Troop
    attr_accessor :id, :name, :members, :pages
  end
end

unless defined?(RPG::State)
  class RPG::State
    attr_accessor :id, :name, :animation_id, :restriction,
                  :nonresistance, :zero_hp, :cant_get_exp, :cant_evade,
                  :slip_damage, :rating, :hit_rate, :mp_cost_rate,
                  :maxhp_rate, :maxsp_rate, :str_rate, :dex_rate,
                  :agi_rate, :int_rate, :atk_rate, :pdef_rate,
                  :mdef_rate, :eva, :battle_message_id,
                  :battle_message_type, :battle_message
  end
end
)PXP_PRELOAD";

}  // namespace pocketxp::compat
