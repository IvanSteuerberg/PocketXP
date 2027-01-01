// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstring>

#include "pocketxp/version.hpp"

namespace {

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
    std::fprintf(stderr, "Usage: %s [--smoke-test | --help]\n", argv0 ? argv0 : "pocketxp");
}

}  // namespace

int main(int argc, char* argv[]) {
    bool smoke_test = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--smoke-test") == 0) {
            smoke_test = true;
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            print_banner();
            print_usage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    print_banner();
    if (smoke_test) {
        std::puts("Smoke test: OK");
    }
    return 0;
}
