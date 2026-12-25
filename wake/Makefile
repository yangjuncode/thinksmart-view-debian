# SPDX-License-Identifier: GPL-3.0-or-later
OUT ?= ../build/wake
NCNN ?= ../../build/wake-lab/native
MODEL_DIR ?= ../../build/wake-lab/export
SHERPA_MODEL_DIR ?= ../../build/wake-lab/sherpa-kws/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01
SHERPA_LIB ?= ../../build/wake-lab/venv/lib/python3.12/site-packages/sherpa_onnx/lib/libsherpa-onnx-c-api.so
PKGS = gio-2.0 glib-2.0
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic -Wshadow
CXXFLAGS += -std=c++17
CORE = pipeline.cpp config.cpp speaker_store.cpp
WORKER = speaker_worker.cpp
HEADERS = pcm.hpp ring_buffer.hpp energy_gate.hpp boundary.hpp debug_recorder.hpp kws_engine.hpp speaker_engine.hpp \
          speaker_store.hpp config.hpp pipeline.hpp
MODELS = models.cpp fbank.cpp
MODEL_HEADERS = models.hpp fbank.hpp pcm.hpp boundary.hpp energy_gate.hpp kws_engine.hpp speaker_engine.hpp
MODEL_TOOLS = $(OUT)/test_models $(OUT)/bench_models $(OUT)/replay
MODEL_INCLUDES = -I. -isystem $(NCNN)/include -isystem $(NCNN)/include/ncnn
CAPTURE_PKGS = libpipewire-0.3 gio-2.0 glib-2.0
CAPTURE_FLAGS = -I. $(patsubst -I%,-isystem %,$(shell pkg-config --cflags-only-I $(CAPTURE_PKGS))) -pthread
CAPTURE_LIBS = $(shell pkg-config --libs $(CAPTURE_PKGS))
CAPTURE_HEADERS = audio_capture.hpp pcm.hpp

KEYWORDS = keyword_store.cpp pinyin.cpp pinyin_table.cpp
KEYWORD_HEADERS = keyword_store.hpp pinyin.hpp
DAEMON_SOURCES = daemon.cpp audio_capture.cpp package.cpp settings.cpp sherpa_spotter.cpp $(KEYWORDS) $(WORKER) $(CORE) $(MODELS)
DAEMON_HEADERS = $(HEADERS) $(MODEL_HEADERS) $(CAPTURE_HEADERS) $(KEYWORD_HEADERS) package.hpp bus.hpp \
                 settings.hpp sherpa_spotter.hpp speaker_worker.hpp
WAKE = $(OUT)/thinksmart-wakeword
CTL = $(OUT)/thinksmart-wakectl

all: production
production: $(WAKE) $(CTL)

$(WAKE)-test: EXTRA_FLAGS = -DWAKE_TEST_ALLOW_EUID
$(WAKE) $(WAKE)-test: $(DAEMON_SOURCES) $(DAEMON_HEADERS) $(NCNN)/lib/libncnn.a | $(OUT)
	$(CXX) $(CXXFLAGS) $(EXTRA_FLAGS) $(MODEL_INCLUDES) $(CAPTURE_FLAGS) $(DAEMON_SOURCES) -o $@ \
		$(NCNN)/lib/libncnn.a $(CAPTURE_LIBS) $$(pkg-config --cflags --libs json-c) -ldl

$(OUT)/test_keywords: tests/test_keywords.cpp $(KEYWORDS) $(KEYWORD_HEADERS) | $(OUT)
	$(CXX) $(CXXFLAGS) -I. tests/test_keywords.cpp $(KEYWORDS) -o $@ \
		$$(pkg-config --cflags --libs json-c gio-2.0 glib-2.0)

check-keywords: $(OUT)/test_keywords
	$(OUT)/test_keywords

$(CTL): ctl.cpp bus.hpp settings.cpp settings.hpp config.cpp config.hpp package.hpp pcm.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) ctl.cpp settings.cpp config.cpp -o $@ $$(pkg-config --cflags --libs $(PKGS))

check-dbus: $(WAKE) $(WAKE)-test $(CTL)
	python3 tests/test_dbus.py $(OUT) $(PACKAGE_DIR)

