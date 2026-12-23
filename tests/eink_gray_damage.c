#include "eink.h"
#include <assert.h>
#include <string.h>

static void expect(kl_core_eink *display, kl_core_rect region, kl_core_rect rect, size_t pixels) {
    kl_core_rect actual;
    size_t changed;
    assert(kl_core_eink_damage_area(display, region, &actual, &changed) == (pixels != 0));
    assert(changed == pixels);
    assert(actual.left == rect.left && actual.top == rect.top &&
           actual.width == rect.width && actual.height == rect.height);
}

int main(void) {
    enum { WIDTH = 37, HEIGHT = 7, STRIDE = 44 };
    uint8_t shown[STRIDE * HEIGHT], drawn[STRIDE * HEIGHT];
    memset(shown, 255, sizeof(shown));
    memcpy(drawn, shown, sizeof(drawn));
    kl_core_eink display = {.xres = WIDTH, .yres = HEIGHT, .line_length = STRIDE,
                       .page_count = 2, .shown_buffer = shown, .render_buffer = drawn};
    kl_core_rect screen = {0, 0, WIDTH, HEIGHT};

    drawn[STRIDE - 1] = 0;
    expect(&display, screen, (kl_core_rect){0}, 0);

    drawn[STRIDE + 5] = 0;
    drawn[STRIDE + 26] = 127;
    drawn[STRIDE * 4 + 18] = 0;
    drawn[STRIDE * 6 + WIDTH - 1] = 1;
    expect(&display, screen, (kl_core_rect){1, 5, WIDTH - 5, 6}, 4);
    expect(&display, (kl_core_rect){1, 6, 20, 4}, (kl_core_rect){4, 18, 1, 1}, 1);
    expect(&display, (kl_core_rect){6, WIDTH - 1, 16, 8}, (kl_core_rect){6, WIDTH - 1, 1, 1}, 1);

    memset(drawn, 0, sizeof(drawn));
    expect(&display, screen, screen, WIDTH * HEIGHT);
    return 0;
}
