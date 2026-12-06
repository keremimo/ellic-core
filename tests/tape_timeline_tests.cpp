// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "halfband_tests.h"
#include "tape_timeline_tests.h"
int main() {
    tape_timeline_tests();
    halfband_tests();
    std::puts("tape timeline ok");
}
