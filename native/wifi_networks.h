#ifndef KL_WIFI_NETWORKS_H
#define KL_WIFI_NETWORKS_H
#include <stddef.h>
#include "device/network.h"

enum { KL_WIFI_LIMIT = 48, KL_SSID_SIZE = 33 };
enum kl_wifi_security { KL_SECURITY_UNKNOWN, KL_SECURITY_OPEN, KL_SECURITY_PSK, KL_SECURITY_OTHER };
typedef struct {
    char ssid[KL_SSID_SIZE];
    enum kl_wifi_security security;
    int saved;
    unsigned network_id; /* LIPC netid + 1, zero when unavailable. */
} kl_wifi_entry;
typedef struct {
    kl_wifi_entry items[KL_WIFI_LIMIT];
    int count, current_row; /* 1-based index from this scan only. */
} kl_wifi_list;

void kl_wifi_clear(void *data, size_t bytes);
int kl_wifi_current(char *ssid, kl_wifi_list *scan, kl_core_wifi_cancel_fn stop, void *ctx);
int kl_wifi_other(const kl_wifi_list *list, int index, const char *ssid);
const char *kl_wifi_scan(kl_wifi_list *list, kl_core_wifi_cancel_fn stop, void *ctx);
const char *kl_wifi_join(const kl_wifi_entry *entry, const char *password, int create,
                         kl_core_wifi_cancel_fn stop, void *ctx);
#endif
