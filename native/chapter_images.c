#include "chapter_images.h"
#include "protocol/json_util.h"
#include "text_projection.h"
#include "vendor/stb_image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { IMAGE_BYTES = 256 * 1024, IMAGE_PIXELS = 1024 * 1024 };

typedef struct {
    unsigned char *encoded;
    int length, width, height;
    kl_core_layout_image image;
} bitmap;

static int inspect(bitmap *picture, const char *json, size_t length, const char *key) {
    size_t limit = 4 * ((IMAGE_BYTES + 2) / 3);
    if (length < limit) limit = length;
    char *encoded = malloc(limit + 1);
    if (!encoded) return -1;
    size_t bytes;
    int w, h, channels;
    if (kl_core_json_str(json, length, key, encoded, limit + 1) ||
        kl_decode_base64(encoded, IMAGE_BYTES, &bytes) ||
        !stbi_info_from_memory((unsigned char *)encoded, (int)bytes, &w, &h, &channels) ||
        w <= 0 || h <= 0 || w > IMAGE_PIXELS / h) {
        free(encoded);
        return -1;
    }
    *picture = (bitmap){.encoded = (unsigned char *)encoded, .length = (int)bytes, .width = w, .height = h};
    return 0;
}

// Integrate the covered area of each source pixel so fine lines survive a
// reduction. In these integer coordinates one output cell covers sw * sh
// units, bounded by IMAGE_PIXELS even for very tall or wide originals.
static void reduce_gray(const unsigned char *src, int sw, int sh, unsigned char *out, int w, int h) {
    const int area = sw * sh;
    for (int y = 0; y < h; ++y) {
        int top = y * sh, bottom = top + sh;
        int first_row = top / h;
        for (int x = 0; x < w; ++x) {
            int left = x * sw, right = left + sw;
            int first_col = left / w, sum = 0;
            for (int row = first_row, a = top; a < bottom; ++row) {
                int b = (row + 1) * h;
                if (b > bottom) b = bottom;
                const unsigned char *line = src + row * sw;
                int gray = 0;
                for (int col = first_col, i = left; i < right; ++col) {
                    int j = (col + 1) * w;
                    if (j > right) j = right;
                    gray += line[col] * (j - i);
                    i = j;
                }
                sum += gray * (b - a);
                a = b;
            }
            *out++ = (unsigned char)((sum + area / 2) / area);
        }
    }
}

static kl_core_layout_image decode(bitmap *picture, size_t budget) {
    kl_core_layout_image image = {0};
    int sw, sh, channels;
    unsigned char *raw = stbi_load_from_memory(picture->encoded, picture->length, &sw, &sh, &channels, 2);
    free(picture->encoded);
    picture->encoded = NULL;
    if (!raw || sw != picture->width || sh != picture->height) {
        stbi_image_free(raw);
        return image;
    }
    size_t count = (size_t)sw * sh;
    int w = sw, h = sh;
    if (count > budget) {
        double scale = sqrt((double)budget / count);
        w = (int)(sw * scale);
        h = (int)(sh * scale);
    }
    // Retain one byte per pixel, never the full grayscale + alpha buffer.
    if (w > 0 && h > 0 && (size_t)w * h <= budget) {
        image.pixels = malloc((size_t)w * h);
        if (image.pixels) {
            unsigned char *gray = count > budget ? raw : image.pixels;
            for (size_t i = 0; i < count; ++i) {
                unsigned alpha = raw[2 * i + 1];
                gray[i] = (raw[2 * i] * alpha + 255 * (255 - alpha) + 127) / 255;
            }
            if (count > budget) reduce_gray(gray, sw, sh, image.pixels, w, h);
            image.pixel_width = w;
            image.pixel_height = h;
            image.width = image.source_width = sw;
            image.height = image.source_height = sh;
        }
    }
    stbi_image_free(raw);
    return image;
}

