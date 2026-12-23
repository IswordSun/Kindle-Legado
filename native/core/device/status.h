#ifndef KL_CORE_DEVICE_STATUS_H
#define KL_CORE_DEVICE_STATUS_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "runtime.h"
typedef struct {int battery,charging,wifi,bluetooth;} kl_core_device_status; /* -1 unknown; Wi-Fi 0..4 */
typedef struct {pid_t pid;int fd,stopping;uint64_t started;char bytes[128];size_t used;} kl_core_status_task;
void kl_core_device_status_init(kl_core_device_status *status);
int kl_core_device_status_equal(const kl_core_device_status *a,const kl_core_device_status *b);
int kl_core_status_task_start(kl_core_status_task *task,const char *absolute_program);
/* 0 pending, 1 fresh snapshot, -1 failed. Only 1 modifies out. */
int kl_core_status_task_poll(kl_core_status_task *task,kl_core_device_status *out);
/* Kill and reap without blocking; 0 means poll/close again next loop. */
int kl_core_status_task_close(kl_core_status_task *task);
/* Internal executable mode; -1 means ordinary application arguments. */
int kl_core_status_helper(int argc,char **argv);
#endif
