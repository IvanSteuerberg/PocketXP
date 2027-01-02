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

# --- Ruby 1.8 warning noise filter ------------------------------------------
# The original RGSS1 player was a GUI application without a console, so Ruby
# 1.8 interpreter warnings were never surfaced. Large projects routinely
# redefine constants across plugin-style scripts and rely on legacy
# `if x = literal` conditionals; CRuby 3.1 reports both categories through
# Warning.warn. Filter only those legacy diagnostics while forwarding genuine
# warnings (including explicit Kernel#warn calls) to the previous handler.
module Warning
  if respond_to?(:warn) && !respond_to?(:__pxp_legacy_warn)
    class << self
      alias_method :__pxp_legacy_warn, :warn

      def warn(message, category: nil)
        text = message.to_s
        legacy_noise =
          text.include?('already initialized constant') ||
          (text.include?('previous definition of') && text.include?('was here')) ||
          (text.include?('warning: found ') && text.include?(' in conditional, should be '))
        return nil if legacy_noise
        __pxp_legacy_warn(message, category: category)
      end
    end
  end
end

# --- MKXP compatibility module ---------------------------------------------
# The embedded runtime binds MKXP as a native module and sets $MKXP = true
# before this preload runs; the guarded Ruby definitions keep standalone
# preload loads and plain CRuby hosts working with the same surface.
$MKXP = true if $MKXP.nil?
module MKXP
  unless const_defined?(:VERSION)
    VERSION = (defined?(System) && System.const_defined?(:VERSION)) ? System::VERSION : 'PocketXP'
  end

  def self.puts(*args)
    text = args.map { |arg| arg.to_s }.join("\n")
    if defined?(PocketXP) && PocketXP.respond_to?(:log)
      PocketXP.log(text)
    else
      Kernel.puts(text)
    end
    nil
  end

  def self.data_directory
    defined?(System) && System.respond_to?(:data_directory) ? System.data_directory : ''
  end

  def self.raw_key_states
    defined?(Input) && Input.respond_to?(:raw_key_states) ? Input.raw_key_states : []
  end

  def self.desensitize(path)
    original = path.to_s
    normalized = original.tr('\\', '/')
    if defined?(PocketXP::Vfs) && PocketXP::Vfs.respond_to?(:exist?) &&
       PocketXP::Vfs.exist?(normalized)
      normalized
    else
      original
    end
  end

  def self.launch(_cmd, _args = '')
    nil
  end
end unless defined?(MKXP)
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

# Ensure ENV['TEMP'] / ENV['TMP'] are populated on non-Windows hosts so legacy
# RGSS1 scripts calling Dir.chdir(ENV['TEMP']) do not raise TypeError.
if ENV['TEMP'].nil? || ENV['TEMP'].empty?
  pxp_tmp = ENV['TMP']
  pxp_tmp = ENV['TMPDIR'] if pxp_tmp.nil? || pxp_tmp.empty?
  if pxp_tmp.nil? || pxp_tmp.empty?
    pxp_tmp = if Dir.exist?('/tmp')
                '/tmp'
              elsif defined?(System) && System.respond_to?(:data_directory) &&
                    !System.data_directory.to_s.empty?
                System.data_directory.to_s
              else
                '.'
              end
  end
  ENV['TEMP'] = pxp_tmp
end
ENV['TMP'] = ENV['TEMP'] if ENV['TMP'].nil? || ENV['TMP'].empty?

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

# --- Ruby 1.8 top-level method visibility via Kernel.respond_to? -----------
# In Ruby 3.x, top-level `def foo` defines a private instance method on Object
# rather than a public Kernel module function, so `Kernel.respond_to?("foo")`
# returns false. Check Object's own private instance methods as a fallback when
# probing Kernel directly so legacy feature-detection guards do not overwrite
# native runtime methods such as Graphics.snap_to_bitmap.
class << Kernel
  unless method_defined?(:__pxp_orig_respond_to?)
    alias_method :__pxp_orig_respond_to?, :respond_to?

    def respond_to?(name, include_all = false)
      return true if __pxp_orig_respond_to?(name, include_all)
      return false if name.nil?
      sym = name.respond_to?(:to_sym) ? name.to_sym : nil
      sym ? Object.private_instance_methods(false).include?(sym) : false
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

