#ifndef KL_CORE_CHAPTER_DOCUMENT_H
#define KL_CORE_CHAPTER_DOCUMENT_H
#include <stddef.h>
#include <stdint.h>
#include "reader/layout.h"
#define KL_CORE_DOCUMENT_VERSION 1u
#define KL_CORE_DOCUMENT_MAX_HTML (4u*1024u*1024u)
/* Generated reader headings cannot alias any byte in the cached carrier. */
#define KL_CORE_DOCUMENT_GENERATED_SOURCE (KL_CORE_DOCUMENT_MAX_HTML+1u)
/* Match the size allowed for an imported EPUB spine member in engine/epub.rs. */
#define KL_CORE_DOCUMENT_MAX_UNITS (1024u*1024u)
#define KL_CORE_DOCUMENT_MAX_DEPTH 64u
enum { KL_CORE_DOC_UNKNOWN_ENTITY=1, KL_CORE_DOC_STYLES_IGNORED=2, KL_CORE_DOC_UNSUPPORTED=4, KL_CORE_DOC_STYLE_BUDGET=8, KL_CORE_DOC_MARKUP_RECOVERED=16, KL_CORE_DOC_TEXT_CONTROLS=32, KL_CORE_DOC_LINKED_STYLES=64 };
typedef enum { KL_CORE_BLOCK_PARAGRAPH, KL_CORE_BLOCK_HEADING, KL_CORE_BLOCK_PRE, KL_CORE_BLOCK_NOTE, KL_CORE_BLOCK_CAPTION } kl_core_block_kind;
typedef enum { KL_CORE_RESOURCE_IMAGE, KL_CORE_RESOURCE_LINK, KL_CORE_RESOURCE_NOTEREF, KL_CORE_RESOURCE_TEXT_NOTE } kl_core_resource_kind;
typedef enum { KL_CORE_TEXT_ORIGINAL, KL_CORE_TEXT_WITH_TRANSLATION, KL_CORE_TEXT_SIMPLIFIED, KL_CORE_TEXT_TRANSLATION_ONLY } kl_core_text_display;
typedef enum { KL_CORE_EPUB_ORIGINAL_LEGACY, KL_CORE_EPUB_ORIGINAL_NONE, KL_CORE_EPUB_ORIGINAL_FOREIGN,
               KL_CORE_EPUB_ORIGINAL_TRADITIONAL } kl_core_epub_original_mode;
enum { KL_CORE_MARK_NO_TRANSLATION,KL_CORE_MARK_NORMAL,KL_CORE_MARK_TRADITIONAL,KL_CORE_MARK_SIMPLIFIED };
#define KL_CORE_TRANSLATE_REFERENCE_UNITS 100u
/* Room for the bounded prefix and the next complete UTF-8 scalar. */
#define KL_CORE_DOCUMENT_REFERENCE_BYTES (KL_CORE_TRANSLATE_REFERENCE_UNITS*3+5)
/* cloud is the official parser's original-XHTML UTF-16 coordinate, or the
   raw source UTF-16 coordinate for explicit TXT.
   SKIP denotes generated separators; UNSUPPORTED is never uploaded. */
#define KL_CORE_CLOUD_SKIP UINT32_MAX
#define KL_CORE_CLOUD_UNSUPPORTED (UINT32_MAX-1u)
/* source/end are carrier bytes, or the disjoint generated-heading range. */
typedef struct { uint32_t text,source,end,utf16,cloud; } kl_core_document_unit;
/* Source coordinates from the unfiltered EPUB text. Zero is unmapped. */
typedef struct { uint32_t start,end; uint16_t group; } kl_core_cht2s_anchor;
typedef struct { uint32_t source,byte; } kl_core_epub_break_alias;
typedef struct { uint32_t raw,end,index; } kl_core_epub_mark_shift;
typedef struct { uint32_t byte,length; size_t rendered; char *text; } kl_core_epub_wire_replacement;
typedef struct { uint32_t start,end; unsigned char mode; } kl_core_cht2s_style_span;
/* Resolved EPUB translation declaration at a source tag. */
typedef struct { uint32_t source; unsigned mode; int cht2s; } kl_core_epub_translation_mark;
typedef struct { uint32_t start,end,source; kl_core_block_kind kind; unsigned level; char *id; kl_core_heading_style style; uint32_t parent_source; unsigned cht2s_variant,foreign_translation,translation_reference; unsigned reader_prose_family; } kl_core_document_block;
typedef struct { kl_core_heading_style style; uint32_t source; } kl_core_document_container;
typedef struct { uint32_t start,end,source; kl_core_resource_kind kind; char *target,*label; int width,height;
    int align,space_before,space_after; unsigned spacing,flags;
    kl_core_image_sizing sizing;
    unsigned image_active, image_linked, video;
    int float_side,float_gap;
} kl_core_document_resource;
/* EPUB id/name anchors retained for catalogue subheading jumps. */
typedef struct { char *id; uint32_t text; } kl_core_document_anchor_map;
/* A non-rendered original paragraph, located at the break between glyphs. */
typedef struct { uint32_t text,source; char *excerpt; } kl_core_document_reference;
/* Bounded publisher CSS subset: tag/class/id and descendant selectors, image sizing,
   heading/caption layout, and inline glyph styles.
   Does not change text/source units or replace the user's body typography. */
