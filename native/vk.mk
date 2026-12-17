# SPDX-License-Identifier: GPL-3.0-only
DMA_XML ?= $(dir $(WAYLAND_XML))../linux-dmabuf/linux-dmabuf-v1.xml
OBJ += $(BUILD)/vk-dmabuf.o
$(BUILD)/vk.o: $(BUILD)/linux-dmabuf-client-protocol.h
$(BUILD)/linux-dmabuf-client-protocol.h: $(DMA_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/vk-dmabuf.c: $(DMA_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/vk-dmabuf.o: $(BUILD)/vk-dmabuf.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
