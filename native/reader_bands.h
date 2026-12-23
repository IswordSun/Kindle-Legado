#ifndef KINDLE_LEGADO_READER_BANDS_H
#define KINDLE_LEGADO_READER_BANDS_H

#include "ui/scale.h"
#include <stdint.h>

enum {
    KL_READER_HEADER_INSET = 12,
    KL_READER_HEADER_HEIGHT = 62,
    KL_READER_FOOTER_INSET = 10,
    KL_READER_FOOTER_HEIGHT = 58
};

static inline int kl_reader_top_spacing(int height, unsigned margin) {
    return height * 142 / 1872 + (int)((int64_t)height * ((int)margin - 52) / 2896);
}

#endif