typedef struct {
    char *text; size_t length,html_length;
    kl_core_document_unit *units; size_t unit_count;
    kl_core_cht2s_anchor *cht2s_anchors;
    kl_core_cht2s_style_span *cht2s_styles; size_t cht2s_style_count;
    kl_core_document_block *blocks; size_t block_count;
    kl_core_document_container *containers; size_t container_count;
    kl_core_document_resource *resources; size_t resource_count;
    kl_core_document_anchor_map *anchors; size_t anchor_count;
    kl_core_epub_anchor_span *epub_anchors; size_t epub_anchor_count;
    kl_core_epub_code_box *epub_codes; size_t epub_code_count;
    uint32_t *code_crlf; size_t code_crlf_count;
    kl_core_epub_wire_replacement *wire_replacements; size_t wire_replacement_count;
    kl_core_epub_mark_shift *mark_shifts;size_t mark_shift_count;
    kl_core_epub_break_alias *code_break_aliases; size_t code_break_alias_count;
    kl_core_glyph_style_span *glyph_styles; size_t glyph_style_count;
    kl_core_epub_translation_mark *translation_marks; size_t translation_mark_count;
    kl_core_document_reference *hidden_references; size_t hidden_reference_count;
    uint32_t utf16_length,source_utf16_length; unsigned warnings;
    int cloud_supported,source_reordered,native_cht2s,full_cht2s;
    int quote_code_theme,native_code,code_final_break;
    int native_foreign,full_foreign,native_video,native_svg;
    int index_legacy_variants;
    kl_core_epub_original_mode original_mode;
    /* Strict, explicitly closed HTML BODY with no visible content/resources.
       Empty responses, plain whitespace and recovered markup are not pages. */
    int empty_page;
} kl_core_document;
/* Bilingual and translation-only views use the carrier's base underline
   range. Original text uses that range when it is a foreign translation. */
static inline int kl_core_document_foreign_view(const kl_core_document *doc,kl_core_text_display display){
    return doc->native_foreign&&doc->translation_mark_count&&
        (display==KL_CORE_TEXT_WITH_TRANSLATION||display==KL_CORE_TEXT_TRANSLATION_ONLY||
         (display==KL_CORE_TEXT_ORIGINAL&&!doc->native_cht2s));
}
int kl_core_document_image_styles(kl_core_document *doc,const char *html,size_t len,const char *css,size_t css_len);
int kl_core_document_epub_styles(kl_core_document *doc,const char *html,size_t len,const char *css,size_t css_len);
int kl_core_document_imported_epub_styles(kl_core_document *doc,const char *html,size_t len,const char *css,size_t css_len);
/* Keep reader layout rules and apply only typography from publisher styles. */
int kl_core_document_epub_stylesheet(kl_core_document *doc,const char *html,size_t len,const char *css,size_t css_len,
                               const char *publisher,size_t publisher_len);
typedef int (*kl_core_stylesheet_link_fn)(const char *href,void *context);
int kl_core_document_stylesheet_links(const char *html,size_t len,kl_core_stylesheet_link_fn visit,void *context);

// ordinal distinguishes characters generated from the same source tag (images).
typedef struct { uint32_t source,ordinal; } kl_core_source_anchor;
// Bounded XHTML/common HTML-fragment subset, not a browser DOM/CSS engine.
// Missing/misnested structural closers may recover with cloud mapping disabled.
// out must be empty; input is borrowed only while parsing. 0 success, -1 invalid,
// -2 capacity/allocation failure. On error out is empty.
int kl_core_document_parse(const char *html,size_t len,kl_core_document *out);
/* Decode an attribute value to allocated UTF-8, using the document entity rules. */
int kl_core_document_decode_attribute(const char *html,size_t len,char **out,unsigned *warnings);
/* Presentation only; callers must independently establish translation rights.
   Raw carrier/cache/source coordinates are unchanged across these views. */
