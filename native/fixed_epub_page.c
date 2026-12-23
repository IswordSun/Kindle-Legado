#define _POSIX_C_SOURCE 200809L
#include "fixed_epub_page.h"
#include "fixed_page_limits.h"
#include "html-imp.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    fz_display_list *list;
    float w, h;
} slot;

enum { T, R, B, L };
/* Keep in sync with epub::MAX_FIXED_MARKUP. Fixed pages cannot be split. */
enum { MAX_FIXED_MARKUP = 16 * 1024 * 1024 };

static float dimension(fz_context *ctx, const char *text) {
    char *end;
    errno = 0;
    float value = strtof(text, &end);
    if (errno || end == text || *end || !isfinite(value) || value < 0 || value > 32768)
        fz_throw(ctx, FZ_ERROR_FORMAT, "invalid EPUB viewport dimension");
    return value;
}

static void check_size(fz_context *ctx, float w, float h) {
    if (!isfinite(w) || !isfinite(h) || w < 0.1f || h < 0.1f || w > 65536 || h > 65536)
        fz_throw(ctx, FZ_ERROR_LIMIT, "invalid fixed EPUB page size");
}

static void html_link(fz_context *ctx, fz_link **head, unsigned *remaining, fz_rect rect, const char *href) {
    if (!*remaining || !href || !*href || !fz_is_valid_rect(rect) || fz_is_empty_rect(rect)) return;
    fz_link *prior = *head;
    if (prior && prior->rect.y0 == rect.y0 && prior->rect.y1 == rect.y1 &&
        rect.x0 >= prior->rect.x0 && rect.x0 <= prior->rect.x1 + 1 && !strcmp(prior->uri, href)) {
        prior->rect.x1 = fmaxf(prior->rect.x1, rect.x1);
        return;
    }
    if (strnlen(href, KL_FIXED_LINK_HREF + 1) > KL_FIXED_LINK_HREF) return;
    fz_link *link = fz_new_derived_link(ctx, fz_link, rect, href);
    link->next = prior;
    *head = link;
    (*remaining)--;
}

static unsigned area_coords(const char *text, float *coords, unsigned limit) {
    unsigned count = 0;
    while (text && count < limit) {
        while (*text == ',' || *text == ';' || isspace((unsigned char)*text)) text++;
        if (!*text) break;
        char *end;
        float value = strtof(text, &end);
        if (end == text || !isfinite(value) || fabsf(value) > 65536 ||
            (*end && *end != ',' && *end != ';' && !isspace((unsigned char)*end))) return 0;
        coords[count++] = value;
        text = end;
    }
    if (limit == KL_FIXED_AREA_COORDS && text) {
        while (*text == ',' || *text == ';' || isspace((unsigned char)*text)) text++;
        if (*text) return 0;
    }
    return count;
}

static kl_epub_area *image_area(fz_context *ctx, fz_xml *node, fz_rect image, fz_rect clip) {
    const char *kind = fz_xml_att(node, "shape");
    const char *href = fz_xml_att(node, "href");
    if (!href || strnlen(href, KL_FIXED_LINK_HREF + 1) > KL_FIXED_LINK_HREF ||
        strpbrk(href, "\t\r\n")) href = "";
    char shape = 'r';
    fz_rect rect = image;
    float coords[KL_FIXED_AREA_COORDS];
    unsigned count = 0;
    const char *values = fz_xml_att(node, "coords");
    if (kind && (!strcasecmp(kind, "circle") || !strcasecmp(kind, "circ"))) {
        shape = 'c';
        count = area_coords(values, coords, 3);
        if (count != 3 || coords[2] <= 0) return NULL;
        coords[0] += image.x0;
        coords[1] += image.y0;
        rect = fz_make_rect(coords[0] - coords[2], coords[1] - coords[2],
                            coords[0] + coords[2], coords[1] + coords[2]);
    } else if (kind && (!strcasecmp(kind, "poly") || !strcasecmp(kind, "polygon"))) {
        shape = 'p';
        count = area_coords(values, coords, KL_FIXED_AREA_COORDS) & ~1U;
        if (count < 6) return NULL;
        rect = fz_empty_rect;
        for (unsigned i = 0; i < count; i += 2) {
            float x = (coords[i] += image.x0), y = (coords[i + 1] += image.y0);
            rect = fz_include_point_in_rect(rect, fz_make_point(x, y));
        }
    } else if (!kind || strcasecmp(kind, "default")) {
        if (area_coords(values, coords, 4) != 4) return NULL;
        rect = fz_make_rect(image.x0 + fminf(coords[0], coords[2]), image.y0 + fminf(coords[1], coords[3]),
                            image.x0 + fmaxf(coords[0], coords[2]), image.y0 + fmaxf(coords[1], coords[3]));
    }
    rect = fz_intersect_rect(rect, fz_intersect_rect(image, clip));
    if (fz_is_empty_rect(rect) || !fz_is_valid_rect(rect)) return NULL;
    size_t uri_size = strlen(href) + 1;
    kl_epub_area *area = fz_malloc(ctx, sizeof(*area) + count * sizeof(*coords) + uri_size);
    *area = (kl_epub_area){.bounds = rect, .shape = shape, .count = count};
    memcpy(area->coords, coords, count * sizeof(*coords));
    area->href = memcpy(area->coords + count, href, uri_size);
    return area;
}

