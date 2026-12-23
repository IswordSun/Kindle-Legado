#ifndef KL_CORE_NETWORK_H
#define KL_CORE_NETWORK_H
typedef enum {
    KL_CORE_WIFI_UNKNOWN, KL_CORE_WIFI_OFF, KL_CORE_WIFI_CONNECTED,
    KL_CORE_WIFI_CONNECTING, KL_CORE_WIFI_DISCONNECTED
} kl_core_wifi_status;
typedef struct { int enabled; kl_core_wifi_status status; } kl_core_wifi;
/* Neither SSID nor IP is collected. Failed calls leave the snapshot unchanged.
   Enable joins system-managed saved profiles; it does not open system UI. */
int kl_core_wifi_read(kl_core_wifi *wifi);
typedef int (*kl_core_wifi_cancel_fn)(void *context);
typedef struct {
    int status; /* 0 lifecycle complete, -1 failed/unconfirmed, -2 canceled */
    int target,known;
    kl_core_wifi wifi; /* Latest verified readback, not a fabricated target. */
    unsigned elapsed_ms;
    int wifis_running,wifim_running,socket_ready,interface_ready;
    char reason[32]; /* Fixed ASCII diagnostic, no network identifiers. */
} kl_core_wifi_transition_result;
/* Blocking primitive for the background owner only. One bounded transition,
   no automatic service restart or repeated writes. Bool readback alone is not
   completion: native jobs, control socket and interface readiness must settle.
   Cancellation never sends a reverse operation to undo an accepted target. */
int kl_core_wifi_transition(kl_core_wifi_transition_result *result,int target,
                       kl_core_wifi_cancel_fn canceled,void *context);
/* Compatibility blocking wrapper; UI callers must use wifi_task instead. */
int kl_core_wifi_set(kl_core_wifi *wifi,int enabled);
/* Only expose the native btfd contract when BTstate is a known boolean.
   Unsupported services/states leave the snapshot unchanged and disable UI. */
int kl_core_bluetooth_read(int *enabled);
/* 0 confirmed, -1 unconfirmed, -2 canceled. Reports the latest readback. */
int kl_core_bluetooth_transition(int *enabled,int target,kl_core_wifi_cancel_fn canceled,void *context);
int kl_core_bluetooth_set(int *enabled,int target);
#endif