int kl_core_document_parse_display(const char *html,size_t len,kl_core_text_display display,kl_core_document *out);
/* Resolve native stylesheet ranges before constructing the selected view. */
int kl_core_document_parse_epub(const char *html,size_t len,kl_core_text_display display,kl_core_epub_original_mode original,
    const char *css,size_t css_len,kl_core_document *out);
/* Reuse the stylesheet ranges of the exact source already opened. */
int kl_core_document_project_epub(const char *html,size_t len,kl_core_text_display display,kl_core_epub_original_mode original,
    const kl_core_epub_translation_mark *marks,size_t mark_count,kl_core_document *out);
/* The native index includes both legacy class-only script variants.
   Use this projection only to calculate native reading coordinates. */
int kl_core_document_project_epub_index(const char *html,size_t len,kl_core_epub_original_mode original,
    const kl_core_epub_translation_mark *marks,size_t mark_count,kl_core_document *out);
/* Native EPUB views selected by the book's verified wr-cht2s stylesheet. */
int kl_core_document_parse_cht2s(const char *html,size_t len,kl_core_text_display display,
    const char *css,size_t css_len,kl_core_document *out);
/* Exact visible text start in the APK's native EPUB position domain. */
int kl_core_document_native_epub_byte(const kl_core_document *doc,const char *html,size_t len,
    uint32_t offset,size_t *byte);
/* Page starts in the EPUB indexer's UTF-16 text and HTML domains.
   Layout-only whitespace at a page start advances byte to its first source glyph. */
typedef struct {size_t byte,end;uint32_t text_offset,html_offset,last;} kl_core_native_epub_page;
int kl_core_document_native_epub_report_pages(const kl_core_document *doc,const char *html,size_t len,
    kl_core_native_epub_page *pages,size_t count,uint32_t *words);
/* Retain a valid UTF-8 prefix when only the excerpt exceeds capacity. */
int kl_core_document_native_epub_excerpt(const kl_core_document *,size_t from,size_t to,
    int final,char *out,size_t capacity);
/* A report spans the indexed glyph at from up to the next page's glyph at to. */
int kl_core_document_native_epub_page_excerpt(const kl_core_document *,size_t from,size_t to,
    int final,char *out,size_t capacity);
/* Temporary native index for plain EPUB annotations. Caller frees the array. */
kl_core_cht2s_anchor *kl_core_document_epub_annotation_anchors(const kl_core_document *,const char *,size_t length);
/* Translate literal UTF-16 offsets in text redirected by a self-closing BR. */
uint32_t kl_core_document_epub_mark_offset(const kl_core_document *,uint32_t raw);
uint32_t kl_core_document_epub_mark_source(const kl_core_document *,uint32_t indexed);
int kl_core_document_note_image_at(const kl_core_document *,size_t byte);
/* ReviewSummary uses [插图]/[视频] for indexed media. A positive result
   denotes a valid, truncated UTF-8 prefix; a negative result is unmappable. */
int kl_core_document_native_review_excerpt(const kl_core_document *,size_t from,size_t to,char *out,size_t capacity);
/* Project source units to the glyphs sampled by the translation endpoint,
   including one 图 per image. */
int kl_core_document_reference_excerpt(const kl_core_document *,const char *html,size_t len,
    size_t from,size_t to,char out[KL_CORE_DOCUMENT_REFERENCE_BYTES]);
/* Same carrier, alternate view: exact source first, then paired sibling
   paragraph. Foreign hidden text falls back to its original paragraph start. */
int kl_core_document_display_position(const char *html,size_t len,const kl_core_document *from,
    const kl_core_document *to,size_t anchor,size_t *byte);
/* Literal TXT: markup/entities remain text. Nonprinting SOH/SO/SI formatting
   is hidden from layout only; carrier bytes and raw UTF-16 offsets remain. */
int kl_core_document_parse_text(const char *text,size_t len,kl_core_document *out);
void kl_core_document_free(kl_core_document *doc);
int kl_core_document_anchor(const kl_core_document *doc,size_t text_byte,kl_core_source_anchor *anchor);
int kl_core_document_locate(const kl_core_document *doc,kl_core_source_anchor anchor,size_t *text_byte);
int kl_core_document_find_anchor(const kl_core_document *doc,const char *id,size_t *text_byte);
/* Decode an EPUB URL component or a form-encoded footnote payload. */
int kl_core_document_url_decode(const char *input,size_t length,char *out,size_t capacity,int form);
#endif
