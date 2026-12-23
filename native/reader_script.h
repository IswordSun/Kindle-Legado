#ifndef KINDLE_LEGADO_READER_SCRIPT_H
#define KINDLE_LEGADO_READER_SCRIPT_H

#include <stdint.h>

uint32_t kl_simplify_codepoint(uint32_t codepoint);
uint32_t kl_visible_codepoint(uint32_t codepoint);
int kl_simplified(void);
void kl_set_simplified(int enabled);

#endif
