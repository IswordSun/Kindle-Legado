#include "ui/text_keyboard.h"
#include "ui/clipboard.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static kl_core_text_keyboard_action press(kl_core_text_input *in, int w, int h, unsigned options,
                                          kl_core_ui_box key, kl_core_text_keyboard_action_kind kind) {
    assert(key.x >= 0 && key.y >= 0 && key.w > 0 && key.h > 0 && key.x+key.w <= w && key.y+key.h <= h);
    kl_core_text_keyboard_action action = kl_core_text_keyboard_hit_with_options(
        in, w, h, key.x + key.w/2, key.y + key.h/2, options);
    assert(action.kind == kind);
    return action;
}

void test_keyboard(kl_core_font *font, int w, int h) {
    kl_core_text_input in;
    kl_core_text_keyboard_layout g;
    uint8_t *page = malloc((size_t)w*h), *full = malloc((size_t)w*h);
    assert(page && full);
    memset(page, 255, (size_t)w*h);
    assert(!kl_core_text_input_init(&in, ""));
    for (int dav = 0; dav < 2; ++dav) {
        for (int i = 0; i <= KL_CORE_TEXT_SYMBOL; ++i) {
            unsigned opts = dav ? KL_CORE_TEXT_KEYBOARD_DAV | KL_CORE_TEXT_KEYBOARD_UPPER : 0;
            assert(kl_core_text_input_set_mode(&in,i) >= 0);
            assert(!kl_core_text_keyboard_geometry_with_options(&in,w,h,opts,&g));
            assert(g.panel.y > h/2 && g.panel.y + g.panel.h == h);
            assert(g.key_count <= KL_CORE_TEXT_KEYBOARD_KEY_MAX && g.space.w > w/4);
            assert(g.backspace.y == g.keys[g.key_count-1].y);
            for (size_t j = 0; j < g.key_count; ++j)
                assert(press(&in,w,h,opts,g.keys[j],KL_CORE_TEXT_KEYBOARD_KEY).value == g.characters[j]);
            for (size_t j = 0; g.shortcuts[j]; ++j)
                assert(press(&in,w,h,opts,g.quick[j],KL_CORE_TEXT_KEYBOARD_KEY).value == (unsigned)g.shortcuts[j]);
            for (int j = 0; j < 4; j++) if (g.modes[j].w)
                assert(press(&in,w,h,opts,g.modes[j],KL_CORE_TEXT_KEYBOARD_MODE).value == (unsigned)j);
            if (i == KL_CORE_TEXT_ENGLISH) {
                assert(g.characters[0] == (dav ? 'Q' : 'q'));
                press(&in,w,h,opts,g.modifier,KL_CORE_TEXT_KEYBOARD_SHIFT);
                if (dav) assert(!strcmp(g.shortcuts, "@._-/:"));
            }
            press(&in,w,h,opts,g.submit,KL_CORE_TEXT_KEYBOARD_SUBMIT);
            press(&in,w,h,opts,g.backspace,KL_CORE_TEXT_KEYBOARD_BACKSPACE);
            press(&in,w,h,opts,g.space,KL_CORE_TEXT_KEYBOARD_SPACE);
            press(&in,w,h,opts,g.hide,KL_CORE_TEXT_KEYBOARD_HIDE);
            assert(!kl_core_text_keyboard_render_with_options(&in,font,page,w,h,w,"保存笔记",opts));
        }
    }
    assert(!kl_core_text_input_init(&in, ""));
    assert(!kl_core_text_keyboard_render(&in,font,page,w,h,w,"保存笔记"));
    for (const char *key = "hlm"; *key; ++key) {
        assert(!kl_core_text_keyboard_geometry(&in,w,h,&g));
        size_t i = 0;
        while (i < g.key_count && g.characters[i] != (unsigned)*key) ++i;
        assert(i < g.key_count);
        kl_core_text_keyboard_action a = press(&in,w,h,0,g.keys[i],KL_CORE_TEXT_KEYBOARD_KEY);
        assert(kl_core_text_keyboard_edit(&in,a) == KL_KEYBOARD_STRIP);
        memcpy(full,page,(size_t)w*h);
        assert(!kl_core_text_keyboard_render_input(&in,font,page,w,h,w));
        assert(!kl_core_text_keyboard_render(&in,font,full,w,h,w,"保存笔记"));
        assert(!memcmp(full,page,(size_t)w*h));
    }
    assert(!kl_core_text_keyboard_geometry(&in,w,h,&g));
    assert(!g.shortcuts && !strcmp(in.suggestions[0].text, "红楼梦"));
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.candidates[0],KL_CORE_TEXT_KEYBOARD_CANDIDATE)) == KL_KEYBOARD_FIELD);
    assert(!strcmp(in.text,"红楼梦"));
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.comma,KL_CORE_TEXT_KEYBOARD_KEY)) == KL_KEYBOARD_FIELD);
    assert(!strcmp(in.text,"红楼梦，"));
    assert(kl_core_text_input_set_composition(&in,"nihao") == 1);
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.space,KL_CORE_TEXT_KEYBOARD_SPACE)) == KL_KEYBOARD_FIELD);
    assert(!strcmp(in.text,"红楼梦，你好"));
    assert(kl_core_text_input_set_composition(&in,"shi") == 1);
    assert(!kl_core_text_keyboard_geometry(&in,w,h,&g));
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.next,KL_CORE_TEXT_KEYBOARD_NEXT)) == KL_KEYBOARD_STRIP);
    assert(in.candidate_page == 1);
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.previous,KL_CORE_TEXT_KEYBOARD_PREVIOUS)) == KL_KEYBOARD_STRIP);
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.backspace,KL_CORE_TEXT_KEYBOARD_BACKSPACE)) == KL_KEYBOARD_STRIP);
    assert(!strcmp(in.composition,"sh"));
    assert(kl_core_text_input_clear(&in));
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.modes[KL_CORE_TEXT_ENGLISH],KL_CORE_TEXT_KEYBOARD_MODE)) == KL_KEYBOARD_LAYOUT);
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.modifier,KL_CORE_TEXT_KEYBOARD_SHIFT)) == KL_KEYBOARD_LAYOUT);
    assert(!kl_core_text_keyboard_geometry(&in,w,h,&g));
    assert(kl_core_text_keyboard_edit(&in,press(&in,w,h,0,g.keys[0],KL_CORE_TEXT_KEYBOARD_KEY)) == KL_KEYBOARD_FIELD);
    assert(!strcmp(in.text,"Q"));
    assert(!kl_core_text_input_init(&in,""));
    assert(kl_core_text_input_set_composition(&in,"nihaohongloumeng") == 1);
    assert(kl_core_text_input_confirm(&in) == 1 && !strcmp(in.text,"你好红楼梦") && !*in.composition);
    assert(!kl_core_text_input_init_with_limit(&in,"",6));
    assert(kl_core_text_input_set_composition(&in,"nihaohongloumeng") == 1);
    assert(kl_core_text_input_confirm(&in) < 0 && !*in.text && !strcmp(in.composition,"nihaohongloumeng"));
    free(page);
    free(full);
}
