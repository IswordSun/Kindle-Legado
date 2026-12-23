#ifndef KL_CORE_UI_TEXT_KEYBOARD_H
#define KL_CORE_UI_TEXT_KEYBOARD_H
#include "chrome.h"
#include "text_input.h"
#define KL_CORE_TEXT_KEYBOARD_KEY_MAX 30
typedef enum {
    KL_CORE_TEXT_KEYBOARD_NONE,KL_CORE_TEXT_KEYBOARD_KEY,KL_CORE_TEXT_KEYBOARD_CANDIDATE,
    KL_CORE_TEXT_KEYBOARD_MODE,KL_CORE_TEXT_KEYBOARD_BACKSPACE,KL_CORE_TEXT_KEYBOARD_SPACE,
    KL_CORE_TEXT_KEYBOARD_SUBMIT,KL_CORE_TEXT_KEYBOARD_HIDE,
    KL_CORE_TEXT_KEYBOARD_PREVIOUS,KL_CORE_TEXT_KEYBOARD_NEXT,KL_CORE_TEXT_KEYBOARD_PASTE,KL_CORE_TEXT_KEYBOARD_SHIFT
} kl_core_text_keyboard_action_kind;
enum { KL_CORE_TEXT_KEYBOARD_DAV = 1, KL_CORE_TEXT_KEYBOARD_UPPER = 2,
       KL_CORE_TEXT_KEYBOARD_SUBMIT_DISABLED = 4 };
typedef struct {kl_core_text_keyboard_action_kind kind;size_t value;} kl_core_text_keyboard_action;
typedef struct {
    kl_core_ui_box panel,composition,paste,hide,candidates[KL_CORE_TEXT_INPUT_CANDIDATES_PER_PAGE],previous,next;
    kl_core_ui_box keys[KL_CORE_TEXT_KEYBOARD_KEY_MAX],modes[4],space,backspace,submit;
    kl_core_ui_box modifier, comma, period, quick[10];
    const char *shortcuts;
    uint32_t characters[KL_CORE_TEXT_KEYBOARD_KEY_MAX];size_t key_count;
} kl_core_text_keyboard_layout;
/* Apply an ordinary editing action. Owners handle submit, hide and special
   fields with their own validation (e.g. URLs and passwords). */
enum { KL_KEYBOARD_STRIP = 1, KL_KEYBOARD_FIELD, KL_KEYBOARD_LAYOUT };
/* Return the region affected, zero on a no-op, or -1 on rejection. */
int kl_core_text_keyboard_edit(kl_core_text_input *input, kl_core_text_keyboard_action action);
/* panel.y is the last usable edge for results above the visible keyboard. */
int kl_core_text_keyboard_geometry(const kl_core_text_input *input,int width,int height,kl_core_text_keyboard_layout *out);
kl_core_text_keyboard_action kl_core_text_keyboard_hit(const kl_core_text_input *input,int width,int height,int x,int y);
int kl_core_text_keyboard_render(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int width,int height,int stride,const char *submit_label);
int kl_core_text_keyboard_geometry_with_options(const kl_core_text_input *input,int width,int height,unsigned options,kl_core_text_keyboard_layout *out);
kl_core_text_keyboard_action kl_core_text_keyboard_hit_with_options(const kl_core_text_input *input,int width,int height,int x,int y,unsigned options);
/* Paint only panel; existing results above panel are preserved. */
int kl_core_text_keyboard_render_with_options(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int width,int height,int stride,const char *submit_label,unsigned options);
int kl_core_text_keyboard_render_input(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int w,int h,int stride);

#endif
