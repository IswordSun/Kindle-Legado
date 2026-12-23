#ifndef KL_CORE_KOBO_SAGE
#include "wifi_task.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
struct kl_core_wifi_task {
    pthread_t thread;
    pthread_mutex_t mutex;
    atomic_int cancel;
    int done,taken,target;
    kl_core_wifi_transition_result result;
};
static atomic_flag owner=ATOMIC_FLAG_INIT;
static int canceled(void *context){kl_core_wifi_task *task=context;return atomic_load(&task->cancel);}
static void *perform(void *context){
    kl_core_wifi_task *task=context;kl_core_wifi_transition_result result={0};
    kl_core_wifi_transition(&result,task->target,canceled,task);
    pthread_mutex_lock(&task->mutex);task->result=result;task->done=1;pthread_mutex_unlock(&task->mutex);return NULL;
}
kl_core_wifi_task *kl_core_wifi_task_start(int target){
    if((target!=0&&target!=1)||atomic_flag_test_and_set(&owner))return NULL;
    kl_core_wifi_task *task=calloc(1,sizeof(*task));if(!task){atomic_flag_clear(&owner);return NULL;}
    task->target=target;atomic_init(&task->cancel,0);
    if(pthread_mutex_init(&task->mutex,NULL)){free(task);atomic_flag_clear(&owner);return NULL;}
    if(pthread_create(&task->thread,NULL,perform,task)){pthread_mutex_destroy(&task->mutex);free(task);atomic_flag_clear(&owner);return NULL;}return task;
}
void kl_core_wifi_task_cancel(kl_core_wifi_task *task){if(task)atomic_store(&task->cancel,1);}
int kl_core_wifi_task_poll(kl_core_wifi_task *task,kl_core_wifi_transition_result *result){
    if(!task||!result)return -1;pthread_mutex_lock(&task->mutex);int rc=task->taken?-1:task->done;
    if(rc==1){*result=task->result;task->taken=1;if(canceled(task)){result->status=-2;strcpy(result->reason,"canceled");}}
    pthread_mutex_unlock(&task->mutex);return rc;
}
static void release(kl_core_wifi_task *task){pthread_mutex_destroy(&task->mutex);free(task);atomic_flag_clear(&owner);}
int kl_core_wifi_task_destroy(kl_core_wifi_task *task){
    if(!task)return 0;pthread_mutex_lock(&task->mutex);int done=task->done;pthread_mutex_unlock(&task->mutex);
    if(!done)return -1;pthread_join(task->thread,NULL);release(task);return 0;
}
void kl_core_wifi_task_drain(kl_core_wifi_task *task){if(task){kl_core_wifi_task_cancel(task);pthread_join(task->thread,NULL);release(task);}}
#endif
