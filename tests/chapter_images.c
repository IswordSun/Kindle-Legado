/* Read an illustrated worker reply on stdin. Inspect the real image planes
   independently of clipping and pagination on the first page. */
#include "chapter_images.h"
#include "protocol/json_util.h"
#include "vendor/stb_image.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int measure(void *context, uint32_t cp) {
    (void)cp;
    return *(int *)context;
}

static void check_pages(const kl_core_reader *reader, const kl_epub *assets) {
    const int screens[][3] = {{600,800,167}, {758,1024,212}, {1072,1448,300}, {1236,1648,300},
                               {1264,1680,300}, {1272,1696,300}, {1404,1872,300}, {1860,2480,300}, {1986,2648,300}};
    for (size_t i = 0; i < sizeof(screens)/sizeof(screens[0]); ++i) {
        for (int portrait = 0; portrait <= 1; ++portrait) {
            int em = 42 * screens[i][2] / 300;
            kl_core_layout_config cfg = {.width = screens[i][!portrait] - 2 * em,
                .height = screens[i][portrait] - 4 * em, .font_size = em, .line_height = em * 3 / 2};
            kl_core_layout layout = {0};
            assert(!kl_core_layout_build_images(reader->text, reader->length, &cfg, measure, &em,
                                                assets->images, assets->image_count, &layout));
            size_t found = 0;
            for (size_t j = 0; j < layout.line_count; ++j) {
                const kl_core_text_line *line = &layout.lines[j];
                if (!line->image) continue;
                assert(line->image == found + 1 && found < assets->image_count);
                assert(line->start == assets->images[found].start);
                assert(line->width > 0 && line->x >= 0 && line->width + line->x <= cfg.width);
                assert(line->height > 0 && line->y >= 0 && line->height + line->y <= cfg.height);
                ++found;
            }
            assert(found == assets->image_count);
            kl_core_layout_free(&layout);
        }
    }
}

int main(void) {
    kl_worker worker = {.reply = malloc(KL_RESPONSE_LIMIT + 1)};
    assert(worker.reply);
    worker.length = fread(worker.reply, 1, KL_RESPONSE_LIMIT, stdin);
    assert(worker.length && worker.length < KL_RESPONSE_LIMIT && feof(stdin));
    worker.reply[worker.length] = '\0';
    char body[1024];
    assert(!kl_core_json_str(worker.reply, worker.length, "result.body", body, sizeof(body)));
    kl_core_reader reader = {.text = body, .length = strlen(body)};
    kl_epub assets = {0};
    kl_chapter_illustrations(&assets, &worker, &reader);
    free(worker.reply);
    check_pages(&reader, &assets);

    size_t total = 0;
    for (size_t i = 0; i < assets.image_count; ++i) {
        const kl_core_layout_image *image = &assets.images[i];
        assert(image->width == image->source_width && image->height == image->source_height);
        assert(image->pixel_width > 0 && image->pixel_width <= image->width);
        assert(image->pixel_height > 0 && image->pixel_height <= image->height);
        assert(image->sizing.width == -90000 && image->sizing.max_height == -55000);
        size_t owner = 0;
        while (owner < assets.image_plane_count && image->pixels != assets.image_planes[owner]) ++owner;
        assert(owner < assets.image_plane_count);
        size_t area = (size_t)image->pixel_width * image->pixel_height;
        unsigned low = 255, high = 0;
        for (size_t j = 0; j < area; ++j) {
            unsigned shade = image->pixels[j];
            if (low > shade) low = shade;
            if (high < shade) high = shade;
        }
        printf("%zu %zu %d %d %d %d %u %u\n", image->start, owner, image->source_width,
               image->source_height, image->pixel_width, image->pixel_height, low, high);
    }
    for (size_t i = 0; i < assets.image_plane_count; ++i) {
        const kl_core_layout_image *owner = NULL;
        for (size_t j = 0; j < assets.image_count; ++j)
            if (assets.images[j].pixels == assets.image_planes[i]) owner = &assets.images[j];
        assert(owner);
        total += (size_t)owner->pixel_width * owner->pixel_height;
    }
    assert(total <= KL_SOURCE_IMAGE_PIXELS);
    for (size_t i = 0; i < assets.image_plane_count; ++i) stbi_image_free(assets.image_planes[i]);
    free(assets.images);
    return 0;
}