void kl_epub_transform_area(kl_epub_area *area, fz_matrix transform, fz_rect clip) {
    area->bounds = fz_intersect_rect(fz_transform_rect(area->bounds, transform), clip);
    unsigned points = area->shape == 'c' ? 2 : area->count;
    for (unsigned i = 0; i < points; i += 2) {
        fz_point p = fz_transform_point(fz_make_point(area->coords[i], area->coords[i + 1]), transform);
        area->coords[i] = p.x;
        area->coords[i + 1] = p.y;
    }
    if (area->shape == 'c') area->coords[2] *= transform.a;
}

typedef struct {
    fz_link **links;
    kl_epub_area **areas;
    fz_rect viewport;
    fz_matrix margin;
    fz_xml *root;
    unsigned remaining, maps;
} html_navigation;

static void html_image_links(fz_context *ctx, html_navigation *nav, fz_html_flow *flow, fz_rect image) {
    fz_rect clip = nav->viewport;
    fz_rect visible = fz_intersect_rect(image, clip);
    if (fz_is_empty_rect(visible) || !fz_is_valid_rect(visible)) return;
    fz_matrix placement = fz_make_matrix(flow->w, 0, 0, flow->h, image.x0, image.y0);
    for (fz_link *link = flow->content.svg_links; link && nav->remaining; link = link->next) {
        fz_rect rect = fz_intersect_rect(fz_transform_rect(link->rect, placement), visible);
        html_link(ctx, nav->links, &nav->remaining, fz_transform_rect(rect, nav->margin), link->uri);
    }
    if (!nav->maps || !nav->root) return;
    const char *usemap = flow->content.usemap;
    const char *name = usemap ? strchr(usemap, '#') : NULL;
    if (!name || !name[1]) return;
    name++;
    nav->maps--;
    fz_xml *map = fz_xml_find_dfs(nav->root, "map", NULL, NULL);
    for (; map; map = fz_xml_find_next_dfs(map, "map", NULL, NULL)) {
        const char *id = fz_xml_att(map, "id"), *label = fz_xml_att(map, "name");
        if ((label && !strcmp(name, label)) || (id && !strcmp(name, id))) break;
    }
    if (!map) return;
    fz_xml *node = fz_xml_find_dfs_top(fz_xml_down(map), "area", NULL, NULL, map);
    while (node && nav->remaining) {
        kl_epub_area *area = image_area(ctx, node, image, clip);
        if (area) {
            kl_epub_transform_area(area, nav->margin, fz_transform_rect(visible, nav->margin));
            *nav->areas = area;
            nav->areas = &area->next;
            nav->remaining--;
        }
        node = fz_xml_find_next_dfs_top(node, "area", NULL, NULL, map);
    }
}

/* Use the same viewport and laid-out boxes that fz_draw_html draws. Keep hrefs encoded
   so that the worker can distinguish an escaped '#' in a member name from a fragment. */
static void html_links(fz_context *ctx, fz_html_box *box, html_navigation *nav) {
    for (; box && nav->remaining; box = box->next) {
        if (box->type == BOX_FLOW) {
            for (fz_html_flow *flow = box->u.flow.head; flow && nav->remaining; flow = flow->next) {
                if (flow->box->style->visibility != V_VISIBLE) continue;
                int image = flow->type == FLOW_IMAGE;
                if (!image && flow->type != FLOW_WORD &&
                    (flow->type != FLOW_SPACE || flow->breaks_line) &&
                    (flow->type != FLOW_SHYPHEN || !flow->breaks_line)) continue;
                float y = image ? flow->y : flow->y - .8f * flow->h;
                fz_rect rect = fz_make_rect(flow->x, y, flow->x + flow->w, y + flow->h);
                html_link(ctx, nav->links, &nav->remaining,
                          fz_transform_rect(fz_intersect_rect(rect, nav->viewport), nav->margin), flow->box->href);
                if (image) html_image_links(ctx, nav, flow, rect);
            }
        } else if (fz_html_box_has_boxes(box) && box->tag && !strcmp(box->tag, "a") &&
                   box->style->visibility == V_VISIBLE) {
            const float *padding = box->u.block.padding;
            const float *border = box->u.block.border;
            fz_rect rect = fz_make_rect(box->s.layout.x - padding[L] - border[L],
                                       box->s.layout.y - padding[T] - border[T],
                                       box->s.layout.x + box->s.layout.w + padding[R] + border[R],
                                       box->s.layout.b + padding[B] + border[B]);
            html_link(ctx, nav->links, &nav->remaining,
                      fz_transform_rect(fz_intersect_rect(rect, nav->viewport), nav->margin), box->href);
        }
        if (box->down) html_links(ctx, box->down, nav);
    }
}

