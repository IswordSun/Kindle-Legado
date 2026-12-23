#define _POSIX_C_SOURCE 200809L
#include "shelf_controls.h"
#include "wifi_picker.h"
#include "device/network.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void wait_for_result(kl_shelf_controls *c) {
    for (int i = 0; c->job && i < 800; ++i) {
        nanosleep(&(struct timespec){.tv_nsec=10000000}, NULL);
        kl_shelf_controls_poll(c);
    }
    assert(!c->job);
}

static void touch(kl_shelf_controls *c, int x, int y, int ex, int ey) {
    assert(kl_shelf_controls_touch(c,1072,x,y,ex,ey));
    wait_for_result(c);
}

static void write_value(const char *name, int value) {
    FILE *f = fopen(name,"w");
    assert(f && fprintf(f,"%d\n",value)>0 && !fclose(f));
}

static off_t size(const char *name) {
    struct stat s;
    assert(!stat(name,&s));
    return s.st_size;
}

static void render(kl_shelf_controls *c, kl_core_font *font, int w, int h) {
    int stride = w+8;
    uint8_t *pixels = malloc((size_t)stride*h);
    assert(pixels);
    memset(pixels, 127, (size_t)stride*h);
    painter p = {pixels,w,h,stride,font};
    int bottom = c->picker ? h : c->open ? kl_core_ui_unit(w,476) : kl_shelf_bar_height(w);
    assert(!kl_shelf_controls_draw(c,&p,34860));
    assert(c->minute == 581 && !c->dirty && kl_core_font_current_size(font)==38);
    for (int y=0;y<h;y++) for (int x=y>=bottom?0:w;x<stride;x++) assert(pixels[y*stride+x]==127);
    if (getenv("KL_RENDER")) {
        char path[1024];
        snprintf(path,sizeof(path),"%s/%d-%d-%d.raw",getenv("KL_RENDER"),w,c->picker ? 2+c->picker->editing : c->open,c->current.flight);
        FILE *file=fopen(path,"wb");
        assert(file);
        for (int y=0;y<bottom;y++) assert(fwrite(pixels+y*stride,1,w,file)==(size_t)w);
        fclose(file);
    }
    free(pixels);
}

static void check_connect(kl_wifi_picker *picker, kl_core_font *font, kl_core_ui_box key, int enabled) {
    painter screen={malloc(1072*1448),1072,1448,1072,font};
    assert(screen.c && !kl_picker_draw(picker,&screen,64,"",1,NULL));
    int x=key.x+24, y=key.y+key.h/2;
    assert(screen.c[y*screen.s+x]==(enabled ? 24 : 189));
    assert(kl_picker_tap(picker,1072,64,x,y,"",1,0)==(enabled ? PICK_CREATE : PICK_NONE));
    assert(picker->editing && !picker->notice);
    assert(!kl_core_font_size(font,38));
    free(screen.c);
}

static void bluetooth_bar(kl_shelf_controls c, kl_core_font *font) {
    const int w = 1072, h = 1448;
    size_t bytes = (size_t)w * kl_shelf_bar_height(w);
    painter p = {malloc((size_t)w*h), w, h, w, font};
    uint8_t *hidden = malloc(bytes);
    assert(p.c && hidden && c.has_bluetooth);
    c.current.status.bluetooth = -1;
    assert(!kl_shelf_controls_draw(&c, &p, 34860));
    memcpy(hidden, p.c, bytes);
    c.current.status.bluetooth = 1;
    assert(!kl_shelf_controls_draw(&c, &p, 34860));
    assert(memcmp(hidden, p.c, bytes) != 0);
    c.current.status.bluetooth = 0;
    assert(!kl_shelf_controls_draw(&c, &p, 34860));
    assert(!memcmp(hidden, p.c, bytes));
    assert(c.has_bluetooth && c.current.status.bluetooth == 0);
    free(hidden);
    free(p.c);
}