# --- Ruby 1.8 byte-oriented stream reads -----------------------------------
# RGSS1 ran on Ruby 1.8, where IO#getc and IO#readchar returned a byte as an
# Integer (0..255) instead of a one-character String. Binary parsers written
# for RGSS1 consume the result arithmetically (for example `count = io.getc`
# followed by `count.times`), so restore the 1.8 contract for real files,
# pipes, and the StringIO buffers used by the VFS transparency shim.
begin
  require 'stringio'
rescue LoadError
end

[IO, (StringIO if defined?(StringIO))].compact.each do |klass|
  next if klass.method_defined?(:__pxp_orig_getc)
  klass.class_eval do
    alias_method :__pxp_orig_getc, :getc
    alias_method :__pxp_orig_readchar, :readchar

    def getc
      if respond_to?(:getbyte)
        getbyte
      else
        ch = __pxp_orig_getc
        ch.nil? ? nil : (ch.respond_to?(:__pxp_orig_getbyte) ? ch.__pxp_orig_getbyte(0) : ch.getbyte(0))
      end
    end

    def readchar
      byte = getc
      # Delegate EOF to the original implementation so it raises EOFError.
      __pxp_orig_readchar if byte.nil?
      byte
    end
  end
end

# Mirror modules included into IO/File (e.g., binary reader/writer mixins
# adding helpers like fgetdw/fgetw) onto StringIO so VFS-backed File.open
# streams expose the same mixin interface as real files.
if defined?(StringIO)
  class << IO
    unless method_defined?(:__pxp_orig_include)
      alias_method :__pxp_orig_include, :include

      def include(*modules)
        result = __pxp_orig_include(*modules)
        modules.each do |mod|
          next unless mod.is_a?(Module) && !StringIO.ancestors.include?(mod)
          begin
            StringIO.include(mod)
          rescue TypeError
          end
        end
        result
      end
      private :include
    end
  end
end

# --- Ruby 1.8 byte-oriented String indexing --------------------------------
# RGSS1 scripts were authored for Ruby 1.8, where `str[index]` with an
# Integer index returned a byte as an Integer. CRuby 3.x returns a
# one-character String instead, so legacy binary parsers fail on idioms such
# as `header[26].times`, byte arithmetic, bitwise flags, and numeric
# comparisons. Single-index results are wrapped in a String subclass that
# keeps the full Ruby 3 String surface for modern scripts while also
# exposing the legacy Integer operations.
module PocketXP
end unless defined?(PocketXP)

class String
  unless method_defined?(:__pxp_orig_getbyte)
    alias_method :__pxp_orig_getbyte, :getbyte
  end
end

