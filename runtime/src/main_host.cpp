// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

#include "pocketxp/host/cli_args.hpp"
#include "pocketxp/input/input_manager.hpp"
#include "pocketxp/ruby/engine.hpp"
#include "pocketxp/version.hpp"
#include "host/audio_headless.hpp"
#include "host/graphics_headless.hpp"
#include "host/input_headless.hpp"

namespace {

using pocketxp::host::PressEvent;
using pocketxp::host::TextEvent;
using pocketxp::host::parse_press_spec;
using pocketxp::host::parse_text_spec;

void print_banner() {
    std::printf("%s %s (%s) [target=%s, build=%s, ptr=%zu-bit]\n",
                pocketxp::kProjectName,
                pocketxp::kVersionString,
                pocketxp::kMilestone,
                pocketxp::kBuildTarget,
                pocketxp::kBuildType,
                sizeof(void*) * 8);
    std::printf("%s\n", pocketxp::kProjectDescription);
}

void print_usage(const char* argv0) {
    std::fprintf(stderr,
                 "Usage: %s [--smoke-test | --help]\n"
                 "       %s --game <dir_or_pxp> [--save-dir <dir>] [--max-frames N]\n"
                 "              [--dump-frame out.png] [--eval \"ruby_code\"]\n"
                 "              [--press frame[-end]:btn] [--text frame:string] [--profile]\n",
                 argv0 ? argv0 : "pocketxp",
                 argv0 ? argv0 : "pocketxp");
}

long query_peak_rss_kb() {
#if defined(__unix__) || defined(__APPLE__)
    struct rusage ru{};
    if (::getrusage(RUSAGE_SELF, &ru) == 0) {
#if defined(__APPLE__)
        return static_cast<long>(ru.ru_maxrss / 1024L);
#else
        return static_cast<long>(ru.ru_maxrss);
#endif
    }
#endif
    return 0L;
}

}  // namespace

