/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_GFX_VOP2_H
#define PIE_GFX_VOP2_H
#include <stddef.h>
#include <stdbool.h>
#include <pie/display.h>
#include "include/PIEVOP2.h"

struct pie_vop2_io {
	void *context;
	uint32_t (*read)(void *, uint32_t);
	void (*write)(void *, uint32_t, uint32_t);
};
struct pie_vop2_storage {
	uint64_t bus, length;
	uint32_t width, height, stride, depth;
};

static inline uint32_t
pie_vop2_value(const pie_boot_display_recovery_t *image, unsigned index)
{
	return image->registers[index].value;
}

static inline bool
pie_vop2_image_valid(const pie_boot_display_t *display, const pie_boot_display_recovery_t *image,
    const struct pie_vop2_storage *storage)
{
	const uint64_t required = PIE_DISPLAY_KNOWN_CONTROLLER | PIE_DISPLAY_KNOWN_PORT |
	    PIE_DISPLAY_KNOWN_CONNECTOR | PIE_DISPLAY_KNOWN_ACTIVE | PIE_DISPLAY_KNOWN_TIMING |
	    PIE_DISPLAY_KNOWN_CLOCK | PIE_DISPLAY_KNOWN_POLARITY | PIE_DISPLAY_KNOWN_FORMAT |
	    PIE_DISPLAY_KNOWN_FRAMEBUFFER | PIE_DISPLAY_CHECKED_REGISTERS;
	if (display == NULL || image == NULL || storage == NULL ||
	    display->version != PIE_BOOT_DISPLAY_VERSION || display->size != sizeof(*display) ||
	    display->generation == 0 || (display->known & required) != required ||
	    display->controller != PIE_DISPLAY_CONTROLLER_VOP2 || display->controller_index != 0 || display->port != 1 ||
	    image->version != PIE_BOOT_DISPLAY_RECOVERY_VERSION || image->size != sizeof(*image) ||
	    image->generation != display->generation || image->controller != display->controller ||
	    image->controller_index != display->controller_index || image->port != display->port ||
	    image->coverage != PIE_DISPLAY_RECOVERY_VOP2_FULL || image->reserved != 0 ||
	    image->register_count != PIE_BOOT_VOP2_RECOVERY_REGISTER_COUNT) {
		return false;
	}
#define PIE_GFX_VOP2_CHECK(name, address, bits) \
	if (image->registers[PIE_BOOT_VOP2_INDEX_##name].offset != (address) || \
	    (image->registers[PIE_BOOT_VOP2_INDEX_##name].value & ~(bits)) != 0) { return false; }
	PIE_BOOT_VOP2_RECOVERY_REGISTERS(PIE_GFX_VOP2_CHECK)
#undef PIE_GFX_VOP2_CHECK
	uint32_t depth = display->pixel_format == PIE_DISPLAY_FORMAT_XRGB8888 ? 32U :
	    display->pixel_format == PIE_DISPLAY_FORMAT_RGB565 ? 16U : 0;
	uint64_t length = (uint64_t)storage->stride * storage->height;
	if (depth == 0 || storage->depth != depth || storage->width == 0 || storage->width > 4096 ||
	    storage->height == 0 || storage->height > 4096 || storage->width != display->horizontal.active ||
	    storage->height != display->vertical.active || storage->stride != display->stride ||
	    storage->stride < (uint64_t)storage->width * (depth / 8U) || (storage->stride & 3U) != 0 ||
	    storage->bus == 0 || storage->bus != display->framebuffer_bus || storage->bus > UINT32_MAX ||
	    length == 0 || length > storage->length || length > display->framebuffer_length ||
	    length - 1 > UINT32_MAX - storage->bus) {
		return false;
	}
	uint32_t control = pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_CTRL);
	uint32_t size = (storage->width - 1U) | ((storage->height - 1U) << 16);
	if ((control & 1U) == 0 || ((control >> 1) & 31U) != (depth == 32 ? 0U : 2U) ||
	    pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_YRGB_MST) != storage->bus ||
	    (pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_VIR) & 0xffffU) * 4U != storage->stride ||
	    pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_ACT_INFO) != size ||
	    pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_DSP_INFO) != size ||
	    pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_REGION0_DSP_ST) != 0 ||
	    (pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_SMART0_CTRL1) & (1U << 31)) != 0) {
		return false;
	}
	for (unsigned i = PIE_BOOT_VOP2_INDEX_ESMART0_REGION1_CTRL; i <= PIE_BOOT_VOP2_INDEX_ESMART0_REGION3_CTRL; i++) {
		if ((image->registers[i].value & 1U) != 0) {
			return false;
		}
	}
	if ((pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_ESMART0_REGION0_CTRL) & 1U) != 0) {
		return false;
	}
	for (unsigned i = PIE_BOOT_VOP2_INDEX_SMART0_REGION1_CTRL; i <= PIE_BOOT_VOP2_INDEX_SMART0_REGION3_CTRL; i++) {
		if ((image->registers[i].value & 1U) != 0) {
			return false;
		}
	}
	uint32_t ports = pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_OVL_PORT_SEL);
	uint32_t layers = pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_OVL_LAYER_SEL);
	uint32_t first = (ports & 15U) == 8U ? 0U : (ports & 15U) + 1U;
	uint32_t last = (ports >> 4) & 15U;
	if (first > last || last >= 6 || ((ports >> 8) & 15U) != 5 ||
	    ((ports >> 28) & 3U) != 1 || (layers & 0x00888888U) != 0) {
		return false;
	}
	uint32_t seen = 0, smart = 6;
	for (unsigned slot = 0; slot < 6; slot++) {
		uint32_t window = (layers >> (slot * 4)) & 7U;
		if ((0xcfU & (1U << window)) == 0 || (seen & (1U << window)) != 0) {
			return false;
		}
		seen |= 1U << window;
		if (window == 3) {
			smart = slot;
		}
	}
	return smart >= first && smart <= last;
}

