#include "input_events.h"
#include <string.h>
#ifdef KL_CORE_KOBO_SAGE
#include "kobo/input_mapping.h"
#endif

void kl_core_input_init(kl_core_input *in, uint32_t xres, uint32_t yres) {
    memset(in, 0, sizeof(*in));
    in->fd_touch = in->fd_keys = in->fd_power = in->fd_orientation = -1;
    in->xres = xres; in->yres = yres;
    in->primary_slot = in->tracking_id = -1;
    for (int i = 0; i < 4; i++) in->slots[i].tracking_id = -1;
}
int kl_core_input_orientation_kind(const char *model){
    if(!model)return 0;
#ifdef KL_CORE_KOBO_SAGE
    if(!strcmp(model,"KoboSage"))return 3;
#endif
    if(!strcmp(model,"Oasis1"))return 1;
    return !strcmp(model,"Oasis2")||!strcmp(model,"Oasis3")?2:0;
}
int kl_core_input_orientation_value(int kind,int value){
    if(kind==1){
        if(value==15||value==17||value==19)return 0;
        if(value==16||value==18||value==20)return 2;
    }else if(kind==2){
        if(value==15)return 0;
        if(value==16)return 2;
    }
    return -1; /* Landscape/unknown readings do not rotate the portrait UI. */
}
void kl_core_input_orientation(kl_core_input *in,const char *model,unsigned fb_rotation){
    if(!in)return;
    int kind=kl_core_input_orientation_kind(model);
    in->landscape_page_keys=kind==1||kind==2||(model&&!strcmp(model,"Voyage"));
#ifdef KL_CORE_KOBO_SAGE
    if(model&&!strcmp(model,"KoboSage")){
        in->flip_x=fb_rotation!=2;in->flip_y=fb_rotation==2;
        in->rotation_reverse_keys=fb_rotation==2;return;
    }
#endif
    int inverted=kind&&fb_rotation==2;
    in->flip_x=in->flip_y=inverted;
    in->rotation_reverse_keys=inverted;
}
int kl_core_input_has_page_buttons(const kl_core_input *in,const char *model){
    return in&&in->fd_keys>=0&&model&&strcmp(model,"Voyage");
}

static uint32_t coord(int v, int minimum, int maximum, uint32_t res, int flip) {
    if (!res || maximum < minimum) return 0;
    int64_t offset = (int64_t)v - minimum;
    int64_t range = (int64_t)maximum - minimum;
    if (offset < 0) offset = 0;
    if (offset > range) offset = range;
    uint32_t position=(uint32_t)(offset * res / (range + 1));
    return flip?res-1-position:position;
}
static int slot_has_position(const kl_core_input *in, int slot) {
    return in->slots[slot].x != KL_CORE_INPUT_AXIS_UNKNOWN && in->slots[slot].y != KL_CORE_INPUT_AXIS_UNKNOWN;
}

static void touch_point(const kl_core_input *in,int raw_x,int raw_y,uint32_t *x,uint32_t *y){
    uint32_t px=coord(raw_x,in->touch_min_x,in->touch_max_x,in->xres,in->flip_x);
    uint32_t py=coord(raw_y,in->touch_min_y,in->touch_max_y,in->yres,in->flip_y);
    *x=in->landscape==1?py:in->landscape==3?in->yres-1-py:px;
    *y=in->landscape==1?in->xres-1-px:in->landscape==3?px:py;
}

static void type_a_contact(kl_core_input *in){
    if(in->type_a.fields){
        if(in->type_a.fields!=7||in->type_a.id<0)in->type_a.invalid=1;
        else{
            if(!in->type_a.contacts){in->type_a.frame_id=in->type_a.id;in->type_a.frame_x=in->type_a.x;in->type_a.frame_y=in->type_a.y;}
            if(in->type_a.contacts<2)in->type_a.contacts++;
        }
    }
    in->type_a.fields=0;
}
/* Type A publishes a complete contact list per SYN_REPORT, rather than slots.
   A multi-contact/ambiguous frame cancels the gesture; never synthesize a tap. */
