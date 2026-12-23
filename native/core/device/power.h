#ifndef KL_CORE_DEVICE_POWER_H
#define KL_CORE_DEVICE_POWER_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
typedef enum {
    KL_CORE_POWER_NONE,KL_CORE_POWER_SLEEP,KL_CORE_POWER_WAKE,KL_CORE_POWER_WAKE_OFFLINE,
    KL_CORE_POWER_WAKE_RECONNECTING,KL_CORE_POWER_WIFI_RESTORED
} kl_core_power_event;
typedef struct {
    pid_t child,state_child;
    int fd,state_fd,opened,sleeping,awake_only;
    char pending[512],state_pending[32];
    size_t used,state_used;
    uint64_t activity_ms,state_check_ms,state_deadline_ms;
    unsigned reconnects, sleep_confirmed;
    uint64_t suspended_ms;
    int poll_saturated; /* The bounded listener drain had more work. */
} kl_core_power;
int kl_core_power_open(kl_core_power *power);
void kl_core_power_close(kl_core_power *power);
/* 1 event, 0 idle, -1 unrecoverable listener. EOF allows at most two bounded
   resubscriptions. Idle polling reconciles state asynchronously, less often during confirmed sleep;
   malformed/overflow event input fails. */
int kl_core_power_poll(kl_core_power *power,kl_core_power_event *event);
/* Kindle: maximum time to wait for listener readiness before reconciling state. */
int kl_core_power_suspend_timeout(const kl_core_power *power);
int kl_core_power_activity(kl_core_power *power,uint64_t now_ms);
kl_core_power_event kl_core_power_decode(const char *line);
#endif