.PHONY: check-events
check-events: $(WAKE)-test $(CTL)
	@test -n "$(PACKAGE_DIR)" || { echo 'Set PACKAGE_DIR to the staged KWS package'; exit 1; }
	@test -z "$(WORD_DIR)" || test -n "$(FIXTURE_DIR)" || { echo 'Set FIXTURE_DIR with WORD_DIR'; exit 1; }
	WAKE_WORDS="$(WORD_DIR)" WAKE_FIXTURES="$(FIXTURE_DIR)" python3 tests/test_events.py $(OUT) $(PACKAGE_DIR) $(MODEL_DIR)/input.s16

$(OUT):
	mkdir -p $@

$(OUT)/test_pipeline: tests/test_pipeline.cpp $(CORE) $(HEADERS) | $(OUT)
	$(CXX) $(CXXFLAGS) -I. tests/test_pipeline.cpp $(CORE) -o $@ \
		$$(pkg-config --cflags --libs gio-2.0 glib-2.0)

$(MODEL_TOOLS): $(OUT)/%: tests/%.cpp $(MODELS) sherpa_spotter.cpp sherpa_spotter.hpp $(MODEL_HEADERS) $(NCNN)/lib/libncnn.a | $(OUT)
	$(CXX) $(CXXFLAGS) $(MODEL_INCLUDES) $< $(MODELS) sherpa_spotter.cpp -o $@ \
		$(NCNN)/lib/libncnn.a -pthread -ldl

$(OUT)/test_capture: tests/test_capture.cpp audio_capture.cpp $(CAPTURE_HEADERS) | $(OUT)
	$(CXX) $(CXXFLAGS) $(CAPTURE_FLAGS) tests/test_capture.cpp audio_capture.cpp -o $@ $(CAPTURE_LIBS)

check-capture: $(OUT)/test_capture
	$(OUT)/test_capture

$(OUT)/test_settings: tests/test_settings.cpp settings.cpp settings.hpp config.cpp config.hpp package.hpp pcm.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) -I. tests/test_settings.cpp settings.cpp config.cpp -o $@ \
		$$(pkg-config --cflags --libs gio-2.0 glib-2.0)

check-settings: $(OUT)/test_settings
	$(OUT)/test_settings

$(OUT)/test_worker: tests/test_worker.cpp $(WORKER) speaker_worker.hpp pipeline.hpp speaker_engine.hpp pcm.hpp | $(OUT)
	$(CXX) $(CXXFLAGS) -I. tests/test_worker.cpp $(WORKER) -o $@ -pthread

check-worker: $(OUT)/test_worker
	$(OUT)/test_worker

VOICE ?= ../build/voice
GRAPH_TOOLS = $(VOICE)/thinksmart-audio-control-test $(VOICE)/thinksmart-audioctl

$(OUT)/wake-graph-client: tests/graph_client.cpp audio_capture.cpp $(CAPTURE_HEADERS) | $(OUT)
	$(CXX) $(CXXFLAGS) $(CAPTURE_FLAGS) tests/graph_client.cpp audio_capture.cpp -o $@ $(CAPTURE_LIBS)

$(GRAPH_TOOLS):
	$(MAKE) -C ../voice OUT=$(abspath $(VOICE)) $(abspath $@)

check-graph: $(OUT)/wake-graph-client $(GRAPH_TOOLS)
	python3 tests/test_graph.py $(OUT) $(VOICE)

model-tools: $(MODEL_TOOLS)

check-core: $(OUT)/test_pipeline
	$(OUT)/test_pipeline

check-models: $(OUT)/test_models
	THINKSMART_SHERPA_MODEL_DIR=$(SHERPA_MODEL_DIR) THINKSMART_SHERPA_LIB=$(SHERPA_LIB) \
		$(OUT)/test_models $(MODEL_DIR)

check: check-core check-capture check-settings check-keywords check-worker check-dbus check-graph
ifneq ($(strip $(PACKAGE_DIR)),)
check: check-events
endif

clean:
	rm -f $(OUT)/test_pipeline $(MODEL_TOOLS) $(OUT)/test_capture $(OUT)/test_settings $(OUT)/test_worker \
		$(OUT)/test_keywords $(OUT)/wake-graph-client $(WAKE) $(WAKE)-test $(CTL)

.PHONY: all production check check-core check-models check-capture check-settings check-worker check-graph check-dbus \
	check-events check-keywords model-tools clean
