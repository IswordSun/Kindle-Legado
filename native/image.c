#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 4096
#include "vendor/stb_image.h"

/* The chapter cache only counts images the reader can decode. stb can
 * tolerate a short read (notably in BMP and JPEG), so check the file end
 * before allocating pixels. Allow padding after an end marker. */
int kl_check_illustration(const unsigned char *data, int len) {
    int w, h, channels;
    if (len < 12 || !stbi_info_from_memory(data, len, &w, &h, &channels) ||
        w <= 0 || h <= 0 || w > (1024 * 1024) / h) return 0;
    if (data[0] == 'B' && data[1] == 'M') {
        unsigned size = data[2] | data[3] << 8 | data[4] << 16 | (unsigned)data[5] << 24;
        if (size > (unsigned)len) return 0;
    } else {
        const char *end;
        int n;
        if (data[0] == 0x89) { end = "\0\0\0\0IEND\xae\x42\x60\x82"; n = 12; }
        else if (data[0] == 0xff) { end = "\xff\xd9"; n = 2; }
        else if (data[0] == 'G') { end = "\0;"; n = 2; }
        else return 0;
        int i = len - n;
        while (i >= 0 && memcmp(data + i, end, n)) i--;
        if (i < 0) return 0;
    }
    unsigned char *pixels = stbi_load_from_memory(data, len, &w, &h, &channels, 2);
    if (!pixels) return 0;
    stbi_image_free(pixels);
    return 1;
}