kl_core_layout_image kl_chapter_title_image(const kl_worker *worker, int *style) {
    const char *key = "result.chapterTitleImageBase64";
    bitmap picture;
    if (!kl_core_json_has(worker->reply, worker->length, key) ||
        inspect(&picture, worker->reply, worker->length, key)) return (kl_core_layout_image){0};
    kl_core_layout_image image = decode(&picture, IMAGE_PIXELS);
    if (!image.pixels) return image;
    image.flags = KL_CORE_IMAGE_STRETCH;
    image.align = 1;
    int inline_image;
    long preferred_width;
    if (style && !kl_core_json_bool(worker->reply, worker->length, "result.chapterTitleImageOptions.inline", &inline_image))
        *style = inline_image ? KL_CORE_OPENING_IMAGE_INLINE : KL_CORE_OPENING_IMAGE_BLOCK;
    if (!kl_core_json_int(worker->reply, worker->length, "result.chapterTitleImageOptions.width", &preferred_width) &&
        preferred_width >= -100 && preferred_width <= 4096) {
        image.sizing.width = preferred_width < 0 ? (int)preferred_width * 1000 : (int)preferred_width;
        image.sizing.percent = preferred_width < 0;
    }
    return image;
}

typedef struct {
    size_t start, end;
    bitmap *owner;
} placement;

typedef struct {
    const kl_core_reader *view;
    placement positions[KL_SOURCE_IMAGE_LIMIT];
    bitmap pictures[KL_SOURCE_IMAGE_LIMIT];
    bitmap *by_size[KL_SOURCE_IMAGE_LIMIT];
    size_t visited, count, last_end;
} illustration_batch;

static int collect(const char *json, size_t length, void *context) {
    illustration_batch *batch = context;
    if (batch->visited >= KL_SOURCE_IMAGE_LIMIT) return -1;
    // References use reply order, even when a previous entry was malformed.
    size_t index = batch->visited++;
    long first, last;
    if (kl_core_json_int(json, length, "start", &first) || kl_core_json_int(json, length, "end", &last) ||
        first < 0 || last <= first) return 0;
    const kl_core_reader *view = batch->view;
    size_t start = (size_t)first, end = (size_t)last;
    if (view->projection) {
        start = kl_text_to_display(view, start, KL_TEXT_START);
        end = kl_text_to_display(view, end, KL_TEXT_END);
    }
    static const char label[] = "〔插图〕";
    if (start < batch->last_end || start >= end || end > view->length || end - start != sizeof(label) - 1 ||
        memcmp(view->text + start, label, sizeof(label) - 1)) return 0;

    long reuse;
    bitmap *owner;
    if (!kl_core_json_int(json, length, "reuse", &reuse)) {
        if (reuse < 0 || (size_t)reuse >= index) return 0;
        owner = batch->positions[reuse].owner;
        if (!owner) return 0;
    } else {
        owner = &batch->pictures[index];
        if (inspect(owner, json, length, "base64")) return 0;
        batch->by_size[batch->count++] = owner;
    }
    batch->positions[index] = (placement){start, end, owner};
    batch->last_end = end;
    return 0;
}

static int compare_area(const void *a, const void *b) {
    const bitmap *left = *(bitmap *const *)a, *right = *(bitmap *const *)b;
    return left->width * left->height - right->width * right->height;
}

void kl_chapter_illustrations(kl_epub *assets, const kl_worker *worker, const kl_core_reader *view) {
    if (!kl_core_json_has(worker->reply, worker->length, "result.chapterImages")) return;
    assets->images = calloc(KL_SOURCE_IMAGE_LIMIT, sizeof(*assets->images));
    if (!assets->images) return;
    illustration_batch batch = {.view = view};
    (void)kl_core_json_array_view(worker->reply, worker->length, "result.chapterImages", collect, &batch);

    // Reserve small originals first. Larger images share the remaining
    // budget regardless of chapter order. Only the owner releases pixels.
    qsort(batch.by_size, batch.count, sizeof(batch.by_size[0]), compare_area);
    size_t left = KL_SOURCE_IMAGE_PIXELS;
    for (size_t i = 0; i < batch.count; ++i) {
        bitmap *owner = batch.by_size[i];
        owner->image = decode(owner, left / (batch.count - i));
        if (!owner->image.pixels) continue;
        left -= (size_t)owner->image.pixel_width * owner->image.pixel_height;
        assets->image_planes[assets->image_plane_count++] = owner->image.pixels;
    }
    for (size_t i = 0; i < batch.visited; ++i) {
        const placement *position = &batch.positions[i];
        if (!position->owner || !position->owner->image.pixels) continue;
        kl_core_layout_image image = position->owner->image;
        image.start = position->start;
        image.end = position->end;
        image.sizing.width = -90000;
        image.sizing.max_height = -55000;
        image.sizing.percent = 1 | 8;
        assets->images[assets->image_count++] = image;
    }
}
