/* Simulate a stock UI restart during handover without signalling real tasks. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE 1
#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <sys/types.h>
static int fixture_kill(pid_t,int);
#define kill fixture_kill
#define main framework_session_main
#include "framework_session.c"
#undef main
#undef kill

static const char *log_path="session";
static int stock_pid=105,restarts,attempts,fail_stop,reuse,late_restart;

static void task(int pid,const char *name,char state,int start) {
    char path[128];
    snprintf(path,sizeof(path),"%d/stat",pid);
    FILE *f=fopen(path,"w");
    assert(f);
    fprintf(f,"%d (%s) %c",pid,name,state);
    for(int i=4;i<22;i++)fputs(" 0",f);
    fprintf(f," %d\n",start);
    assert(!fclose(f));
}

static void add(int pid,const char *name) {
    char path[128];
    snprintf(path,sizeof(path),"%d",pid);assert(!mkdir(path,0700));
    snprintf(path,sizeof(path),"%d/task",pid);assert(!mkdir(path,0700));
    snprintf(path,sizeof(path),"%d/task/%d",pid,pid);assert(!mkdir(path,0700));
    snprintf(path,sizeof(path),"%d/task/%d/stat",pid,pid);assert(!symlink("../../stat",path));
    if(!strcmp(name,"KPPMainApp")){
        snprintf(path,sizeof(path),"%d/exe",pid);assert(!symlink("/app/bin/KPPMainAppV2",path));
    }
    task(pid,name,'S',pid);
}

static int fixture_kill(pid_t pid,int sig) {
    identity id;char state;
    journal recorded;
    assert(sig==SIGCONT||sig==SIGSTOP);
    assert(!process(pid,&id,&state));
    assert(!read_journal(log_path,&recorded));
    size_t i=0;
    while(i<recorded.count&&!same(&id,&recorded.items[i]))i++;
    assert(i<recorded.count); /* includes the new PID before any STOP */
    if(pid==101&&sig==SIGSTOP){
        attempts++;
        if(fail_stop)return -1;
        if(reuse)task(stock_pid,"KPPMainApp",'S',stock_pid+500);
    }
    task(pid,id.name,sig==SIGSTOP?'T':'S',(int)id.start);
    if(restarts&&sig==SIGSTOP&&pid==(late_restart?stock_pid:101)){
        char old[32],dead[32];
        snprintf(old,sizeof(old),"%d",stock_pid);
        snprintf(dead,sizeof(dead),"dead-%d",stock_pid);
        assert(!rename(old,dead));
        add(++stock_pid,"KPPMainApp");
        restarts--;
    }
    return 0;
}

static void restore(void) {
    assert(!portable_resume(log_path,NULL));
    assert(!unlink(log_path));
    attempts=0;
}

int main(int argc,char **argv) {
    java_profile=argc==2&&!strcmp(argv[1],"java");
    proc_root=".";
    assert(!mkdir("sys",0700)&&!mkdir("sys/kernel",0700)&&!mkdir("sys/kernel/random",0700));
    FILE *f=fopen("sys/kernel/random/boot_id","w");assert(f);
    fputs("test-boot\n",f);assert(!fclose(f));
    if(java_profile){
        add(101,"java");
        assert(!symlink("/usr/java/bin/java","101/exe"));
        FILE *args=fopen("101/cmdline","w");assert(args);
        fputs("ch.ethz.iks.concierge.framework.Framework",args);
        assert(fputc(0,args)==0&&!fclose(args));
    }else add(101,"cvm");
    add(102,"pillowd");add(103,"awesome");add(104,"Xorg");
    add(stock_pid,"KPPMainApp");
    restarts=1;
    assert(!pause_ui(log_path,1)&&attempts==2);
    restore();
    restarts=1;late_restart=1; /* replacement first noticed at verification */
    assert(!pause_ui(log_path,1)&&attempts==2);
    restore();
    restarts=2;late_restart=0;
    assert(pause_ui(log_path,1)!=0&&attempts==2);
    restore();
    restarts=1;
    assert(pause_ui(log_path,0)!=0&&attempts==1);
    restore();
    fail_stop=1;
    assert(pause_ui(log_path,1)!=0&&attempts==1);
    assert(pause_ui(log_path,1)!=0&&attempts==1); /* existing journal */
    restore();
    fail_stop=0;reuse=1;
    assert(pause_ui(log_path,1)!=0&&attempts==1);
    restore();
    puts("Stock UI handover checks passed");
    return 0;
}
