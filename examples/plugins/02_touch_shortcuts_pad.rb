# SPDX-License-Identifier: MIT
# PocketXP Example Plugin 02 — Customizable 6-Tile Touch Shortcuts Pad
#
# Renders a responsive 3x2 bottom-screen touch shortcut grid mapping stylus taps
# to common RGSS1 actions (MENU, SAVE, F5, RUN, L, R). Designed to be customized
# by editing TILES below.

module PocketXPExamples
  module TouchShortcutsPad
    BG_COLOR     = Color.new(12, 18, 32, 255)
    HEADER_COLOR = Color.new(18, 30, 54, 255)
    TILE_BG      = Color.new(26, 40, 70, 255)
    TILE_ACTIVE  = Color.new(20, 90, 120, 255)
    TILE_BORDER  = Color.new(74, 111, 165, 255)
    ACCENT_CYAN  = Color.new(56, 189, 248, 255)
    TEXT_WHITE   = Color.new(248, 250, 252, 255)
    TEXT_DIM     = Color.new(148, 163, 184, 255)

    # 3 columns x 2 rows across 320x240 bottom LCD (header occupies y = 0..27).
    TILES = [
      { id: :menu, label: 'MENU', sub: 'Input::X',  x: 8,   y: 36,  w: 96, h: 92, action: :button, button: :X  },
      { id: :save, label: 'SAVE', sub: 'Autosave',  x: 112, y: 36,  w: 96, h: 92, action: :save,   button: nil },
      { id: :f5,   label: 'F5',   sub: 'Quick Key', x: 216, y: 36,  w: 96, h: 92, action: :button, button: :F5 },
      { id: :run,  label: 'RUN',  sub: 'Input::A',  x: 8,   y: 138, w: 96, h: 92, action: :button, button: :A  },
      { id: :l,    label: 'L',    sub: 'Page Prev', x: 112, y: 138, w: 96, h: 92, action: :button, button: :L  },
      { id: :r,    label: 'R',    sub: 'Page Next', x: 216, y: 138, w: 96, h: 92, action: :button, button: :R  }
    ].freeze

    @canvas = nil
    @active_tile = nil
    @tap_count = 0
    @last_triggered = nil
    @installed = false

    class << self
      attr_reader :canvas, :tap_count, :last_triggered

      def install!
        return false if @installed
        return false unless defined?(PocketXP::BottomScreen) && PocketXP::BottomScreen.available?

        @canvas = PocketXP::BottomScreen.create_bitmap
        PocketXP::BottomScreen.bitmap = @canvas
        @active_tile = nil
        @tap_count = 0
        @last_triggered = nil
        @installed = true

        hook_graphics_update!
        redraw!
        true
      rescue StandardError
        false
      end

      def refresh!
        return unless @installed && @canvas && !@canvas.disposed?
        return unless PocketXP::BottomScreen.active?

        if PocketXP::BottomScreen.touch_triggered?
          tile = hit_tile(PocketXP::BottomScreen.touch_x, PocketXP::BottomScreen.touch_y)
          if tile
            @active_tile = tile[:id]
            @last_triggered = tile[:id]
            @tap_count += 1
            dispatch_tile(tile)
            redraw!
          end
        elsif PocketXP::BottomScreen.touch_released? && !@active_tile.nil?
          @active_tile = nil
          redraw!
        end
      rescue StandardError
        nil
      end

      private

      def hook_graphics_update!
        return if Graphics.respond_to?(:__pxp_ex02_orig_update)

        Graphics.singleton_class.alias_method(:__pxp_ex02_orig_update, :update)
        Graphics.define_singleton_method(:update) do
          __pxp_ex02_orig_update
          PocketXPExamples::TouchShortcutsPad.refresh!
        end
      end

      def hit_tile(tx, ty)
        TILES.find do |t|
          tx >= t[:x] && tx < t[:x] + t[:w] && ty >= t[:y] && ty < t[:y] + t[:h]
        end
      end

      def dispatch_tile(tile)
        if tile[:action] == :save
          if defined?(PocketXP::Autosave) && PocketXP::Autosave.respond_to?(:trigger_now)
            PocketXP::Autosave.trigger_now(false)
          end
        elsif tile[:action] == :button && tile[:button] && defined?(Input) && Input.const_defined?(tile[:button])
          btn_const = Input.const_get(tile[:button])
          if PocketXP::BottomScreen.respond_to?(:pulse_button)
            PocketXP::BottomScreen.pulse_button(btn_const)
          end
        end
      end

      def draw_box(x, y, w, h, fill, border)
        @canvas.fill_rect(x, y, w, h, fill)
        @canvas.fill_rect(x, y, w, 2, border)
        @canvas.fill_rect(x, y + h - 2, w, 2, border)
        @canvas.fill_rect(x, y, 2, h, border)
        @canvas.fill_rect(x + w - 2, y, 2, h, border)
      end

      def redraw!
        @canvas.fill_rect(0, 0, 320, 240, BG_COLOR)
        @canvas.fill_rect(0, 0, 320, 26, HEADER_COLOR)
        @canvas.fill_rect(0, 25, 320, 1, ACCENT_CYAN)

        @canvas.font.outline = false
        @canvas.font.shadow = false
        @canvas.font.size = 14
        @canvas.font.color = TEXT_WHITE
        @canvas.draw_text(8, 4, 210, 18, 'TOUCH SHORTCUTS PAD', 0)
        @canvas.font.color = TEXT_DIM
        @canvas.draw_text(220, 4, 92, 18, 'SEL: HUD', 2)

        TILES.each do |t|
          pressed = (@active_tile == t[:id])
          draw_box(t[:x], t[:y], t[:w], t[:h],
                   pressed ? TILE_ACTIVE : TILE_BG,
                   pressed ? ACCENT_CYAN : TILE_BORDER)
          @canvas.font.size = 18
          @canvas.font.color = TEXT_WHITE
          @canvas.draw_text(t[:x], t[:y] + 24, t[:w], 24, t[:label], 1)
          @canvas.font.size = 12
          @canvas.font.color = pressed ? ACCENT_CYAN : TEXT_DIM
          @canvas.draw_text(t[:x], t[:y] + 54, t[:w], 18, t[:sub], 1)
        end
      end
    end
  end
end

PocketXPExamples::TouchShortcutsPad.install!