unless defined?(PocketXP::LegacyByte)
  class PocketXP::LegacyByte < String
    def self.__pxp_wrap(value)
      return value unless value.is_a?(String)
      return value if value.is_a?(PocketXP::LegacyByte)
      new(value)
    end

    def __pxp_byte
      __pxp_orig_getbyte(0) || 0
    end

    def __pxp_int(value)
      value.is_a?(PocketXP::LegacyByte) ? value.__pxp_byte : value
    end

    def times
      return enum_for(:times) unless block_given?
      count = __pxp_byte
      index = 0
      while index < count
        yield index
        index += 1
      end
      count
    end

    def upto(limit)
      return enum_for(:upto, limit) unless block_given?
      __pxp_byte.upto(__pxp_int(limit)) { |i| yield i }
      self
    end

    def downto(limit)
      return enum_for(:downto, limit) unless block_given?
      __pxp_byte.downto(__pxp_int(limit)) { |i| yield i }
      self
    end

    def to_int
      __pxp_byte
    end

    def coerce(other)
      [other, __pxp_byte]
    end

    def +(other)
      return __pxp_byte + other if other.is_a?(Numeric)
      super
    end

    def -(other)
      __pxp_byte - __pxp_int(other)
    end

    def *(other)
      __pxp_byte * __pxp_int(other)
    end

    def /(other)
      __pxp_byte / __pxp_int(other)
    end

    def %(other)
      __pxp_byte % __pxp_int(other)
    end

    def **(other)
      __pxp_byte ** __pxp_int(other)
    end

    def &(other)
      __pxp_byte & __pxp_int(other)
    end

    def |(other)
      __pxp_byte | __pxp_int(other)
    end

    def ^(other)
      __pxp_byte ^ __pxp_int(other)
    end

    def <<(other)
      if other.is_a?(Numeric) || other.is_a?(PocketXP::LegacyByte)
        return __pxp_byte << __pxp_int(other)
      end
      super
    end

    def >>(other)
      __pxp_byte >> __pxp_int(other)
    end

    def ~
      ~__pxp_byte
    end

    def -@
      -__pxp_byte
    end

    def ==(other)
      return __pxp_byte == other if other.is_a?(Numeric)
      super
    end

    def !=(other)
      !(self == other)
    end

    def <=>(other)
      return __pxp_byte <=> other if other.is_a?(Numeric)
      super
    end

    def <(other)
      return __pxp_byte < other if other.is_a?(Numeric)
      super
    end

    def <=(other)
      return __pxp_byte <= other if other.is_a?(Numeric)
      super
    end

    def >(other)
      return __pxp_byte > other if other.is_a?(Numeric)
      super
    end

    def >=(other)
      return __pxp_byte >= other if other.is_a?(Numeric)
      super
    end

    def zero?
      __pxp_byte == 0
    end

    def nonzero?
      __pxp_byte == 0 ? nil : __pxp_byte
    end

    def even?
      __pxp_byte.even?
    end

    def odd?
      __pxp_byte.odd?
    end

    def abs
      __pxp_byte
    end

    def succ
      __pxp_byte + 1
    end
    alias_method :next, :succ

    def pred
      __pxp_byte - 1
    end

    def chr(*args)
      __pxp_byte.chr(*args)
    end

    def bit_length
      __pxp_byte.bit_length
    end

    def between?(min, max)
      __pxp_byte >= __pxp_int(min) && __pxp_byte <= __pxp_int(max)
    end

    def to_s(base = nil)
      return __pxp_byte.to_s(base) unless base.nil?
      super()
    end
  end

  module PocketXP::LegacyIntegerCase
    def ===(other)
      if defined?(PocketXP::LegacyByte) && other.is_a?(PocketXP::LegacyByte)
        return self == other.__pxp_byte
      end
      super
    end
  end

  unless Integer.ancestors.include?(PocketXP::LegacyIntegerCase)
    Integer.prepend(PocketXP::LegacyIntegerCase)
  end
end

class String
  unless method_defined?(:__pxp_orig_aref)
    alias_method :__pxp_orig_aref, :[]
    alias_method :__pxp_orig_slice, :slice

    def [](*args)
      result = __pxp_orig_aref(*args)
      if args.length == 1 &&
         (args[0].is_a?(Integer) ||
          (defined?(PocketXP::LegacyByte) && args[0].is_a?(PocketXP::LegacyByte)))
        return PocketXP::LegacyByte.__pxp_wrap(result)
      end
      result
    end

    def slice(*args)
      if args.length == 1 &&
         (args[0].is_a?(Integer) ||
          (defined?(PocketXP::LegacyByte) && args[0].is_a?(PocketXP::LegacyByte)))
        return PocketXP::LegacyByte.__pxp_wrap(__pxp_orig_slice(*args))
      end
      __pxp_orig_slice(*args)
    end
  end
end

# --- Removed Ruby 1.8 global thread-critical switch -------------------------
# Ruby 1.8 exposed Thread.critical / Thread.critical= to guard shared state
# (legacy cache helpers still toggle it around updates). CRuby 3.x removed
# the switch; keep the call surface as a stored boolean no-op so legacy
# scripts keep booting without touching real thread scheduling.
class << Thread
  unless Thread.respond_to?(:critical)
    def critical
      @__pxp_thread_critical ? true : false
    end
  end

  unless Thread.respond_to?(:critical=)
    def critical=(value)
      @__pxp_thread_critical = value ? true : false
      value
    end
  end

  # Thread.exclusive(date) was the block-oriented companion of the critical
  # switch in Ruby 1.8; keep it callable as a plain yield.
  unless Thread.respond_to?(:exclusive)
    def exclusive
      yield
    end
  end
