# SPDX-License-Identifier: MIT
# PocketXP Example Plugin 01 — Generic RPG Party HUD Template
#
# Demonstrates a 60 FPS-friendly Nintendo 3DS bottom-screen status dashboard
# reading standard RGSS1 globals ($game_party, $game_map) with dirty-signature
# caching (zero GPU re-uploads when state is unchanged) and touch quick buttons.
#
# Install on 3DS:
#   1. Set `plugins_enabled = 1` in sdmc:/3ds/pocketxp/config.ini
#   2. Copy this file to sdmc:/3ds/pocketxp/plugins/ or plugins/<slug>/
#   3. Press SELECT anytime in-game to toggle between this HUD and PocketXP's
#      built-in system HUD.

module PocketXPExamples
  module RpgPartyHud
    BG_COLOR      = Color.new(14, 21, 37, 255)
    HEADER_COLOR  = Color.new(20, 34, 62, 255)
    CARD_COLOR    = Color.new(24, 36, 62, 255)
    BORDER_COLOR  = Color.new(56, 189, 248, 255)
    HP_BG_COLOR   = Color.new(40, 24, 34, 255)
    HP_FILL_COLOR = Color.new(52, 211, 153, 255)
    HP_LOW_COLOR  = Color.new(239, 68, 68, 255)
    SP_BG_COLOR   = Color.new(22, 32, 54, 255)
    SP_FILL_COLOR = Color.new(56, 189, 248, 255)
    BTN_BG_COLOR  = Color.new(30, 47, 82, 255)
    BTN_HI_COLOR  = Color.new(22, 78, 99, 255)
    TEXT_WHITE    = Color.new(248, 250, 252, 255)
    TEXT_DIM      = Color.new(148, 163, 184, 255)
    TEXT_GOLD     = Color.new(251, 191, 36, 255)

    BTN_MENU = [8, 200, 148, 32].freeze
    BTN_SAVE = [164, 200, 148, 32].freeze

    @canvas = nil
    @last_signature = nil
    @last_action = nil
    @installed = false

    class << self
      attr_reader :canvas, :last_action

      def install!
        return false if @installed
        return false unless defined?(PocketXP::BottomScreen) && PocketXP::BottomScreen.available?

        @canvas = PocketXP::BottomScreen.create_bitmap
        PocketXP::BottomScreen.bitmap = @canvas
        @last_signature = nil
        @last_action = nil
        @installed = true

        hook_graphics_update!
        refresh!
        true
      rescue StandardError
        false
      end

      def refresh!
        return unless @installed && @canvas && !@canvas.disposed?
        return unless PocketXP::BottomScreen.active?

        handle_touch!

        sig = compute_signature
        return if sig == @last_signature

        @last_signature = sig
        redraw!
      rescue StandardError
        nil
      end

      private

      def hook_graphics_update!
        return if Graphics.respond_to?(:__pxp_ex01_orig_update)

        Graphics.singleton_class.alias_method(:__pxp_ex01_orig_update, :update)
        Graphics.define_singleton_method(:update) do
          PocketXPExamples::RpgPartyHud.refresh!
          __pxp_ex01_orig_update
        end
      end

      def rect_hit?(rect, tx, ty)
        tx >= rect[0] && tx < rect[0] + rect[2] && ty >= rect[1] && ty < rect[1] + rect[3]
      end

      def handle_touch!
        return unless PocketXP::BottomScreen.touch_triggered?

        tx = PocketXP::BottomScreen.touch_x
        ty = PocketXP::BottomScreen.touch_y
        if rect_hit?(BTN_MENU, tx, ty)
          @last_action = :menu
          @last_signature = nil
          if PocketXP::BottomScreen.respond_to?(:pulse_button) && defined?(Input::X)
            PocketXP::BottomScreen.pulse_button(Input::X)
          end
        elsif rect_hit?(BTN_SAVE, tx, ty)
          @last_action = :save
          @last_signature = nil
          if defined?(PocketXP::Autosave) && PocketXP::Autosave.respond_to?(:trigger_now)
            PocketXP::Autosave.trigger_now(false)
          end
        end
      end

      def party_actors
        return [] unless defined?($game_party) && $game_party && $game_party.respond_to?(:actors)

        actors = $game_party.actors
        actors.is_a?(Array) ? actors.first(4) : []
      end

      def party_gold
        return 0 unless defined?($game_party) && $game_party && $game_party.respond_to?(:gold)

        $game_party.gold.to_i
      end

      def current_map_label
        return 'MAP --' unless defined?($game_map) && $game_map

        if $game_map.respond_to?(:display_name) && !$game_map.display_name.to_s.empty?
          $game_map.display_name.to_s[0, 18]
        elsif $game_map.respond_to?(:map_id)
          "MAP ##{$game_map.map_id.to_i}"
        else
          'MAP --'
        end
      end

      def compute_signature
        rows = party_actors.map do |a|
          [
            a.respond_to?(:name) ? a.name.to_s : 'Hero',
            a.respond_to?(:level) ? a.level.to_i : 1,
            a.respond_to?(:hp) ? a.hp.to_i : 0,
            a.respond_to?(:maxhp) ? a.maxhp.to_i : 1,
            a.respond_to?(:sp) ? a.sp.to_i : 0,
            a.respond_to?(:maxsp) ? a.maxsp.to_i : 1
          ]
        end
        [rows, party_gold, current_map_label, @last_action]
      end

      def draw_box(x, y, w, h, fill, border)
        @canvas.fill_rect(x, y, w, h, fill)
        @canvas.fill_rect(x, y, w, 1, border)
        @canvas.fill_rect(x, y + h - 1, w, 1, border)
        @canvas.fill_rect(x, y, 1, h, border)
        @canvas.fill_rect(x + w - 1, y, 1, h, border)
      end

      def draw_bar(x, y, w, h, value, max_value, bg, fg)
        @canvas.fill_rect(x, y, w, h, bg)
        denom = max_value.to_i > 0 ? max_value.to_i : 1
        ratio = [[value.to_f / denom, 0.0].max, 1.0].min
        fill_w = (w * ratio).round
        @canvas.fill_rect(x, y, fill_w, h, fg) if fill_w > 0
      end

      def redraw!
        @canvas.fill_rect(0, 0, 320, 240, BG_COLOR)
        @canvas.fill_rect(0, 0, 320, 26, HEADER_COLOR)
        @canvas.fill_rect(0, 25, 320, 1, BORDER_COLOR)

        @canvas.font.size = 14
        @canvas.font.outline = false
        @canvas.font.shadow = false
        @canvas.font.color = TEXT_WHITE
        @canvas.draw_text(8, 4, 180, 18, current_map_label, 0)
        @canvas.font.color = TEXT_GOLD
        @canvas.draw_text(192, 4, 120, 18, "#{party_gold} G", 2)

        actors = party_actors
        if actors.empty?
          draw_box(8, 36, 304, 152, CARD_COLOR, BORDER_COLOR)
          @canvas.font.color = TEXT_DIM
          @canvas.draw_text(16, 98, 288, 24, 'Waiting for active RGSS1 party...', 1)
        else
          actors.each_with_index do |actor, idx|
            cy = 34 + idx * 40
            draw_box(8, cy, 304, 36, CARD_COLOR, BORDER_COLOR)
            name = actor.respond_to?(:name) ? actor.name.to_s[0, 12] : "Actor #{idx + 1}"
            lv   = actor.respond_to?(:level) ? actor.level.to_i : 1
            hp   = actor.respond_to?(:hp) ? actor.hp.to_i : 0
            mhp  = actor.respond_to?(:maxhp) ? [actor.maxhp.to_i, 1].max : 1
            sp   = actor.respond_to?(:sp) ? actor.sp.to_i : 0
            msp  = actor.respond_to?(:maxsp) ? [actor.maxsp.to_i, 1].max : 1

            @canvas.font.size = 13
            @canvas.font.color = TEXT_WHITE
            @canvas.draw_text(14, cy + 3, 124, 16, "#{name} Lv#{lv}", 0)

            hp_color = (hp * 4 <= mhp) ? HP_LOW_COLOR : HP_FILL_COLOR
            draw_bar(146, cy + 6, 156, 8, hp, mhp, HP_BG_COLOR, hp_color)
            draw_bar(146, cy + 20, 156, 8, sp, msp, SP_BG_COLOR, SP_FILL_COLOR)

            @canvas.font.size = 11
            @canvas.font.color = TEXT_DIM
            @canvas.draw_text(14, cy + 19, 124, 14, "HP #{hp}/#{mhp}", 0)
          end
        end

        @canvas.font.size = 14
        menu_bg = (@last_action == :menu) ? BTN_HI_COLOR : BTN_BG_COLOR
        save_bg = (@last_action == :save) ? BTN_HI_COLOR : BTN_BG_COLOR
        draw_box(*BTN_MENU, menu_bg, BORDER_COLOR)
        draw_box(*BTN_SAVE, save_bg, BORDER_COLOR)
        @canvas.font.color = TEXT_WHITE
        @canvas.draw_text(BTN_MENU[0], BTN_MENU[1] + 6, BTN_MENU[2], 20, 'MENU (X)', 1)
        @canvas.draw_text(BTN_SAVE[0], BTN_SAVE[1] + 6, BTN_SAVE[2], 20, 'QUICK SAVE', 1)
      end
    end
  end
end

PocketXPExamples::RpgPartyHud.install!
