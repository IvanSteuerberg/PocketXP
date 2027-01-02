# SPDX-License-Identifier: MIT
# PocketXP Example Plugin 03 — Custom Safe-State Autosave Guard
#
# Registers a custom PocketXP::Autosave callback that layers project-specific
# safety checks (e.g. requiring at least one living party member and skipping
# designated cutscene switches) on top of PocketXP::Autosave.safe_to_save?,
# then writes an atomic snapshot inside System.data_directory (automatically
# protected with .tmp -> .bak1..3 rotation by PocketXP's save layer).

module PocketXPExamples
  module AutosaveCustomGuard
    CUTSCENE_SWITCH_ID = 99
    OUTPUT_FILENAME    = 'CustomAutosave.rxdata'

    @saves_completed = 0
    @last_blocked_reason = nil
    @installed = false

    class << self
      attr_reader :saves_completed, :last_blocked_reason

      def party_alive?
        return true unless defined?($game_party) && $game_party && $game_party.respond_to?(:actors)

        actors = $game_party.actors
        return true unless actors.is_a?(Array) && !actors.empty?

        actors.any? { |a| !a.respond_to?(:hp) || a.hp.to_i > 0 }
      end

      def cutscene_active?
        return false unless defined?($game_switches) && $game_switches && $game_switches.respond_to?(:[])

        !!$game_switches[CUTSCENE_SWITCH_ID]
      end

      def install!
        return false if @installed
        return false unless defined?(PocketXP::Autosave) && PocketXP::Autosave.respond_to?(:register)

        @saves_completed = 0
        @last_blocked_reason = nil
        @installed = true

        PocketXP::Autosave.register do
          if !party_alive?
            @last_blocked_reason = :party_ko
            false
          elsif cutscene_active?
            @last_blocked_reason = :cutscene_switch
            false
          else
            save_dir = (defined?(System) && System.respond_to?(:data_directory)) ? System.data_directory.to_s : ''
            if save_dir.empty?
              @last_blocked_reason = :no_save_dir
              false
            else
              payload = {
                format: 'pocketxp_custom_autosave_v1',
                frame_count: (defined?(Graphics) && Graphics.respond_to?(:frame_count)) ? Graphics.frame_count : 0,
                map_id: (defined?($game_map) && $game_map && $game_map.respond_to?(:map_id)) ? $game_map.map_id : 0,
                gold: (defined?($game_party) && $game_party && $game_party.respond_to?(:gold)) ? $game_party.gold : 0
              }
              target = File.join(save_dir, OUTPUT_FILENAME)
              File.open(target, 'wb') { |f| Marshal.dump(payload, f) }
              @saves_completed += 1
              @last_blocked_reason = nil
              true
            end
          end
        end
        true
      rescue StandardError
        false
      end
    end
  end
end

PocketXPExamples::AutosaveCustomGuard.install!
