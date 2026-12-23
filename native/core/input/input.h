// input.h — touch, PagePress and power key input.
#ifndef KL_CORE_INPUT_H
#define KL_CORE_INPUT_H
#include <stdint.h>
typedef enum {
    KL_CORE_EV_NONE = 0, KL_CORE_EV_TOUCH_DOWN, KL_CORE_EV_TOUCH_MOVE,
    KL_CORE_EV_TOUCH_UP, KL_CORE_EV_KEY, KL_CORE_EV_ORIENTATION, KL_CORE_EV_TOUCH_CANCEL, KL_CORE_EV_TOUCH_PINCH
} kl_core_ev_type;
typedef struct {
    kl_core_ev_type type;
    uint32_t x, y; // normalized screen coordinates
    uint32_t code;
    uint32_t physical_code; /* rotation-normalized page key, before user reversal */
    int32_t value;
    uint64_t at_ms; // evdev CLOCK_MONOTONIC time; 0 when unavailable/replayed.
    uint32_t x2,y2; /* Second contact in a preview pinch event. */
} kl_core_event;
typedef struct {
    uint16_t type, code;
    int32_t value;
    uint64_t at_ms;
} kl_core_raw_event;
typedef struct kl_core_input {
    int fd_touch, fd_keys, fd_power, fd_orientation;
    uint32_t xres, yres;
    int touch_min_x, touch_min_y, touch_max_x, touch_max_y;
    int flip_x, flip_y;
    unsigned landscape;
    int landscape_page_keys;
    int touch_protocol,reverse_keys,rotation_reverse_keys;
    int current_slot, primary_slot, tracking_id, is_down;
    int preview_contacts, pinch_active;
    uint32_t last_x, last_y;
    struct { int x, y, tracking_id; } slots[4];
    struct {int fields,contacts,invalid,blocked,touch,await_fresh,id,x,y,frame_id,frame_x,frame_y;} type_a;
    // read() may return several complete frames. Keep the tail across polls.
    kl_core_raw_event pending[16];
    int pending_count, pending_index, pending_touch, pending_orientation;
    int orientation_kind,orientation_pending,orientation_value;
    int sync_lost;
    unsigned clock_monotonic; // bit 0 touch, bit 1 PagePress, bit 2 power, bit 3 sensor.
    // Drag polling may read one event/error ahead; ordinary polling owns it next.
    kl_core_event lookahead;
    int lookahead_result;
#ifdef KL_CORE_KOBO_SAGE
    kl_core_event cover_pending;
    int cover_pending_valid;
#endif
} kl_core_input;
int kl_core_input_open(kl_core_input *in, uint32_t xres, uint32_t yres);
/* Page-key input exists; Voyage PagePress is pressure input, not these buttons. */
int kl_core_input_has_page_buttons(const kl_core_input *in,const char *model);
/* Configure before the first contact. Oasis stock portrait orientations are
   0/2; other panels retain their established touch basis (often FB rotate=3). */
void kl_core_input_orientation(kl_core_input *in,const char *model,unsigned fb_rotation);
void kl_core_input_close(kl_core_input *in);
void kl_core_input_discard(kl_core_input *in);
/* Bounded reopen after SYN_DROPPED; discard old frames and await a fresh contact. */
int kl_core_input_recover(kl_core_input *in);
// 1 = event, 0 = timeout/no completed frame, -1 = error (sync_lost allows bounded recover).
int kl_core_input_poll(kl_core_input *in, kl_core_event *ev, int timeout_ms);
/* Non-consuming readiness check. Drain buffered/raw input before background
   rendering; touch events must not wait behind repeated e-ink updates. */
int kl_core_input_ready(const kl_core_input *in);
/* Wait without consuming input, power notifications, or a foreground reply. */
int kl_core_input_wait(const kl_core_input *in,int wake_fd,int worker_fd,int timeout_ms);
// Active drags only: retain latest of <=256 consecutive ready MOVE events.
// DOWN/UP/KEY and read errors are deferred intact to the next poll; the first
// event uses timeout_ms and lookahead never waits. Other gestures use poll().
int kl_core_input_poll_drag(kl_core_input *in, kl_core_event *ev, int timeout_ms);
#endif
