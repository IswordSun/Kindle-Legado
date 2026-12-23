// Linux adapter: read evdev without losing the tail of a batch.
#include "input_events.h"
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <linux/input.h>

#include "evdev.h"
#ifdef KL_CORE_KOBO_SAGE
#include "kobo/input_mapping.h"
#endif

// Older target headers may omit this optional evdev ioctl. Old kernels reject
// it with ENOTTY; their realtime timestamps must never be read as monotonic.
#ifndef EVIOCSCLOCKID
#define EVIOCSCLOCKID _IOW('E',0xa0,int)
#endif
#ifndef input_event_sec
#define input_event_sec time.tv_sec
#define input_event_usec time.tv_usec
#endif

static uint64_t event_time(const struct input_event *event,int monotonic) {
    int64_t seconds=(int64_t)event->input_event_sec,micros=(int64_t)event->input_event_usec;
    if(!monotonic || seconds<0 || micros<0 || micros>=1000000 ||
       (uint64_t)seconds>(UINT64_MAX-999u)/1000u)return 0;
    return (uint64_t)seconds*1000u+(uint64_t)micros/1000u;
}

#if defined(KL_DEVICE) && !defined(KL_CORE_KOBO_SAGE)
/* Older Type B kernels suppress unchanged coordinates but provide no slot
   snapshot. Only on exclusive open, invalidate idle slots so the next real
   touch supplies both axes. Never send a key or tracking ID. */
static void reset_idle_axes(kl_core_input *in, const struct input_absinfo *slot) {
    enum { count = sizeof(in->slots) / sizeof(in->slots[0]) };
    if (slot->minimum != 0 || slot->value < 0 || slot->value > slot->maximum ||
        slot->value >= count || in->touch_min_x < 0 || in->touch_min_y < 0) return;
    unsigned long caps[KL_CORE_BITS(KEY_MAX)] = {0}, keys[KL_CORE_BITS(KEY_MAX)] = {0};
    if (ioctl(in->fd_touch, EVIOCGBIT(EV_KEY, sizeof(caps)), caps) < 0 ||
        !kl_core_has_bit(caps, BTN_TOUCH)) return;

    /* Finish on the kernel's current slot. Keep the discovery
       descriptor read-only and close the optional writer immediately. */
    struct input_event frame[count * 3 + 1] = {0};
    int n = 0, slots = slot->maximum < count ? slot->maximum + 1 : count;
    for (int i = 1; i <= slots; ++i) {
        int index = (slot->value + i) % slots;
        frame[n++] = (struct input_event){.type=EV_ABS, .code=ABS_MT_SLOT, .value=index};
        frame[n++] = (struct input_event){.type=EV_ABS, .code=ABS_MT_POSITION_X, .value=-1};
        frame[n++] = (struct input_event){.type=EV_ABS, .code=ABS_MT_POSITION_Y, .value=-1};
    }
    frame[n++] = (struct input_event){.type=EV_SYN, .code=SYN_REPORT};
    char path[48];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", in->fd_touch);
    int writer = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (writer < 0) return;
    struct pollfd queued = {in->fd_touch, POLLIN, 0};
    unsigned long idle[KL_CORE_BITS(KEY_MAX)] = {0};
    if (ioctl(in->fd_touch, EVIOCGKEY(sizeof(keys)), keys) >= 0 &&
        !memcmp(keys, idle, sizeof(keys)) && poll(&queued, 1, 0) == 0) {
        ssize_t bytes = write(writer, frame, (size_t)n * sizeof(frame[0]));
        if (bytes > 0 && (size_t)bytes != (size_t)n * sizeof(frame[0])) in->sync_lost = 1;
    }
    close(writer);
}
#endif

