#include "wifi_picker.h"
#include "ui/clipboard.h"
#include "display.h"
#include <stdio.h>


typedef kl_core_ui_box box;
typedef struct {
    box back, title, refresh, power, info, prev, page, next;
    int top, row, rows, inset;
} picker_geometry;

static picker_geometry layout(int w, int h, int bar) {
    int m=kl_core_ui_unit(w,48), header=kl_core_ui_unit(w,100);
    int side=kl_core_ui_unit(w,164), row=kl_core_ui_unit(w,112);
    int y=bar+header+kl_core_ui_unit(w,22), info=kl_core_ui_unit(w,84);
    int top=y+row+info;
    picker_geometry g={
        .back={m,bar,side,header},.title={side+m,bar,w-2*(side+m),header},.refresh={w-m-side,bar,side,header},
        .power={m,y,w-2*m,row},.info={m,y+row,w-2*m,info},
        .prev={m,h-header,w/3-m,header},.page={w/3,h-header,w/3,header},
        .next={2*w/3,h-header,w/3-m,header},.top=top,.row=row,.inset=m,
        .rows=(h-header-top)/row
    };
    if (g.rows<1) g.rows=1;
    return g;
}

static int hit(box b, int x, int y) {
    return x>=b.x && y>=b.y && x<b.x+b.w && y<b.y+b.h;
}

void kl_picker_reset(kl_wifi_picker *p) {
    kl_wifi_clear(p->password,sizeof(p->password));
    p->editing=0;
    p->show_password=0;
    p->visibility_toggle=(box){0};
    p->notice=NULL;
}

static int text(painter *screen, box b, const char *s, int px, int center, int gray) {
    return kl_core_font_size(screen->font,kl_core_ui_text_size(screen->w,px)) ||
        kl_ellipsized_label(screen,b,s,center,gray);
}

static unsigned options(const kl_wifi_picker *p) {
    unsigned flags=KL_CORE_TEXT_KEYBOARD_DAV | (p->keys.upper ? KL_CORE_TEXT_KEYBOARD_UPPER : 0);
    size_t n=strlen(p->password);
    if (n<8 || (n==64 && strspn(p->password,"0123456789abcdefABCDEF")!=64))
        flags|=KL_CORE_TEXT_KEYBOARD_SUBMIT_DISABLED;
    return flags;
}

/* The password editor accepts printable ASCII only. Wrap long keys in the
   existing field without copying cleartext to a label or the keyboard. */
static int password_value(painter *screen, box field, const kl_wifi_picker *p) {
    size_t n=strlen(p->password);
    if (!n) return text(screen,field,"输入 Wi-Fi 密码",34,0,105);
    char mask[sizeof(p->password)];
    memset(mask,'*',n);
    mask[n]=0;
    const char *value=p->show_password ? p->password : mask;
    if (kl_core_font_size(screen->font,kl_core_ui_text_size(screen->w,34))) return -1;
    int width=0;
    for (size_t i=0;i<n;i++) width+=kl_core_font_advance(screen->font,value[i]);
    if (width<=field.w) return label(screen,field,value,0,0);
    if (kl_core_font_size(screen->font,kl_core_ui_text_size(screen->w,28))) return -1;
    if (field.h<2*kl_core_font_height(screen->font)) return kl_input_label(screen,field,value);
    size_t split=0;
    width=0;
    while (split<n && (width+=kl_core_font_advance(screen->font,value[split]))<=field.w) ++split;
    if (split==n) return label(screen,field,value,0,0);
    field.h/=2;
    if (label(screen,field,value,0,0)) return -1;
    field.y+=field.h;
    return kl_input_label(screen,field,value+split);
}

static int visibility_option(kl_wifi_picker *p, painter *screen, box row) {
    int w=screen->w, size=kl_core_ui_unit(w,38), gap=kl_core_ui_unit(w,20);
    int x=row.x+gap, y=row.y+(row.h-size)/2;
    box check={x,y,size,size};
    p->visibility_toggle=(box){row.x,row.y,kl_core_ui_unit(w,232),row.h};
    if (p->show_password) {
        rounded(screen,check,kl_core_ui_unit(w,7),0);
        int pen=kl_core_ui_unit(w,5);
        stroke(screen,x+size/5,y+size/2,x+size*2/5,y+size*7/10,255,pen);
        stroke(screen,x+size*2/5,y+size*7/10,x+size*4/5,y+size*3/10,255,pen);
    } else outline(screen,check,kl_core_ui_unit(w,7),0);
    return text(screen,(box){x+size+kl_core_ui_unit(w,14),row.y,kl_core_ui_unit(w,152),row.h},
                "显示密码",31,0,0);
}

