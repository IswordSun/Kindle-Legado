#ifndef KL_CORE_UI_TEXT_INPUT_H
#define KL_CORE_UI_TEXT_INPUT_H
#include <stddef.h>
#include <stdint.h>

#define KL_CORE_TEXT_INPUT_MAX_BYTES 256u
#define KL_CORE_TEXT_INPUT_STORAGE_BYTES 1024u
#define KL_CORE_TEXT_INPUT_COMPOSITION_BYTES 64u
#define KL_CORE_TEXT_INPUT_CANDIDATES_PER_PAGE 6u
#define KL_CORE_TEXT_INPUT_CANDIDATE_BYTES 25u
#define KL_CORE_TEXT_INPUT_SUGGESTIONS 24u
typedef enum {KL_CORE_TEXT_PINYIN,KL_CORE_TEXT_ENGLISH,KL_CORE_TEXT_NUMBER,KL_CORE_TEXT_SYMBOL} kl_core_text_input_mode;
typedef struct {char text[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES];size_t consumed;uint32_t weight;} kl_core_text_suggestion;
typedef struct {
    char text[KL_CORE_TEXT_INPUT_STORAGE_BYTES+1];
    size_t max_bytes;
    char composition[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES];
    kl_core_text_input_mode mode;
    kl_core_text_input_mode language; /* Pinyin/English; retained in number/symbol pages. */
    size_t candidate_page;
    int upper;
    char context[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES];
    kl_core_text_suggestion suggestions[KL_CORE_TEXT_INPUT_SUGGESTIONS];
    size_t suggestion_count,syllable_index,syllable_bytes;
} kl_core_text_input;

/* Valid UTF-8 printable text, no C0/C1 controls, maximum 256 bytes. Init starts
   in pinyin mode; set preserves mode. Invalid input leaves the owner unchanged. */
int kl_core_text_input_init(kl_core_text_input *input,const char *text);
int kl_core_text_input_init_with_limit(kl_core_text_input *input,const char *text,size_t max_bytes);
/* Mutators below: 1=changed, 0=no change, -1=rejected without mutation. */
int kl_core_text_input_set(kl_core_text_input *input,const char *text);
/* A page change commits pending text atomically; the current page is a no-op. */
int kl_core_text_input_set_mode(kl_core_text_input *input,kl_core_text_input_mode mode);
int kl_core_text_input_set_composition(kl_core_text_input *input,const char *pinyin);
int kl_core_text_input_cancel_composition(kl_core_text_input *input);
int kl_core_text_input_clear(kl_core_text_input *input);
/* Commit all remaining pinyin without losing a partially converted suffix.
   Reject incomplete syllables and overflow without changing the input. */
int kl_core_text_input_confirm(kl_core_text_input *input);
/* Key accepts printable Unicode. Pinyin letters form words (v means ü),
   English inserts literally; number mode accepts digits/punctuation, not letters.
   Space chooses the first composing candidate on the current page. Apostrophe
   separates syllables; Chinese comma/period commit the pending word atomically.
   Prediction is local, bounded, and never uploaded or learned from user text. */
int kl_core_text_input_key(kl_core_text_input *input,uint32_t key);
/* Insert a printable ASCII string literally, then discard composition. */
int kl_core_text_input_commit_ascii(kl_core_text_input *input,const char *ascii);
/* Literal UTF-8 paste. Line separators become spaces in single-line inputs;
   punctuation is preserved. Overflow/invalid UTF-8 leaves composition and text intact. */
int kl_core_text_input_paste(kl_core_text_input *input,const char *text);
/* Delete one composition letter first; otherwise delete one UTF-8 codepoint. */
int kl_core_text_input_delete(kl_core_text_input *input);
const char *kl_core_text_input_query(const kl_core_text_input *input);

/* Local phrase, continuation and single-character candidates. Absolute indices;
   long phrases use three wider slots, otherwise six slots per page. */
size_t kl_core_text_input_candidate_count(const kl_core_text_input *input);
size_t kl_core_text_input_candidates_per_page(const kl_core_text_input *input);
size_t kl_core_text_input_candidate_pages(const kl_core_text_input *input);
int kl_core_text_input_candidate(const kl_core_text_input *input,size_t index,char utf8[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES]);
int kl_core_text_input_choose(kl_core_text_input *input,size_t index);
int kl_core_text_input_candidate_page(kl_core_text_input *input,int direction);
/* Most common tone-free reading for one standard simplified character; v=ü.
   0=found, -1=unmapped/invalid. Output unchanged on failure. */
int kl_core_text_pinyin(uint32_t codepoint,char pinyin[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES]);
#endif
