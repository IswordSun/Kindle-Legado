#include "reader_script.h"

#include <stdatomic.h>
#include <stddef.h>

static atomic_int display_simplified;
static const struct {
    uint32_t original, simplified;
} mappings[] = {
#include "data/opencc-t2s.inc"
};

uint32_t kl_simplify_codepoint(uint32_t codepoint) {
    if (codepoint < 0x3400) return codepoint;
    size_t first = 0, last = sizeof(mappings) / sizeof(mappings[0]);
    while (first < last) {
        size_t middle = first + (last - first) / 2;
        if (mappings[middle].original < codepoint) first = middle + 1;
        else last = middle;
    }
    if (first < sizeof(mappings) / sizeof(mappings[0]) && mappings[first].original == codepoint)
        return mappings[first].simplified;
    return codepoint;
}

uint32_t kl_visible_codepoint(uint32_t codepoint) {
    return kl_simplified() ? kl_simplify_codepoint(codepoint) : codepoint;
}

int kl_simplified(void) {
    return atomic_load_explicit(&display_simplified, memory_order_relaxed);
}

void kl_set_simplified(int enabled) {
    atomic_store_explicit(&display_simplified, !!enabled, memory_order_relaxed);
}
