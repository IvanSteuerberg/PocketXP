// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace pocketxp::rgss {

// Clean-room PICA200 6-stage TEV planner for RGSS1 custom-mask transitions.
// Computes frozen-scene overlay alpha = clamp((lum + v - p * (1 + v)) / v, 0, 1)
// where v = clamp(vague, 1, 255) / 255 and lum = Rec.601 luma of mask RGB.
//
// PICA200 stage mapping:
//   Stage 0: RGB = MULTIPLY_ADD(TEXTURE1, 0.5, 0.5)
//   Stage 1: RGB = DOT3_RGB(PREVIOUS, (166, 202, 142)/255)  -> Rec.601 luma
//   Stage 2: RGB = REPLACE(TEXTURE0)                        -> frozen scene RGB
//            Alpha = (ADD or SUBTRACT)(PREVIOUS.r, |t|) * scale
//   Stages 3..5 (0..3 extra stages):
//            RGB = REPLACE(PREVIOUS)
//            Alpha = REPLACE(PREVIOUS) * scale  OR  MODULATE(PREVIOUS, const_a) * scale
struct TransitionTevAlphaStage {
    enum class Op : std::uint8_t {
        Add = 0,
        Subtract = 1,
        Replace = 2,
        Modulate = 3,
    };

    Op op = Op::Replace;
    float const_alpha = 0.0f;  // [0, 1]
    std::uint8_t scale = 1;    // 1, 2, or 4 (matches GPU_TEVSCALE_1/2/4)
};

struct TransitionTevPlan {
    static constexpr std::size_t kMaxAlphaStages = 4;  // PICA200 TEV stages 2..5
    std::array<TransitionTevAlphaStage, kMaxAlphaStages> stages{};
    std::size_t stage_count = 0;
};

inline TransitionTevPlan plan_transition_tev(float progress, std::uint32_t vague) noexcept {
    TransitionTevPlan plan{};
    const float p = std::clamp(progress, 0.0f, 1.0f);
    const std::uint32_t clamped_vague = std::clamp<std::uint32_t>(vague, 1U, 255U);
    const float v = static_cast<float>(clamped_vague) / 255.0f;
    // Target: freeze_alpha = clamp((lum - t) / v, 0, 1), where t = p * (1 + v) - v in [-v, 1].
    const float t = p * (1.0f + v) - v;
    float k = 255.0f / static_cast<float>(clamped_vague);  // in [1.0, 255.0]

    // First alpha stage (TEV stage 2): compute (lum - t) with clamping + initial scale.
    TransitionTevAlphaStage s0{};
    if (t < 0.0f) {
        s0.op = TransitionTevAlphaStage::Op::Add;
        s0.const_alpha = std::clamp(-t, 0.0f, 1.0f);
    } else {
        s0.op = TransitionTevAlphaStage::Op::Subtract;
        s0.const_alpha = std::clamp(t, 0.0f, 1.0f);
    }
    if (k >= 4.0f) {
        s0.scale = 4;
        k /= 4.0f;
    } else if (k >= 2.0f) {
        s0.scale = 2;
        k /= 2.0f;
    } else {
        s0.scale = 1;
    }
    plan.stages[plan.stage_count++] = s0;

    // Additional scale-4 stages for sharp transitions (small vague).
    while (k >= 4.0f && plan.stage_count < TransitionTevPlan::kMaxAlphaStages) {
        TransitionTevAlphaStage s{};
        s.op = TransitionTevAlphaStage::Op::Replace;
        s.const_alpha = 0.0f;
        s.scale = 4;
        plan.stages[plan.stage_count++] = s;
        k /= 4.0f;
    }

    // Final fractional multiplier stage: k in (1.0, 4.0) -> (k/4)*4 or (k/2)*2.
    if (k > 1.001f && plan.stage_count < TransitionTevPlan::kMaxAlphaStages) {
        TransitionTevAlphaStage s{};
        s.op = TransitionTevAlphaStage::Op::Modulate;
        if (k > 2.0f) {
            s.scale = 4;
            s.const_alpha = std::clamp(k / 4.0f, 0.0f, 1.0f);
        } else {
            s.scale = 2;
            s.const_alpha = std::clamp(k / 2.0f, 0.0f, 1.0f);
        }
        plan.stages[plan.stage_count++] = s;
    }
    return plan;
}

// Software 8-bit fixed-point simulator of the PICA200 TEV transition pipeline
// (for host unit testing against RGSS1 floating-point transition semantics).
inline std::uint8_t simulate_transition_tev_alpha(std::uint8_t mask_r,
                                                  std::uint8_t mask_g,
                                                  std::uint8_t mask_b,
                                                  const TransitionTevPlan& plan) noexcept {
    auto quant8 = [](float x) noexcept -> float {
        return static_cast<float>(std::clamp(std::lround(x * 255.0f), 0L, 255L)) / 255.0f;
    };

    // Stages 0..1: Bias [0,1]->[128/255,1.0] via constant 0xFF808080 then DOT3 with
    // exact unit-sum Rec.601 weights (166, 202, 142)/255.
    const float kHalf = 128.0f / 255.0f;
    const float br = quant8(std::clamp(kHalf * (mask_r / 255.0f) + kHalf, 0.0f, 1.0f));
    const float bg = quant8(std::clamp(kHalf * (mask_g / 255.0f) + kHalf, 0.0f, 1.0f));
    const float bb = quant8(std::clamp(kHalf * (mask_b / 255.0f) + kHalf, 0.0f, 1.0f));
    const float luma_raw =
        4.0f * ((br - 0.5f) * (166.0f / 255.0f - 0.5f) +
                (bg - 0.5f) * (202.0f / 255.0f - 0.5f) +
                (bb - 0.5f) * (142.0f / 255.0f - 0.5f));
    float alpha = quant8(std::clamp(luma_raw, 0.0f, 1.0f));

    for (std::size_t i = 0; i < plan.stage_count; ++i) {
        const auto& st = plan.stages[i];
        const float ca = quant8(st.const_alpha);
        switch (st.op) {
            case TransitionTevAlphaStage::Op::Add:
                alpha = std::clamp(alpha + ca, 0.0f, 1.0f);
                break;
            case TransitionTevAlphaStage::Op::Subtract:
                alpha = std::clamp(alpha - ca, 0.0f, 1.0f);
                break;
            case TransitionTevAlphaStage::Op::Replace:
                break;
            case TransitionTevAlphaStage::Op::Modulate:
                alpha = std::clamp(alpha * ca, 0.0f, 1.0f);
                break;
        }
        alpha = quant8(std::clamp(alpha * static_cast<float>(st.scale), 0.0f, 1.0f));
    }
    return static_cast<std::uint8_t>(std::clamp(std::lround(alpha * 255.0f), 0L, 255L));
}

}  // namespace pocketxp::rgss