end

# --- RGSS1 data classes -----------------------------------------------------
# The class hierarchy and accessor names mirror the RGSS1 Marshal schema so
# that Actors, Classes, Skills, Items, Weapons, Armors, Enemies, Troops,
# States, Animations, Tilesets, CommonEvents, System, MapXXX and MapInfos can
# be loaded with Marshal.load without undefined classes or missing methods.

module RPG
end unless defined?(RPG)

unless defined?(RPG::AudioFile)
  class RPG::AudioFile
    attr_accessor :name, :volume, :pitch

    def initialize(name = '', volume = 100, pitch = 100)
      @name = name
      @volume = volume
      @pitch = pitch
    end
  end
end

unless defined?(RPG::Map)
  class RPG::Map
    attr_accessor :display_name, :tileset_id, :width, :height,
                  :autoplay_bgm, :bgm, :autoplay_bgs, :bgs,
                  :encounter_list, :encounter_step, :data, :events

    def initialize
      @display_name = ''
      @tileset_id = 1
      @width = 20
      @height = 15
      @autoplay_bgm = false
      @bgm = RPG::AudioFile.new
      @autoplay_bgs = false
      @bgs = RPG::AudioFile.new('', 80)
      @encounter_list = []
      @encounter_step = 30
      @data = defined?(Table) ? Table.new(@width, @height, 3) : nil
      @events = {}
    end
  end
end

unless defined?(RPG::MapInfo)
  class RPG::MapInfo
    attr_accessor :name, :parent_id, :order, :expanded,
                  :scroll_x, :scroll_y

    def initialize
      @name = ''
      @parent_id = 0
      @order = 0
      @expanded = false
      @scroll_x = 0
      @scroll_y = 0
    end
  end
end

unless defined?(RPG::Event)
  class RPG::Event
    attr_accessor :id, :name, :x, :y, :pages

    def initialize
      @id = 0
      @name = ''
      @x = 0
      @y = 0
      @pages = [RPG::Event::Page.new]
    end
  end
end

unless defined?(RPG::Event::Page)
  class RPG::Event::Page
    attr_accessor :condition, :graphic, :move_type, :move_speed,
                  :move_frequency, :move_route, :walk_anime, :step_anime,
                  :direction_fix, :through, :always_on_top, :trigger, :list

    def initialize
      @condition = RPG::Event::Page::Condition.new
      @graphic = RPG::Event::Page::Graphic.new
      @move_type = 0
      @move_speed = 3
      @move_frequency = 6
      @move_route = RPG::MoveRoute.new
      @walk_anime = true
      @step_anime = false
      @direction_fix = false
      @through = false
      @always_on_top = false
      @trigger = 0
      @list = [RPG::EventCommand.new]
    end
  end
end

unless defined?(RPG::Event::Page::Condition)
  class RPG::Event::Page::Condition
    attr_accessor :switch1_valid, :switch2_valid, :variable_valid,
                  :self_switch_valid, :switch1_id, :switch2_id,
                  :variable_id, :variable_value, :self_switch_ch

    def initialize
      @switch1_valid = false
      @switch2_valid = false
      @variable_valid = false
      @self_switch_valid = false
      @switch1_id = 1
      @switch2_id = 1
      @variable_id = 1
      @variable_value = 0
      @self_switch_ch = 'A'
    end
  end
end

unless defined?(RPG::Event::Page::Graphic)
  class RPG::Event::Page::Graphic
    attr_accessor :tile_id, :character_name, :character_hue,
                  :direction, :pattern, :opacity, :blend_type

    def initialize
      @tile_id = 0
      @character_name = ''
      @character_hue = 0
      @direction = 2
      @pattern = 0
      @opacity = 255
      @blend_type = 0
    end
  end
end

unless defined?(RPG::EventCommand)
  class RPG::EventCommand
    attr_accessor :code, :indent, :parameters

    def initialize
      @code = 0
      @indent = 0
      @parameters = []
    end
  end