static void check_status_refresh(kl_shelf_controls *c, kl_core_font *font) {
    time_t next=(c->sample_minute+1)*60;
    off_t reads=size("reads");
    kl_shelf_controls_tick(c,next-1);
    assert(!c->job && reads==size("reads"));
    write_value("battLevel",90);
    write_value("isCharging",1);
    write_value("BTstate",0);
    write_value("wirelessEnable",0);
    /* A full redraw may already have advanced the clock. */
    c->minute=next/60;
    kl_shelf_controls_tick(c,next);
    wait_for_result(c);
    assert(c->dirty && c->current.status.battery==90 && c->current.status.charging==1);
    assert(c->current.status.bluetooth==0 && c->current.status.wifi==KL_CORE_WIFI_OFF && c->current.flight==1);
    render(c,font,600,800);
    reads=size("reads");
    kl_shelf_controls_tick(c,next+59);
    assert(!c->job && reads==size("reads"));
    kl_shelf_controls_tick(c,next+60);
    wait_for_result(c);
    assert(!c->dirty && size("reads")>reads);
    write_value("battLevel",86);
    write_value("isCharging",0);
    write_value("BTstate",1);
    write_value("wirelessEnable",1);
    kl_shelf_controls_tick(c,next+600);
    wait_for_result(c);
    assert(c->dirty && c->current.status.wifi==KL_CORE_WIFI_CONNECTED && c->current.status.battery==86);
    assert(access("writes",F_OK)!=0);
}

static void begin_slow_enable(kl_shelf_controls *c, kl_core_font *font) {
    assert(c->open && !c->picker && c->current.status.wifi==KL_CORE_WIFI_OFF);
    touch(c,292,268,292,268);
    render(c,font,1072,1448);
    write_value("hold_enable",1);
    assert(kl_shelf_controls_touch(c,1072,910,240,910,240));
    for (int i=0;i<400 && access("enabling",F_OK);++i)
        nanosleep(&(struct timespec){.tv_nsec=5000000},NULL);
    assert(!unlink("enabling"));
}

static void check_enable_interruption(kl_shelf_controls *c, kl_core_font *font) {
    off_t scans=size("scans");
    begin_slow_enable(c,font);
    /* Back between the two system writes must only drop the pending scan. */
    assert(kl_shelf_controls_touch(c,1072,100,112,100,112));
    assert(!c->picker && c->open && c->job);
    assert(!unlink("hold_enable"));
    wait_for_result(c);
    assert(!c->notice && c->current.status.wifi==KL_CORE_WIFI_CONNECTED);
    assert(size("scans")==scans);
    touch(c,292,160,292,160);
    assert(!c->notice && c->current.flight==1);

    /* Sleep must stop the worker. A partial request cannot block the retry. */
    begin_slow_enable(c,font);
    kl_shelf_controls_suspend(c);
    assert(!c->job && !c->picker && !c->visible);
    assert(!unlink("hold_enable"));
    kl_shelf_controls_visible(c,1);
    wait_for_result(c);
    touch(c,500,4,501,202);
    assert(c->current.status.wifi==KL_CORE_WIFI_OFF);
    touch(c,292,160,292,160);
    assert(!c->notice && c->current.status.wifi==KL_CORE_WIFI_CONNECTED);
    assert(size("scans")==scans);
    touch(c,292,160,292,160);
    assert(!c->notice && c->current.flight==1);
}