static int draw_password(kl_wifi_picker *p, painter *screen, picker_geometry g) {
    int w=screen->w, h=screen->h;
    kl_core_text_keyboard_layout kb;
    if (kl_core_text_keyboard_geometry_with_options(&p->keys,w,h,options(p),&kb)) return -1;
    int gap=kl_core_ui_unit(w,20);
    box b=g.power;
    int room=kb.panel.y-b.y;
    if (b.h>room/4) b.h=room/4;
    if (text(screen,b,p->list.items[p->selected].ssid,40,0,0)) return -1;
    b.y+=b.h;
    rounded(screen,b,gap,239);
    if (password_value(screen,(box){b.x+gap,b.y,b.w-2*gap,b.h},p)) return -1;
    b.y+=b.h;
    if (visibility_option(p,screen,b)) return -1;
    b.y+=b.h;
    b.x+=gap; b.w-=2*gap;
    if ((p->notice && text(screen,b,p->notice,29,0,70)) ||
        kl_core_text_keyboard_render_with_options(&p->keys,screen->font,screen->c,w,h,screen->s,"连接",options(p))) return -1;
    /* Reuse the keyboard geometry, but never send a password to the IME. */
    if (kb.modes[KL_CORE_TEXT_PINYIN].w) {
        box clear=kb.modes[KL_CORE_TEXT_PINYIN];
        fill(screen,clear,218);
        rounded(screen,clear,kl_core_ui_unit(w,8),189);
        if (text(screen,clear,"清空",29,1,0)) return -1;
    }
    return 0;
}

/* The connected network has its own row. Map taps through the same
   filtered indices as rendering, even after switching on a later page. */
static int other_networks(const kl_wifi_list *list, const char *ssid, int *index) {
    int n=0;
    for (int i=0;i<list->count;i++)
        if (kl_wifi_other(list,i,ssid)) index[n++]=i;
    return n;
}

int kl_picker_draw(kl_wifi_picker *p, painter *screen, int bar, const char *ssid, int on, const char *busy) {
    int w=screen->w, h=p->height=screen->h;
    picker_geometry g=layout(w,h,bar);
    fill(screen,(box){0,bar,w,h-bar},255);
    if (text(screen,g.back,"‹ 返回",34,0,0) ||
        text(screen,g.title,p->editing?"加入网络":"Wi-Fi",42,1,0)) return -1;
    fill(screen,(box){0,bar+g.title.h-1,w,1},185);
    if (p->editing) return draw_password(p,screen,g);
    if (on && !busy && text(screen,g.refresh,"刷新",34,1,0)) return -1;
    int pad=kl_core_ui_unit(w,26), side=kl_core_ui_unit(w,194);
    rounded(screen,g.power,kl_core_ui_unit(w,18),239);
    box left=g.power;
    left.x+=pad; left.w-=side+2*pad;
    box right={g.power.x+g.power.w-side,g.power.y,side,g.row};
    const char *name = on && *ssid ? ssid : on ? "Wi-Fi" : "Wi-Fi 已关闭";
    const char *status = !on ? "开启 Wi-Fi" : *ssid ? "已连接" : "未连接";
    if (text(screen,left,name,34,0,0) || text(screen,right,status,30,1,24)) return -1;
    const char *message=busy ? busy : p->notice ? p->notice :
        !on ? "开启 Wi-Fi 后选择网络" : *ssid ? "其他网络" : "选择网络";
    if (text(screen,g.info,message,30,0,73)) return -1;
    if (!on) return 0;
    int index[KL_WIFI_LIMIT], n=other_networks(&p->list,ssid,index);
    int pages=(n+g.rows-1)/g.rows;
    if (p->page>=pages) p->page=pages ? pages-1 : 0;
    int offset=p->page*g.rows;
    for (int i=0;i<g.rows && offset+i<n;i++) {
        const kl_wifi_entry *e=&p->list.items[index[offset+i]];
        const char *state=e->saved ? "已保存" :
            e->security==KL_SECURITY_OPEN ? "开放" : e->security==KL_SECURITY_OTHER ? "暂不支持" : "需密码";
        left.y=right.y=g.top+i*g.row;
        if (text(screen,left,e->ssid,34,0,0) || text(screen,right,state,29,1,90)) return -1;
        fill(screen,(box){g.inset,left.y+g.row-1,w-2*g.inset,1},213);
    }
    if (pages>1) {
        char count[32];
        snprintf(count,sizeof(count),"%d / %d",p->page+1,pages);
        if ((p->page && text(screen,g.prev,"上一页",32,1,0)) ||
            (p->page+1<pages && text(screen,g.next,"下一页",32,1,0)) ||
            text(screen,g.page,count,30,1,50)) return -1;
    }
    return 0;
}