static int type_a(kl_core_input *in,kl_core_raw_event raw,kl_core_event *ev){
    if(raw.type==KL_CORE_RAW_KEY){
        if(raw.code==KL_CORE_BTN_TOUCH){
            if(in->type_a.await_fresh){in->type_a.blocked=0;in->type_a.await_fresh=0;}
            in->type_a.touch=raw.value!=0;
        }else if((raw.code==0x14d||raw.code==0x14e)&&raw.value)in->type_a.invalid=1;
    }else if(raw.type==KL_CORE_RAW_ABS){
        if(raw.code==KL_CORE_MT_TRACKING_ID){in->type_a.id=raw.value;in->type_a.fields|=1;}
        else if(raw.code==KL_CORE_MT_X){in->type_a.x=raw.value;in->type_a.fields|=2;}
        else if(raw.code==KL_CORE_MT_Y){in->type_a.y=raw.value;in->type_a.fields|=4;}
    }else if(raw.type==KL_CORE_RAW_SYN&&raw.code==KL_CORE_SYN_MT_REPORT)type_a_contact(in);
    if(raw.type!=KL_CORE_RAW_SYN||raw.code!=KL_CORE_SYN_REPORT)return 0;
    type_a_contact(in);
    int empty=!in->type_a.touch&&!in->type_a.contacts&&!in->type_a.invalid;
    int valid=in->type_a.touch==1&&in->type_a.contacts==1&&!in->type_a.invalid&&!in->type_a.blocked;
    if(valid&&in->is_down&&in->tracking_id!=in->type_a.frame_id)valid=0;
    if(empty){in->type_a.blocked=in->type_a.await_fresh=0;in->slots[0].tracking_id=-1;}
    else if(valid){in->slots[0].tracking_id=in->type_a.frame_id;in->slots[0].x=in->type_a.frame_x;in->slots[0].y=in->type_a.frame_y;}
    else in->type_a.blocked=1;
    in->type_a.fields=in->type_a.contacts=in->type_a.invalid=0;
    if(!empty&&!valid){
        if(!in->is_down)return 0;
        in->is_down=0;in->primary_slot=in->tracking_id=-1;in->slots[0].tracking_id=-1;
        ev->type=KL_CORE_EV_TOUCH_CANCEL;return 1;
    }
    return 2; /* A complete unambiguous frame uses the common coordinate path. */
}
void kl_core_input_axis(kl_core_input *in, uint16_t code, int value) {
    if (in->touch_protocol) {
        if (in->touch_protocol == 3) return; /* Type A supplies complete frames. */
        if (code == (in->touch_protocol == 1 ? KL_CORE_ABS_X : KL_CORE_MT_X)) in->slots[0].x = value;
        if (code == (in->touch_protocol == 1 ? KL_CORE_ABS_Y : KL_CORE_MT_Y)) in->slots[0].y = value;
    } else if (code == KL_CORE_MT_SLOT) {
        in->current_slot = value;
    } else if (in->current_slot >= 0 && in->current_slot < 4) {
        /* The legacy adapter invalidates dormant axes with -1. Never turn
           that out-of-range value into a tap at the edge of the screen. */
        if (code == KL_CORE_MT_X)
            in->slots[in->current_slot].x = value == -1 && in->touch_min_x >= 0 ? KL_CORE_INPUT_AXIS_UNKNOWN : value;
        if (code == KL_CORE_MT_Y)
            in->slots[in->current_slot].y = value == -1 && in->touch_min_y >= 0 ? KL_CORE_INPUT_AXIS_UNKNOWN : value;
    }
}

