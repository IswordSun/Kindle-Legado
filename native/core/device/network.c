#define _POSIX_C_SOURCE 200809L
#include "network.h"
#include "lipc.h"
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifndef KL_BLUETOOTH_SETTLE_MS
#define KL_BLUETOOTH_SETTLE_MS 4000
#endif
static long long wifi_now(void) {
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return -1;return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}
static int read_switches(int *enabled,int *radio) {
    if(kl_core_lipc_service_get_int(KL_CORE_LIPC_WIFID,"enable",enabled)||*enabled>1||
       kl_core_lipc_service_get_int(KL_CORE_LIPC_CONNECTION_MANAGER,"wirelessEnable",radio)||*radio>1)return -1;
    return 0;
}
static int read_state(kl_core_wifi *wifi,int enabled,int radio) {
    kl_core_wifi next={enabled&&radio,KL_CORE_WIFI_UNKNOWN};
    if(!next.enabled)next.status=KL_CORE_WIFI_OFF;
    else {
        char state[64];
        if(!kl_core_lipc_service_get_string(KL_CORE_LIPC_WIFID,"cmState",state,sizeof(state))) {
            if(!strcmp(state,"CONNECTED")||!strcmp(state,"CONNECTED_LOCAL"))next.status=KL_CORE_WIFI_CONNECTED;
            else if(!strcmp(state,"CONNECTING")||!strcmp(state,"PENDING"))next.status=KL_CORE_WIFI_CONNECTING;
            /* wifid reports NA while the supplicant is stopped, even with
               both enable switches on. This is an observed loss of link. */
            else if(!strcmp(state,"DISCONNECTED")||!strcmp(state,"READY")||!strcmp(state,"NA"))next.status=KL_CORE_WIFI_DISCONNECTED;
        }
    }
    *wifi=next;return 0;
}
int kl_core_wifi_read(kl_core_wifi *wifi) {
    int enabled,radio;
    if(!wifi||read_switches(&enabled,&radio))return -1;
    return read_state(wifi,enabled,radio);
}
int kl_core_bluetooth_read(int *enabled){
    int state;if(!enabled||kl_core_lipc_service_get_int(KL_CORE_LIPC_BLUETOOTH,"BTstate",&state)||state<0||state>1)return -1;
    *enabled=state;return 0;
}
int kl_core_bluetooth_transition(int *enabled,int target,kl_core_wifi_cancel_fn canceled,void *context) {
    if(!enabled||(target!=0&&target!=1))return -1;
    *enabled=-1;
    if(canceled&&canceled(context))return -2;
    if(kl_core_bluetooth_read(enabled))return -1;
    if(*enabled==target)return 0;
    if(canceled&&canceled(context))return -2;

    /* BTenable controls the native Bluetooth preference. BTflightMode restores
       the previous intent and cannot turn on a radio the user left off. */
    int audible;
    int paired_value=!kl_core_lipc_service_get_int(KL_CORE_LIPC_BLUETOOTH,"isAudibleAvailable",&audible) && audible==0;
    const char *value = paired_value ? (target ? "1:1" : "0:1") : (target ? "true" : "false");
    if(canceled&&canceled(context))return -2;
    if(kl_core_lipc_service_set_string(KL_CORE_LIPC_BLUETOOTH,"BTenable",value))return -1;
    long long started=wifi_now();if(started<0)return -1;
    long long deadline=started+KL_BLUETOOTH_SETTLE_MS;
    for(;;){
        if(canceled&&canceled(context))return -2;
        if(kl_core_bluetooth_read(enabled))*enabled=-1;
        if(*enabled==target)return 0;
        long long at=wifi_now();if(at<started||at>=deadline)return -1;
        const struct timespec delay={0,100000000};nanosleep(&delay,NULL);
    }
}
int kl_core_bluetooth_set(int *enabled,int target) {
    int actual;
    if(!enabled||kl_core_bluetooth_transition(&actual,target,NULL,NULL))return -1;
    *enabled=actual;
    return 0;
}
#ifndef KL_CORE_WIFI_GET
#define KL_CORE_WIFI_GET "/usr/bin/lipc-get-prop"
#endif
#ifndef KL_CORE_WIFI_SET
#define KL_CORE_WIFI_SET "/usr/bin/lipc-set-prop"
#endif
#ifndef KL_CORE_WIFI_INITCTL
#define KL_CORE_WIFI_INITCTL "/sbin/initctl"
#endif
#ifndef KL_CORE_WIFI_SOCKET
#define KL_CORE_WIFI_SOCKET "/var/run/wpa_supplicant/wlan0"
#endif
#ifndef KL_CORE_WIFI_ADDRESS
#define KL_CORE_WIFI_ADDRESS "/sys/class/net/wlan0/address"
#endif
#ifndef KL_CORE_WIFI_OPERSTATE
#define KL_CORE_WIFI_OPERSTATE "/sys/class/net/wlan0/operstate"
#endif
#ifndef KL_CORE_WIFI_TOTAL_MS
#define KL_CORE_WIFI_TOTAL_MS 35000
#endif
#ifndef KL_CORE_WIFI_COMMAND_MS
#define KL_CORE_WIFI_COMMAND_MS 800
#endif
#ifndef KL_CORE_WIFI_OFF_MIN_MS
#define KL_CORE_WIFI_OFF_MIN_MS 2000
#endif
#ifndef KL_CORE_WIFI_STABLE_MS
#define KL_CORE_WIFI_STABLE_MS 250
#endif
static atomic_flag transition_owner=ATOMIC_FLAG_INIT;
/* Protected by transition_owner; survives cancellation of its observer. */
static long long off_not_before;
static int pending_target=-1;
typedef struct {
    kl_core_wifi_transition_result *result;kl_core_wifi_cancel_fn canceled;void *context;
    long long started,deadline;
} wifi_transition;
static int transition_check(wifi_transition *t){
    if(t->canceled&&t->canceled(t->context)){t->result->status=-2;strcpy(t->result->reason,"canceled");return -1;}
    long long at=wifi_now();if(at<t->started){strcpy(t->result->reason,"clock");return -1;}
    if(at>=t->deadline){strcpy(t->result->reason,"timeout");return -1;}return 0;
}
static void stop_command(pid_t pid,int reaped){
    kill(-pid,SIGKILL);if(!reaped){kill(pid,SIGKILL);while(waitpid(pid,NULL,0)<0&&errno==EINTR){}}
}
/* Only fixed native commands with fixed arguments. Drain stdout while waiting,
   bound each child by the remaining overall deadline and reap every child. */
