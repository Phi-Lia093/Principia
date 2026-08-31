CC      := gcc
CXX     := g++

# Build layout (everything under build/, nothing next to the sources):
#   build/objs/     - compiled objects (mirroring the src/ pack layout)
#   build/d/        - -MMD dependency files (flat: object names are unique)
#   build/tests/    - headless test executables
#   build/principia - the game binary itself
#   build/mkpak     - the resource-packer tool
BUILD   := build
OBJDIR  := $(BUILD)/objs
DEPDIR  := $(BUILD)/d
TESTDIR := $(BUILD)/tests

# Source layout: src/ holds one subdirectory ("pack") per subsystem - core
# (physics, config, prediction, SPK, save, archive...), render (GL viewport +
# textures), ui (ImGui dashboard), worker (prediction thread) and main (the
# game).  Headers keep flat names ("#include \"physics.h\""), resolved by one
# -I per pack.  Tests live outside src/ in test/.
SRC     := src
PACKS   := core render ui worker main
INCDIRS := $(SRC) $(addprefix $(SRC)/, $(PACKS)) third_party

CFLAGS  := -std=c99 -Wall -Wextra -O2 -g -MMD -MP \
           $(addprefix -I, $(INCDIRS)) -DGL_GLEXT_PROTOTYPES
CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -g -MMD -MP \
            $(addprefix -I, $(INCDIRS)) -Ithird_party/imgui -Ithird_party/imgui/backends
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 SDL2_ttf)
SDL_LIBS   := $(shell pkg-config --libs sdl2 SDL2_ttf)
GL_LIBS    := $(shell pkg-config --libs gl)
LZMA_LIBS  := -llzma

# Dependency output: every object's .d lands in $(DEPDIR)/<name>.d (the
# object basenames are unique across the tree).  Recursive assignment: $@ is
# only known inside the rule, so this must not expand at parse time.
DEPFLAGS = -MF $(DEPDIR)/$(notdir $(@:.o=.d))

# The default build goal is `all` (dev build).  The `release` target below is
# deliberately not the first rule, so plain `make` never triggers it; this
# guard makes that explicit.
.DEFAULT_GOAL := all

# Release build: define PRINCIPIA_RELEASE to compile ALL dev/test-only code
# out of the binary (see src/core/build.h) - the --test-* switches, --save,
# the PRINCIPIA_AUTOLAUNCH / *_BENCH / *_WARP_RATE / *_DEBUG* env hooks, the
# benchmark loop and the scripted harnesses.  Rebuilds from a clean tree:
#     make release
RELEASE_CFLAGS  := $(CFLAGS) -DPRINCIPIA_RELEASE
RELEASE_CXXFLAGS := $(CXXFLAGS) -DPRINCIPIA_RELEASE

.PHONY: release
release:
	$(MAKE) clean
	$(MAKE) CFLAGS="$(RELEASE_CFLAGS)" CXXFLAGS="$(RELEASE_CXXFLAGS)"

# Non-SDL modules: physics engine, config, prediction, camera, frames, trails,
# SPK ephemeris reader, apsides, orbital elements, i18n, save, PRAAR archive,
# packed-data VFS, hotkeys.  (tex.o - the DDS texture loader - links GL, so it
# is added to the game binary only, not to the headless test binaries.)
CORE_OBJ := $(OBJDIR)/core/physics.o $(OBJDIR)/core/config.o \
            $(OBJDIR)/core/prediction.o $(OBJDIR)/core/trail.o \
            $(OBJDIR)/core/spk.o $(OBJDIR)/core/camera.o \
            $(OBJDIR)/core/frame.o $(OBJDIR)/core/apsides.o \
            $(OBJDIR)/core/orbit.o $(OBJDIR)/core/lang.o \
            $(OBJDIR)/third_party/cJSON.o $(OBJDIR)/core/planopt.o \
            $(OBJDIR)/core/save.o $(OBJDIR)/core/challenge.o \
            $(OBJDIR)/core/pack.o $(OBJDIR)/core/histenc.o \
            $(OBJDIR)/core/vfs.o $(OBJDIR)/core/hotkey.o \
            $(OBJDIR)/core/platform.o

# Background prediction compute (SDL thread, links into the game only).
PRED_OBJ := $(OBJDIR)/worker/predworker.o

# Dear ImGui core + SDL2/SDL_Renderer backends + the control dashboard (C++).
IMGUI_OBJ := $(OBJDIR)/third_party/imgui_core_imgui.o \
             $(OBJDIR)/third_party/imgui_core_imgui_draw.o \
             $(OBJDIR)/third_party/imgui_core_imgui_tables.o \
             $(OBJDIR)/third_party/imgui_core_imgui_widgets.o \
             $(OBJDIR)/third_party/imgui_back_imgui_impl_sdl2.o \
             $(OBJDIR)/third_party/imgui_back_imgui_impl_sdlrenderer2.o
UI_OBJ := $(OBJDIR)/ui/ui.o

BINS := $(BUILD)/principia $(TESTDIR)/test_physics $(TESTDIR)/test_apsides \
        $(TESTDIR)/test_spk $(TESTDIR)/test_real $(TESTDIR)/test_orbit \
        $(TESTDIR)/test_save $(TESTDIR)/test_challenge $(TESTDIR)/test_hotkey

