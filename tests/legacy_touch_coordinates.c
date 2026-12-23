#include "input/input_events.h"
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
    return 0;
}