static enum kl_picker_action edit(kl_wifi_picker *p, int w, int x, int y) {
    kl_core_text_keyboard_action a=kl_core_text_keyboard_hit_with_options(&p->keys,w,p->height,x,y,options(p));
    if (a.kind==KL_CORE_TEXT_KEYBOARD_NONE) return PICK_NONE;
    size_t n=strlen(p->password);
    p->notice=NULL;
    if (a.kind==KL_CORE_TEXT_KEYBOARD_HIDE) return PICK_BACK;
    if (a.kind==KL_CORE_TEXT_KEYBOARD_SUBMIT) return PICK_CREATE;
    if (a.kind==KL_CORE_TEXT_KEYBOARD_MODE && a.value==KL_CORE_TEXT_PINYIN)
        kl_wifi_clear(p->password,sizeof(p->password));
    else if (a.kind==KL_CORE_TEXT_KEYBOARD_MODE || a.kind==KL_CORE_TEXT_KEYBOARD_SHIFT)
        kl_core_text_keyboard_edit(&p->keys,a);
    else if (a.kind==KL_CORE_TEXT_KEYBOARD_BACKSPACE && n) p->password[n-1]=0;
    else if (a.kind==KL_CORE_TEXT_KEYBOARD_KEY || a.kind==KL_CORE_TEXT_KEYBOARD_SPACE ||
             a.kind==KL_CORE_TEXT_KEYBOARD_PASTE) {
        char key[2]={a.kind==KL_CORE_TEXT_KEYBOARD_SPACE ? ' ' : (char)a.value,0};
        const char *s=a.kind==KL_CORE_TEXT_KEYBOARD_PASTE ? kl_core_clipboard_text() : key;
        if (!s || strlen(s)>64-n) p->notice="密码过长";
        else {
            for (const unsigned char *ch=(const unsigned char *)s;*ch;ch++)
                if (*ch<32 || *ch>126) { p->notice="请使用英文、数字或符号"; return PICK_NONE; }
            strcpy(p->password+n,s);
        }
    }
    return PICK_NONE;
}

enum kl_picker_action kl_picker_tap(kl_wifi_picker *p, int w, int bar, int x, int y,
                                    const char *ssid, int on, int busy) {
    picker_geometry g=layout(w,p->height,bar);
    if (hit(g.back,x,y)) return PICK_BACK;
    if (busy) return PICK_NONE;
    if (p->editing) {
        if (hit(p->visibility_toggle,x,y)) {
            p->show_password=!p->show_password;
            return PICK_NONE;
        }
        return edit(p,w,x,y);
    }
    if (!on && hit(g.power,x,y) && x>=g.power.x+g.power.w-kl_core_ui_unit(w,194)) return PICK_ENABLE;
    if (!on) return PICK_NONE;
    if (hit(g.refresh,x,y)) return PICK_SCAN;
    int index[KL_WIFI_LIMIT], n=other_networks(&p->list,ssid,index);
    int first=p->page*g.rows;
    if (p->page && hit(g.prev,x,y)) --p->page;
    else if (first+g.rows<n && hit(g.next,x,y)) ++p->page;
    else if (x>=g.inset && x<w-g.inset && y>=g.top && y<g.top+g.rows*g.row) {
        int i=first+(y-g.top)/g.row;
        if (i>=n) return PICK_NONE;
        i=index[i];
        const kl_wifi_entry *e=&p->list.items[i];
        p->selected=i;
        p->notice=NULL;
        if (e->saved && p->retry!=i+1) return PICK_CONNECT;
        if (e->security==KL_SECURITY_OTHER) p->notice="请在 Kindle 系统设置中连接";
        else if (e->security==KL_SECURITY_OPEN) return PICK_CREATE;
        else {
            kl_picker_reset(p);
            kl_core_text_input_init(&p->keys,"");
            kl_core_text_input_set_mode(&p->keys,KL_CORE_TEXT_ENGLISH);
            p->editing=1;
        }
    }
    return PICK_NONE;
}