static void restore_touch_slot_axes(kl_core_input *in, int opening) {
    if(in->fd_touch<0||in->touch_protocol!=0)return;
    enum { count=sizeof(in->slots)/sizeof(in->slots[0]) };
    int32_t x[count+1]={ABS_MT_POSITION_X},y[count+1]={ABS_MT_POSITION_Y};
#ifdef KL_CORE_KOBO_SAGE
    x[0]=kl_core_kobo_touch_axis((uint16_t)x[0]);
    y[0]=kl_core_kobo_touch_axis((uint16_t)y[0]);
#endif
    /* Evdev only queues changed axes. A new tracking ID may arrive without
       coordinates or a slot number. Read positions without adopting contacts
       that were already down before the grab or the discard. */
    int snapshot = ioctl(in->fd_touch, EVIOCGMTSLOTS(sizeof(x)), x);
    int unsupported = snapshot < 0 && (errno == EINVAL || errno == ENOTTY);
    if(snapshot==0 && ioctl(in->fd_touch,EVIOCGMTSLOTS(sizeof(y)),y)==0){
        for(unsigned i=0;i<count;i++){
            in->slots[i].x=x[i+1];
            in->slots[i].y=y[i+1];
        }
    }
    struct input_absinfo slot;
    if(ioctl(in->fd_touch,EVIOCGABS(ABS_MT_SLOT),&slot)==0) {
        in->current_slot=slot.value;
#if defined(KL_DEVICE) && !defined(KL_CORE_KOBO_SAGE)
        if (opening && unsupported) reset_idle_axes(in, &slot);
#else
        (void)opening;
        (void)unsupported;
#endif
    }
}

int kl_core_input_open(kl_core_input *in, uint32_t xres, uint32_t yres) {
    kl_core_input_init(in, xres, yres);
    if (!xres || !yres) return -1;
    struct input_absinfo x,y;
    in->fd_touch=kl_core_evdev_find(0,&in->touch_protocol,&x,&y);
    in->fd_keys=kl_core_evdev_find(1,NULL,NULL,NULL);
    in->fd_power=kl_core_evdev_find(2,NULL,NULL,NULL);
    in->orientation_kind=kl_core_input_orientation_kind(getenv("KL_CORE_DEVICE_MODEL"));
    if(in->orientation_kind&&in->orientation_kind!=3)in->fd_orientation=kl_core_evdev_find(3,NULL,NULL,NULL);
    if(in->fd_touch<0){kl_core_input_close(in);return -1;}
#ifdef KL_CORE_KOBO_SAGE
    char touch_name[128]={0};
    if(in->orientation_kind!=3||in->touch_protocol!=0||in->fd_keys<0||in->fd_power<0||
       ioctl(in->fd_touch,EVIOCGNAME(sizeof(touch_name)-1),touch_name)<0||strcmp(touch_name,"Elan Touchscreen")||
       x.minimum!=0||x.maximum!=1919||y.minimum!=0||y.maximum!=1439||xres!=1440||yres!=1920){
        kl_core_input_close(in);return -1;
    }
    struct input_absinfo swap=x;x=y;y=swap;
#endif
    const char *reverse=getenv("KL_CORE_REVERSE_PAGE_KEYS");
    in->reverse_keys=reverse&&!strcmp(reverse,"1");
    in->touch_min_x = x.minimum; in->touch_max_x = x.maximum;
    in->touch_min_y = y.minimum; in->touch_max_y = y.maximum;
    // Own touch/PagePress while framework is stopped. close() releases the
    // grab even if the process is terminated by the independent watchdog.
    if (ioctl(in->fd_touch, EVIOCGRAB, 1) < 0 ||
        (in->fd_keys >= 0 && ioctl(in->fd_keys, EVIOCGRAB, 1) < 0)) {
        perror("input exclusive grab");
        kl_core_input_close(in);
        return -1;
    }
    if (in->touch_protocol == 0) {
        /* Older evdev drivers can drop unchanged axes and lack a slot snapshot. */
        for (unsigned i = 0; i < sizeof(in->slots) / sizeof(in->slots[0]); i++) {
            in->slots[i].x = KL_CORE_INPUT_AXIS_UNKNOWN;
            in->slots[i].y = KL_CORE_INPUT_AXIS_UNKNOWN;
        }
    }
    if (in->touch_protocol == 1) {
        in->slots[0].x = x.value;
        in->slots[0].y = y.value;
    }
    restore_touch_slot_axes(in, 1);
    int clock_id=CLOCK_MONOTONIC;
    int clock_fds[]={in->fd_touch,in->fd_keys,in->fd_power,in->fd_orientation};
    for(unsigned i=0;i<4;i++)if(clock_fds[i]>=0 && ioctl(clock_fds[i],EVIOCSCLOCKID,&clock_id)==0)
        in->clock_monotonic|=1u<<i;
    if(in->fd_orientation>=0){
        struct input_absinfo pressure;
        if(ioctl(in->fd_orientation,EVIOCGABS(ABS_PRESSURE),&pressure)==0){
            in->orientation_value=kl_core_input_orientation_value(in->orientation_kind,pressure.value);
            in->orientation_pending=in->orientation_value>=0;
        }
        fprintf(stderr,"input: orientation=%d kind=%d\n",in->fd_orientation,in->orientation_kind);
    }
    fprintf(stderr, "input: touch=%d PagePress=%d power=%d range=%d..%d,%d..%d clock_monotonic=%u\n",
            in->fd_touch, in->fd_keys, in->fd_power, x.minimum, x.maximum, y.minimum, y.maximum, in->clock_monotonic);
    return 0;
}