static void load_slot(fz_context *ctx, fz_archive *archive, char *const fields[],
                      int viewport_w, int viewport_h, slot *page, fz_link **links, kl_epub_area **areas) {
    if (!strcmp(fields[0], "-")) return;
    const char *path = fields[1];
    char base[514];
    if (!*path || strlen(path) >= sizeof(base) - 1 || path[0] == '/')
        fz_throw(ctx, FZ_ERROR_FORMAT, "invalid fixed EPUB member");
    fz_dirname(base, path, sizeof(base));
    float w = dimension(ctx, fields[2]), h = dimension(ctx, fields[3]);
    fz_buffer *buffer = NULL;
    fz_stream *stream = NULL;
    fz_display_list *list = NULL;
    fz_device *dev = NULL;
    fz_html_font_set *fonts = NULL;
    fz_html *html = NULL;
    fz_xml_doc *xml = NULL;
    fz_image *image = NULL;
    fz_var(buffer);
    fz_var(stream);
    fz_var(list);
    fz_var(dev);
    fz_var(fonts);
    fz_var(html);
    fz_var(xml);
    fz_var(image);
    fz_try(ctx) {
        if (!strcmp(fields[0], "html") || !strcmp(fields[0], "svg")) {
            stream = fz_open_archive_entry(ctx, archive, path);
            buffer = fz_read_best(ctx, stream, 8192, NULL, MAX_FIXED_MARKUP);
            if (buffer->len > MAX_FIXED_MARKUP) fz_throw(ctx, FZ_ERROR_LIMIT, "oversized fixed EPUB page");
        } else {
            buffer = fz_read_archive_entry(ctx, archive, path);
        }
        if (!strcmp(fields[0], "html")) {
            if (w <= 0) w = viewport_w;
            if (h <= 0) h = viewport_h;
            check_size(ctx, w, h);
            fonts = fz_new_html_font_set(ctx);
            html = fz_parse_html(ctx, fonts, archive, base, buffer, NULL, 1, 1, FZ_HTML_FLAVOR_FIXED_EPUB, 1);
            html->meta_w = w;
            html->meta_h = h;
            fz_layout_html(ctx, html, w, h, 16);
            list = fz_new_display_list(ctx, fz_make_rect(0, 0, w, h));
            dev = fz_new_list_device(ctx, list);
            fz_draw_html(ctx, dev, fz_identity, html, 0);
            fz_close_device(ctx, dev);
            if (links) {
                html_navigation nav = {.links = links, .areas = areas, .remaining = KL_FIXED_LINKS, .maps = KL_FIXED_LINKS,
                    .root = fz_xml_root(html->tree.fixed_xml), .viewport = fz_make_rect(0, 0, html->page_w, html->page_h),
                    .margin = fz_translate(html->page_margin[L], html->page_margin[T])};
                html_links(ctx, html->tree.root->down, &nav);
            }
        } else if (!strcmp(fields[0], "svg")) {
            xml = fz_parse_xml(ctx, buffer, 0);
            fz_xml *root = fz_xml_root(xml);
            if (!fz_xml_is_tag(root, "svg")) fz_throw(ctx, FZ_ERROR_FORMAT, "invalid EPUB SVG");
            if (w > 0 && h > 0) {
                char width[32], height[32];
                snprintf(width, sizeof(width), "%.8g", (double)w);
                snprintf(height, sizeof(height), "%.8g", (double)h);
                fz_xml_add_att(ctx, xml->u.doc.pool, root, "width", width);
                fz_xml_add_att(ctx, xml->u.doc.pool, root, "height", height);
            }
            list = fz_new_display_list_from_svg_xml_with_links(ctx, xml, root, base, archive, &w, &h,
                                                               links, KL_FIXED_LINKS, KL_FIXED_LINK_HREF);
        } else if (!strcmp(fields[0], "image")) {
            if (buffer->len > 32 * 1024 * 1024) fz_throw(ctx, FZ_ERROR_LIMIT, "oversized EPUB raster member");
            image = fz_new_image_from_buffer(ctx, buffer);
            w = image->w;
            h = image->h;
            check_size(ctx, w, h);
            list = fz_new_display_list(ctx, fz_make_rect(0, 0, w, h));
            dev = fz_new_list_device(ctx, list);
            fz_fill_image(ctx, dev, image, fz_scale(w, h), 1, fz_default_color_params);
            fz_close_device(ctx, dev);
        } else fz_throw(ctx, FZ_ERROR_FORMAT, "invalid fixed EPUB media type");
        check_size(ctx, w, h);
        *page = (slot){list, w, h};
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_image(ctx, image);
        fz_drop_xml(ctx, xml);
        fz_drop_html(ctx, html);
        fz_drop_html_font_set(ctx, fonts);
        fz_drop_buffer(ctx, buffer);
        fz_drop_stream(ctx, stream);
    }
    fz_catch(ctx) {
        fz_drop_display_list(ctx, list);
        fz_rethrow(ctx);
    }
}