int main(int argc, char* argv[]) {
    bool smoke_test = false;
    bool profile = false;
    std::string game_path;
    std::string save_dir;
    std::string dump_frame_path;
    std::string eval_code;
    std::uint64_t max_frames = 0;
    std::vector<PressEvent> presses;
    std::vector<TextEvent> texts;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--smoke-test") == 0) {
            smoke_test = true;
        } else if (std::strcmp(arg, "--profile") == 0) {
            profile = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            print_banner();
            print_usage(argv[0]);
            return 0;
        } else if (std::strcmp(arg, "--game") == 0 && i + 1 < argc) {
            game_path = argv[++i];
        } else if (std::strcmp(arg, "--save-dir") == 0 && i + 1 < argc) {
            save_dir = argv[++i];
        } else if (std::strcmp(arg, "--max-frames") == 0 && i + 1 < argc) {
            max_frames = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (std::strcmp(arg, "--dump-frame") == 0 && i + 1 < argc) {
            dump_frame_path = argv[++i];
        } else if (std::strcmp(arg, "--eval") == 0 && i + 1 < argc) {
            eval_code = argv[++i];
        } else if (std::strcmp(arg, "--press") == 0 && i + 1 < argc) {
            PressEvent ev{};
            if (!parse_press_spec(argv[++i], ev)) {
                std::fprintf(stderr, "Invalid --press spec (expected frame[-end]:btn): %s\n", argv[i]);
                return 1;
            }
            presses.push_back(ev);
        } else if (std::strcmp(arg, "--text") == 0 && i + 1 < argc) {
            TextEvent ev{};
            if (!parse_text_spec(argv[++i], ev)) {
                std::fprintf(stderr, "Invalid --text spec (expected frame:string): %s\n", argv[i]);
                return 1;
            }
            texts.push_back(ev);
        } else {
            std::fprintf(stderr, "Unknown option: %s\n", arg);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (game_path.empty() && eval_code.empty()) {
        print_banner();
        if (smoke_test) {
            std::puts("Smoke test: OK");
        }
        return 0;
    }

    pocketxp::platform::host::GraphicsHeadlessBackend gfx;
    pocketxp::host::AudioHeadless audio;
    pocketxp::host::InputHeadless input;

    const auto t_start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point t_first_frame{};
    std::chrono::steady_clock::time_point t_last_frame{};
    bool saw_frame = false;

    pocketxp::ruby::EngineRuntime* engine_ptr = nullptr;
    pocketxp::ruby::EngineOptions opts;
    opts.game_path = game_path;
    opts.save_dir = save_dir;
    opts.max_frames = max_frames;
    opts.argv0 = (argc > 0 && argv[0]) ? argv[0] : "pocketxp";
    if (profile) {
        opts.on_log = [](const std::string& msg) {
            std::fprintf(stderr, "%s\n", msg.c_str());
        };
    }
    opts.on_frame = [&input, &presses, &texts, &engine_ptr, profile, &t_first_frame, &t_last_frame, &saw_frame](
                        std::uint64_t frame_idx) {
        if (profile) {
            const auto now = std::chrono::steady_clock::now();
            if (!saw_frame) {
                t_first_frame = now;
                saw_frame = true;
            }
            t_last_frame = now;
        }
        for (const auto& ev : presses) {
            input.set_button(ev.button, false);
            const std::uint32_t vk = pocketxp::input::button_to_default_vk(ev.button);
            if (vk != 0) {
                input.set_key(vk, false);
            }
        }
        for (const auto& ev : presses) {
            if (frame_idx >= ev.start_frame && frame_idx <= ev.end_frame) {
                input.set_button(ev.button, true);
                const std::uint32_t vk = pocketxp::input::button_to_default_vk(ev.button);
                if (vk != 0) {
                    input.set_key(vk, true);
                }
            }
        }
        if (engine_ptr != nullptr) {
            for (const auto& tv : texts) {
                if (frame_idx == tv.frame) {
                    engine_ptr->push_text_input(tv.text);
                }
            }
        }
    };

    pocketxp::ruby::CRubyVm vm;
    pocketxp::ruby::EngineRuntime engine(gfx, audio, input, std::move(opts));
    engine_ptr = &engine;
    std::string init_err;
    if (!engine.init(vm, &init_err)) {
        std::fprintf(stderr, "Engine init failed: %s\n", init_err.c_str());
        return 1;
    }
    const auto t_after_init = std::chrono::steady_clock::now();

    int exit_code = 0;
    if (!game_path.empty()) {
        const auto run = engine.boot_and_run_scripts();
        if (!run.ok) {
            std::fprintf(stderr, "Ruby error (%s): %s\n",
                         run.error_class.c_str(), run.error_message.c_str());
            for (const auto& line : run.backtrace) {
                std::fprintf(stderr, "  %s\n", line.c_str());
            }
            exit_code = 1;
        }
    }

    if (exit_code == 0 && !eval_code.empty()) {
        const auto ev = engine.eval(eval_code, "(--eval)", 1);
        if (!ev.ok) {
            std::fprintf(stderr, "Eval error (%s): %s\n",
                         ev.error_class.c_str(), ev.error_message.c_str());
            for (const auto& line : ev.backtrace) {
                std::fprintf(stderr, "  %s\n", line.c_str());
            }
            exit_code = 1;
        } else if (!ev.output.empty()) {
            std::puts(ev.output.c_str());
        }
    }

    if (!dump_frame_path.empty()) {
        std::string err;
        if (!engine.save_screenshot(dump_frame_path, &err)) {
            std::fprintf(stderr, "Failed to dump frame to '%s': %s\n",
                         dump_frame_path.c_str(), err.c_str());
            exit_code = 1;
        }
    }

    const std::uint64_t frames = engine.frame_index();
    engine.shutdown();

    if (profile) {
        const auto t_end = std::chrono::steady_clock::now();
        const double total_ms =
            std::chrono::duration<double, std::milli>(t_end - t_start).count();
        const double init_ms =
            std::chrono::duration<double, std::milli>(t_after_init - t_start).count();
        const double boot_to_first_ms =
            saw_frame ? std::chrono::duration<double, std::milli>(t_first_frame - t_start).count()
                      : total_ms;
        const double frame_span_ms =
            saw_frame ? std::chrono::duration<double, std::milli>(t_last_frame - t_first_frame).count()
                      : 0.0;
        const double avg_frame_ms =
            (frames > 1 && saw_frame) ? (frame_span_ms / static_cast<double>(frames - 1)) : 0.0;
        const long rss_kb = query_peak_rss_kb();
        std::fprintf(stderr,
                     "[prof] host summary: frames=%llu init_ms=%.2f boot_ms=%.2f "
                     "frame_span_ms=%.2f total_ms=%.2f avg_frame_ms=%.3f "
                     "peak_rss_mb=%.2f peak_rss_kb=%ld exit=%d\n",
                     static_cast<unsigned long long>(frames),
                     init_ms,
                     boot_to_first_ms,
                     frame_span_ms,
                     total_ms,
                     avg_frame_ms,
                     static_cast<double>(rss_kb) / 1024.0,
                     rss_kb,
                     exit_code);
    }
    return exit_code;
}