static int wifi_command(wifi_transition *t,const char *program,char *const argv[],char *out,size_t cap){
    if(transition_check(t))return -1;
    int pipefd[2];if(pipe(pipefd)){strcpy(t->result->reason,"pipe");return -1;}
    if(fcntl(pipefd[0],F_SETFL,O_NONBLOCK)<0||fcntl(pipefd[0],F_SETFD,FD_CLOEXEC)<0||fcntl(pipefd[1],F_SETFD,FD_CLOEXEC)<0){close(pipefd[0]);close(pipefd[1]);strcpy(t->result->reason,"pipe");return -1;}
    long long begin=wifi_now();if(begin<t->started){close(pipefd[0]);close(pipefd[1]);strcpy(t->result->reason,"clock");return -1;}
    long long deadline=begin+KL_CORE_WIFI_COMMAND_MS;if(deadline>t->deadline)deadline=t->deadline;
    pid_t pid=fork();if(pid<0){close(pipefd[0]);close(pipefd[1]);strcpy(t->result->reason,"fork");return -1;}
    if(!pid){
        if(setpgid(0,0))_exit(126);close(pipefd[0]);int null=open("/dev/null",O_RDWR);
        if(null<0||dup2(null,STDIN_FILENO)<0||dup2(null,STDERR_FILENO)<0||dup2(pipefd[1],STDOUT_FILENO)<0)_exit(126);
        if(null>STDERR_FILENO)close(null);if(pipefd[1]>STDERR_FILENO)close(pipefd[1]);execv(program,argv);_exit(127);
    }
    close(pipefd[1]);setpgid(pid,pid);char buffer[512];size_t used=0;int status=0,reaped=0,bad=0;
    for(;;){
        for(;;){ssize_t n=read(pipefd[0],buffer+used,sizeof(buffer)-1-used);if(n>0){used+=(size_t)n;if(used==sizeof(buffer)-1){bad=1;break;}}else if(n<0&&errno==EINTR)continue;else if(n<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK)bad=1;else break;}
        if(bad)break;pid_t done=waitpid(pid,&status,WNOHANG);if(done==pid){reaped=1;break;}if(done<0&&errno!=EINTR){bad=1;break;}
        if(transition_check(t)){bad=1;break;}long long at=wifi_now();if(at<begin||at>=deadline){strcpy(t->result->reason,at<begin?"clock":"command-timeout");bad=1;break;}
        const struct timespec pause={0,5000000};nanosleep(&pause,NULL);
    }
    if(!bad&&reaped){ssize_t n;do{n=read(pipefd[0],buffer+used,sizeof(buffer)-1-used);}while(n<0&&errno==EINTR);if(n>0)used+=(size_t)n;}
    close(pipefd[0]);
    if(bad||!reaped||!WIFEXITED(status)||WEXITSTATUS(status)||used==sizeof(buffer)-1){stop_command(pid,reaped);if(!t->result->reason[0])strcpy(t->result->reason,"command");return -1;}
    if(transition_check(t))return -1;
    if(out){while(used&&(buffer[used-1]=='\n'||buffer[used-1]=='\r'||buffer[used-1]==' '||buffer[used-1]=='\t'))used--;if(!used||used>=cap||memchr(buffer,0,used)){strcpy(t->result->reason,"response");return -1;}memcpy(out,buffer,used);out[used]=0;}
    return 0;
}
static int transition_get(wifi_transition *t,const char *service,const char *property,char *out,size_t cap){
    char *const argv[]={(char *)KL_CORE_WIFI_GET,(char *)service,(char *)property,NULL};return wifi_command(t,KL_CORE_WIFI_GET,argv,out,cap);
}
static int transition_bool(wifi_transition *t,const char *service,const char *property,int *out){
    char value[8];if(transition_get(t,service,property,value,sizeof(value)))return -1;
    if((value[0]!='0'&&value[0]!='1')||value[1]){strcpy(t->result->reason,"boolean");return -1;}*out=value[0]-'0';return 0;
}
static int transition_set(wifi_transition *t,const char *service,const char *property,int target){
    char value[2]={(char)('0'+target),0};char *const argv[]={(char *)KL_CORE_WIFI_SET,"-i",(char *)service,(char *)property,value,NULL};return wifi_command(t,KL_CORE_WIFI_SET,argv,NULL,0);
}
static int job_state(wifi_transition *t,const char *job,int *running){
    char text[128];char *const argv[]={(char *)KL_CORE_WIFI_INITCTL,"status",(char *)job,NULL};if(wifi_command(t,KL_CORE_WIFI_INITCTL,argv,text,sizeof(text)))return -1;
    size_t n=strlen(job);if(strncmp(text,job,n)||text[n]!=' '){strcpy(t->result->reason,"job-response");return -1;}
    const char *s=text+n+1;if(!strcmp(s,"stop/waiting"))*running=0;
    else if(!strcmp(s,"start/running")||!strncmp(s,"start/running, process ",23))*running=1;
    else *running=-1;return 0;
}
/* 0 text, 1 absent, 2 transient teardown/startup read, -1 permanent error. */
static int file_text(const char *path,char *out,size_t cap){
    int fd=open(path,O_RDONLY|O_NONBLOCK);if(fd<0)return errno==ENOENT?1:(errno==ENODEV||errno==ENXIO||errno==EAGAIN)?2:-1;
    ssize_t n;do{n=read(fd,out,cap-1);}while(n<0&&errno==EINTR);int error=errno;close(fd);
    if(!n||(n<0&&(error==ENODEV||error==ENXIO||error==ENOENT||error==EAGAIN)))return 2;
    if(n<0||(size_t)n>=cap-1||memchr(out,0,(size_t)n))return -1;
    while(n>0&&(out[n-1]=='\n'||out[n-1]=='\r'))n--;out[n]=0;return n?0:2;
}
static int interface_ready(int target){
    char address[64],operstate[32];int rc=file_text(KL_CORE_WIFI_ADDRESS,address,sizeof(address));
    if(rc)return rc<0?-1:rc==1&&!target?1:0;
    if(!target){rc=file_text(KL_CORE_WIFI_OPERSTATE,operstate,sizeof(operstate));if(rc)return rc<0?-1:0;return !strcmp(operstate,"down");}
    if(strlen(address)!=17)return 0;int nonzero=0;for(unsigned i=0;i<17;i++){unsigned char c=(unsigned char)address[i];if(i%3==2){if(c!=':')return 0;}else{if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F')))return 0;if(c!='0')nonzero=1;}}return nonzero;
}
static int snapshot(wifi_transition *t,int *radio){
    int enabled;if(transition_bool(t,"com.lab126.wifid","enable",&enabled)||transition_bool(t,"com.lab126.cmd","wirelessEnable",radio))return -1;
    kl_core_wifi state={enabled&&*radio,KL_CORE_WIFI_UNKNOWN};char value[64];
    if(!state.enabled)state.status=KL_CORE_WIFI_OFF;
    else {if(transition_get(t,"com.lab126.wifid","cmState",value,sizeof(value)))return -1;
        if(!strcmp(value,"CONNECTED")||!strcmp(value,"CONNECTED_LOCAL"))state.status=KL_CORE_WIFI_CONNECTED;
        else if(!strcmp(value,"PENDING")||!strcmp(value,"CONNECTING"))state.status=KL_CORE_WIFI_CONNECTING;
        else if(!strcmp(value,"READY")||!strcmp(value,"DISCONNECTED"))state.status=KL_CORE_WIFI_DISCONNECTED;
    }
    t->result->wifi=state;t->result->known=1;return enabled;
}
static int gates(wifi_transition *t,int target){
    kl_core_wifi_transition_result *r=t->result;int radio=0,enabled=snapshot(t,&radio);if(enabled<0)return -1;
    if(job_state(t,"wifis",&r->wifis_running)||job_state(t,"wifim",&r->wifim_running))return -1;
    r->socket_ready=r->interface_ready=-1;
    /* Sysfs may disappear or read empty while the native jobs transition. */
    if(enabled!=target||radio!=target||r->wifis_running!=target||r->wifim_running!=target)return 0;
    struct stat st;if(lstat(KL_CORE_WIFI_SOCKET,&st)){if(errno==ENODEV||errno==ENXIO||errno==EAGAIN)return 0;if(errno!=ENOENT){strcpy(r->reason,"socket");return -1;}r->socket_ready=0;}else {if(!S_ISSOCK(st.st_mode)){strcpy(r->reason,"socket-type");return -1;}r->socket_ready=1;}
    r->interface_ready=interface_ready(target);if(r->interface_ready<0){strcpy(r->reason,"interface");return -1;}
    if(target)return r->wifis_running==1&&r->wifim_running==1&&r->socket_ready&&r->interface_ready&&r->wifi.status!=KL_CORE_WIFI_UNKNOWN;
    return r->wifis_running==0&&r->wifim_running==0&&!r->socket_ready&&r->interface_ready;
}
static int wait_gates(wifi_transition *t,int target){
    long long stable=-1;
    for(;;){
        if(transition_check(t))return -1;int ready=gates(t,target);if(ready<0)return -1;
        long long at=wifi_now();if(at<t->started){strcpy(t->result->reason,"clock");return -1;}
        /* No CLI readiness acknowledgement exists for the event subscription.
           Use the real jobs/socket/interface gates, stable on two probes.
           An accepted OFF still owns its settling interval after cancellation. */
        if(ready&&at>=off_not_before){if(stable<0)stable=at;else if(at-stable>=KL_CORE_WIFI_STABLE_MS)return 0;}else stable=-1;
        const struct timespec pause={0,50000000};nanosleep(&pause,NULL);
    }
}
/* A normal native power-save sleep may have WirelessOff=false while wifis is
   stopped and cmState=NA. It is still safe to ask for OFF. Require quiescent
   jobs here, not an invented requirement that Wi-Fi must first be connected. */
static int wait_quiescent(wifi_transition *t){
    long long stable=-1;int previous_s=-2,previous_m=-2;for(;;){
        if(transition_check(t)||job_state(t,"wifis",&t->result->wifis_running)||job_state(t,"wifim",&t->result->wifim_running))return -1;
        long long at=wifi_now();if(at<t->started){strcpy(t->result->reason,"clock");return -1;}
        if(t->result->wifis_running>=0&&t->result->wifim_running>=0&&at>=off_not_before){if(stable<0||previous_s!=t->result->wifis_running||previous_m!=t->result->wifim_running)stable=at;else if(at-stable>=KL_CORE_WIFI_STABLE_MS)return 0;}else stable=-1;
        previous_s=t->result->wifis_running;previous_m=t->result->wifim_running;
        const struct timespec pause={0,50000000};nanosleep(&pause,NULL);
    }
}
int kl_core_wifi_transition(kl_core_wifi_transition_result *result,int target,kl_core_wifi_cancel_fn canceled,void *context){
    if(!result)return -1;memset(result,0,sizeof(*result));result->status=-1;result->target=target;result->wifis_running=result->wifim_running=-1;
    if(target!=0&&target!=1){strcpy(result->reason,"target");return -1;}
    if(atomic_flag_test_and_set(&transition_owner)){strcpy(result->reason,"busy");return -1;}
    long long started=wifi_now();wifi_transition t={result,canceled,context,started,started+KL_CORE_WIFI_TOTAL_MS};
    if(started<0){strcpy(result->reason,"clock");goto done;}
    printf("wifi transition phase=prepare target=%d\n",target);
    if(transition_check(&t))goto done;
    int initial_radio=0,initial=snapshot(&t,&initial_radio);if(initial<0)goto done;
    /* Only an operation we actually accepted owns a full completion barrier.
       Native power-save states are not fabricated failed ON transitions. */
    if(pending_target>=0){if(wait_gates(&t,pending_target))goto done;pending_target=-1;}
    else if(wait_quiescent(&t))goto done;
    initial=snapshot(&t,&initial_radio);if(initial<0)goto done;
    if(initial==target&&initial_radio==target){int ready=gates(&t,target);if(ready<0)goto done;if(ready){if(!wait_gates(&t,target)){pending_target=-1;result->status=0;strcpy(result->reason,"ready");}goto done;}}
    printf("wifi transition phase=apply target=%d\n",target);result->known=0;
    /* Retain the firmware/KOReader order. Each write happens once; native
       services own their asynchronous driver/supplicant operations. */
    if(target&&transition_set(&t,"com.lab126.cmd","wirelessEnable",1))goto done;
    if(!target){long long at=wifi_now();if(at<started){strcpy(result->reason,"clock");goto done;}off_not_before=at+KL_CORE_WIFI_OFF_MIN_MS;}
    if(transition_set(&t,"com.lab126.wifid","enable",target))goto done;
    if(!target&&transition_set(&t,"com.lab126.cmd","wirelessEnable",0))goto done;
    /* A suspend between writes leaves no complete request to wait for.
       Retry after quiescence in that case, retaining the OFF cooldown. */
    pending_target=target;
    if(!wait_gates(&t,target)){pending_target=-1;result->status=0;strcpy(result->reason,"ready");}
done:
    {long long ended=wifi_now();if(started>=0&&ended>=started){uint64_t elapsed=(uint64_t)(ended-started);result->elapsed_ms=elapsed>UINT32_MAX?UINT32_MAX:(unsigned)elapsed;}}
    if(result->status==-1&&!result->reason[0])strcpy(result->reason,"unconfirmed");
    printf("wifi transition target=%d status=%d reason=%s elapsed_ms=%u wifis=%d wifim=%d socket=%d interface=%d\n",target,result->status,result->reason,result->elapsed_ms,result->wifis_running,result->wifim_running,result->socket_ready,result->interface_ready);
    atomic_flag_clear(&transition_owner);return result->status;
}
int kl_core_wifi_set(kl_core_wifi *wifi,int enabled){
    if(!wifi)return -1;kl_core_wifi_transition_result result;if(kl_core_wifi_transition(&result,enabled,NULL,NULL))return -1;*wifi=result.wifi;return 0;
}
