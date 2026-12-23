#define _GNU_SOURCE
#include "status.h"
#include "network.h"
#include "lipc.h"
#ifdef KL_CORE_KOBO_SAGE
#include "kobo/services.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#ifndef KL_CORE_STATUS_TIMEOUT_MS
#define KL_CORE_STATUS_TIMEOUT_MS 6000
#endif
static uint64_t status_clock(void){struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;return (uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;}
void kl_core_device_status_init(kl_core_device_status *s){if(s)*s=(kl_core_device_status){-1,-1,-1,-1};}
int kl_core_device_status_equal(const kl_core_device_status *a,const kl_core_device_status *b){return a&&b&&a->battery==b->battery&&a->charging==b->charging&&a->wifi==b->wifi&&a->bluetooth==b->bluetooth;}
int kl_core_status_task_start(kl_core_status_task *t,const char *program){
    if(!t||t->pid||!program||program[0]!='/'||strnlen(program,1024)>=1024)return -1;
    uint64_t at=status_clock();if(!at)return -1;
    int pipefd[2];if(pipe(pipefd))return -1;
    if(fcntl(pipefd[0],F_SETFL,O_NONBLOCK)<0){close(pipefd[0]);close(pipefd[1]);return -1;}
    struct rlimit limit;long maxfd=1024;
    if(!getrlimit(RLIMIT_NOFILE,&limit)&&limit.rlim_cur!=RLIM_INFINITY&&limit.rlim_cur<INT_MAX)maxfd=(long)limit.rlim_cur;
    else{long v=sysconf(_SC_OPEN_MAX);if(v>0&&v<INT_MAX)maxfd=v;}
    pid_t parent=getpid(),pid=fork();
    if(pid<0){close(pipefd[0]);close(pipefd[1]);return -1;}
    if(!pid){
#ifdef __linux__
        if(prctl(PR_SET_PDEATHSIG,SIGKILL)||getppid()!=parent)_exit(2);
#else
        if(getppid()!=parent)_exit(2);
#endif
        /* No allocation or LIPC between fork and exec in the threaded UI. */
        int nullfd=open("/dev/null",O_RDWR);if(nullfd<0)_exit(2);
        if(dup2(pipefd[1],STDOUT_FILENO)<0||dup2(nullfd,STDIN_FILENO)<0||dup2(nullfd,STDERR_FILENO)<0)_exit(2);
#ifdef SYS_close_range
        if(syscall(SYS_close_range,3u,~0u,0u))
#endif
            for(int fd=3;fd<maxfd;fd++)close(fd);
        execl(program,program,"--device-status",(char *)NULL);_exit(2);
    }
    close(pipefd[1]);*t=(kl_core_status_task){.pid=pid,.fd=pipefd[0],.started=at};return 0;
}
static void reset(kl_core_status_task *t){if(t->pid&&t->fd>=0)close(t->fd);memset(t,0,sizeof(*t));}
static void read_status(kl_core_status_task *t){
    for(;;){
        ssize_t n=read(t->fd,t->bytes+t->used,sizeof(t->bytes)-1-t->used);
        if(n>0){t->used+=(size_t)n;if(t->used==sizeof(t->bytes)-1){t->stopping=1;break;}continue;}
        if(n<0&&errno==EINTR)continue;break;
    }
}
static int collect_status(kl_core_status_task *t,kl_core_device_status *out){
    read_status(t);int status=0;pid_t reaped=waitpid(t->pid,&status,WNOHANG);
    if(!reaped){
        uint64_t at=status_clock();if(!at||at<t->started||at-t->started>=KL_CORE_STATUS_TIMEOUT_MS)t->stopping=1;
        if(t->stopping)kill(t->pid,SIGKILL);return 0;
    }
    if(reaped<0&&errno==EINTR)return 0;
    read_status(t); /* the child may have written between read(EAGAIN) and waitpid */
    int ok=!t->stopping&&reaped==t->pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
    kl_core_device_status result={0};int used=0;t->bytes[t->used]=0;
    if(ok)ok=sscanf(t->bytes,"WRSTAT1 %d %d %d %d\n%n",&result.battery,&result.charging,&result.wifi,&result.bluetooth,&used)==4&&used==(int)t->used&&
        result.battery>=-1&&result.battery<=100&&result.charging>=-1&&result.charging<=1&&result.wifi>=-1&&result.wifi<=4&&result.bluetooth>=-1&&result.bluetooth<=1;
    reset(t);if(ok&&out)*out=result;return ok?1:-1;
}
int kl_core_status_task_poll(kl_core_status_task *t,kl_core_device_status *out){return !t||!t->pid||!out?-1:collect_status(t,out);}
int kl_core_status_task_close(kl_core_status_task *t){if(!t||!t->pid)return 1;t->stopping=1;return collect_status(t,NULL)!=0;}
int kl_core_status_helper(int argc,char **argv){
    if(argc<2||strcmp(argv[1],"--device-status"))return -1;if(argc!=2)return 2;
    kl_core_device_status s;kl_core_device_status_init(&s);
#ifdef KL_CORE_KOBO_SAGE
    (void)kl_core_kobo_status_read(&s);
#else
    int value;
    if(!kl_core_lipc_get_int("battLevel",&value)&&value<=100)s.battery=value;
    if(!kl_core_lipc_get_int("isCharging",&value)&&value<=1)s.charging=value;
    kl_core_wifi wifi={0};if(!kl_core_wifi_read(&wifi))s.wifi=(int)wifi.status;
    if(!kl_core_bluetooth_read(&value))s.bluetooth=value;
#endif
    return printf("WRSTAT1 %d %d %d %d\n",s.battery,s.charging,s.wifi,s.bluetooth)<0||fflush(stdout)?2:0;
}
