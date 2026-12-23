#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "power.h"
#include "lipc.h"
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <limits.h>
#include <sys/resource.h>
#include <poll.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#ifndef KL_CORE_LIPC_WAIT
#define KL_CORE_LIPC_WAIT "/usr/bin/lipc-wait-event"
#endif
#ifndef KL_CORE_LIPC_GET
#define KL_CORE_LIPC_GET "/usr/bin/lipc-get-prop"
#endif
enum { STATE_CHECK_INTERVAL_MS=5000, SLEEP_CHECK_INTERVAL_MS=30000, STATE_QUERY_POLL_MS=100 };
kl_core_power_event kl_core_power_decode(const char *line) {
    if(!strncmp(line,"goingToScreenSaver",18)&&(line[18]==' '||line[18]=='\t'))return KL_CORE_POWER_SLEEP;
    if(!strncmp(line,"outOfScreenSaver",16)&&(line[16]==' '||line[16]=='\t'))return KL_CORE_POWER_WAKE;
    return KL_CORE_POWER_NONE;
}
static uint64_t state_time(void) {
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;
}
/* CLOCK_MONOTONIC stops across suspend. A change in the difference lets us
   reconcile a lost wake event promptly without spawning a process every tick. */
static uint64_t suspended_time(uint64_t now) {
#ifdef CLOCK_BOOTTIME
    struct timespec t;
    if(now && !clock_gettime(CLOCK_BOOTTIME,&t)) {
        uint64_t boot=(uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;
        if(boot>=now)return boot-now+1;
    }
#else
    (void)now;
#endif
    return 0;
}
static unsigned check_interval(const kl_core_power *p) {
    return p->sleeping && p->sleep_confirmed ? SLEEP_CHECK_INTERVAL_MS : STATE_CHECK_INTERVAL_MS;
}
static int decode_state(const char *state,int *sleeping) {
    *sleeping=!strcmp(state,"screenSaver")||!strcmp(state,"readyToSuspend")||!strcmp(state,"suspended");
    return !*sleeping&&strcmp(state,"active")?-1:0;
}
static int current_state(int *sleeping) {
    char state[32];return kl_core_lipc_get_string("state",state,sizeof(state))?-1:decode_state(state,sleeping);
}
static int state_event(kl_core_power *p,kl_core_power_event *event,int sleeping) {
    if(sleeping==p->sleeping)return 0;
    p->sleeping=sleeping;*event=sleeping?KL_CORE_POWER_SLEEP:KL_CORE_POWER_WAKE;return 1;
}
static long descriptor_limit(void) {
    /* Same ceiling as the status helper; avoid walking a live procfs FD
       directory on the UI thread before each power-state query. */
    struct rlimit limit;
    if(!getrlimit(RLIMIT_NOFILE,&limit)&&limit.rlim_cur!=RLIM_INFINITY&&limit.rlim_cur<INT_MAX)
        return (long)limit.rlim_cur;
    long maximum=sysconf(_SC_OPEN_MAX);
    return maximum>0&&maximum<INT_MAX?maximum:1024;
}
static int child_output(int output,int keep,pid_t parent,long maximum) {
    struct sigaction action={0};action.sa_handler=SIG_DFL;sigemptyset(&action.sa_mask);
    if(sigaction(SIGTERM,&action,NULL)||sigaction(SIGINT,&action,NULL))return -1;
#ifdef __linux__
    if(prctl(PR_SET_PDEATHSIG,SIGTERM)||getppid()!=parent)return -1;
#else
    (void)parent;
#endif
    if(dup2(output,STDOUT_FILENO)<0)return -1;
    /* Neither listener nor state CLI may retain input grabs or display FDs. */
#ifdef SYS_close_range
    if(keep<3){
        if(!syscall(SYS_close_range,3u,~0u,0u))return 0;
    }else if((keep==3||!syscall(SYS_close_range,3u,(unsigned)keep-1,0u))&&
             !syscall(SYS_close_range,(unsigned)keep+1,~0u,0u))return 0;
#endif
    for(int fd=3;fd<maximum;fd++)if(fd!=keep)close(fd);
    return 0;
}
static void state_discard(kl_core_power *p) {
    if(p->state_child>0)kill(p->state_child,SIGKILL);
    if(p->state_fd>=0)close(p->state_fd);
    p->state_fd=-1;p->state_deadline_ms=0;p->state_used=0;
}
static int state_query(kl_core_power *p,kl_core_power_event *event) {
    uint64_t tick=state_time();
    if(p->sleeping && p->suspended_ms) {
        uint64_t suspended=suspended_time(tick);
        if(suspended>p->suspended_ms+100) {
            state_discard(p);
            p->state_check_ms=0;
            p->sleep_confirmed=0;
            p->suspended_ms=suspended;
        }
    }
    if(!tick&&p->state_child>0)state_discard(p);
    if(p->state_child>0) {
        if(p->state_fd>=0) {
            char bytes[32];ssize_t n=read(p->state_fd,bytes,sizeof(bytes));
            if(n<0&&errno==EINTR)return 0;
            if(n>0&&p->state_used+(size_t)n<sizeof(p->state_pending)){
                memcpy(p->state_pending+p->state_used,bytes,(size_t)n);p->state_used+=(size_t)n;
            }else if(n>0||(n<0&&errno!=EAGAIN))state_discard(p);
        }
        int status=0;pid_t done=waitpid(p->state_child,&status,WNOHANG);
        if(done==p->state_child||(done<0&&errno==ECHILD)) {
            int valid=done>0&&p->state_deadline_ms&&(!tick||tick<p->state_deadline_ms)&&WIFEXITED(status)&&!WEXITSTATUS(status);
            /* EAGAIN above can precede the child's final write and exit. Only
               close the pipe after draining that successful child's output. */
            if(valid) {
                int eof=0;
                for(unsigned attempt=0;attempt<64;attempt++) {
                    char bytes[32];ssize_t n=read(p->state_fd,bytes,sizeof(bytes));
                    if(!n){eof=1;break;}
                    if(n<0){if(errno==EINTR)continue;break;}
                    if(p->state_used+(size_t)n>=sizeof(p->state_pending))break;
                    memcpy(p->state_pending+p->state_used,bytes,(size_t)n);p->state_used+=(size_t)n;
                }
                uint64_t completed=state_time();valid=eof&&completed&&completed<p->state_deadline_ms;
            }
            if(p->state_fd>=0)close(p->state_fd);p->state_fd=-1;p->state_child=0;p->state_deadline_ms=0;
            size_t used=p->state_used;p->state_used=0;
            if(valid&&used&&!memchr(p->state_pending,0,used)){
                while(used&&strchr("\r\n \t",p->state_pending[used-1]))used--;
                p->state_pending[used]=0;int sleeping;
                if(!decode_state(p->state_pending,&sleeping)){
                    p->sleep_confirmed=sleeping;
                    p->suspended_ms=sleeping?suspended_time(state_time()):0;
                    return state_event(p,event,sleeping);
                }
            }
        }else {
            if(tick&&p->state_deadline_ms&&tick>=p->state_deadline_ms)state_discard(p);
            return 0; /* Timeout only signals; reaping always uses WNOHANG here. */
        }
    }
    if(!tick||(p->state_check_ms&&tick>=p->state_check_ms&&tick-p->state_check_ms<check_interval(p)))return 0;
    /* Limit failures too, and keep the event subscription authoritative when
       the secondary state query is unavailable. Never wait for its CLI here. */
    p->state_check_ms=tick;
    p->sleep_confirmed=0;
    int output[2];if(pipe(output))return 0;
    if(fcntl(output[0],F_SETFL,O_NONBLOCK)<0||fcntl(output[0],F_SETFD,FD_CLOEXEC)<0||fcntl(output[1],F_SETFD,FD_CLOEXEC)<0){close(output[0]);close(output[1]);return 0;}
    long maximum=descriptor_limit();pid_t parent=getpid(),child=fork();
    if(child<0){close(output[0]);close(output[1]);return 0;}
    if(!child){if(child_output(output[1],-1,parent,maximum))_exit(126);execl(KL_CORE_LIPC_GET,KL_CORE_LIPC_GET,"com.lab126.powerd","state",(char *)NULL);_exit(127);}
    close(output[1]);p->state_child=child;p->state_fd=output[0];p->state_used=0;p->state_deadline_ms=tick+800;return 0;
}
static void listener_close(kl_core_power *p) {
    if(p->fd>=0)close(p->fd);p->fd=-1;
    if(p->child<=0)return;
    pid_t done=waitpid(p->child,NULL,WNOHANG);
    if(done==p->child||(done<0&&errno==ECHILD)){p->child=0;return;}
    kill(p->child,SIGINT);
    for(unsigned i=0;i<100;i++) {
        done=waitpid(p->child,NULL,WNOHANG);
        if(done==p->child||(done<0&&errno==ECHILD)){p->child=0;return;}
        struct timespec t={0,5000000};nanosleep(&t,NULL);
    }
    kill(p->child,SIGKILL);while(waitpid(p->child,NULL,0)<0&&errno==EINTR){}
    p->child=0;
}
void kl_core_power_close(kl_core_power *p) {
    if(!p||!p->opened)return;
    /* Keep our final exit frame/recovery awake; runner restores the saved policy. */
    if(p->sleeping)kl_core_lipc_set_int("wakeUp",1);
    kl_core_lipc_set_int("preventScreenSaver",1);
    kl_core_power query={.child=p->state_child,.fd=p->state_fd};listener_close(&query);
    listener_close(p);*p=(kl_core_power){0};
}
static int listener_open(kl_core_power *p) {
    int output[2];if(pipe(output))return -1;
    if(fcntl(output[0],F_SETFL,O_NONBLOCK)<0||fcntl(output[0],F_SETFD,FD_CLOEXEC)<0){close(output[0]);close(output[1]);return -1;}
    int ready[2];if(pipe(ready)){close(output[0]);close(output[1]);return -1;}
    if(fcntl(ready[1],F_SETFD,FD_CLOEXEC)<0){close(output[0]);close(output[1]);close(ready[0]);close(ready[1]);return -1;}
    long max_fd=descriptor_limit();pid_t parent=getpid(),child=fork();
    if(child<0){close(output[0]);close(output[1]);close(ready[0]);close(ready[1]);return -1;}
    if(!child) {
        char failed=1;
        if(child_output(output[1],ready[1],parent,max_fd)){write(ready[1],&failed,1);_exit(126);}
        execl(KL_CORE_LIPC_WAIT,KL_CORE_LIPC_WAIT,"-m","-s","0","com.lab126.powerd","goingToScreenSaver,outOfScreenSaver",(char *)NULL);
        write(ready[1],&failed,1);_exit(127);
    }
    close(output[1]);close(ready[1]);p->child=child;p->fd=output[0];
    struct pollfd acknowledgment={ready[0],POLLIN|POLLHUP,0};char failure;
    int awake=poll(&acknowledgment,1,800),executed=awake>0&&read(ready[0],&failure,1)==0;close(ready[0]);
    if(!executed){listener_close(p);return -1;}
    /* This is only an exec handshake; lipc-wait-event provides no subscription
       acknowledgment. Reconcile state after startup and while polling too. */
    struct timespec t={0,50000000};nanosleep(&t,NULL);
    int status;if(waitpid(child,&status,WNOHANG)==child){listener_close(p);return -1;}
    return 0;
}
int kl_core_power_open(kl_core_power *p) {
    if(!p||p->opened)return -1;int sleeping;if(current_state(&sleeping))return -1;
    *p=(kl_core_power){.fd=-1,.state_fd=-1};if(listener_open(p))return -1;p->opened=1;
    const char *session=getenv("KL_CORE_SESSION_STATE");
#ifdef KL_DEVICE
    if(!session){kl_core_power_close(p);return -1;}
#endif
    if(session) {
        char path[768];int n=snprintf(path,sizeof(path),"%s/power.managed",session);
        int marker=n>0&&n<(int)sizeof(path)?open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600):-1;
        if(marker<0){kl_core_power_close(p);return -1;}close(marker);
    }
    const char *native_sleep=getenv("KL_CORE_NATIVE_SLEEP");p->awake_only=native_sleep&&!strcmp(native_sleep,"0");
    if(kl_core_lipc_set_int("preventScreenSaver",p->awake_only?1:0)||(!p->awake_only&&kl_core_lipc_set_int("touchScreenSaverTimeout",1))){kl_core_power_close(p);return -1;}
    if(current_state(&sleeping)){kl_core_power_close(p);return -1;}
    p->sleeping=sleeping;p->state_check_ms=state_time();return 0;
}
int kl_core_power_poll(kl_core_power *p,kl_core_power_event *event) {
    if(!p||!p->opened||!event)return -1;*event=KL_CORE_POWER_NONE;
    p->poll_saturated=0;
    /* A noisy publisher must yield to input, timers and state reconciliation. */
    for(unsigned work=0;work<64;work++) {
        char *newline=memchr(p->pending,'\n',p->used);
        if(newline) {
            size_t n=(size_t)(newline-p->pending);*newline=0;kl_core_power_event next=kl_core_power_decode(p->pending);
            memmove(p->pending,p->pending+n+1,p->used-n-1);p->used-=n+1;
            if(next!=KL_CORE_POWER_NONE){
                state_discard(p);p->state_check_ms=state_time();p->sleep_confirmed=0;
                p->suspended_ms=next==KL_CORE_POWER_SLEEP?suspended_time(p->state_check_ms):0;
                *event=next;p->sleeping=next==KL_CORE_POWER_SLEEP;return 1;
            }
            continue;
        }
        if(p->used==sizeof(p->pending)-1)return -1;
        ssize_t n=read(p->fd,p->pending+p->used,sizeof(p->pending)-1-p->used);
        if(n>0){p->used+=(size_t)n;continue;}
        if(n<0&&errno==EINTR)return 0;
        if(n<0&&errno==EAGAIN)return state_query(p,event);
        if(n!=0||p->reconnects>=2)return -1;
        state_discard(p);
        int sleeping;if(current_state(&sleeping))return -1;
        listener_close(p);p->used=0;
        if(listener_open(p))return -1;
        if(current_state(&sleeping))return -1;p->state_check_ms=state_time();p->sleep_confirmed=0;
        p->suspended_ms=sleeping?suspended_time(p->state_check_ms):0;
        p->reconnects++;printf("ui power listener reconnected attempt=%u\n",p->reconnects);
        return state_event(p,event,sleeping);
    }
    p->poll_saturated=1;
    return state_query(p,event);
}
int kl_core_power_suspend_timeout(const kl_core_power *p) {
    if(!p||!p->opened||p->poll_saturated)return STATE_QUERY_POLL_MS;
    if(memchr(p->pending,'\n',p->used))return 0;
    if(p->state_child>0)return STATE_QUERY_POLL_MS;
    uint64_t at=state_time();
    if(!at)return STATE_QUERY_POLL_MS;
    if(!p->state_check_ms||at<p->state_check_ms)return 0;
    uint64_t elapsed=at-p->state_check_ms;
    int interval=(int)check_interval(p);
    return elapsed<(uint64_t)interval?interval-(int)elapsed:0;
}
int kl_core_power_activity(kl_core_power *p,uint64_t now) {
    if(!p||!p->opened||p->sleeping||p->awake_only)return 0;
    if(p->activity_ms&&now-p->activity_ms<30000)return 0;
    if(kl_core_lipc_set_int("touchScreenSaverTimeout",1))return -1;
    p->activity_ms=now;return 0;
}