int main(int argc, char **argv) {
    assert(argc==2);
    kl_core_font *font=kl_core_font_open(argv[1],38);
    assert(font);
    kl_shelf_controls c;
    kl_shelf_controls_init(&c);
    assert(!kl_shelf_controls_touch(&c,1072,22,14,22,220));
    write_value("wirelessEnable",1);
    write_value("enable",1);
    write_value("BTstate",1);
    write_value("flIntensity",12);
    write_value("battLevel",86);
    write_value("isCharging",0);
    kl_shelf_controls_visible(&c,1);
    wait_for_result(&c);
    assert(c.current.status.battery==86 && c.current.status.charging==0 && c.current.status.bluetooth==1);
    assert(c.current.flight==0 && c.current.status.wifi==KL_CORE_WIFI_CONNECTED);
    bluetooth_bar(c, font);
    assert(!kl_shelf_controls_touch(&c,1072,50,65,50,300));
    touch(&c,10,13,180,48);
    assert(!c.open);
    render(&c,font,1072,1448);
    render(&c,font,600,800);
    off_t reads=size("reads");
    for(int i=0;i<10000;i++) {kl_shelf_controls_visible(&c,1); kl_shelf_controls_poll(&c);}
    assert(!c.job && reads==size("reads"));
    check_status_refresh(&c,font);
    touch(&c,500,4,501,202);
    assert(c.open && c.current.light.level==12 && c.current.light.max==24);
    render(&c,font,1072,1448);
    render(&c,font,600,800);
    render(&c,font,758,1024);
    render(&c,font,1236,1648);
    render(&c,font,1448,1072);
    touch(&c,536,166,536,166);
    assert(c.open && access("writes", F_OK) != 0);
    assert(!strcmp(c.current.ssid,"Test AP"));
    kl_shelf_controls long_name=c;
    strcpy(long_name.current.ssid,"0123456789ABCDEFGHIJKLMNOPQRSTUV");
    render(&long_name,font,758,1024);
    touch(&c,292,268,292,268);
    assert(c.picker && c.picker->list.count==4 && c.picker->list.items[3].saved);
    assert(!c.picker->list.items[1].saved && c.picker->list.items[1].security==KL_SECURITY_PSK);
    render(&c,font,600,800);
    render(&c,font,1072,1448);
    assert(c.picker->list.current_row==1);
    assert(!kl_wifi_other(&c.picker->list,0,c.current.ssid));
    kl_wifi_list names={.count=3,.items={{.ssid="Test AP "},{.ssid="Test AP\xe2\x80\x8b"},{.ssid="test AP"}}};
    assert(!kl_wifi_other(&names,0,c.current.ssid) && !kl_wifi_other(&names,1,c.current.ssid));
    assert(kl_wifi_other(&names,2,c.current.ssid));
    off_t quiet=size("writes");
    reads=size("reads");
    touch(&c,910,240,910,240);
    assert(c.picker && !c.current.flight && !strcmp(c.current.ssid,"Test AP"));
    assert(kl_picker_tap(c.picker,1072,64,910,240,"",1,0)==PICK_NONE);
    for(int i=0;i<10000;i++) kl_shelf_controls_poll(&c);
    assert(size("writes")==quiet && size("reads")==reads);
    touch(&c,350,660,350,660);
    assert(!strcmp(c.current.ssid,"Saved") && !c.picker->editing);
    assert(kl_wifi_other(&c.picker->list,0,c.current.ssid));
    assert(!kl_wifi_other(&c.picker->list,3,c.current.ssid));
    touch(&c,350,550,350,550);
    assert(c.picker->editing && !c.picker->show_password);
    render(&c,font,1072,1448);
    strcpy(c.picker->password,"Book@2026");
    quiet=size("writes");
    c.picker->notice="输入提示";
    kl_shelf_controls_tick(&c,(c.sample_minute+1)*60);
    wait_for_result(&c);
    assert(c.picker->notice && !strcmp(c.picker->notice,"输入提示") && size("writes")==quiet);
    kl_shelf_controls_tick(&c,(c.sample_minute+1)*60);
    assert(c.job);
    touch(&c,84,466,84,466);
    assert(c.picker->show_password && !strcmp(c.picker->password,"Book@2026"));
    touch(&c,900,466,900,466);
    assert(c.picker->show_password && !*c.picker->keys.text);
    touch(&c,188,466,188,466);
    assert(!c.picker->show_password && !strcmp(c.picker->password,"Book@2026"));
    touch(&c,188,466,188,466);
    assert(c.picker->show_password);
    memset(c.picker->password,'W',63); c.picker->password[63]=0;
    render(&c,font,600,800);
    render(&c,font,1448,1072);
    render(&c,font,1072,1448);
    kl_shelf_controls_back(&c);
    assert(!c.picker->editing && !*c.picker->password && !c.picker->show_password);
    touch(&c,350,550,350,550);
    assert(c.picker->editing && !c.picker->show_password);
    render(&c,font,600,800);
    render(&c,font,1072,1448);
    kl_core_text_keyboard_layout keys;
    assert(!kl_core_text_keyboard_geometry_with_options(&c.picker->keys,1072,1448,KL_CORE_TEXT_KEYBOARD_DAV,&keys));
    check_connect(c.picker,font,keys.submit,0);
    memset(c.picker->password,'a',63);
    check_connect(c.picker,font,keys.submit,1);
    c.picker->password[63]='F';
    check_connect(c.picker,font,keys.submit,1);
    c.picker->password[63]='G';
    check_connect(c.picker,font,keys.submit,0);
    kl_core_ui_box clear=keys.modes[KL_CORE_TEXT_PINYIN];
    touch(&c,clear.x+8,clear.y+8,clear.x+8,clear.y+8);
    assert(!*c.picker->password);
    check_connect(c.picker,font,keys.submit,0);
    int x=keys.keys[0].x+8, y=keys.keys[0].y+8;
    for(int i=0;i<7;i++) touch(&c,x,y,x,y);
    check_connect(c.picker,font,keys.submit,0);
    int sx=keys.submit.x+12,sy=keys.submit.y+10;
    quiet=size("writes");
    touch(&c,sx,sy,sx,sy);
    assert(c.picker->editing && !c.picker->notice && size("writes")==quiet);
    touch(&c,185,466,185,466);
    assert(c.picker->show_password && !c.picker->notice);
    render(&c,font,1072,1448);
    touch(&c,x,y,x,y);
    check_connect(c.picker,font,keys.submit,1);
    int bx=keys.backspace.x+8, by=keys.backspace.y+8;
    touch(&c,bx,by,bx,by);
    check_connect(c.picker,font,keys.submit,0);
    touch(&c,x,y,x,y);
    assert(!strcmp(c.picker->password,"qqqqqqqq") && !*c.picker->keys.text);
    touch(&c,sx,sy,sx,sy);
    assert(!c.picker->editing && !*c.picker->password && !c.picker->show_password &&
           !strcmp(c.current.ssid,"手机热点"));
    touch(&c,350,550,350,550);
    assert(!strcmp(c.current.ssid,"Guest"));
    write_value("use_wpa",1);
    touch(&c,920,110,920,110);
    assert(c.picker->list.count==6 && c.picker->list.items[0].saved &&
           !strcmp(c.picker->list.items[0].ssid,"Test AP") && c.picker->list.items[1].security==KL_SECURITY_OPEN);
    assert(c.picker->list.items[2].security==KL_SECURITY_OPEN);
    assert(c.picker->list.items[3].security==KL_SECURITY_OPEN);
    assert(c.picker->list.items[4].security==KL_SECURITY_OTHER);
    assert(c.picker->list.items[5].security!=KL_SECURITY_OPEN);
    assert(c.picker->list.current_row==2 && !kl_wifi_other(&c.picker->list,1,c.current.ssid));
    assert(!strcmp(c.current.ssid,"Guest"));
    write_value("switched",1);
    touch(&c,920,110,920,110);
    assert(!strcmp(c.current.ssid,"Test AP") && c.picker->list.current_row==1);
    assert(kl_wifi_other(&c.picker->list,1,c.current.ssid));
    assert(kl_picker_tap(c.picker,1072,64,350,550,c.current.ssid,1,0)==PICK_CREATE);
    assert(!c.picker->editing && !strcmp(c.picker->list.items[c.picker->selected].ssid,"Cafe"));
    unlink("switched");
    unlink("use_wpa");
    write_value("empty_scan",1);
    touch(&c,920,110,920,110);
    assert(c.picker && c.picker->list.count==0 && !strcmp(c.current.ssid,"Guest"));
    unlink("empty_scan");
    write_value("stuck",1);
    assert(kl_shelf_controls_touch(&c,1072,920,110,920,110));
    for(int i=0;i<400 && access("waiting",F_OK);i++) nanosleep(&(struct timespec){.tv_nsec=10000000},NULL);
    assert(!access("waiting",F_OK));
    touch(&c,100,112,100,112);
    assert(!c.picker && c.open);
    unlink("stuck");
    touch(&c,292,160,292,160);
    assert(c.current.flight==1 && c.current.status.wifi==KL_CORE_WIFI_OFF && c.current.status.bluetooth==1);
    check_enable_interruption(&c,font);
    bluetooth_bar(c, font);
    render(&c,font,1072,1448);
    off_t writes=size("writes");
    write_value("ignore",1);
    touch(&c,780,160,780,160);
    assert(c.current.flight==1 && c.current.status.bluetooth==1);
    assert(c.notice && !strcmp(c.notice,"蓝牙仍开启"));
    unlink("ignore");
    touch(&c,780,160,780,160);
    assert(!c.notice && c.current.flight==1 && c.current.status.bluetooth==0);
    write_value("late",1);
    touch(&c,780,160,780,160);
    assert(!c.notice && c.current.flight==1 && c.current.status.bluetooth==1);
    unlink("late");
    write_value("unreadable",1);
    touch(&c,780,160,780,160);
    assert(c.has_bluetooth && c.current.status.bluetooth==-1 && c.notice);
    unlink("unreadable");
    writes=size("writes");
    touch(&c,780,160,780,160);
    assert(!c.notice && c.current.status.bluetooth==1 && size("writes")==writes);
    quiet=size("writes");
    touch(&c,292,268,292,268);
    assert(c.picker && !c.picker->list.count && size("writes")==quiet);
    render(&c,font,1072,1448);
    touch(&c,910,240,910,240);
    assert(c.picker->list.count==4);
    kl_shelf_controls_back(&c);
    assert(c.open && !c.picker);
    assert(!c.current.flight && c.current.status.wifi==KL_CORE_WIFI_CONNECTED);
    touch(&c,292,160,292,160);
    assert(!c.notice && c.current.flight && c.current.status.wifi==KL_CORE_WIFI_OFF);
    assert(c.current.status.bluetooth==1);
    write_value("enable",0);
    touch(&c,292,160,292,160);
    assert(!c.notice && !c.current.flight && c.current.status.wifi==KL_CORE_WIFI_CONNECTED);
    assert(c.current.status.bluetooth==1);
    touch(&c,895,375,895,375);
    assert(c.current.light.level==13);
    touch(&c,275,375,275,375);
    assert(c.current.light.level==12);
    touch(&c,460,375,305,375);
    assert(c.current.light.level==0);
    touch(&c,460,375,855,375);
    assert(c.current.light.level==24);
    touch(&c,900,900,900,900);
    assert(!c.open);
    touch(&c,25,14,25,14);
    assert(c.open);
    touch(&c,510,370,510,110);
    assert(!c.open);
    touch(&c,200,15,200,15);
    write_value("ignore",1);
    touch(&c,292,164,292,164);
    assert(c.notice && !c.current.flight);
    unlink("ignore");
    assert(kl_shelf_controls_touch(&c,1072,200,200,200,200));
    assert(c.job);
    assert(kl_shelf_controls_touch(&c,1072,200,200,200,200));
    nanosleep(&(struct timespec){.tv_nsec=30000000},NULL);
    kl_shelf_controls_suspend(&c);
    assert(!c.visible && !c.open && !c.job && !c.refresh);
    reads=size("reads"); writes=size("writes");
    kl_shelf_controls_tick(&c,34920);
    for(int i=0;i<10000;i++) kl_shelf_controls_poll(&c);
    nanosleep(&(struct timespec){.tv_nsec=220000000},NULL);
    assert(!c.job && size("reads")==reads && size("writes")==writes);
    write_value("stall",1);
    kl_shelf_controls_visible(&c,1);
    for(int i=0;i<100 && access("blocked", F_OK);++i)
        nanosleep(&(struct timespec){.tv_nsec=5000000},NULL);
    assert(!access("blocked", F_OK));
    struct timespec begin, end;
    clock_gettime(CLOCK_MONOTONIC,&begin);
    kl_shelf_controls_suspend(&c);
    clock_gettime(CLOCK_MONOTONIC,&end);
    assert((end.tv_sec-begin.tv_sec)*1000+(end.tv_nsec-begin.tv_nsec)/1000000 < 500);
    assert(!c.visible && !c.job);
    unlink("stall");
    unlink("BTstate");
    unlink("wirelessEnable");
    kl_shelf_controls_visible(&c,1);
    wait_for_result(&c);
    assert(c.current.flight==-1 && c.current.status.bluetooth==-1 && c.current.status.wifi==-1);
    touch(&c,30,15,30,15);
    render(&c,font,600,800);
    touch(&c,536,160,536,160);
    assert(size("writes")==writes);
    kl_shelf_controls_visible(&c,0);
    assert(!c.job && !c.visible && !c.open);
    kl_core_font_close(font);
    puts("Shelf controls: gestures, glyph bounds, minute refresh, interrupted Wi-Fi, scan, open networks, password, Bluetooth readback, brightness, cancellation and sleep passed");
}
