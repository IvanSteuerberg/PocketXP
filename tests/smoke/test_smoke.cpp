// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstring>
#include <string>

#include "pocketxp/version.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s (%s)\n", message, expr);
        ++g_failures;
    }
}

}  // namespace

int main() {
    check(std::strcmp(pocketxp::kProjectName, "PocketXP") == 0,
          "kProjectName == \"PocketXP\"",
          "Unexpected project name");
    check(pocketxp::kProjectDescription != nullptr && std::strlen(pocketxp::kProjectDescription) > 0,
          "strlen(kProjectDescription) > 0",
          "Project description must be non-empty");
    check(pocketxp::kMilestone != nullptr && std::strlen(pocketxp::kMilestone) > 0,
          "strlen(kMilestone) > 0",
          "Milestone identifier must be non-empty");

    const std::string expected_version =
        std::to_string(pocketxp::kVersionMajor) + "." +
        std::to_string(pocketxp::kVersionMinor) + "." +
        std::to_string(pocketxp::kVersionPatch);
    check(expected_version == pocketxp::kVersionString,
          "major.minor.patch == kVersionString",
          "Version string mismatch");

    check(!pocketxp::kIs3DS, "!kIs3DS", "Host build must set kIs3DS = false");
    check(std::strcmp(pocketxp::kBuildTarget, "host") == 0,
          "kBuildTarget == \"host\"",
          "Host build must set kBuildTarget = \"host\"");

    if (g_failures > 0) {
        std::fprintf(stderr, "Smoke test failed with %d error(s).\n", g_failures);
        return 1;
    }

    std::printf("PASS: %s %s (%s, target=%s)\n",
                pocketxp::kProjectName,
                pocketxp::kVersionString,
                pocketxp::kMilestone,
                pocketxp::kBuildTarget);
    return 0;
}