void kl_core_input_close(kl_core_input *in) {
    if (in->fd_touch >= 0) close(in->fd_touch);
    if (in->fd_keys >= 0) close(in->fd_keys);
    if (in->fd_power >= 0) close(in->fd_power);
    if (in->fd_orientation >= 0) close(in->fd_orientation);
    kl_core_input_init(in, 0, 0);
}

void kl_core_input_discard(kl_core_input *in) {
    if(!in)return;int fds[]={in->fd_touch,in->fd_keys,in->fd_power};struct input_event raw[16];
    int overflow=in->sync_lost;
    /* Only drop contacts. Evdev may omit any unchanged axis next time,
       including one held in an unread tail of the current batch. */
    if (in->pending_touch) {
        for (int k = in->pending_index; k < in->pending_count; k++) {
            kl_core_raw_event e = in->pending[k];
            if (e.type == EV_ABS) kl_core_input_axis(in, e.code, e.value);
            if (e.type == EV_SYN && e.code == SYN_DROPPED) overflow = 1;
        }
    }
#ifdef KL_CORE_KOBO_SAGE
    int kobo_direction=-1;
    kl_core_event kobo_cover=in->cover_pending;int have_kobo_cover=in->cover_pending_valid;
    if(in->orientation_kind==3&&in->lookahead_result==1&&in->lookahead.type==KL_CORE_EV_KEY&&
       (in->lookahead.code==35||in->lookahead.code==59)&&(in->lookahead.value==0||in->lookahead.value==1)){
        kobo_cover=in->lookahead;have_kobo_cover=1;
    }
    if(in->orientation_kind==3&&!in->pending_touch)
        for(int k=in->pending_index;k<in->pending_count;k++){
            int d=kl_core_kobo_portrait_direction(in->pending[k].type,in->pending[k].code,in->pending[k].value);
            if(d>=0)kobo_direction=d;
            kl_core_raw_event raw_cover=in->pending[k];
            if(raw_cover.type==KL_CORE_RAW_KEY&&(raw_cover.code==35||raw_cover.code==59)&&(raw_cover.value==0||raw_cover.value==1)){
                kobo_cover=(kl_core_event){.type=KL_CORE_EV_KEY,.code=raw_cover.code,.physical_code=raw_cover.code,.value=raw_cover.value,.at_ms=raw_cover.at_ms};have_kobo_cover=1;
            }
        }
#endif
    for(unsigned i=0;i<3;i++)if(fds[i]>=0){
        unsigned batch=0;
        for(;batch<64;batch++){
            ssize_t bytes=read(fds[i],raw,sizeof(raw));if(bytes<=0)break;
            if (fds[i] == in->fd_touch) {
                if (bytes % sizeof(raw[0])) { overflow = 1; break; }
                for (size_t k = 0; k < (size_t)bytes / sizeof(raw[0]); k++) {
                    if (raw[k].type == EV_SYN && raw[k].code == SYN_DROPPED) overflow = 1;
                    if (raw[k].type != EV_ABS) continue;
                    uint16_t code = raw[k].code;
#ifdef KL_CORE_KOBO_SAGE
                    code = kl_core_kobo_touch_axis(code);
#endif
                    kl_core_input_axis(in, code, raw[k].value);
                }
            }
#ifdef KL_CORE_KOBO_SAGE
            if(in->orientation_kind==3&&fds[i]==in->fd_keys){
                if(bytes%sizeof(raw[0])){overflow=1;break;}
                for(unsigned k=0;k<(unsigned)bytes/sizeof(raw[0]);k++){
                    int d=kl_core_kobo_portrait_direction(raw[k].type,raw[k].code,raw[k].value);
                    if(d>=0)kobo_direction=d;
                    if(raw[k].type==EV_KEY&&(raw[k].code==35||raw[k].code==59)&&(raw[k].value==0||raw[k].value==1)){
                        kobo_cover=(kl_core_event){.type=KL_CORE_EV_KEY,.code=raw[k].code,.physical_code=raw[k].code,.value=raw[k].value,.at_ms=event_time(&raw[k],(int)(in->clock_monotonic&2u))};have_kobo_cover=1;
                    }
                }
            }
#endif
        }
        if(batch==64)overflow=1;
    }
    /* Keep the sensor tail: a second hand switch may already follow the first
       one in this batch. Touch/key packets belong to the previous picture. */
    if(!in->pending_orientation)in->pending_count=in->pending_index=0;
#ifdef KL_CORE_KOBO_SAGE
    if(kobo_direction>=0){in->orientation_value=kobo_direction;in->orientation_pending=1;}
    in->cover_pending=kobo_cover;in->cover_pending_valid=have_kobo_cover;
#endif
    in->lookahead_result=0;memset(&in->lookahead,0,sizeof(in->lookahead));in->sync_lost=overflow;
    in->primary_slot=in->tracking_id=-1;in->is_down=0;in->pinch_active=0;
    memset(&in->type_a,0,sizeof(in->type_a));
    if(in->touch_protocol==3){in->type_a.touch=-1;in->type_a.blocked=in->type_a.await_fresh=1;}
    for(unsigned i=0;i<4;i++)in->slots[i].tracking_id=-1;
    restore_touch_slot_axes(in, 0);
}
int kl_core_input_recover(kl_core_input *in) {
    if(!in||!in->sync_lost)return -1;
    uint32_t w=in->xres,h=in->yres;int flip_x=in->flip_x,flip_y=in->flip_y,rotation_reverse=in->rotation_reverse_keys;
    unsigned landscape=in->landscape;
    int landscape_page_keys=in->landscape_page_keys;
    kl_core_input_close(in);
    for(unsigned attempt=0;attempt<3;attempt++){
        if(!kl_core_input_open(in,w,h)){
            in->flip_x=flip_x;in->flip_y=flip_y;in->rotation_reverse_keys=rotation_reverse;in->landscape=landscape;
            in->landscape_page_keys=landscape_page_keys;
            kl_core_input_discard(in);if(in->sync_lost){kl_core_input_close(in);return -1;}return 0;
        }
        if(attempt<2){const struct timespec delay={0,100000000};nanosleep(&delay,NULL);}
    }
    return -1;
}
int kl_core_input_wait(const kl_core_input *in,int wake_fd,int worker_fd,int timeout_ms) {
    struct pollfd fds[6];nfds_t count=0;
    if(in){
        if(in->orientation_pending||in->lookahead_result||in->pending_index<in->pending_count||in->sync_lost)return 1;
#ifdef KL_CORE_KOBO_SAGE
        if(in->cover_pending_valid)return 1;
#endif
        int all[]={in->fd_power,in->fd_orientation,in->fd_keys,in->fd_touch};
        for(unsigned i=0;i<4;i++)if(all[i]>=0)fds[count++]=(struct pollfd){all[i],POLLIN,0};
    }
    if(wake_fd>=0)fds[count++]=(struct pollfd){wake_fd,POLLIN,0};
    if(worker_fd>=0)fds[count++]=(struct pollfd){worker_fd,POLLIN,0};
    int rc=poll(fds,count,timeout_ms>0?timeout_ms:0);
    if(rc<0)return errno==EINTR?0:-1;
    return rc>0;
}
int kl_core_input_ready(const kl_core_input *in) {
    return in&&kl_core_input_wait(in,-1,-1,0)>0;
}
int kl_core_input_poll(kl_core_input *in, kl_core_event *ev, int timeout_ms) {
    if(!in||!ev)return -1;
#ifdef KL_CORE_KOBO_SAGE
    if(in->sync_lost){memset(ev,0,sizeof(*ev));return -1;}
#endif
    if(in->lookahead_result){
        int result=in->lookahead_result;in->lookahead_result=0;
        if(result==1)*ev=in->lookahead;else memset(ev,0,sizeof(*ev));
        return result;
    }
#ifdef KL_CORE_KOBO_SAGE
    if(in->cover_pending_valid){*ev=in->cover_pending;in->cover_pending_valid=0;return 1;}
#endif
    if(in->orientation_pending){
        in->orientation_pending=0;memset(ev,0,sizeof(*ev));ev->type=KL_CORE_EV_ORIENTATION;ev->value=in->orientation_value;return 1;
    }
    int rc = kl_core_input_next_pending(in, ev);
    if (rc) return rc;
    struct pollfd pfd[4];
    // Keys first; pending touch events are always consumed before polling again.
    int fds[] = { in->fd_power, in->fd_orientation, in->fd_keys, in->fd_touch };
    int n = 0;
    for (int i = 0; i < 4; i++) {
        if (fds[i] >= 0) pfd[n++] = (struct pollfd){fds[i], POLLIN, 0};
    }
    if (!n) return -1;
    rc = poll(pfd, (nfds_t)n, timeout_ms > 0 ? timeout_ms : 0);
    if (rc < 0) return errno == EINTR ? 0 : -1;
    if (!rc) return 0;
    for (int i = 0; i < n; i++) {
        if (pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
        if (!(pfd[i].revents & POLLIN)) continue;
        struct input_event raw[16];
        ssize_t bytes = read(pfd[i].fd, raw, sizeof(raw));
        if (bytes < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            return -1;
        }
        if (!bytes || bytes % sizeof(raw[0])) return -1;
        in->pending_count = (int)(bytes / sizeof(raw[0]));
        in->pending_index = 0;
        in->pending_touch = pfd[i].fd == in->fd_touch;
        in->pending_orientation=pfd[i].fd==in->fd_orientation;
        unsigned clock_bit=in->pending_orientation?8u:pfd[i].fd==in->fd_touch?1u:pfd[i].fd==in->fd_keys?2u:4u;
        for (int k = 0; k < in->pending_count; k++){
            in->pending[k] = (kl_core_raw_event){raw[k].type, raw[k].code, raw[k].value,
                event_time(&raw[k],(int)(in->clock_monotonic&clock_bit))};
#ifdef KL_CORE_KOBO_SAGE
            if(in->pending_touch&&raw[k].type==EV_ABS){
                in->pending[k].code=kl_core_kobo_touch_axis(raw[k].code);
            }
#endif
        }
        if (getenv("KL_CORE_INPUT_DEBUG")) {
            for (int k = 0; k < in->pending_count; k++)
                fprintf(stderr, "raw %s fd=%d type=%u code=%u value=%d\n",
                        in->pending_touch ? "touch" : "key", pfd[i].fd, raw[k].type, raw[k].code, raw[k].value);
        }
        rc = kl_core_input_next_pending(in, ev);
        if (rc) return rc;
    }
    return 0;
}

int kl_core_input_poll_drag(kl_core_input *in,kl_core_event *ev,int timeout_ms) {
    int rc=kl_core_input_poll(in,ev,timeout_ms);
    if(rc!=1||ev->type!=KL_CORE_EV_TOUCH_MOVE)return rc;
    for(unsigned count=1;count<256;count++){
        kl_core_event next;rc=kl_core_input_poll(in,&next,0);
        if(!rc)break;
        if(rc==1&&next.type==KL_CORE_EV_TOUCH_MOVE){*ev=next;continue;}
        in->lookahead_result=rc;
        if(rc==1)in->lookahead=next;
        break;
    }
    return 1;
}
