#include "input/input_events.h"
#undef NDEBUG
#include <assert.h>

static int frame(kl_core_input *input, kl_core_event *event, const kl_core_raw_event *axes, int count) {
    for (int i = 0; i < count; i++) input->pending[i] = axes[i];
    input->pending[count] = (kl_core_raw_event){.type = KL_CORE_RAW_SYN, .code = KL_CORE_SYN_REPORT};
    input->pending_touch = 1;
    input->pending_index = 0;
    input->pending_count = count + 1;
    return kl_core_input_next_pending(input, event);
}

int main(void) {
    kl_core_input input;
    kl_core_event event;
    kl_core_input_init(&input, 1072, 1448);
    input.touch_max_x = 1071;
    input.touch_max_y = 1447;
    input.slots[0].x = KL_CORE_INPUT_AXIS_UNKNOWN;
    input.slots[0].y = KL_CORE_INPUT_AXIS_UNKNOWN;

    const kl_core_raw_event down = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_TRACKING_ID, .value = 7};
    const kl_core_raw_event up = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_TRACKING_ID, .value = -1};
    const kl_core_raw_event x = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_X, .value = 0};
    const kl_core_raw_event y = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_Y, .value = 62};

    assert(frame(&input, &event, &down, 1) == 0);
    assert(frame(&input, &event, &up, 1) == 0);
    assert(frame(&input, &event, &down, 1) == 0);
    assert(frame(&input, &event, &x, 1) == 0);
    assert(frame(&input, &event, &y, 1) == 1 && event.type == KL_CORE_EV_TOUCH_DOWN);
    assert(event.x == 0 && event.y == 62);
    assert(frame(&input, &event, &up, 1) == 1 && event.type == KL_CORE_EV_TOUCH_UP);

    assert(frame(&input, &event, &down, 1) == 1 && event.type == KL_CORE_EV_TOUCH_DOWN);
    assert(event.x == 0 && event.y == 62);
    assert(frame(&input, &event, &up, 1) == 1 && event.type == KL_CORE_EV_TOUCH_UP);

    /* Priming an idle legacy slot is not a contact. Neither a missing
       coordinate nor -1 can be interpreted as an edge tap. */
    const kl_core_raw_event reset[] = {
        {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_X, .value = -1},
        {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_Y, .value = -1},
    };
    assert(frame(&input, &event, reset, 2) == 0);
    assert(frame(&input, &event, &down, 1) == 0);
    assert(frame(&input, &event, &y, 1) == 0);
    assert(frame(&input, &event, &x, 1) == 1 && event.type == KL_CORE_EV_TOUCH_DOWN);
    assert(event.x == 0 && event.y == 62);
    assert(frame(&input, &event, reset, 2) == 1 && event.type == KL_CORE_EV_TOUCH_CANCEL);
    assert(frame(&input, &event, &up, 1) == 0);

    /* The two fingers must supply their own coordinates. */
    input.preview_contacts = 1;
    input.slots[1].x = input.slots[1].y = KL_CORE_INPUT_AXIS_UNKNOWN;
    const kl_core_raw_event slot1 = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_SLOT, .value = 1};
    const kl_core_raw_event slot0 = {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_SLOT, .value = 0};
    const kl_core_raw_event pinch[] = {down, x, y, slot1,
        {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_TRACKING_ID, .value = 9},
        {.type = KL_CORE_RAW_ABS, .code = KL_CORE_MT_X, .value = 80}};
    assert(frame(&input, &event, pinch, 6) == 0);
    assert(frame(&input, &event, &y, 1) == 1 && event.type == KL_CORE_EV_TOUCH_PINCH);
    assert(event.value == 1 && event.x == 0 && event.x2 == 80);
    assert(frame(&input, &event, &up, 1) == 0);
    const kl_core_raw_event release[] = {slot0, up};
    assert(frame(&input, &event, release, 2) == 1 && event.type == KL_CORE_EV_TOUCH_PINCH);
    assert(event.value == 0 && !input.is_down);

    /* Single-touch drivers send BTN_TOUCH. Type A instead needs complete
       contacts, so axes seen during discard must never complete its frame. */
    const kl_core_raw_event press = {.type = KL_CORE_RAW_KEY, .code = KL_CORE_BTN_TOUCH, .value = 1};
    const kl_core_raw_event lift = {.type = KL_CORE_RAW_KEY, .code = KL_CORE_BTN_TOUCH, .value = 0};
    for (int protocol = 1; protocol <= 3; ++protocol) {
        kl_core_input_init(&input, 600, 800);
        input.touch_max_x = 599;
        input.touch_max_y = 799;
        input.touch_protocol = protocol;
        kl_core_input_axis(&input, protocol == 1 ? KL_CORE_ABS_X : KL_CORE_MT_X, 81);
        kl_core_input_axis(&input, protocol == 1 ? KL_CORE_ABS_Y : KL_CORE_MT_Y, 162);
        if (protocol == 3) {
            assert(frame(&input, &event, &press, 1) == 0);
            assert(frame(&input, &event, &lift, 1) == 0);
            const kl_core_raw_event contact[] = {press, down, x, y};
            assert(frame(&input, &event, contact, 4) == 1);
            assert(event.type == KL_CORE_EV_TOUCH_DOWN && event.x == 0 && event.y == 62);
        } else {
            input.landscape = 1;
            assert(frame(&input, &event, &press, 1) == 1);
            assert(event.type == KL_CORE_EV_TOUCH_DOWN && event.x == 162 && event.y == 518);
        }
        assert(frame(&input, &event, &lift, 1) == 1 && event.type == KL_CORE_EV_TOUCH_UP);
    }
    return 0;
}
