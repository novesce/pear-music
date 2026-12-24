# SPDX-License-Identifier: GPL-3.0-only
.DEFAULT_GOAL := all
CC ?= gcc
BUILD ?= build
ARCH ?= native
TUNE ?= native
WAYLAND_XML ?= $(shell pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
PROTOCOL_ROOT ?= $(abspath $(dir $(WAYLAND_XML))/../..)
DECORATION_XML ?= $(PROTOCOL_ROOT)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
CURSOR_XML ?= $(PROTOCOL_ROOT)/staging/cursor-shape/cursor-shape-v1.xml
TABLET_XML ?= $(PROTOCOL_ROOT)/stable/tablet/tablet-v2.xml
PRESENTATION_XML ?= $(PROTOCOL_ROOT)/stable/presentation-time/presentation-time.xml
GESTURES_XML ?= $(PROTOCOL_ROOT)/unstable/pointer-gestures/pointer-gestures-unstable-v1.xml
LAYER_SHELL_XML ?= protocols/wlr-layer-shell-unstable-v1.xml
DEPS := wayland-client vulkan libpng freetype2 harfbuzz fontconfig fribidi libjpeg libcurl jansson xkbcommon openssl zlib
CPPFLAGS += -D_GNU_SOURCE -I. -I$(BUILD) $(shell pkg-config --cflags $(DEPS))
CFLAGS += -std=c11 -O3 -march=$(ARCH) -mtune=$(TUNE) -flto=auto -fuse-linker-plugin -fno-plt \
 -fvisibility=hidden -fipa-pta -fomit-frame-pointer -fno-semantic-interposition -ffunction-sections \
 -fdata-sections -fstack-protector-strong -fstack-clash-protection -Wall -Wextra -Wformat=2 \
 -Werror=implicit-function-declaration -Werror=return-type $(PROFILE)
ifeq ($(shell $(CC) -dumpmachine |cut -d- -f1),x86_64)
CFLAGS += -fcf-protection=full
endif
LDFLAGS += -Wl,--gc-sections,-O1,--as-needed,-z,relro,-z,now,-z,noexecstack
# Package builds can use a static JPEG archive across distributions with
# different JPEG sonames. Source builds keep the host's default shared library.
JPEG_LIBS ?= $(shell pkg-config --libs libjpeg)
LDLIBS += $(shell pkg-config --libs $(filter-out libjpeg,$(DEPS))) $(JPEG_LIBS) -lm -ldl
SRC = text.c spicy_lyrics.c preferences.c smart.c keys.c theme.c gecko.c panels.c studio.c cast.c cast_wire.c airplay2.c cider_runtime.c apple_api.c cider.c controls.c scrobble.c plugins.c room.c fm.c community.c output.c library.c lyrics.c mix.c discord.c download.c folder.c main.c ui.c runtime.c local.c player.c queue.c catalog.c editorial.c net.c firefox.c portable.c ring.c topology.c raster.c shm.c deeplink.c rpc.c tray.c desktop.c popover.c a11y.c motion_cover.c updater.c $(wildcard vk*.c) lyric_timeline.c songinfo.c page_layout.c pages.c http.c remote.c mcp_bridge.c remote_tls.c
# Invented complex-script titles and lyrics for PEAR_SNAPSHOT_SCRIPTS.
SRC += script_sample.c
SRC += power.c page_cache.c cover_cache.c translate.c
SRC += touch.c player_screen.c x11.c software_glass.c
$(BUILD)/player_screen.o: $(BUILD)/xdg-shell-client-protocol.h
SRC += replay.c replay_panel.c
DBUS ?= $(shell pkg-config --exists dbus-1 && echo 1 || echo 0)
ifeq ($(DBUS),1)
DEPS += dbus-1
CPPFLAGS += -DPEAR_DBUS
SRC += media.c
endif
OBJ = $(patsubst %.c,$(BUILD)/%.o,$(SRC)) $(BUILD)/xdg.o $(BUILD)/decoration.o $(BUILD)/cursor.o $(BUILD)/tablet.o $(BUILD)/presentation.o $(BUILD)/gestures.o $(BUILD)/wlr-layer-shell.o $(BUILD)/assets.o $(BUILD)/pack.o $(BUILD)/glass_math.o
-include vk.mk
.PHONY: all clean shaders check pgo-generate pgo-use pgo-train
all: $(BUILD)/pear-native
$(BUILD):
	mkdir -p $@
$(BUILD)/%.spv: shaders/%.spvasm | $(BUILD)
	spirv-as --target-env vulkan1.4 $< -o $@
	@if command -v spirv-opt >/dev/null 2>&1; then spirv-opt -O --target-env=vulkan1.4 $@ -o $@; fi
	spirv-val --target-env vulkan1.4 $@
$(BUILD)/shaders.h: $(BUILD)/blur.spv $(BUILD)/glass.spv
	@set -e; { for f in blur glass; do \
	  echo "_Alignas(4) static const unsigned char $$f"_spv"[] = {"; \
	  od -An -v -tu1 $(BUILD)/$$f.spv | awk '{for(i=1;i<=NF;i++) printf "%s,",$$i;print ""}'; \
	  echo '};'; done; } >$@.tmp
	mv $@.tmp $@
shaders: $(BUILD)/shaders.h
$(BUILD)/xdg-shell-client-protocol.h: $(WAYLAND_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/xdg.c: $(WAYLAND_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/xdg.o: $(BUILD)/xdg.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/decoration.h: $(DECORATION_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/decoration.c: $(DECORATION_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/cursor-shape.h: $(CURSOR_XML) | $(BUILD)
	wayland-scanner client-header $< $@
# The shape manager also references zwp_tablet_tool_v2 in its interface table.
$(BUILD)/cursor.c: $(CURSOR_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/tablet.c: $(TABLET_XML) | $(BUILD)
	wayland-scanner private-code $< $@
# Presentation feedback times each frame's scanout for animation sampling.
$(BUILD)/presentation-time.h: $(PRESENTATION_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/presentation.c: $(PRESENTATION_XML) | $(BUILD)
	wayland-scanner private-code $< $@
# Touchpad hold gestures stop a coasting list (pointer-gestures v3).
$(BUILD)/pointer-gestures.h: $(GESTURES_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/gestures.c: $(GESTURES_XML) | $(BUILD)
	wayland-scanner private-code $< $@
# Floating Wayland layer-shell tray mini-player popover (wlr-layer-shell v4).
$(BUILD)/wlr-layer-shell.h: $(LAYER_SHELL_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/wlr-layer-shell.c: $(LAYER_SHELL_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/wlr-layer-shell.o: $(BUILD)/wlr-layer-shell.c $(BUILD)/xdg-shell-client-protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/decoration.o $(BUILD)/cursor.o $(BUILD)/tablet.o $(BUILD)/presentation.o $(BUILD)/gestures.o: $(BUILD)/%.o: $(BUILD)/%.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/popover.o: $(BUILD)/wlr-layer-shell.h $(BUILD)/xdg-shell-client-protocol.h
$(BUILD)/main.o: $(BUILD)/decoration.h $(BUILD)/xdg-shell-client-protocol.h $(BUILD)/cursor-shape.h \
	$(BUILD)/presentation-time.h $(BUILD)/pointer-gestures.h $(BUILD)/wlr-layer-shell.h
$(patsubst %.c,$(BUILD)/%.o,$(wildcard vk*.c)): $(BUILD)/shaders.h
$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
$(BUILD)/%.o: %.S | $(BUILD)
	$(CC) $(CPPFLAGS) -c $< -o $@
# Keep the raster with the source so end users don't need librsvg to build.
.PHONY: note-mask
note-mask:
	rsvg-convert --height 512 --page-width 512 --page-height 512 --left 45.23 ../assets/pear-music-note-white.svg -o ../assets/pear-music-note.png
$(BUILD)/assets.o: tools/icons.png ../assets/plugins/rehearsal.json ../assets/plugins/liner-notes.json ../assets/pear-music.png ../assets/pear-music-note.png ../assets/fonts/GoogleSans.ttf $(wildcard ../src/Apple/*.js) favorite.js
$(BUILD)/pear-native: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)
# Optional integration test on a Wayland laptop with two supported GPUs.
$(BUILD)/pear-switch-test: tests/charger.c $(filter-out $(BUILD)/power.o,$(OBJ))
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)
.PHONY: check-gpu-switch
check-gpu-switch: $(BUILD)/pear-switch-test
	PEAR_BENCH_SCROLL=1 PEAR_SMOKE_MS=5200 $(RUN) $< --smoke 2>$(BUILD)/gpu-switch.log
	cat $(BUILD)/gpu-switch.log
	grep -q 'Pear GPU switched on battery' $(BUILD)/gpu-switch.log
	grep -q 'Pear GPU switched on AC' $(BUILD)/gpu-switch.log
	! grep -E 'GPU (preparation|switch) failed|using software rendering' $(BUILD)/gpu-switch.log
$(BUILD)/ring-test: tests/ring.c ring.c topology.c ring.h sys.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/ring.c ring.c topology.c
$(BUILD)/queue-test: tests/queue.c $(BUILD)/queue.o $(BUILD)/runtime.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -lm
SUITES := text blend raster shm frame_clock scroll style_import smart keys gecko prepare cast airplay2 continuous studio sing ring queue local folder library lyrics spicy_lyrics discord mix level download output plugins room fm community scrobble cider apple_api catalog deeplink rpc a11y popover theme updater glass_math cider_options cider_views songinfo page_layout pages http mcp_bridge remote
SUITES += gpu_policy software_glass touch player_screen widget_board
SUITES += replay replay_panel covers playlist_panel visible queue_drawer lyric_find translate
TESTS := $(addprefix $(BUILD)/,$(addsuffix -test,$(SUITES)))
.PHONY: binaries check check-cpu
binaries: all $(TESTS) $(BUILD)/ff-test $(BUILD)/gpu-test
# Everything that needs neither a GPU nor a desktop session. CI runs this.
check-cpu: $(TESTS) $(BUILD)/ff-test
	@set -e; for name in $(TESTS); do $(RUN) $$name; done
	$(RUN) $(BUILD)/ff-test --unit
check: binaries check-cpu
	$(RUN) $(BUILD)/gpu-test
	$(RUN) $(BUILD)/pear-native --test

BASE_TEST := $(BUILD)/ring.o $(BUILD)/topology.o $(BUILD)/runtime.o
CATALOG_TEST := $(BUILD)/catalog.o $(BUILD)/page_cache.o $(BUILD)/cover_cache.o
LOCAL_TEST := $(BASE_TEST) $(BUILD)/local.o $(BUILD)/mix.o $(BUILD)/output.o
$(BUILD)/software_glass-test: tests/software_glass.c $(BUILD)/software_glass.o $(BUILD)/runtime.o $(BUILD)/raster.o
$(BUILD)/text-test: tests/text.c $(BUILD)/text.o $(BUILD)/assets.o
$(BUILD)/mix-test: tests/mix.c $(LOCAL_TEST)
$(BUILD)/library-test: tests/library.c $(LOCAL_TEST) $(CATALOG_TEST) $(BUILD)/library.o $(BUILD)/queue.o
$(BUILD)/download-test: tests/download.c $(LOCAL_TEST) $(BUILD)/download.o $(CATALOG_TEST) $(BUILD)/library.o
$(BUILD)/visible-test: tests/visible.c $(BUILD)/queue.o $(BUILD)/runtime.o
$(BUILD)/queue_drawer-test: tests/queue_drawer.c $(BUILD)/queue.o $(BUILD)/runtime.o
$(BUILD)/lyric_find-test: tests/lyric_find.c $(BASE_TEST) $(BUILD)/lyrics.o $(BUILD)/spicy_lyrics.o
$(BUILD)/translate-test: tests/translate.c $(BASE_TEST) $(BUILD)/translate.o
$(BUILD)/lyrics-test: tests/lyrics.c $(BASE_TEST) $(BUILD)/lyrics.o $(BUILD)/lyric_timeline.o
$(BUILD)/songinfo-test: tests/songinfo.c $(BASE_TEST) $(BUILD)/songinfo.o $(CATALOG_TEST)
$(BUILD)/spicy_lyrics-test: tests/spicy_lyrics.c $(BUILD)/spicy_lyrics.o
$(BUILD)/apple_api-test: LDFLAGS += -Wl,--wrap=execv
$(BUILD)/catalog-test: tests/catalog.c $(BASE_TEST) $(CATALOG_TEST) $(BUILD)/queue.o $(BUILD)/mix.o $(BUILD)/editorial.o $(BUILD)/pages.o
$(BUILD)/covers-test: tests/covers.c $(BASE_TEST) $(CATALOG_TEST)
$(BUILD)/page_layout-test: tests/page_layout.c $(BUILD)/page_layout.o
$(BUILD)/pages-test: tests/pages.c $(BASE_TEST) $(BUILD)/pages.o $(BUILD)/page_layout.o
$(BUILD)/deeplink-test: tests/deeplink.c $(BASE_TEST) $(BUILD)/deeplink.o
RPC_TEST := $(BASE_TEST) $(BUILD)/mcp_bridge.o $(BUILD)/rpc.o $(BUILD)/http.o $(BUILD)/remote.o $(BUILD)/remote_tls.o $(BUILD)/room.o $(BUILD)/cider.o $(BUILD)/cider_runtime.o $(BUILD)/lyrics.o $(BUILD)/theme.o $(BUILD)/desktop.o
$(BUILD)/rpc-test: tests/rpc.c $(RPC_TEST)
$(BUILD)/remote-test: tests/remote.c $(RPC_TEST)
$(BUILD)/mcp_bridge-test: tests/mcp_bridge.c $(RPC_TEST)
$(BUILD)/http-test: tests/http.c $(BUILD)/http.o
$(BUILD)/a11y-test: tests/a11y.c $(BASE_TEST) $(BUILD)/a11y.o
$(BUILD)/popover-test: tests/popover.c $(BASE_TEST) $(BUILD)/popover.o $(BUILD)/wlr-layer-shell.o $(BUILD)/xdg.o $(BUILD)/shm.o $(BUILD)/text.o $(BUILD)/assets.o $(BUILD)/desktop.o $(BUILD)/motion_cover.o
$(BUILD)/theme-test: tests/theme.c $(BASE_TEST) $(BUILD)/theme.o $(BUILD)/desktop.o
$(BUILD)/updater-test: tests/updater.c $(BASE_TEST) $(BUILD)/updater.o
$(BUILD)/apple_api-test: tests/apple_api.c $(BASE_TEST) $(BUILD)/apple_api.o
$(BUILD)/cider-test: tests/cider.c $(BASE_TEST) $(BUILD)/cider.o $(BUILD)/cider_runtime.o $(BUILD)/lyrics.o
$(BUILD)/style_import-test: tests/style_import.c style_import.h theme.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@ -ljansson
$(BUILD)/frame_clock-test: tests/frame_clock.c frame_clock.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@
$(BUILD)/cider_options-test: tests/cider_options.c cider_options_gen.h preferences.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@ -ljansson
$(BUILD)/glass_math-test: tests/glass_math.c $(BUILD)/glass_math.o $(BUILD)/portable.o | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -lm
$(BUILD)/blend-test: tests/blend.c blend.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@
$(BUILD)/level-test: tests/level.c level.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@ -lm
$(BUILD)/scroll-test: tests/scroll.c scroll.h responsive.h motion.h sleeve_motion.h seekbar.h scanout.h frame_stats.h controls.h app.h preferences.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@ -lm
$(BUILD)/shm-test: tests/shm.c shm.c shm.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@ -lwayland-client
$(BUILD)/raster-test: tests/raster.c $(BUILD)/raster.o
$(BUILD)/raster-test: LDLIBS += -pthread
$(BUILD)/smart-test: tests/smart.c $(BASE_TEST) $(BUILD)/smart.o
$(BUILD)/replay-test: tests/replay.c $(BUILD)/replay.o
$(BUILD)/replay_panel-test: tests/replay_panel.c $(BUILD)/replay_panel.o $(BUILD)/replay.o $(BUILD)/runtime.o
$(BUILD)/keys-test: tests/keys.c $(BUILD)/keys.o
$(BUILD)/gecko-test: tests/gecko.c $(BUILD)/gecko.o $(BASE_TEST)
$(BUILD)/gecko-test: LDFLAGS += -Wl,--wrap=execve
$(BUILD)/cast-test: tests/cast.c $(BUILD)/cast.o $(BUILD)/cast_wire.o $(BUILD)/lyrics.o $(BUILD)/output.o $(BASE_TEST)
$(BUILD)/cast-test: LDFLAGS += -Wl,--wrap=execv
$(BUILD)/airplay2-test: tests/airplay2.c $(BUILD)/airplay2.o $(BUILD)/output.o $(BASE_TEST)
$(BUILD)/airplay2-test: LDFLAGS += -Wl,--wrap=execv
$(BUILD)/continuous-test: tests/continuous.c $(LOCAL_TEST) $(BUILD)/player.o $(BUILD)/queue.o
$(BUILD)/studio-test: tests/studio.c $(BASE_TEST) $(BUILD)/studio_dsp.o $(BUILD)/sing.o $(BUILD)/kemar.o $(BUILD)/mix.o
$(BUILD)/sing-test: tests/sing.c $(BASE_TEST) $(BUILD)/studio_dsp.o $(BUILD)/sing.o $(BUILD)/kemar.o $(BUILD)/mix.o
$(BUILD)/kemar.o: ../decoder/assets/kemar-7.1.4.f32le
$(BUILD)/studio_dsp.o $(BUILD)/sing.o: CFLAGS += -fopenmp-simd -fcx-limited-range
.PHONY: workers
workers: $(BUILD)/pear-cider-worker $(BUILD)/pear-studio-worker $(BUILD)/studio-route-test
$(BUILD)/studio-route-test: tests/studio-route.c $(BASE_TEST) $(BUILD)/studio.o $(BUILD)/output.o $(BUILD)/queue.o $(BUILD)/mix.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)
$(BUILD)/pear-cider-worker: cider_worker.c ../src/Cider/host.js | $(BUILD)
	$(CC) -D_GNU_SOURCE $(CFLAGS) $(LDFLAGS) $< -o $@ -ldl
$(BUILD)/pear-studio-worker: studio_worker.c $(BUILD)/studio_dsp.o $(BUILD)/sing.o $(BUILD)/kemar.o $(BUILD)/mix.o $(BUILD)/runtime.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -lpulse -pthread -lm
$(BUILD)/plugins-test: tests/plugins.c $(BASE_TEST) $(BUILD)/plugins.o $(BUILD)/assets.o
$(BUILD)/discord-test: tests/discord.c $(BASE_TEST) $(BUILD)/discord.o
$(BUILD)/output-test: tests/output.c $(BASE_TEST) $(BUILD)/output.o
$(BUILD)/output-test: LDFLAGS += -Wl,--wrap=execv
$(BUILD)/room-test: tests/room.c $(BASE_TEST) $(BUILD)/room.o
$(BUILD)/fm-test: tests/fm.c $(BASE_TEST) $(BUILD)/fm.o $(BUILD)/room.o
$(BUILD)/community-test: tests/community.c $(BASE_TEST) $(BUILD)/community.o $(BUILD)/room.o
$(BUILD)/scrobble-test: tests/scrobble.c $(BASE_TEST) $(BUILD)/scrobble.o
$(BUILD)/cider_views-test: tests/cider_views.c cider_views_gen.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@
$(BUILD)/touch-test: tests/touch.c $(BUILD)/touch.o
$(BUILD)/player_screen-test: tests/player_screen.c
$(BUILD)/widget_board-test: tests/widget_board.c
$(BUILD)/playlist_panel-test: tests/playlist_panel.c $(BUILD)/panels.o $(BASE_TEST)
$(filter-out $(BUILD)/shm-test $(BUILD)/blend-test $(BUILD)/level-test $(BUILD)/scroll-test $(BUILD)/frame_clock-test $(BUILD)/style_import-test $(BUILD)/prepare-test $(BUILD)/ring-test $(BUILD)/queue-test $(BUILD)/local-test $(BUILD)/folder-test $(BUILD)/glass_math-test $(BUILD)/cider_options-test $(BUILD)/cider_views-test $(BUILD)/gpu_policy-test,$(TESTS)):
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)
pgo-generate:
	rm -rf $(BUILD)/pgo
	$(MAKE) -B all PROFILE=-fprofile-generate=$(abspath $(BUILD))/pgo
pgo-train:
	$(BUILD)/pear-native --test
pgo-use:
	@test -d $(BUILD)/pgo && find $(BUILD)/pgo -name '*.gcda' |grep -q .
	$(MAKE) -B all PROFILE="-fprofile-use=$(abspath $(BUILD))/pgo -fprofile-correction"
clean:
	rm -rf $(BUILD)
-include $(OBJ:.o=.d) $(BUILD)/studio_dsp.d $(BUILD)/sing.d
$(BUILD)/gpu_policy-test: tests/gpu_policy.c gpu_policy.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@
$(BUILD)/gpu-test: tests/gpu.c
$(BUILD)/bench-optics: tools/bench-optics.c
$(BUILD)/gpu-test $(BUILD)/bench-optics: $(BUILD)/power.o $(BUILD)/runtime.o $(BUILD)/software_glass.o $(BUILD)/vk.o $(BUILD)/vk-dmabuf.o $(BUILD)/pack.o $(BUILD)/portable.o $(BUILD)/raster.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -lvulkan -lwayland-client -lm
$(BUILD)/local-test: tests/local.c $(BUILD)/local.o $(BUILD)/mix.o $(BUILD)/output.o $(BUILD)/ring.o $(BUILD)/topology.o $(BUILD)/runtime.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -ljansson -lm
$(BUILD)/ff-test: tests/firefox.c
$(BUILD)/favorite-live-test: tests/favorite-live.c
$(BUILD)/favorite-live-test $(BUILD)/ff-test: $(BUILD)/firefox.o $(BUILD)/output.o $(BUILD)/ring.o $(BUILD)/topology.o $(BUILD)/runtime.o $(BUILD)/assets.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ -lcurl -ljansson -lm
$(BUILD)/prepare-test: tests/prepare.c firefox.c firefox.h $(BUILD)/output.o $(BASE_TEST) $(BUILD)/assets.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=curl_ws_send $< $(filter %.o,$^) -o $@ -lcurl -ljansson -lm
.PHONY: ff-check
ff-check: $(BUILD)/ff-test
	$(BUILD)/ff-test
$(BUILD)/folder-test: tests/folder.c $(BUILD)/folder.o $(BUILD)/mix.o $(BUILD)/output.o $(BUILD)/library.o $(BUILD)/queue.o $(CATALOG_TEST) $(BUILD)/local.o $(BUILD)/ring.o $(BUILD)/topology.o $(BUILD)/runtime.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)
