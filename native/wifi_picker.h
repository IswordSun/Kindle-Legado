#ifndef KL_WIFI_PICKER_H
#define KL_WIFI_PICKER_H
#include "wifi_networks.h"
#include "ui/text_keyboard.h"
#include "ui/painter.h"

enum kl_picker_action { PICK_NONE, PICK_BACK, PICK_SCAN, PICK_ENABLE, PICK_CONNECT, PICK_CREATE };
typedef struct kl_wifi_picker {
    kl_wifi_list list;
    int page, selected, editing, retry, height;
    int show_password;
    kl_core_ui_box visibility_toggle;
    kl_core_text_input keys;
    char password[65];
    const char *notice;
} kl_wifi_picker;

void kl_picker_reset(kl_wifi_picker *p);
int kl_picker_draw(kl_wifi_picker *p, painter *screen, int bar, const char *ssid, int on, const char *busy);
enum kl_picker_action kl_picker_tap(kl_wifi_picker *p, int w, int bar, int x, int y,
                                    const char *ssid, int on, int busy);
#endif
