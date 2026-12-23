#define _POSIX_C_SOURCE 200809L
#include "lipc.h"
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifndef KL_CORE_LIPC_GET
#define KL_CORE_LIPC_GET "/usr/bin/lipc-get-prop"
#endif
#ifndef KL_CORE_LIPC_SET
#define KL_CORE_LIPC_SET "/usr/bin/lipc-set-prop"
#endif
#ifndef KL_CORE_LIGHT_TIMEOUT_MS
#define KL_CORE_LIGHT_TIMEOUT_MS 800
#endif
/* Only the short-lived shelf worker opts into cancellation. */
static _Thread_local int (*should_stop)(void *);
static _Thread_local void *stop_context;
void kl_core_lipc_cancel_on_thread(int (*cancel)(void *), void *context) {
    should_stop = cancel;
    stop_context = context;
}
static long long milliseconds(void) {
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return -1;return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}
/* Fixed executables and separate arguments: no shell or user-provided code.
   Wait is bounded so an unavailable system service cannot trap the reader. */
static const char *endpoint(kl_core_lipc_service service) {
    switch(service) {
    case KL_CORE_LIPC_POWERD:return "com.lab126.powerd";
    case KL_CORE_LIPC_WIFID:return "com.lab126.wifid";
    case KL_CORE_LIPC_CONNECTION_MANAGER:return "com.lab126.cmd";
    case KL_CORE_LIPC_BLUETOOTH:return "com.lab126.btfd";
    default:return NULL;
    }
}
static int command(const char *program,kl_core_lipc_service service,const char *property,const char *type,const char *value,char *text,size_t capacity) {
    const char *destination=endpoint(service);
    if((should_stop && should_stop(stop_context))||!destination||!program||!property||!*property)return -1;
    long long started=milliseconds();if(started<0)return -1;
    int output[2];if(pipe(output))return -1;
    if(fcntl(output[0],F_SETFL,O_NONBLOCK)<0){close(output[0]);close(output[1]);return -1;}
    pid_t pid=fork();if(pid<0){close(output[0]);close(output[1]);return -1;}
    if(!pid) {
        if(setpgid(0,0))_exit(126);
        close(output[0]);if(dup2(output[1],STDOUT_FILENO)<0)_exit(126);close(output[1]);
        if(value)execl(program,program,type,destination,property,value,(char *)NULL);
        else execl(program,program,destination,property,(char *)NULL);
        _exit(127);
    }
    close(output[1]);setpgid(pid,pid);
    long long deadline=started+KL_CORE_LIGHT_TIMEOUT_MS;int status=0,ok=0,reaped=0;
    for(;;) {
        pid_t done=waitpid(pid,&status,WNOHANG);
        if(done==pid){reaped=1;ok=WIFEXITED(status)&&WEXITSTATUS(status)==0;break;}
        if(done<0&&errno!=EINTR){reaped=1;break;}
        if(should_stop && should_stop(stop_context))break;
        long long at=milliseconds();if(at<started||at>=deadline)break;
        struct timespec delay={0,5000000};nanosleep(&delay,NULL);
    }
    if(!ok){
        if(!reaped){kill(-pid,SIGKILL);kill(pid,SIGKILL);while(waitpid(pid,&status,0)<0&&errno==EINTR){}}
        close(output[0]);return -1;
    }
    char buffer[256];ssize_t n=read(output[0],buffer,sizeof(buffer)-1);close(output[0]);
    if(!text)return 0;
    if(n<1||n==(ssize_t)sizeof(buffer)-1||(size_t)n>=capacity)return -1;
    while(n>0&&(buffer[n-1]=='\n'||buffer[n-1]=='\r'||buffer[n-1]==' '||buffer[n-1]=='\t'))n--;
    if(!n||memchr(buffer,0,(size_t)n))return -1;
    memcpy(text,buffer,(size_t)n);text[n]=0;return 0;
}
int kl_core_lipc_service_get_string(kl_core_lipc_service service,const char *property,char *out,size_t capacity) {
    if(!out||!capacity)return -1;
    return command(KL_CORE_LIPC_GET,service,property,NULL,NULL,out,capacity);
}
int kl_core_lipc_service_get_int(kl_core_lipc_service service,const char *property,int *number) {
    char text[32];if(!number||kl_core_lipc_service_get_string(service,property,text,sizeof(text)))return -1;
    char *end;errno=0;long parsed=strtol(text,&end,10);
    if(errno||end==text||*end||parsed<0||parsed>255)return -1;*number=(int)parsed;return 0;
}
int kl_core_lipc_service_set_int(kl_core_lipc_service service,const char *property,int value) {
    if(value<0||value>255)return -1;
    char text[16];snprintf(text,sizeof(text),"%d",value);return command(KL_CORE_LIPC_SET,service,property,"-i",text,NULL,0);
}
int kl_core_lipc_service_set_string(kl_core_lipc_service service,const char *property,const char *value) {
    if(!value)return -1;
    return command(KL_CORE_LIPC_SET,service,property,"-s",value,NULL,0);
}
int kl_core_lipc_get_string(const char *property,char *out,size_t capacity) {
    return kl_core_lipc_service_get_string(KL_CORE_LIPC_POWERD,property,out,capacity);
}
int kl_core_lipc_get_int(const char *property,int *number) {
    return kl_core_lipc_service_get_int(KL_CORE_LIPC_POWERD,property,number);
}
int kl_core_lipc_set_int(const char *property,int value) {
    return kl_core_lipc_service_set_int(KL_CORE_LIPC_POWERD,property,value);
}