end

unless defined?(RPG::MoveRoute)
  class RPG::MoveRoute
    attr_accessor :repeat, :skippable, :list

    def initialize
      @repeat = true
      @skippable = false
      @list = [RPG::MoveCommand.new]
    end
  end
end

unless defined?(RPG::MoveCommand)
  class RPG::MoveCommand
    attr_accessor :code, :parameters

    def initialize
      @code = 0
      @parameters = []
    end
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

    def initialize
      @id = 0
      @name = ''
      @class_id = 1
      @initial_level = 1
      @final_level = 99
      @exp_basis = 30
      @exp_inflation = 30
      @character_name = ''
      @character_hue = 0
      @battler_name = ''
      @battler_hue = 0
      @parameters = nil
      @weapon_id = 0
      @armor1_id = 0
      @armor2_id = 0
      @armor3_id = 0
      @armor4_id = 0
      @weapon_fix = false
      @armor1_fix = false
      @armor2_fix = false
      @armor3_fix = false
      @armor4_fix = false
    end
  end
end

unless defined?(RPG::Class)
  class RPG::Class
    attr_accessor :id, :name, :position, :weapon_set, :armor_set,
                  :element_ranks, :state_ranks, :learnings

    def initialize
      @id = 0
      @name = ''
      @position = 0
      @weapon_set = []
      @armor_set = []
      @element_ranks = nil
      @state_ranks = nil
      @learnings = []
    end
  end
end

unless defined?(RPG::Class::Learning)
  class RPG::Class::Learning
    attr_accessor :level, :skill_id

    def initialize
      @level = 1
      @skill_id = 1
    end
  end
end

unless defined?(RPG::Skill)
  class RPG::Skill
    attr_accessor :id, :name, :icon_name, :description,
                  :scope, :occasion, :animation1_id, :animation2_id,
                  :menu_se, :common_event_id, :sp_cost, :power,
                  :atk_f, :eva_f, :str_f, :dex_f, :agi_f, :int_f,
                  :hit, :pdef_f, :mdef_f, :variance, :element_set,
                  :plus_state_set, :minus_state_set

    def initialize
      @id = 0
      @name = ''
      @icon_name = ''
      @description = ''
      @scope = 0
      @occasion = 1
      @animation1_id = 0
      @animation2_id = 0
      @menu_se = RPG::AudioFile.new('', 80)
      @common_event_id = 0
      @sp_cost = 0
      @power = 0
      @atk_f = 0
      @eva_f = 0
      @str_f = 0
      @dex_f = 0
      @agi_f = 0
      @int_f = 100
      @hit = 100
      @pdef_f = 0
      @mdef_f = 100
      @variance = 15
      @element_set = []
      @plus_state_set = []
      @minus_state_set = []
    end
  end
end

unless defined?(RPG::Item)
  class RPG::Item
    attr_accessor :id, :name, :icon_name, :description, :scope,
                  :occasion, :animation1_id, :animation2_id,
                  :menu_se, :common_event_id, :price, :consumable,
                  :parameter_type, :parameter_points, :recover_hp_rate,
                  :recover_hp, :recover_sp_rate, :recover_sp, :hit,
                  :pdef_f, :mdef_f, :variance, :element_set,
                  :plus_state_set, :minus_state_set

    def initialize
      @id = 0
      @name = ''
      @icon_name = ''
      @description = ''
      @scope = 0
      @occasion = 0
      @animation1_id = 0
      @animation2_id = 0
      @menu_se = RPG::AudioFile.new('', 80)
      @common_event_id = 0
      @price = 0
      @consumable = true
      @parameter_type = 0
      @parameter_points = 0
      @recover_hp_rate = 0
      @recover_hp = 0
      @recover_sp_rate = 0
      @recover_sp = 0
      @hit = 100
      @pdef_f = 0
      @mdef_f = 0
      @variance = 0
      @element_set = []
      @plus_state_set = []
      @minus_state_set = []
    end
  end
end

