// Linux evdev ABI codes used by the portable decoder and replay tests.
#ifndef KL_CORE_INPUT_EVENTS_H
#define KL_CORE_INPUT_EVENTS_H
#include "input.h"
#include <limits.h>
#define KL_CORE_INPUT_AXIS_UNKNOWN INT_MIN
enum {
    KL_CORE_RAW_SYN = 0, KL_CORE_RAW_KEY = 1, KL_CORE_RAW_ABS = 3,
    KL_CORE_SYN_REPORT = 0, KL_CORE_SYN_MT_REPORT = 2, KL_CORE_SYN_DROPPED = 3,
    KL_CORE_ABS_X = 0, KL_CORE_ABS_Y = 1, KL_CORE_ABS_PRESSURE = 24,
    KL_CORE_BTN_TOUCH = 0x14a, KL_CORE_MT_SLOT = 0x2f,
    KL_CORE_MT_X = 0x35, KL_CORE_MT_Y = 0x36, KL_CORE_MT_TRACKING_ID = 0x39
};
void kl_core_input_init(kl_core_input *in, uint32_t xres, uint32_t yres);
/* Keep differential coordinates even when the gesture itself is discarded. */
void kl_core_input_axis(kl_core_input *in, uint16_t code, int value);
int kl_core_input_orientation_kind(const char *model);
int kl_core_input_orientation_value(int kind,int value);
// Consume queued raw events until one output is produced. -1 = lost evdev sync;
// caller must reopen the device before accepting further touch input.
int kl_core_input_next_pending(kl_core_input *in, kl_core_event *ev);
#endif