all: $(BINS)

# Resource packer (tools/mkpak.c -> build/mkpak).
$(BUILD)/mkpak: tools/mkpak.c $(OBJDIR)/core/pack.o $(OBJDIR)/core/platform.o
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# Pack all static config + language data into res00.dat (tools/mkpak.sh).
pack: $(BUILD)/mkpak
	tools/mkpak.sh

# Pack the planet/moon DDS textures into res01.dat - XOR-only, NO LZMA (the
# DDS are already compressed): tools/mktex.sh packs ./assets (gitignored;
# drop a new DDS there and re-run).  TEXDIR/OUT override the source dir /
# output name.
texpack: $(BUILD)/mkpak
	tools/mktex.sh

# Game: OpenGL 3.3 viewport renderer + SDL2/SDL_ttf.
$(BUILD)/principia: $(OBJDIR)/main/main.o $(OBJDIR)/render/render.o \
                    $(OBJDIR)/render/gl.o $(OBJDIR)/render/tex.o \
                    $(UI_OBJ) $(PRED_OBJ) $(CORE_OBJ) $(IMGUI_OBJ)
	@mkdir -p $(BUILD)
	$(CXX) $(CFLAGS) -o $@ $^ $(SDL_LIBS) $(GL_LIBS) $(LZMA_LIBS) -lm -lX11

# Physics test links only the non-SDL modules.
$(TESTDIR)/test_physics: $(OBJDIR)/test/test_physics.o $(CORE_OBJ)
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# Ap/Pe extraction test (no SDL).
$(TESTDIR)/test_apsides: $(OBJDIR)/test/test_apsides.o $(OBJDIR)/core/apsides.o \
                         $(OBJDIR)/core/prediction.o $(OBJDIR)/core/physics.o \
                         $(OBJDIR)/core/spk.o $(OBJDIR)/core/trail.o \
                         $(OBJDIR)/core/orbit.o $(OBJDIR)/third_party/cJSON.o \
                         $(OBJDIR)/core/platform.o
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# SPK ephemeris reader test (needs data/de440s.bsp).
$(TESTDIR)/test_spk: $(OBJDIR)/test/test_spk.o $(OBJDIR)/core/spk.o \
                     $(OBJDIR)/core/platform.o
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# Real solar-system mode test (needs data/de440s.bsp + the generated config).
$(TESTDIR)/test_real: $(OBJDIR)/test/test_real.o $(CORE_OBJ)
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# Keplerian orbital-element extraction test (no SDL).
$(TESTDIR)/test_orbit: $(OBJDIR)/test/test_orbit.o $(OBJDIR)/core/orbit.o
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# Save/load round-trip test (needs data/de440s.bsp + the generated config).
$(TESTDIR)/test_save: $(OBJDIR)/test/test_save.o $(CORE_OBJ)
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# Challenge / campaign test (no SDL; needs the config + de440s.bsp).
$(TESTDIR)/test_challenge: $(OBJDIR)/test/test_challenge.o $(CORE_OBJ)
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# Rebindable-hotkey / settings round-trip test (no SDL).
$(TESTDIR)/test_hotkey: $(OBJDIR)/test/test_hotkey.o $(CORE_OBJ)
	@mkdir -p $(TESTDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LZMA_LIBS) -lm

# One compile rule per src/ pack (deps redirected into $(DEPDIR)).
$(OBJDIR)/core/%.o: $(SRC)/core/%.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/render/%.o: $(SRC)/render/%.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/worker/%.o: $(SRC)/worker/%.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/main/%.o: $(SRC)/main/%.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/ui/ui.o: $(SRC)/ui/ui.cpp $(SRC)/ui/ui.h
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/test/%.o: test/%.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/third_party/imgui_core_%.o: third_party/imgui/%.cpp
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/third_party/imgui_back_%.o: third_party/imgui/backends/%.cpp
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/third_party/cJSON.o: third_party/cJSON.c
	@mkdir -p $(dir $@) $(DEPDIR)
	$(CC) -std=c99 -O2 -MMD -MP $(DEPFLAGS) -c -o $@ $<


test: $(BINS) pack
	$(TESTDIR)/test_physics
	$(TESTDIR)/test_apsides
	$(TESTDIR)/test_spk
	$(TESTDIR)/test_real
	$(TESTDIR)/test_orbit
	$(TESTDIR)/test_save
	$(TESTDIR)/test_challenge
	$(TESTDIR)/test_hotkey
	@mkdir -p saves
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-flow
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-fire-save
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --load /tmp/principia_fire_test.pwz@test --test-fire
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --load /tmp/principia_fire_test.pwz@test --test-drag
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-drag
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-reentry
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-plan
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-death
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-rcs
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-autoburn
	SDL_VIDEODRIVER=offscreen $(BUILD)/principia --test-campaign
	python3 tools/check_lang.py

run: $(BUILD)/principia
	$(BUILD)/principia

screenshot: $(BUILD)/principia
	$(BUILD)/principia --screenshot /tmp/principia.bmp

clean:
	rm -rf $(BUILD)

.PHONY: all test run screenshot clean

# Auto-generated dependency files (from -MMD -MP): without this include, a
# header change (e.g. physics.h's System layout) never triggers a rebuild of
# the objects that use it.
-include $(wildcard $(DEPDIR)/*.d)