unless defined?(RPG::Weapon)
  class RPG::Weapon
    attr_accessor :id, :name, :icon_name, :description,
                  :animation1_id, :animation2_id, :price,
                  :atk, :pdef, :mdef, :str_plus, :dex_plus, :agi_plus,
                  :int_plus, :element_set, :plus_state_set,
                  :minus_state_set

    def initialize
      @id = 0
      @name = ''
      @icon_name = ''
      @description = ''
      @animation1_id = 0
      @animation2_id = 0
      @price = 0
      @atk = 0
      @pdef = 0
      @mdef = 0
      @str_plus = 0
      @dex_plus = 0
      @agi_plus = 0
      @int_plus = 0
      @element_set = []
      @plus_state_set = []
      @minus_state_set = []
    end
  end
end

unless defined?(RPG::Armor)
  class RPG::Armor
    attr_accessor :id, :name, :icon_name, :description, :kind,
                  :auto_state_id, :price, :pdef, :mdef, :eva,
                  :str_plus, :dex_plus, :agi_plus, :int_plus,
                  :guard_element_set, :guard_state_set

    def initialize
      @id = 0
      @name = ''
      @icon_name = ''
      @description = ''
      @kind = 0
      @auto_state_id = 0
      @price = 0
      @pdef = 0
      @mdef = 0
      @eva = 0
      @str_plus = 0
      @dex_plus = 0
      @agi_plus = 0
      @int_plus = 0
      @guard_element_set = []
      @guard_state_set = []
    end
  end
end

unless defined?(RPG::Enemy)
  class RPG::Enemy
    attr_accessor :id, :name, :battler_name, :battler_hue,
                  :maxhp, :maxsp, :str, :dex, :agi, :int, :atk,
                  :pdef, :mdef, :eva, :animation1_id, :animation2_id,
                  :element_ranks, :state_ranks, :actions, :exp, :gold,
                  :item_id, :weapon_id, :armor_id, :treasure_prob

    def initialize
      @id = 0
      @name = ''
      @battler_name = ''
      @battler_hue = 0
      @maxhp = 500
      @maxsp = 500
      @str = 50
      @dex = 50
      @agi = 50
      @int = 50
      @atk = 100
      @pdef = 100
      @mdef = 100
      @eva = 0
      @animation1_id = 0
      @animation2_id = 0
      @element_ranks = nil
      @state_ranks = nil
      @actions = [RPG::Enemy::Action.new]
      @exp = 0
      @gold = 0
      @item_id = 0
      @weapon_id = 0
      @armor_id = 0
      @treasure_prob = 100
    end
  end
end

unless defined?(RPG::Enemy::Action)
  class RPG::Enemy::Action
    attr_accessor :kind, :basic, :skill_id, :condition_turn_a,
                  :condition_turn_b, :condition_hp, :condition_level,
                  :condition_switch_id, :rating

    def initialize
      @kind = 0
      @basic = 0
      @skill_id = 1
      @condition_turn_a = 0
      @condition_turn_b = 1
      @condition_hp = 100
      @condition_level = 1
      @condition_switch_id = 0
      @rating = 5
    end
  end
end

unless defined?(RPG::Troop)
  class RPG::Troop
    attr_accessor :id, :name, :members, :pages

    def initialize
      @id = 0
      @name = ''
      @members = []
      @pages = [RPG::Troop::Page.new]
    end
  end
end

unless defined?(RPG::Troop::Member)
  class RPG::Troop::Member
    attr_accessor :enemy_id, :x, :y, :hidden, :immortal

    def initialize
      @enemy_id = 1
      @x = 0
      @y = 0
      @hidden = false
      @immortal = false
    end
  end
end

unless defined?(RPG::Troop::Page)
  class RPG::Troop::Page
    attr_accessor :condition, :span, :list

    def initialize
      @condition = RPG::Troop::Page::Condition.new
      @span = 0
      @list = [RPG::EventCommand.new]
    end
  end
end

