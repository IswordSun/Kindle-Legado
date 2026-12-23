#include "text_keyboard.h"
#include "painter.h"
#include "clipboard.h"

static int inside(kl_core_ui_box b, int x, int y) {
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

static int upper(const kl_core_text_input *input, unsigned options) {
    return options & KL_CORE_TEXT_KEYBOARD_DAV ? !!(options & KL_CORE_TEXT_KEYBOARD_UPPER) : input->upper;
}

static int chinese(const kl_core_text_input *input, unsigned options) {
    return !(options & KL_CORE_TEXT_KEYBOARD_DAV) && input->language == KL_CORE_TEXT_PINYIN;
}

/* Keep every row aligned to the same edges, including the last few pixels
   left over on narrow screens. Boxes describe touch areas, not keycaps. */
static kl_core_ui_box cell(kl_core_ui_box row, int start, int span, int total) {
    int left = row.w * start / total;
    return (kl_core_ui_box){row.x + left, row.y, row.w * (start + span) / total - left, row.h};
}

int kl_core_text_keyboard_geometry_with_options(const kl_core_text_input *input, int w, int h,
                                                unsigned options, kl_core_text_keyboard_layout *g) {
    /* The library passes a content viewport below its status bar.
       Validate the panel size but keep all keys relative to the content. */
    int supported = kl_core_ui_viewport_supported(w,h) ||
        (h < 800 && kl_core_ui_viewport_supported(w,h + kl_core_ui_unit(w,64)));
    if (!input || !g || !supported ||
        input->mode < KL_CORE_TEXT_PINYIN || input->mode > KL_CORE_TEXT_SYMBOL) return -1;
    memset(g, 0, sizeof(*g));
    int s = w < h ? w : h;
    int margin = kl_core_ui_unit(s, 8), pad = kl_core_ui_unit(s, 12);
    int compose = kl_core_ui_unit(s, 64), candidate = kl_core_ui_unit(s, 84);
    int key = kl_core_ui_unit(s, w > h ? 88 : 100);
    int total = compose + candidate + key * 4 + pad;
    int y = h - total, action = kl_core_ui_unit(s, 128);
    g->panel = (kl_core_ui_box){0, y, w, total};
    g->composition = (kl_core_ui_box){2*pad, y, w - 4*pad - 2*action, compose};
    g->paste = (kl_core_ui_box){w - pad - 2*action, y, action, compose};
    g->hide = (kl_core_ui_box){w - pad - action, y, action, compose};

    int dav = (options & KL_CORE_TEXT_KEYBOARD_DAV) != 0;
    int cn = chinese(input, options);
    kl_core_ui_box row = {margin, y + compose, w - 2*margin, candidate};
    if (input->mode == KL_CORE_TEXT_PINYIN && (input->composition[0] || input->suggestion_count)) {
        int nav = kl_core_ui_unit(s, 82);
        g->previous = (kl_core_ui_box){row.x, row.y, nav, row.h};
        g->next = (kl_core_ui_box){row.x + row.w - nav, row.y, nav, row.h};
        kl_core_ui_box strip = {row.x + nav, row.y, row.w - 2*nav, row.h};
        int slots = (int)kl_core_text_input_candidates_per_page(input);
        for (int i = 0; i < slots; ++i) g->candidates[i] = cell(strip, i, 1, slots);
    } else {
        g->shortcuts = dav && input->mode == KL_CORE_TEXT_ENGLISH ? "@._-/:" :
                       input->mode == KL_CORE_TEXT_NUMBER ? "@._-/:+#" : "1234567890";
        int n = (int)strlen(g->shortcuts);
        for (int i = 0; i < n; ++i) g->quick[i] = cell(row, i, 1, n);
    }

    static const char *const letters[] = {"qwertyuiop","asdfghjkl","zxcvbnm"};
    static const char *const numbers[] = {"1234567890","-/:;()$&@",".,?!'\"#%+"};
    static const char *const dav_numbers[] = {"1234567890","-/:;()$&@","^`?!'\"#%+"};
    static const char *const cn_numbers[] = {"1234567890","－／：；（）￥＆＠","。，？！‘“＃％＋"};
    static const char *const symbols[] = {"，。？！、；：…—·","“”‘’（）《》【】","＠＃％＆＋－／＝￥＊"};
    static const char *const en_symbols[] = {",.?!;:'\"()","[]{}<>/\\|@","#%&+-=_~$*"};
    const char *const *rows = input->mode == KL_CORE_TEXT_SYMBOL ? (cn ? symbols : en_symbols) :
        input->mode == KL_CORE_TEXT_NUMBER ? (dav ? dav_numbers : cn ? cn_numbers : numbers) : letters;

    row.y += row.h;
    row.h = key;
    for (int r = 0; r < 3; ++r, row.y += key) {
        const char *chars = rows[r];
        size_t len = strlen(chars), at = 0;
        uint32_t codes[10];
        int count = 0;
        while (at < len) {
            if (count == 10 || kl_core_utf8_next(chars, len, &at, &codes[count])) return -1;
            ++count;
        }
        int start = 10 - count, units = 20;
        if (r == 2) {
            if (rows == letters) g->modifier = cell(row, 0, 3, units);
            else { start = 0; units = 2*count + 3; }
            g->backspace = cell(row, units - 3, 3, units);
        }
        for (int i = 0; i < count; ++i) {
            size_t k = g->key_count++;
            g->keys[k] = cell(row, start + 2*i, 2, units);
            uint32_t cp = codes[i];
            if (input->mode == KL_CORE_TEXT_ENGLISH && upper(input, options)) cp -= 'a' - 'A';
            g->characters[k] = cp;
        }
    }
    int language = input->mode == KL_CORE_TEXT_PINYIN ? KL_CORE_TEXT_ENGLISH :
                   input->mode == KL_CORE_TEXT_ENGLISH ? KL_CORE_TEXT_PINYIN : input->language;
    g->modes[KL_CORE_TEXT_NUMBER] = cell(row, 0, 11, 100);
    g->modes[KL_CORE_TEXT_SYMBOL] = cell(row, 11, 11, 100);
    g->modes[language] = cell(row, 22, 12, 100);
    g->comma = cell(row, 34, 9, 100);
    g->space = cell(row, 43, 29, 100);
    g->period = cell(row, 72, 9, 100);
    g->submit = cell(row, 81, 19, 100);
    return 0;
}

kl_core_text_keyboard_action kl_core_text_keyboard_hit_with_options(const kl_core_text_input *input,
        int w, int h, int x, int y, unsigned options) {
    kl_core_text_keyboard_layout g;
    kl_core_text_keyboard_action none = {KL_CORE_TEXT_KEYBOARD_NONE, 0};
    if (x < 0 || y < 0 || x >= w || y >= h ||
        kl_core_text_keyboard_geometry_with_options(input,w,h,options,&g)) return none;
    if (inside(g.hide,x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_HIDE,0};
    if (inside(g.paste,x,y) && kl_core_clipboard_available())
        return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_PASTE,0};
    if (inside(g.modifier,x,y)) {
        if (input->mode == KL_CORE_TEXT_ENGLISH) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_SHIFT,0};
        if (!input->composition[0]) return none;
        return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_KEY,'\''};
    }
    for (size_t i=0; i<g.key_count; ++i)
        if (inside(g.keys[i],x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_KEY,g.characters[i]};
    for (size_t i=0; i<4; ++i)
        if (inside(g.modes[i],x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_MODE,i};
    if (inside(g.comma,x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_KEY,chinese(input,options)?0xff0c:','};
    if (inside(g.period,x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_KEY,chinese(input,options)?0x3002:'.'};
    if (inside(g.backspace,x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_BACKSPACE,0};
    if (inside(g.space,x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_SPACE,0};
    if (inside(g.submit,x,y)) {
        if (options & KL_CORE_TEXT_KEYBOARD_SUBMIT_DISABLED) return none;
        return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_SUBMIT,0};
    }
    if (g.shortcuts) {
        for (size_t i=0; g.shortcuts[i]; ++i)
            if (inside(g.quick[i],x,y)) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_KEY,g.shortcuts[i]};
        return none;
    }
    if (inside(g.previous,x,y) && input->candidate_page) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_PREVIOUS,0};
    size_t pages = kl_core_text_input_candidate_pages(input);
    if (inside(g.next,x,y) && pages && input->candidate_page < pages-1) return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_NEXT,0};
    size_t slots = kl_core_text_input_candidates_per_page(input);
    if (input->candidate_page >= pages) return none;
    size_t start = input->candidate_page * slots;
    for (size_t i=0; i<slots; ++i)
        if (inside(g.candidates[i],x,y) && start+i < kl_core_text_input_candidate_count(input))
            return (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_CANDIDATE,start+i};
    return none;
}

static int apply_edit(kl_core_text_input *input, kl_core_text_keyboard_action action) {
    switch (action.kind) {
    case KL_CORE_TEXT_KEYBOARD_KEY: return kl_core_text_input_key(input, (uint32_t)action.value);
    case KL_CORE_TEXT_KEYBOARD_CANDIDATE: return kl_core_text_input_choose(input, action.value);
    case KL_CORE_TEXT_KEYBOARD_MODE: return kl_core_text_input_set_mode(input, (kl_core_text_input_mode)action.value);
    case KL_CORE_TEXT_KEYBOARD_SHIFT:
        if (input->mode != KL_CORE_TEXT_ENGLISH) return 0;
        input->upper = !input->upper;
        return 1;
    case KL_CORE_TEXT_KEYBOARD_SPACE: return kl_core_text_input_key(input, ' ');
    case KL_CORE_TEXT_KEYBOARD_BACKSPACE: return kl_core_text_input_delete(input);
    case KL_CORE_TEXT_KEYBOARD_PREVIOUS: return kl_core_text_input_candidate_page(input, -1);
    case KL_CORE_TEXT_KEYBOARD_NEXT: return kl_core_text_input_candidate_page(input, 1);
    case KL_CORE_TEXT_KEYBOARD_PASTE: return kl_core_text_input_paste(input, kl_core_clipboard_text());
    default: return 0;
    }
}

int kl_core_text_keyboard_edit(kl_core_text_input *input, kl_core_text_keyboard_action action) {
    size_t before = strlen(input->text);
    int changed = apply_edit(input, action);
    if (changed <= 0) return changed;
    if (action.kind == KL_CORE_TEXT_KEYBOARD_SHIFT || action.kind == KL_CORE_TEXT_KEYBOARD_MODE)
        return KL_KEYBOARD_LAYOUT;
    // Ordinary keys only append or delete. Pending syllables leave the field untouched.
    return strlen(input->text) == before ? KL_KEYBOARD_STRIP : KL_KEYBOARD_FIELD;
}

static void key_label(uint32_t cp,char text[5]){
    if(cp<0x80){text[0]=(char)cp;text[1]=0;}
    else if(cp<0x800){text[0]=(char)(0xc0|(cp>>6));text[1]=(char)(0x80|(cp&63));text[2]=0;}
    else {text[0]=(char)(0xe0|(cp>>12));text[1]=(char)(0x80|((cp>>6)&63));text[2]=(char)(0x80|(cp&63));text[3]=0;}
}

static kl_core_ui_box cap(kl_core_ui_box box, int s) {
    int x = kl_core_ui_unit(s, 5), y = kl_core_ui_unit(s, 6);
    return (kl_core_ui_box){box.x+x,box.y+y,box.w-2*x,box.h-2*y};
}

static int button(painter *p, kl_core_ui_box box, int s, const char *title, int shade) {
    rounded(p, cap(box,s), kl_core_ui_unit(s,13), shade);
    return label(p,box,title,1,shade < 100 ? 255 : 0);
}

static void backspace(painter *p, kl_core_ui_box box, int s) {
    int x = box.x + box.w/2, y = box.y + box.h/2;
    int a = kl_core_ui_unit(s, 16), b = kl_core_ui_unit(s, 24);
    int d = kl_core_ui_unit(s, 7), t = kl_core_ui_unit(s, 3);
    stroke(p,x-b,y,x-d,y-a,0,t);
    stroke(p,x-b,y,x-d,y+a,0,t);
    stroke(p,x-d,y-a,x+b,y-a,0,t);
    stroke(p,x-d,y+a,x+b,y+a,0,t);
    stroke(p,x+b,y-a,x+b,y+a,0,t);
    stroke(p,x,y-d,x+2*d,y+d,0,t);
    stroke(p,x,y+d,x+2*d,y-d,0,t);
}

static int render_strip(const kl_core_text_input *input, painter *p, const kl_core_text_keyboard_layout *g,
                        int s, unsigned options) {
    int dav = options & KL_CORE_TEXT_KEYBOARD_DAV;
    int header = g->composition.h;
    kl_core_ui_box strip = g->panel;
    strip.h = g->keys[0].y - strip.y;
    fill(p,strip,255);
    fill(p,(kl_core_ui_box){0,strip.y,p->w,kl_core_ui_unit(s,2)},146);
    const char *modes[] = {"中文拼音", "英文", "数字", "符号"};
    if (kl_core_font_size(p->font,kl_core_ui_text_size(s,30))) return -1;
    const char *text = input->composition[0] ? input->composition : modes[input->mode];
    if (input->composition[0]) {
        size_t start = strlen(text);
        int room = g->composition.w;
        while (start) {
            room -= kl_core_font_advance(p->font,(unsigned char)text[start-1]);
            if (room < 0) break;
            --start;
        }
        text += start;
    }
    if (label(p,g->composition,text,0,input->composition[0]?0:85) ||
        (kl_core_clipboard_available() && label(p,g->paste,"粘贴",1,0)) ||
        label(p,g->hide,dav?"取消":"收起",1,0)) return -1;
    fill(p,(kl_core_ui_box){g->hide.x,strip.y+header/4,1,header/2},171);
    if (g->shortcuts) {
        if (kl_core_font_size(p->font,kl_core_ui_text_size(s,38))) return -1;
        for (size_t i=0; g->shortcuts[i]; ++i) {
            char key[] = {g->shortcuts[i],0};
            if (label(p,g->quick[i],key,1,35)) return -1;
        }
        return 0;
    }
    size_t pages = kl_core_text_input_candidate_pages(input);
    if (!pages) return 0;
    if (input->candidate_page >= pages) return -1;
    if (kl_core_font_size(p->font,kl_core_ui_text_size(s,48)) ||
        (input->candidate_page && label(p,g->previous,"‹",1,0)) ||
        (input->candidate_page+1<pages && label(p,g->next,"›",1,0))) return -1;
    size_t slots = kl_core_text_input_candidates_per_page(input);
    for (size_t i=0; i<slots; ++i) {
        char word[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES];
        if (kl_core_text_input_candidate(input,input->candidate_page*slots+i,word)) break;
        kl_core_ui_box box = g->candidates[i];
        /* The dictionary contains Han characters. Fit the whole word in one
           step instead of resetting the font for every possible pixel size. */
        unsigned chars = 0;
        for (const unsigned char *c=(const unsigned char *)word; *c; ++c)
            if ((*c & 0xc0) != 0x80) ++chars;
        unsigned px = kl_core_ui_text_size(s,42);
        unsigned fit = (box.w - 2*kl_core_ui_unit(s,9)) / (chars ? chars : 1);
        if (kl_core_font_size(p->font,px < fit ? px : fit)) return -1;
        if (!i && input->composition[0]) {
            if (button(p,box,s,word,28)) return -1;
        } else if (label(p,box,word,1,0)) return -1;
    }
    return 0;
}

static int render_keyboard(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int w,int h,int stride,
                           const char *submit_label,int entry_only,unsigned options) {
    kl_core_text_keyboard_layout g;
    if (!font || !canvas || stride<w || kl_core_text_keyboard_geometry_with_options(input,w,h,options,&g)) return -1;
    painter p = {canvas,w,h,stride,font};
    int s = w<h ? w:h;
    if (render_strip(input,&p,&g,s,options)) return -1;
    if (entry_only) return 0;
    fill(&p,(kl_core_ui_box){0,g.keys[0].y,w,h-g.keys[0].y},218);
    if (kl_core_font_size(font,kl_core_ui_text_size(s,43))) return -1;
    for (size_t i=0; i<g.key_count; ++i) {
        char text[5];
        key_label(g.characters[i],text);
        if (button(&p,g.keys[i],s,text,255)) return -1;
    }
    const char *modes[] = {"中文","英文","123","符号"};
    if (kl_core_font_size(font,kl_core_ui_text_size(s,31))) return -1;
    for (int i=0; i<4; ++i) {
        if (g.modes[i].w && button(&p,g.modes[i],s,modes[i],input->mode==(kl_core_text_input_mode)i?45:189)) return -1;
    }
    if (g.modifier.w && button(&p,g.modifier,s,input->mode==KL_CORE_TEXT_PINYIN?"分词":"大写",
                               upper(input,options) && input->mode==KL_CORE_TEXT_ENGLISH ? 45:189)) return -1;
    if (button(&p,g.backspace,s,NULL,189)) return -1;
    backspace(&p,g.backspace,s);
    int cn = chinese(input,options);
    return button(&p,g.space,s,"空格",255) ||
           button(&p,g.submit,s,submit_label && *submit_label ? submit_label:"完成",
                  options & KL_CORE_TEXT_KEYBOARD_SUBMIT_DISABLED ? 189 : 24) ||
           kl_core_font_size(font,kl_core_ui_text_size(s,44)) ||
           button(&p,g.comma,s,cn?"，":",",255) ||
           button(&p,g.period,s,cn?"。":".",255) ? -1:0;
}
int kl_core_text_keyboard_render_with_options(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int w,int h,int stride,const char *submit_label,unsigned options){
    return render_keyboard(input,font,canvas,w,h,stride,submit_label,0,options);
}
int kl_core_text_keyboard_render_input(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int w,int h,int stride){
    return render_keyboard(input,font,canvas,w,h,stride,NULL,1,0);
}

int kl_core_text_keyboard_geometry(const kl_core_text_input *input,int w,int h,kl_core_text_keyboard_layout *out){
    return kl_core_text_keyboard_geometry_with_options(input,w,h,0,out);
}
kl_core_text_keyboard_action kl_core_text_keyboard_hit(const kl_core_text_input *input,int w,int h,int x,int y){
    return kl_core_text_keyboard_hit_with_options(input,w,h,x,y,0);
}
int kl_core_text_keyboard_render(const kl_core_text_input *input,kl_core_font *font,uint8_t *canvas,int w,int h,int stride,const char *submit_label){
    return kl_core_text_keyboard_render_with_options(input,font,canvas,w,h,stride,submit_label,0);
}
