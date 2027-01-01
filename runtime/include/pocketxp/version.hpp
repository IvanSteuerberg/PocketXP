// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace pocketxp {

inline constexpr const char* kProjectName = "PocketXP";
inline constexpr const char* kProjectDescription = "Open-Source RGSS1 Runtime";
inline constexpr const char* kMilestone = "M0";

inline constexpr std::uint32_t kVersionMajor = 0;
inline constexpr std::uint32_t kVersionMinor = 1;
inline constexpr std::uint32_t kVersionPatch = 0;
inline constexpr const char* kVersionString = "0.1.0";

#if defined(POCKETXP_TARGET_3DS) || defined(__3DS__)
inline constexpr bool kIs3DS = true;
inline constexpr const char* kBuildTarget = "3ds";
#else
inline constexpr bool kIs3DS = false;
inline constexpr const char* kBuildTarget = "host";
#endif

#if defined(POCKETXP_BUILD_TYPE)
inline constexpr const char* kBuildType = POCKETXP_BUILD_TYPE;
#else
inline constexpr const char* kBuildType = "Unknown";
#endif

}  // namespace pocketxp
