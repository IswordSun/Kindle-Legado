#ifndef KL_CORE_WIFI_TASK_H
#define KL_CORE_WIFI_TASK_H
#include "network.h"
typedef struct kl_core_wifi_task kl_core_wifi_task;
/* A single task owns Kindle radio transitions until destroyed. A second start,
   including a reversed target, is rejected while that owner exists. */
kl_core_wifi_task *kl_core_wifi_task_start(int target);
void kl_core_wifi_task_cancel(kl_core_wifi_task *task);
/* Nonblocking one-shot result: 0 pending, 1 copied, -1 invalid/already taken. */
int kl_core_wifi_task_poll(kl_core_wifi_task *task,kl_core_wifi_transition_result *result);
/* Nonblocking: refuses a live worker. */
int kl_core_wifi_task_destroy(kl_core_wifi_task *task);
/* Final shutdown only: cancel owned commands, join and release the owner. */
void kl_core_wifi_task_drain(kl_core_wifi_task *task);
#endif
