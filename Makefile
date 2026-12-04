CXX ?= g++
PKG_CONFIG ?= pkg-config
BUILD ?= build
CORE_PACKAGES = glib-2.0 libpcre2-8
PACKAGES = sdl2 gio-2.0 xkbcommon libdrm ncursesw $(CORE_PACKAGES)
FONT ?= freetype
AI ?= $(if $(filter diagnostic,$(FONT)),0,1)
ifeq ($(AI),1)
PACKAGES += libcurl json-c
CPPFLAGS += -DTXEDIT_AI
CHAT_OBJECT = $(BUILD)/chat.o
endif
ifeq ($(FONT),freetype)
PACKAGES += freetype2
CPPFLAGS += -DTXEDIT_FREETYPE
else ifeq ($(FONT),diagnostic)
LDLIBS += -lSDL2_test
else
$(error FONT must be freetype or diagnostic)
endif
CPPFLAGS += -D_FILE_OFFSET_BITS=64 $(shell $(PKG_CONFIG) --cflags $(PACKAGES))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PACKAGES))
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Wpedantic -pthread
LDFLAGS += -pthread
ifeq ($(ARCH),i686)
CXXFLAGS += -march=i686 -mtune=pentium-m
endif

OBJECTS = $(addprefix $(BUILD)/,main.o display.o terminal.o console_keyboard.o scanout.o ime.o fcitx.o config.o config_tui.o setup.o sleep.o document.o storage.o) $(CHAT_OBJECT)

.PHONY: all clean test check-deps
all: $(BUILD)/txedit

check-deps:
	$(PKG_CONFIG) --print-errors --exists $(PACKAGES)

$(BUILD)/txedit: $(OBJECTS)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/%.o: %.cpp | $(BUILD) check-deps
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD):
	mkdir -p $@

$(BUILD)/core-test: tests/core.cpp document.cpp storage.cpp document.hpp storage.hpp | $(BUILD)
	$(CXX) -D_FILE_OFFSET_BITS=64 $(CXXFLAGS) $(LDFLAGS) -I. $(shell $(PKG_CONFIG) --cflags $(CORE_PACKAGES)) $(filter %.cpp,$^) $(shell $(PKG_CONFIG) --libs $(CORE_PACKAGES)) -o $@

test: $(BUILD)/core-test
	$(BUILD)/core-test

clean:
	rm -rf -- $(BUILD)

-include $(OBJECTS:.o=.d)

.PHONY: rgb565-probe
rgb565-probe: $(BUILD)/txedit-rgb565-probe

$(BUILD)/txedit-rgb565-probe: tools/rgb565-probe.cpp scanout.cpp scanout.hpp | $(BUILD)
	$(CXX) -D_FILE_OFFSET_BITS=64 $(CXXFLAGS) $(LDFLAGS) $(shell $(PKG_CONFIG) --cflags libdrm) -I. $(filter %.cpp,$^) $(shell $(PKG_CONFIG) --libs libdrm) -o $@
