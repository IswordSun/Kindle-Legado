#ifndef KL_CORE_LIPC_H
#define KL_CORE_LIPC_H
#include <stddef.h>
void kl_core_lipc_cancel_on_thread(int (*cancel)(void *), void *context);
/* Fixed endpoints, bounded separate-argument processes; no shell. */
typedef enum { KL_CORE_LIPC_POWERD, KL_CORE_LIPC_WIFID, KL_CORE_LIPC_CONNECTION_MANAGER, KL_CORE_LIPC_BLUETOOTH } kl_core_lipc_service;
int kl_core_lipc_service_get_string(kl_core_lipc_service service,const char *property,char *out,size_t capacity);
int kl_core_lipc_service_get_int(kl_core_lipc_service service,const char *property,int *number);
int kl_core_lipc_service_set_int(kl_core_lipc_service service,const char *property,int value);
int kl_core_lipc_service_set_string(kl_core_lipc_service service,const char *property,const char *value);
/* Existing convenience calls always address powerd. */
int kl_core_lipc_get_string(const char *property,char *out,size_t capacity);
int kl_core_lipc_get_int(const char *property,int *number);
int kl_core_lipc_set_int(const char *property,int value);
#endif