unless defined?(RPG::Troop::Page::Condition)
  class RPG::Troop::Page::Condition
    attr_accessor :turn_valid, :enemy_valid, :actor_valid,
                  :switch_valid, :turn_a, :turn_b, :enemy_index,
                  :enemy_hp, :actor_id, :actor_hp, :switch_id

    def initialize
      @turn_valid = false
      @enemy_valid = false
      @actor_valid = false
      @switch_valid = false
      @turn_a = 0
      @turn_b = 0
      @enemy_index = 0
      @enemy_hp = 50
      @actor_id = 1
      @actor_hp = 50
      @switch_id = 1
    end
  end
end

unless defined?(RPG::State)
  class RPG::State
    attr_accessor :id, :name, :animation_id, :restriction,
                  :nonresistance, :zero_hp, :cant_get_exp, :cant_evade,
                  :slip_damage, :rating, :hit_rate, :maxhp_rate,
                  :maxsp_rate, :str_rate, :dex_rate, :agi_rate,
                  :int_rate, :atk_rate, :pdef_rate, :mdef_rate,
                  :eva, :battle_only, :hold_turn, :auto_release_prob,
                  :shock_release_prob, :guard_element_set,
                  :plus_state_set, :minus_state_set

    def initialize
      @id = 0
      @name = ''
      @animation_id = 0
      @restriction = 0
      @nonresistance = false
      @zero_hp = false
      @cant_get_exp = false
      @cant_evade = false
      @slip_damage = false
      @rating = 5
      @hit_rate = 100
      @maxhp_rate = 100
      @maxsp_rate = 100
      @str_rate = 100
      @dex_rate = 100
      @agi_rate = 100
      @int_rate = 100
      @atk_rate = 100
      @pdef_rate = 100
      @mdef_rate = 100
      @eva = 0
      @battle_only = true
      @hold_turn = 0
      @auto_release_prob = 0
      @shock_release_prob = 0
      @guard_element_set = []
      @plus_state_set = []
      @minus_state_set = []
    end
  end
end

unless defined?(RPG::Animation)
  class RPG::Animation
    attr_accessor :id, :name, :animation_name, :animation_hue,
                  :position, :frame_max, :frames, :timings

    def initialize
      @id = 0
      @name = ''
      @animation_name = ''
      @animation_hue = 0
      @position = 1
      @frame_max = 1
      @frames = [RPG::Animation::Frame.new]
      @timings = []
    end
  end
end

unless defined?(RPG::Animation::Frame)
  class RPG::Animation::Frame
    attr_accessor :cell_max, :cell_data

    def initialize
      @cell_max = 0
      @cell_data = nil
    end
  end
end

unless defined?(RPG::Animation::Timing)
  class RPG::Animation::Timing
    attr_accessor :frame, :se, :flash_scope, :flash_color,
                  :flash_duration, :condition

    def initialize
      @frame = 0
      @se = RPG::AudioFile.new('', 80)
      @flash_scope = 0
      @flash_color = nil
      @flash_duration = 5
      @condition = 0
    end
  end
end

unless defined?(RPG::Tileset)
  class RPG::Tileset
    attr_accessor :id, :name, :tileset_name, :autotile_names,
                  :panorama_name, :panorama_hue, :fog_name, :fog_hue,
                  :fog_opacity, :fog_blend_type, :fog_zoom, :fog_sx,
                  :fog_sy, :battleback_name, :passages, :priorities,
                  :terrain_tags

    def initialize
      @id = 0
      @name = ''
      @tileset_name = ''
      @autotile_names = Array.new(7, '')
      @panorama_name = ''
      @panorama_hue = 0
      @fog_name = ''
      @fog_hue = 0
      @fog_opacity = 64
      @fog_blend_type = 0
      @fog_zoom = 200
      @fog_sx = 0
      @fog_sy = 0
      @battleback_name = ''
      @passages = nil
      @priorities = nil
      @terrain_tags = nil
    end
  end
end

unless defined?(RPG::CommonEvent)
  class RPG::CommonEvent
    attr_accessor :id, :name, :trigger, :switch_id, :list

    def initialize
      @id = 0
      @name = ''
      @trigger = 0
      @switch_id = 1
      @list = [RPG::EventCommand.new]
    end
  end
end