#define PIE_VOP2_OUTPUT_BITS (1U << 15)

enum {
	PIE_VOP2_STEP_DISABLE = 1U << 0,
	PIE_VOP2_STEP_CONSOLE = 1U << 1,
	PIE_VOP2_STEP_LATE = 1U << 2,
};
enum { PIE_VOP2_VALUE_ZERO, PIE_VOP2_VALUE_IMAGE, PIE_VOP2_VALUE_PORT };
enum { PIE_VOP2_CHECK_NONE, PIE_VOP2_CHECK_WORD, PIE_VOP2_CHECK_ENABLE, PIE_VOP2_CHECK_MIXER };

struct pie_vop2_restore_entry {
	uint32_t offset, mask;
	uint8_t steps, value, check, index;
};

#define PIE_VOP2_ROW(offset, mask, step, value, check, index) \
	{ (offset), (mask), (step), (value), (check), (index) }
#define PIE_VOP2_ZERO(offset, step, check) \
	PIE_VOP2_ROW((offset), 1U, (step), PIE_VOP2_VALUE_ZERO, (check), 0)
#define PIE_VOP2_IMAGE(name, step, check) \
	PIE_VOP2_ROW(PIE_BOOT_VOP2_##name, UINT32_MAX, (step), PIE_VOP2_VALUE_IMAGE, (check), PIE_BOOT_VOP2_INDEX_##name)
#define PIE_VOP2_WINDOW(base, step, check) \
	PIE_VOP2_ZERO((base) + PIE_VOP2_REGION(0), step, check), PIE_VOP2_ZERO((base) + PIE_VOP2_REGION(1), step, check), \
	PIE_VOP2_ZERO((base) + PIE_VOP2_REGION(2), step, check), PIE_VOP2_ZERO((base) + PIE_VOP2_REGION(3), step, check)
#define PIE_VOP2_CLUSTER(base, step, check) \
	PIE_VOP2_ZERO((base), step, check), PIE_VOP2_ZERO((base) + 0x80U, step, check), \
	PIE_VOP2_ZERO((base) + 0x100U, step, check)
#define PIE_VOP2_MIXER(n, step, check) \
	PIE_VOP2_IMAGE(MIX##n##_SRC_COLOR_CTRL, step, check), PIE_VOP2_IMAGE(MIX##n##_DST_COLOR_CTRL, step, check), \
	PIE_VOP2_IMAGE(MIX##n##_SRC_ALPHA_CTRL, step, check), PIE_VOP2_IMAGE(MIX##n##_DST_ALPHA_CTRL, step, check)
#define PIE_VOP2_MIXERS(step, check) \
	PIE_VOP2_MIXER(0, step, check), PIE_VOP2_MIXER(1, step, check), PIE_VOP2_MIXER(2, step, check), \
	PIE_VOP2_MIXER(3, step, check), PIE_VOP2_MIXER(4, step, check)
#define PIE_VOP2_OTHERS(step, check) \
	PIE_VOP2_CLUSTER(PIE_VOP2_CLUSTER0, step, check), PIE_VOP2_CLUSTER(PIE_VOP2_CLUSTER1, step, check), \
	PIE_VOP2_WINDOW(PIE_VOP2_ESMART1, step, check), PIE_VOP2_WINDOW(PIE_VOP2_SMART1, step, check)

static inline const struct pie_vop2_restore_entry *
pie_vop2_restore_table(unsigned *count)
{
	static const struct pie_vop2_restore_entry table[] = {
		PIE_VOP2_OTHERS(PIE_VOP2_STEP_DISABLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_WINDOW(PIE_VOP2_ESMART0, PIE_VOP2_STEP_DISABLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_WINDOW(PIE_VOP2_SMART0, PIE_VOP2_STEP_DISABLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_MIXERS(PIE_VOP2_STEP_DISABLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_OTHERS(PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_ENABLE),
		PIE_VOP2_IMAGE(SYS_AUTO_GATING_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(OTP_WIN_EN, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(OVL_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(OVL_LAYER_SEL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(OVL_PORT_SEL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_MIXERS(PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_MIXER),
		PIE_VOP2_IMAGE(VP1_BG_MIX_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART_DLY_NUM, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(ESMART0_CTRL0, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_CTRL1, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_ENABLE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_YRGB_MST, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_VIR, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_ACT_INFO, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_DSP_INFO, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_DSP_ST, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_SCL_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_SCL_YRGB, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION0_SCL_OFFSET, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_NONE),
		PIE_VOP2_IMAGE(ESMART0_REGION1_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_ENABLE),
		PIE_VOP2_IMAGE(ESMART0_REGION2_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_ENABLE),
		PIE_VOP2_IMAGE(ESMART0_REGION3_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_ENABLE),
		PIE_VOP2_IMAGE(SMART0_CTRL0, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_CTRL1, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_YRGB_MST, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_VIR, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_ACT_INFO, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_DSP_INFO, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_DSP_ST, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION0_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION1_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION2_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_IMAGE(SMART0_REGION3_CTRL, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_CHECK_WORD),
		PIE_VOP2_ROW(PIE_VOP2_VP1, PIE_VOP2_OUTPUT_BITS, PIE_VOP2_STEP_CONSOLE, PIE_VOP2_VALUE_PORT,
		    PIE_VOP2_CHECK_WORD, 0),
		PIE_VOP2_ROW(PIE_BOOT_VOP2_INTR_EN1, PIE_BOOT_VOP2_INTR_EN1_MASK, PIE_VOP2_STEP_LATE,
		    PIE_VOP2_VALUE_IMAGE, PIE_VOP2_CHECK_WORD, PIE_BOOT_VOP2_INDEX_INTR_EN1),
	};
	*count = sizeof(table) / sizeof(table[0]);
	return table;
}

#undef PIE_VOP2_ROW
#undef PIE_VOP2_ZERO
#undef PIE_VOP2_IMAGE
#undef PIE_VOP2_WINDOW
#undef PIE_VOP2_CLUSTER
#undef PIE_VOP2_MIXER
#undef PIE_VOP2_MIXERS
#undef PIE_VOP2_OTHERS

static inline bool
pie_vop2_mixer_shown(const pie_boot_display_recovery_t *image, uint32_t offset)
{
	uint32_t ports = pie_vop2_value(image, PIE_BOOT_VOP2_INDEX_OVL_PORT_SEL);
	uint32_t first = (ports & 15U) == 8U ? 0U : (ports & 15U) + 1U;
	uint32_t last = (ports >> 4) & 15U;
	uint32_t mixer = (offset - PIE_VOP2_MIX0) / 16U;
	return mixer >= first && mixer < last;
}

static inline uint32_t
pie_vop2_entry_value(const struct pie_vop2_restore_entry *entry, const pie_boot_display_recovery_t *image,
    uint32_t port)
{
	return entry->value == PIE_VOP2_VALUE_IMAGE ? pie_vop2_value(image, entry->index) & entry->mask :
	    entry->value == PIE_VOP2_VALUE_PORT ? port & entry->mask : 0;
}

static inline bool
pie_vop2_entry_checked(const struct pie_vop2_restore_entry *entry, const pie_boot_display_recovery_t *image,
    uint32_t port, uint32_t *value, uint32_t *mask)
{
	if (entry->check == PIE_VOP2_CHECK_NONE ||
	    (entry->check == PIE_VOP2_CHECK_MIXER && !pie_vop2_mixer_shown(image, entry->offset))) {
		return false;
	}
	*mask = entry->check == PIE_VOP2_CHECK_ENABLE ? 1U : entry->mask;
	*value = pie_vop2_entry_value(entry, image, port) & *mask;
	return true;
}

static inline void
pie_vop2_restore_step(struct pie_vop2_io *io, const pie_boot_display_recovery_t *image, unsigned step,
    const uint32_t *port)
{
	unsigned count = 0;
	const struct pie_vop2_restore_entry *table = pie_vop2_restore_table(&count);
	for (unsigned i = 0; i < count; i++) {
		const struct pie_vop2_restore_entry *entry = &table[i];
		if ((entry->steps & step) == 0) {
			continue;
		}
		uint32_t value = pie_vop2_entry_value(entry, image, port != NULL ? *port : 0);
		if (entry->value == PIE_VOP2_VALUE_PORT) {
			if (port == NULL) {
				continue;
			}
			uint32_t current = io->read(io->context, entry->offset);
			if ((current & entry->mask) != value) {
				io->write(io->context, entry->offset, (current & ~entry->mask) | value);
			}
		} else if (step == PIE_VOP2_STEP_LATE) {
			io->write(io->context, entry->offset, (entry->mask << 16) | value);
		} else {
			io->write(io->context, entry->offset, value);
		}
	}
}

static inline void
pie_vop2_restore(struct pie_vop2_io *io, const pie_boot_display_recovery_t *image, const uint32_t *port)
{
	io->write(io->context, PIE_VOP2_INTR_EN1, PIE_BOOT_VOP2_INTR_EN1_MASK << 16);
	pie_vop2_restore_step(io, image, PIE_VOP2_STEP_DISABLE, NULL);
	pie_vop2_restore_step(io, image, PIE_VOP2_STEP_CONSOLE, port);
	io->write(io->context, PIE_VOP2_CFG_DONE, (PIE_VOP2_DONE << 16) | PIE_VOP2_DONE);
	io->write(io->context, PIE_VOP2_INTR_CLR1, (PIE_BOOT_VOP2_INTR_EN1_MASK << 16) | PIE_BOOT_VOP2_INTR_EN1_MASK);
	pie_vop2_restore_step(io, image, PIE_VOP2_STEP_LATE, NULL);
}

static inline const struct pie_vop2_restore_entry *
pie_vop2_restore_verify(struct pie_vop2_io *io, const pie_boot_display_recovery_t *image, uint32_t port,
    uint32_t *got, uint32_t *want)
{
	unsigned count = 0;
	const struct pie_vop2_restore_entry *table = pie_vop2_restore_table(&count);
	for (unsigned i = 0; i < count; i++) {
		uint32_t value = 0, mask = 0;
		if (!pie_vop2_entry_checked(&table[i], image, port, &value, &mask)) {
			continue;
		}
		uint32_t actual = io->read(io->context, table[i].offset) & mask;
		if (actual != value) {
			*got = actual;
			*want = value;
			return &table[i];
		}
	}
	return NULL;
}
#endif
