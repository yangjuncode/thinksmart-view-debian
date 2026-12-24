# SPDX-License-Identifier: GPL-3.0-or-later
OUT ?= ../build/voice
PKGS = gio-2.0 webrtc-audio-processing-1 libpipewire-0.3
CXXFLAGS ?= -O2 -Wall -Wextra
CXXFLAGS += -std=c++17
# Cross-build for the aarch64 image (the libraries come from the arm64 build container):
#   PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig \
#       make -B CXX=aarch64-linux-gnu-g++ OUT=../image/parts
# The native build (no CXX override) compiles thinksmart-audio-control-test for the host tests.
all: $(OUT)/thinksmart-audio-control $(OUT)/thinksmart-audioctl $(OUT)/thinksmart-speaker-prewarm
$(OUT):
	mkdir -p $@
$(OUT)/thinksmart-audio-control: control.cpp processor.hpp bus.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs $(PKGS))
$(OUT)/thinksmart-audio-control-test: control.cpp processor.hpp bus.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) -DVOICE_TEST_ALLOW_EUID $< -o $@ $$(pkg-config --cflags --libs $(PKGS))
$(OUT)/thinksmart-audioctl: ctl.cpp bus.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs gio-2.0)
$(OUT)/thinksmart-speaker-prewarm: speaker-prewarm.cpp | $(OUT)
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs libpipewire-0.3)
$(OUT)/test: test.cpp processor.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs webrtc-audio-processing-1)
check: all $(OUT)/test $(OUT)/thinksmart-audio-control-test
	$(OUT)/test
	python3 test.py $(OUT)
.PHONY: all check