static int touch(kl_core_input *in, kl_core_raw_event raw, kl_core_event *ev) {
    if (raw.type == KL_CORE_RAW_SYN && raw.code == KL_CORE_SYN_DROPPED) {
        in->sync_lost = 1;
        return -1; // Never turn lost input into an accidental click.
    }
    if(in->touch_protocol==3){int rc=type_a(in,raw,ev);if(rc!=2)return rc;}
    if(in->touch_protocol && raw.type==KL_CORE_RAW_KEY && raw.code==KL_CORE_BTN_TOUCH){
        in->slots[0].tracking_id=raw.value?0:-1;
    }
    if (raw.type == KL_CORE_RAW_ABS) {
        kl_core_input_axis(in, raw.code, raw.value);
        if (!in->touch_protocol && raw.code == KL_CORE_MT_TRACKING_ID && in->current_slot >= 0 && in->current_slot < 4)
            in->slots[in->current_slot].tracking_id = raw.value;
    }
    if (raw.type != KL_CORE_RAW_SYN || raw.code != KL_CORE_SYN_REPORT) return 0;

    if((in->preview_contacts||in->pinch_active)&&!in->touch_protocol){
        int first=-1,second=-1;
        for(int i=0;i<4;i++)if(in->slots[i].tracking_id>=0){
            if(first<0)first=i;
            else if(second<0)second=i;
        }
        if(in->pinch_active&&!in->preview_contacts){
            if(first<0)in->pinch_active=0;
            return 0;
        }
        if(second>=0){
            if(!slot_has_position(in,first)||!slot_has_position(in,second))return 0;
            in->pinch_active=1;in->is_down=0;in->primary_slot=in->tracking_id=-1;
            ev->type=KL_CORE_EV_TOUCH_PINCH;ev->value=1;
            touch_point(in,in->slots[first].x,in->slots[first].y,&ev->x,&ev->y);
            touch_point(in,in->slots[second].x,in->slots[second].y,&ev->x2,&ev->y2);
            return 1;
        }
        if(in->pinch_active){
            if(first>=0)return 0;
            in->pinch_active=0;ev->type=KL_CORE_EV_TOUCH_PINCH;ev->value=0;return 1;
        }
    }
    // A primary contact remains primary until released; other fingers cannot
    // move it. A new tracking ID in the same slot also ends the old gesture.
    int slot = in->primary_slot;
    if (in->is_down && in->slots[slot].tracking_id != in->tracking_id) {
        in->is_down = 0; in->primary_slot = in->tracking_id = -1;
        ev->type = KL_CORE_EV_TOUCH_UP;
        ev->x = in->last_x; ev->y = in->last_y;
        return 1;
    }
    if (in->is_down && !slot_has_position(in, slot)) {
        in->slots[slot].tracking_id = -1;
        in->is_down = 0; in->primary_slot = in->tracking_id = -1;
        ev->type = KL_CORE_EV_TOUCH_CANCEL;
        return 1;
    }
    if (!in->is_down) {
        slot = -1;
        for (int i = 0; i < 4; i++) {
            if (in->slots[i].tracking_id >= 0) { slot = i; break; }
        }
        if (slot < 0 || !slot_has_position(in, slot)) return 0;
        in->primary_slot = slot;
        in->tracking_id = in->slots[slot].tracking_id;
    }
    uint32_t x,y;touch_point(in,in->slots[slot].x,in->slots[slot].y,&x,&y);
    if (!in->is_down) ev->type = KL_CORE_EV_TOUCH_DOWN;
    else if (x != in->last_x || y != in->last_y) ev->type = KL_CORE_EV_TOUCH_MOVE;
    else return 0;
    in->is_down = 1; in->last_x = x; in->last_y = y;
    ev->x = x; ev->y = y;
    return 1;
}

int kl_core_input_next_pending(kl_core_input *in, kl_core_event *ev) {
    memset(ev, 0, sizeof(*ev));
    if (in->sync_lost) return -1;
    while (in->pending_index < in->pending_count) {
        kl_core_raw_event raw = in->pending[in->pending_index++];
        int rc = 0;
#ifdef KL_CORE_KOBO_SAGE
        if(in->orientation_kind==3&&raw.type==KL_CORE_RAW_SYN&&raw.code==KL_CORE_SYN_DROPPED){in->sync_lost=1;return -1;}
#endif
        if(in->pending_orientation){
            if(raw.type==KL_CORE_RAW_SYN&&raw.code==KL_CORE_SYN_DROPPED){in->sync_lost=1;return -1;}
            int value=raw.type==KL_CORE_RAW_ABS&&raw.code==KL_CORE_ABS_PRESSURE?
                kl_core_input_orientation_value(in->orientation_kind,raw.value):-1;
            if(value>=0){ev->type=KL_CORE_EV_ORIENTATION;ev->value=value;rc=1;}
        }else if (in->pending_touch) rc = touch(in, raw, ev);
#ifdef KL_CORE_KOBO_SAGE
        else if(in->orientation_kind==3&&kl_core_kobo_portrait_direction(raw.type,raw.code,raw.value)>=0){
            ev->type=KL_CORE_EV_ORIENTATION;ev->value=kl_core_kobo_portrait_direction(raw.type,raw.code,raw.value);rc=1;
        }
#endif
        else if (raw.type == KL_CORE_RAW_KEY && (raw.value == 0 || raw.value == 1)) {
#ifdef KL_CORE_KOBO_SAGE
            if(in->orientation_kind==3){unsigned page=kl_core_kobo_page_key(raw.code,raw.value,0);if(page)raw.code=(uint16_t)page;}
#endif
            ev->type = KL_CORE_EV_KEY; ev->code = raw.code; ev->value = raw.value;
            ev->physical_code=raw.code;
            if(raw.code==104||raw.code==109){
                /* Counterclockwise landscape reverses the page buttons relative to portrait. */
                int rotated=in->rotation_reverse_keys^(in->landscape_page_keys&&in->landscape==3);
                if(rotated)ev->physical_code=raw.code==104?109:104;
                ev->code=in->reverse_keys?(ev->physical_code==104?109:104):ev->physical_code;
            }
            rc = 1;
        }
        if (rc) {
            if(rc==1)ev->at_ms=raw.at_ms; // SYN_REPORT for touch, EV_KEY for keys.
            return rc;
        }
    }
    in->pending_index = in->pending_count = 0;
    return 0;
}
