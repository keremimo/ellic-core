# SPDX-License-Identifier: MIT
# Copyright (C) 2026 Kerem Kilic (Ellic Studio)
# The core's own tests (tests/core_tests.cpp) against the core's sources that
# need no JUCE, on Linux: `make test`, from tests/test_core.py or a product's
# build (./build.sh in melodee-sample and melodee-move run it in their build
# images). Products build the core through core.mk, never through this file.
CORE := .
.DEFAULT_GOAL := test
include core.mk
CXX ?= g++
CXXFLAGS := -std=c++17 -O2 -pthread -Wall -Wextra -Werror -MMD -MP
JUCE_SOURCES := $(shell grep -l juce $(CORE_SOURCES))
TEST_SOURCES := $(filter-out $(JUCE_SOURCES),$(CORE_SOURCES)) tests/core_tests.cpp
TEST_OBJECTS := $(patsubst %.cpp,build/obj/%.o,$(TEST_SOURCES))

.PHONY: test test-tape test-waveform
test-waveform: build/waveform-tests
	build/waveform-tests
build/waveform-tests: tests/waveform_tests.cpp tests/waveform_tests.h src/melodee/engine/waveform_data.h src/melodee/engine/waveform_data.cpp
	@mkdir -p $(@D)
	$(CXX) $(CORE_CPPFLAGS) $(CXXFLAGS) tests/waveform_tests.cpp src/melodee/engine/waveform_data.cpp -o $@

test-tape: build/tape-timeline-tests
	build/tape-timeline-tests
build/tape-timeline-tests: tests/tape_timeline_tests.cpp tests/tape_timeline_tests.h src/melodee/engine/tape_timeline.h src/melodee/engine/tape_pages.h tests/halfband_tests.h src/melodee/engine/halfband.h
	@mkdir -p $(@D)
	$(CXX) $(CORE_CPPFLAGS) $(CXXFLAGS) $< -o $@

test: build/core-tests
	build/core-tests
build/core-tests: $(TEST_OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@
STOCK_OBJECTS := $(patsubst %.cpp,build/obj/%.o,$(CORE_STOCK_SOURCES))
$(STOCK_OBJECTS): CXXFLAGS += $(CORE_STOCK_FLAGS)
$(STOCK_OBJECTS): core.mk
build/obj/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CORE_CPPFLAGS) $(CXXFLAGS) -c $< -o $@
-include $(TEST_OBJECTS:.o=.d)