static void draw_slot(fz_context *ctx, fz_device *dev, fz_path *clip, slot page, float x, float height,
                      fz_link *links, kl_epub_area *areas) {
    if (!page.list) return;
    float scale = height / page.h;
    fz_rect bounds = fz_make_rect(x, 0, x + page.w * scale, height);
    fz_rectto(ctx, clip, bounds.x0, bounds.y0, bounds.x1, bounds.y1);
    fz_clip_path(ctx, dev, clip, 0, fz_identity, bounds);
    fz_matrix transform = fz_make_matrix(scale, 0, 0, scale, x, 0);
    fz_run_display_list(ctx, page.list, dev, transform, bounds, NULL);
    fz_pop_clip(ctx, dev);
    for (fz_link *link = links; link; link = link->next)
        link->rect = fz_intersect_rect(fz_transform_rect(link->rect, transform), bounds);
    for (kl_epub_area *area = areas; area; area = area->next)
        kl_epub_transform_area(area, transform, bounds);
}

void kl_epub_drop_page_links(fz_context *ctx, kl_epub_page_links *links) {
    for (unsigned i = 0; i < 2; i++) {
        fz_drop_link(ctx, links->slots[i]);
        kl_epub_area *area = links->areas[i];
        while (area) {
            kl_epub_area *next = area->next;
            fz_free(ctx, area);
            area = next;
        }
    }
}

fz_display_list *kl_epub_display_list(fz_context *ctx, const char *book, char *const fields[],
                                      int spread, int viewport_w, int viewport_h, kl_epub_page_links *links) {
    fz_archive *archive = NULL;
    fz_display_list *list = NULL;
    fz_device *dev = NULL;
    fz_path *left_clip = NULL, *right_clip = NULL;
    slot left = {0}, right = {0};
    fz_var(archive);
    fz_var(list);
    fz_var(dev);
    fz_var(left_clip);
    fz_var(right_clip);
    fz_var(left);
    fz_var(right);
    fz_try(ctx) {
        archive = fz_open_archive(ctx, book);
        if (strcmp(fz_archive_format(ctx, archive), "zip"))
            fz_throw(ctx, FZ_ERROR_FORMAT, "expected an EPUB ZIP archive");
        load_slot(ctx, archive, fields, spread ? viewport_w / 2 : viewport_w, viewport_h,
                  &left, links ? &links->slots[0] : NULL, links ? &links->areas[0] : NULL);
        if (spread) load_slot(ctx, archive, fields + 4, viewport_w / 2, viewport_h,
                              &right, links ? &links->slots[1] : NULL, links ? &links->areas[1] : NULL);
        if ((!spread && !left.list) || (!left.list && !right.list))
            fz_throw(ctx, FZ_ERROR_FORMAT, "empty fixed EPUB viewport");
        const float height = fmaxf(left.h, right.h);
        const float first = left.list ? height * left.w / left.h : height * right.w / right.h;
        const float second = right.list ? height * right.w / right.h : first;
        const float width = first + (spread ? second : 0);
        check_size(ctx, width, height);
        list = fz_new_display_list(ctx, fz_make_rect(0, 0, width, height));
        dev = fz_new_list_device(ctx, list);
        left_clip = fz_new_path(ctx);
        draw_slot(ctx, dev, left_clip, left, 0, height,
                  links ? links->slots[0] : NULL, links ? links->areas[0] : NULL);
        if (right.list) {
            right_clip = fz_new_path(ctx);
            draw_slot(ctx, dev, right_clip, right, first, height,
                      links ? links->slots[1] : NULL, links ? links->areas[1] : NULL);
        }
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_path(ctx, right_clip);
        fz_drop_path(ctx, left_clip);
        fz_drop_device(ctx, dev);
        fz_drop_display_list(ctx, left.list);
        fz_drop_display_list(ctx, right.list);
        fz_drop_archive(ctx, archive);
    }
    fz_catch(ctx) {
        fz_drop_display_list(ctx, list);
        fz_rethrow(ctx);
    }
    return list;
}