unless defined?(RPG::System)
  class RPG::System
    attr_accessor :magic_number, :party_members, :elements,
                  :switches, :variables, :windowskin_name,
                  :title_name, :gameover_name, :battle_transition,
                  :title_bgm, :battle_bgm, :battle_end_me,
                  :gameover_me, :cursor_se, :decision_se, :cancel_se,
                  :buzzer_se, :equip_se, :shop_se, :save_se, :load_se,
                  :battle_start_se, :escape_se, :actor_collapse_se,
                  :enemy_collapse_se, :words, :test_battlers,
                  :test_troop_id, :start_map_id, :start_x, :start_y,
                  :battleback_name, :battler_name, :battler_hue,
                  :edit_map_id

    def initialize
      @magic_number = 0
      @party_members = [1]
      @elements = [nil, '']
      @switches = [nil, '']
      @variables = [nil, '']
      @windowskin_name = ''
      @title_name = ''
      @gameover_name = ''
      @battle_transition = ''
      @title_bgm = RPG::AudioFile.new
      @battle_bgm = RPG::AudioFile.new
      @battle_end_me = RPG::AudioFile.new
      @gameover_me = RPG::AudioFile.new
      @cursor_se = RPG::AudioFile.new('', 80)
      @decision_se = RPG::AudioFile.new('', 80)
      @cancel_se = RPG::AudioFile.new('', 80)
      @buzzer_se = RPG::AudioFile.new('', 80)
      @equip_se = RPG::AudioFile.new('', 80)
      @shop_se = RPG::AudioFile.new('', 80)
      @save_se = RPG::AudioFile.new('', 80)
      @load_se = RPG::AudioFile.new('', 80)
      @battle_start_se = RPG::AudioFile.new('', 80)
      @escape_se = RPG::AudioFile.new('', 80)
      @actor_collapse_se = RPG::AudioFile.new('', 80)
      @enemy_collapse_se = RPG::AudioFile.new('', 80)
      @words = RPG::System::Words.new
      @test_battlers = []
      @test_troop_id = 1
      @start_map_id = 1
      @start_x = 0
      @start_y = 0
      @battleback_name = ''
      @battler_name = ''
      @battler_hue = 0
      @edit_map_id = 1
    end
  end
end

unless defined?(RPG::System::Words)
  class RPG::System::Words
    attr_accessor :gold, :hp, :sp, :str, :dex, :agi, :int, :atk,
                  :pdef, :mdef, :weapon, :armor1, :armor2, :armor3,
                  :armor4, :attack, :skill, :guard, :item, :equip

    def initialize
      @gold = 'Gold'
      @hp = 'HP'
      @sp = 'SP'
      @str = 'STR'
      @dex = 'DEX'
      @agi = 'AGI'
      @int = 'INT'
      @atk = 'ATK'
      @pdef = 'PDEF'
      @mdef = 'MDEF'
      @weapon = 'Weapon'
      @armor1 = 'Shield'
      @armor2 = 'Helmet'
      @armor3 = 'Armor'
      @armor4 = 'Accessory'
      @attack = 'Attack'
      @skill = 'Skill'
      @guard = 'Defend'
      @item = 'Item'
      @equip = 'Equip'
    end
  end
end

unless defined?(RPG::System::TestBattler)
  class RPG::System::TestBattler
    attr_accessor :actor_id, :level, :weapon_id, :armor1_id,
                  :armor2_id, :armor3_id, :armor4_id

    def initialize
      @actor_id = 1
      @level = 1
      @weapon_id = 0
      @armor1_id = 0
      @armor2_id = 0
      @armor3_id = 0
      @armor4_id = 0
    end
  end
end

# --- RGSS1 RPG::Cache ------------------------------------------------------
# Standard RGSS1 cache module expected to expose an initialized @cache hash
# and RPG::Cache.clear before project scripts reopen it.
unless defined?(RPG::Cache)
  module RPG::Cache
    @cache = {}

    def self.clear
      if @cache.is_a?(Hash)
        @cache.each_value do |value|
          if value.respond_to?(:dispose) && value.respond_to?(:disposed?) && !value.disposed?
            value.dispose
          end
        end
      end
      @cache = {}
    end
  end
end
)PXP_PRELOAD";

}  // namespace pocketxp::compat
