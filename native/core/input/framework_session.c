#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE 1
/* Optional warm return: journal exact UI process identities before pausing.
   Called only by the detached runner; never consumes input or draws pixels. */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_UI 64
static const char *proc_root="/proc";
static const char *names[]={"cvm","pillowd","mesquite","awesome","blanket","Xorg","statusbar","java","KPPMainApp","JunoStatusBarDr","kfxview","webreader","kb"};
static int usb_profile,cold_profile,java_profile;
static size_t name_count(void) { return usb_profile?1:(java_profile?sizeof(names)/sizeof(names[0]):cold_profile?7:8); }
static const char *name_at(size_t i) { return usb_profile?"volumd":!java_profile&&i==7?"KPPMainApp":names[i]; }
typedef struct { int pid; unsigned long long start; char name[32]; } identity;
typedef struct { char boot[64]; size_t count; identity items[MAX_UI]; } journal;

static int text_file(const char *path,char *out,size_t cap) {
    FILE *f=fopen(path,"r"); if(!f)return -1;
    int good=fgets(out,(int)cap,f)!=NULL; fclose(f);
    if(good)out[strcspn(out,"\r\n")]=0;
    return good?0:-1;
}
/* Linux 2.6.31 has no /proc/PID/comm. Only that exact absence permits the
   equivalent kernel-provided name from stat; other read errors stay closed. */
static int process_name(int pid,char out[32]) {
    char path[512],buf[4096];snprintf(path,sizeof(path),"%s/%d/comm",proc_root,pid);
    FILE *f=fopen(path,"r");
    if(f){
        int good=fgets(buf,sizeof(buf),f)!=NULL;
        int extra=fgetc(f),bad=ferror(f);fclose(f);
        if(!good||bad||extra!=EOF)return -1;
        size_t n=strlen(buf);if(n&&buf[n-1]=='\n')buf[--n]=0;
        if(!n||n>=32||strchr(buf,'\n')||strchr(buf,'\r'))return -1;
        memcpy(out,buf,n+1);return 0;
    }
    if(errno!=ENOENT)return -1;
    snprintf(path,sizeof(path),"%s/%d/stat",proc_root,pid);
    if(text_file(path,buf,sizeof(buf)))return -1;
    char *left=strchr(buf,'('),*right=strrchr(buf,')'),*tail;
    if(buf[0]<'0'||buf[0]>'9'||!left||!right||right<=left||right[1]!=' '||!right[2]||right[3]!=' ')return -1;
    errno=0;long actual=strtol(buf,&tail,10);
    if(errno||actual!=pid||tail!=left-1||*tail!=' ')return -1;
    size_t n=(size_t)(right-left-1);if(!n||n>=32)return -1;
    memcpy(out,left+1,n);out[n]=0;return 0;
}
static int boot_id(char out[64]) {
    char path[512]; snprintf(path,sizeof(path),"%s/sys/kernel/random/boot_id",proc_root);
    return text_file(path,out,64);
}
/* CVM firmware can also run a native KPP display owner. Only exact shipped
   executables qualify; the separate Java topology retains its own contract. */
static int display_identity(int pid,const char *name){
    if(strcmp(name,"java")&&strcmp(name,"KPPMainApp"))return 0;
    char path[512],exe[512];snprintf(path,sizeof(path),"%s/%d/exe",proc_root,pid);
    ssize_t n=readlink(path,exe,sizeof(exe)-1);if(n<=0||n>=(ssize_t)sizeof(exe)-1)return -1;exe[n]=0;
    if(!strcmp(name,"KPPMainApp"))return strcmp(exe,"/app/bin/KPPMainAppV2")&&strcmp(exe,"/app/bin/KPPMainApp")&&(java_profile||strcmp(exe,"/app/bin/KPPMainAppV1"))?-1:0;
    if(strcmp(exe,"/usr/java/bin/java"))return -1;
    snprintf(path,sizeof(path),"%s/%d/cmdline",proc_root,pid);
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);if(fd<0)return -1;
    char args[16385];size_t used=0;int bad=0;
    while(used<sizeof(args)){ssize_t got=read(fd,args+used,sizeof(args)-used);if(got<0&&errno==EINTR)continue;if(got<0){bad=1;break;}if(!got)break;used+=(size_t)got;}
    close(fd);if(bad||!used||used>=sizeof(args)||args[used-1])return -1;
    const char mainclass[]="ch.ethz.iks.concierge.framework.Framework";int found=0;
    for(size_t at=0;at<used;){size_t size=strlen(args+at);if(size==sizeof(mainclass)-1&&!memcmp(args+at,mainclass,size))found=1;at+=size+1;}
    return found?0:-1;
}
static int process(int pid,identity *out,char *state) {
    char path[512],buf[4096];
    if(process_name(pid,out->name))return -1;
    /* A stock crash-recovery GUI is not a healthy display-owner contract. */
    if(!usb_profile&&!strcmp(out->name,"KPPMainAppCrash"))return -1;
    if((java_profile||(!usb_profile&&!cold_profile&&!strcmp(out->name,"KPPMainApp")))&&display_identity(pid,out->name))return -1;
    snprintf(path,sizeof(path),"%s/%d/stat",proc_root,pid);
    if(text_file(path,buf,sizeof(buf)))return -1;
    char *end=strrchr(buf,')'),*save=NULL; if(!end||end[1]!=' ')return -1;
    char *token=strtok_r(end+2," ",&save);
    for(int field=3;field<=22;field++,token=strtok_r(NULL," ",&save)) {
        if(!token)return -1;
        if(field==3)*state=token[0];
        if(field==22) {
            char *tail; errno=0; out->start=strtoull(token,&tail,10);
            if(errno||*tail||!out->start)return -1;
        }
    }
    out->pid=pid; return 0;
}
static int same(const identity *a,const identity *b) {
    return a->pid==b->pid&&a->start==b->start&&!strcmp(a->name,b->name);
}
static int numeric(const char *s) {
    if(!*s)return 0;
    for(;*s;s++)if(!isdigit((unsigned char)*s))return 0;
    return 1;
}
/* A short procfs record can leave readdir returning the same entry forever.
   Treat a corrupt or interrupted enumeration as an unverified owner set. */
static struct dirent *read_proc_entry(DIR *dir,int *failed) {
    errno=0;
    struct dirent *entry=readdir(dir);
    if(!entry) {
        if(errno)*failed=1;
        return NULL;
    }
    if(entry->d_reclen<offsetof(struct dirent,d_name)+1||!entry->d_name[0]) {
        *failed=1;
        return NULL;
    }
    return entry;
}
static int scan(journal *j,int require_running) {
    memset(j,0,sizeof(*j)); if(boot_id(j->boot))return -1;
    unsigned required=0;
    DIR *dir=opendir(proc_root); if(!dir)return -1;
    struct dirent *de; int rc=0;
    while((de=read_proc_entry(dir,&rc))) {
        if(!numeric(de->d_name))continue;
        identity id; char state;
        if(process(atoi(de->d_name),&id,&state)){
            char name[32];
            if(!process_name(atoi(de->d_name),name)){
                if(!usb_profile&&!strcmp(name,"KPPMainAppCrash"))rc=-1;
                else if(java_profile||(!usb_profile&&!cold_profile&&!strcmp(name,"KPPMainApp")))
                    for(size_t n=0;n<name_count();n++)if(!strcmp(name,name_at(n)))rc=-1;
            }
            if(rc)break;
            continue;
        }
        for(size_t i=0;i<name_count();i++)if(!strcmp(id.name,name_at(i))) {
            if(j->count==MAX_UI||state=='Z'||(require_running&&(state=='T'||state=='t'))) {rc=-1;break;}
            j->items[j->count++]=id;
            if(usb_profile||i==0||i==1||i==3||i==5||(java_profile&&(i==7||i==8)))required|=1u<<i;
        }
        if(rc)break;
    }
    closedir(dir);
    if(cold_profile){
        for(size_t i=0;i<j->count;i++)if(!strcmp(j->items[i].name,"cvm")||!strcmp(j->items[i].name,"pillowd"))return -1;
        return rc;
    }
    if(java_profile&&(required&1u))return -1;
    return rc||required!=(usb_profile?1u:java_profile?((1u<<1)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8)):((1u<<0)|(1u<<1)|(1u<<3)|(1u<<5)))?-1:0;
}
static int write_journal(const char *path,const journal *j) {
    char temp[1024]; if(snprintf(temp,sizeof(temp),"%s.new",path)>=(int)sizeof(temp))return -1;
    int fd=open(temp,O_WRONLY|O_CREAT|O_EXCL,0600); if(fd<0)return -1;
    FILE *f=fdopen(fd,"w"); if(!f){close(fd);unlink(temp);return -1;}
    int ok=fprintf(f,"%s %s %zu\n",usb_profile?"WRUSB1":cold_profile?"WRCOLD1":java_profile?"WRUIJ1":"WRUI1",j->boot,j->count)>0;
    for(size_t i=0;i<j->count;i++)if(fprintf(f,"%d %llu %s\n",j->items[i].pid,j->items[i].start,j->items[i].name)<0)ok=0;
    if(fflush(f)||fsync(fd))ok=0;
    if(fclose(f))ok=0;
    if(!ok||rename(temp,path)){unlink(temp);return -1;}
    return 0;
}
static int read_journal(const char *path,journal *j) {
    FILE *f=fopen(path,"r"); if(!f)return -1;
    char magic[16],boot[64],tail[2]; memset(j,0,sizeof(*j));
    int previous_java=java_profile;
    int ok=fscanf(f,"%15s %63s %zu",magic,j->boot,&j->count)==3;
    if(ok&&!usb_profile&&!cold_profile){java_profile=!strcmp(magic,"WRUIJ1");ok=java_profile||!strcmp(magic,"WRUI1");}
    else if(ok){java_profile=0;ok=!strcmp(magic,usb_profile?"WRUSB1":"WRCOLD1");}
    ok=ok&&(cold_profile?1:j->count>0)&&j->count<=MAX_UI;
    for(size_t i=0;ok&&i<j->count;i++) {
        identity *id=&j->items[i];
        ok=fscanf(f,"%d %llu %31s",&id->pid,&id->start,id->name)==3&&id->pid>1&&id->start;
        int known=0; for(size_t n=0;n<name_count();n++)if(!strcmp(id->name,name_at(n)))known=1;
        ok=ok&&known;
        for(size_t k=0;ok&&k<i;k++)if(j->items[k].pid==id->pid)ok=0;
    }
    if(ok&&java_profile&&!usb_profile&&!cold_profile){
        unsigned required=0;for(size_t i=0;i<j->count;i++)for(size_t n=0;n<name_count();n++)
            if(!strcmp(j->items[i].name,name_at(n)))required|=1u<<n;
        unsigned want=(1u<<1)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8);
        if((required&want)!=want||(required&1u))ok=0;
    }
    if(ok&&fscanf(f,"%1s",tail)==1)ok=0;
    fclose(f);
    if(!ok||boot_id(boot)||strcmp(boot,j->boot)){java_profile=previous_java;return -1;}
    return 0;
}
static int threads_paused(int pid) {
    char path[512],buf[256]; snprintf(path,sizeof(path),"%s/%d/task",proc_root,pid);
    DIR *dir=opendir(path); if(!dir)return 0;
    struct dirent *de; int ok=1,count=0,failed=0;
    while((de=read_proc_entry(dir,&failed)))if(numeric(de->d_name)) {
        snprintf(path,sizeof(path),"%s/%d/task/%s/stat",proc_root,pid,de->d_name);
        if(text_file(path,buf,sizeof(buf))){ok=0;break;}
        char *end=strrchr(buf,')'); if(!end||end[1]!=' '||end[2]!='T'){ok=0;break;}
        count++;
    }
    closedir(dir); return ok&&!failed&&count;
}
/* Report only the final check. A thread may still be stopping during polling. */
static int verify(const journal *j,int report) {
    journal current;
    if(scan(&current,0)||strcmp(current.boot,j->boot)) {
        if(report)fprintf(stderr,"session_verify_failed=owner_scan\n");
        return -1;
    }
    for(size_t i=0;i<j->count;i++) {
        int found=0;
        for(size_t k=0;k<current.count;k++)if(same(&j->items[i],&current.items[k]))found=1;
        if(!found||!threads_paused(j->items[i].pid)){
            if(report)fprintf(stderr,"session_verify_failed=%s name=%s pid=%d\n",
                found?"threads_not_paused":"owner_changed",j->items[i].name,j->items[i].pid);
            return -1;
        }
    }
    if(current.count!=j->count){
        if(report)fprintf(stderr,"session_verify_failed=owner_count saved=%zu current=%zu\n",j->count,current.count);
        return -1;
    }
    return 0;
}
static int pause_recorded(const journal *j) {
    /* All identities are durable before the first signal, including on failure. */
    for(size_t n=0;n<name_count();n++)for(size_t i=0;i<j->count;i++)if(!strcmp(j->items[i].name,name_at(n))) {
        identity current; char state;
        if(process(j->items[i].pid,&current,&state)||!same(&current,&j->items[i])||kill(current.pid,SIGSTOP)){
            fprintf(stderr,"session_pause_failed name=%s pid=%d\n",j->items[i].name,j->items[i].pid);
            return -1;
        }
    }
    const struct timespec delay={0,10000000};
    for(int attempt=0;attempt<100;attempt++) {
        if(!verify(j,attempt==99)){
            printf("%s paused and all threads verified: %zu processes\n",usb_profile?"USB storage service":"UI",j->count);
            return 0;
        }
        nanosleep(&delay,NULL);
    }
    return -1;
}
static int resume_ui(const char *path) {
    journal j; if(read_journal(path,&j))return -1;
    int rc=0,x_first=java_profile;
    for(size_t i=0;i<j.count;i++)if(!strcmp(j.items[i].name,"KPPMainApp"))x_first=1;
    /* X first, then its clients. Never signal a reused PID or another boot. */
    if(x_first)for(size_t i=0;i<j.count;i++)if(!strcmp(j.items[i].name,"Xorg")){
        identity current;char state;
        if(process(j.items[i].pid,&current,&state)||!same(&current,&j.items[i])||kill(current.pid,SIGCONT))rc=-1;
    }
    for(size_t n=name_count();n>0;n--)for(size_t i=0;i<j.count;i++)if(!strcmp(j.items[i].name,name_at(n-1))) {
        if(x_first&&!strcmp(j.items[i].name,"Xorg"))continue;
        identity current; char state;
        if(process(j.items[i].pid,&current,&state)||!same(&current,&j.items[i])){rc=-1;continue;}
        if(kill(current.pid,SIGCONT))rc=-1;
    }
    printf("%s resume requested: %zu processes; result=%d\n",usb_profile?"USB storage service":"UI",j.count,rc); return rc;
}
static int threads_running(int pid) {
    char path[512],buf[256];snprintf(path,sizeof(path),"%s/%d/task",proc_root,pid);
    DIR *dir=opendir(path);if(!dir)return 0;
    struct dirent *de;int ok=1,count=0,failed=0;
    while((de=read_proc_entry(dir,&failed)))if(numeric(de->d_name)){
        snprintf(path,sizeof(path),"%s/%d/task/%s/stat",proc_root,pid,de->d_name);
        if(text_file(path,buf,sizeof(buf))){ok=0;break;}
        char *end=strrchr(buf,')');
        if(!end||end[1]!=' '||!end[2]||!strchr("RSDI",end[2])){ok=0;break;}
        count++;
    }
    closedir(dir);return ok&&!failed&&count;
}
static int portable_resume(const char *path,journal *running) {
    journal saved;if(read_journal(path,&saved))return -1;
    /* Only original identities receive CONT. A restarted CVM is not ours to
       signal, but it must not make recovery permanently impossible either. */
    int exact=resume_ui(path);
    const struct timespec delay={0,10000000};
    for(int attempt=0;attempt<100;attempt++){
        journal current;int good=!scan(&current,1)&&!strcmp(current.boot,saved.boot);
        for(size_t i=0;good&&i<current.count;i++)good=threads_running(current.items[i].pid);
        if(good){
            if(running)*running=current;
            printf("portable UI running; original resume result=%d\n",exact);
            return 0;
        }
        nanosleep(&delay,NULL);
    }
    return -1;
}
/* A stock UI process can exit between discovery and the stop barrier. Only
   retry a single verified replacement. Never adopt a reused PID, an unreadable
   owner or a different UI topology. The caller holds the journal lock. */
static int pause_ui(const char *path,int portable) {
    journal saved;
    if(scan(&saved,1)||access(path,F_OK)==0||errno!=ENOENT||write_journal(path,&saved))return -1;
    if(!pause_recorded(&saved))return 0;
    if(!portable)return -1;

    const identity *lost=NULL;
    for(size_t i=0;i<saved.count;i++){
        char dir[512];struct stat st;
        snprintf(dir,sizeof(dir),"%s/%d",proc_root,saved.items[i].pid);
        if(stat(dir,&st)==0)continue;
        if(errno!=ENOENT||lost)return -1;
        lost=&saved.items[i];
    }
    journal fresh;
    if(!lost||portable_resume(path,&fresh)||strcmp(saved.boot,fresh.boot)||fresh.count!=saved.count)return -1;
    const identity *replacement=NULL;
    for(size_t i=0;i<fresh.count;i++){
        const identity *id=&fresh.items[i];
        size_t k=0;
        while(k<saved.count&&saved.items[k].pid!=id->pid)k++;
        if(k<saved.count){
            if(!same(id,&saved.items[k]))return -1;
        }else{
            if(replacement||strcmp(id->name,lost->name))return -1;
            replacement=id;
        }
    }
    if(!replacement||write_journal(path,&fresh))return -1;
    fprintf(stderr,"session_prepare_retry name=%s old_pid=%d new_pid=%d\n",
            lost->name,lost->pid,replacement->pid);
    return pause_recorded(&fresh);
}
/* Native session leaders may exec from sh into the reader, so comm/exe are
   deliberately not their identity. Boot + start time + SID/PGID must match. */
typedef struct { char boot[64];int pid,group,session;unsigned long long start; } owner;
static int owner_process(int pid,owner *o,char *state) {
    char path[512],buf[4096];snprintf(path,sizeof(path),"%s/%d/stat",proc_root,pid);
    if(text_file(path,buf,sizeof(buf)))return errno==ENOENT||errno==ESRCH?1:2;
    char *end=strrchr(buf,')'),*save=NULL;if(!end||end[1]!=' ')return 2;
    memset(o,0,sizeof(*o));o->pid=pid;
    char *token=strtok_r(end+2," ",&save);
    for(int field=3;field<=22;field++,token=strtok_r(NULL," ",&save)) {
        if(!token)return 2;
        if(field==3)*state=token[0];
        if(field==5||field==6){char *tail;long v=strtol(token,&tail,10);if(*tail||v<0||v>INT32_MAX)return 2;if(field==5)o->group=(int)v;else o->session=(int)v;}
        if(field==22){char *tail;errno=0;if(!isdigit((unsigned char)token[0]))return 2;o->start=strtoull(token,&tail,10);if(errno||*tail)return 2;}
    }
    return 0;
}
static int owner_read(const char *path,owner *o) {
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);if(fd<0)return 2;
    struct stat st;if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size>256){close(fd);return 2;}
    FILE *f=fdopen(fd,"r");if(!f){close(fd);return 2;}
    char magic[16],tail[2];memset(o,0,sizeof(*o));
    int good=fscanf(f,"%15s %63s %d %llu %d %d",magic,o->boot,&o->pid,&o->start,&o->group,&o->session)==6&&
        !strcmp(magic,"WROWNER1")&&o->pid>1&&o->start&&o->group==o->pid&&o->session==o->pid;
    if(good&&fscanf(f,"%1s",tail)==1)good=0;
    fclose(f);return good?0:2;
}
static int owner_capture(int pid,const char *path) {
    owner o;char state;if(owner_process(pid,&o,&state)||o.group!=pid||o.session!=pid||!o.start||boot_id(o.boot))return 2;
    char temp[1024];if(snprintf(temp,sizeof(temp),"%s.new",path)>=(int)sizeof(temp))return 2;
    int fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);if(fd<0)return 2;
    char line[256];int n=snprintf(line,sizeof(line),"WROWNER1 %s %d %llu %d %d\n",o.boot,o.pid,o.start,o.group,o.session);
    int bad=n<0||(size_t)n>=sizeof(line)||write(fd,line,(size_t)n)!=n||fsync(fd);
    if(close(fd))bad=1;
    if(bad||rename(temp,path)){unlink(temp);return 2;}return 0;
}
/* 0 matching boot, 1 an earlier boot, 2 invalid/unknown. */
static int owner_boot(const char *path,owner *o) {
    char boot[64];if(owner_read(path,o)||boot_id(boot))return 2;
    return strcmp(o->boot,boot)?1:0;
}
static int same_owner(const owner *o,const owner *current) {
    return current->start==o->start&&current->group==o->group&&current->session==o->session;
}
static int owner_identity(const owner *o,char *state) {
    owner current;int rc=owner_process(o->pid,&current,state);if(rc)return rc;
    return same_owner(o,&current)?0:2;
}
/* Only the watchdog may retry an inconclusive read. A missing/dead process
   or a confirmed identity change must trigger recovery on the first probe.
   Leave manual recovery and all signal-sending commands single-shot. */
static int watch_owner(const char *path, int expected_pid) {
    for (int attempt = 1; attempt <= 2; ++attempt) {
        owner saved, current;
        char boot[64], state;
        const char *reason;
        int result = 2, retryable = 0;
        errno = 0;
        if (owner_read(path, &saved)) {
            reason = "journal";
            retryable = 1;
        } else if (saved.pid != expected_pid) {
            reason = "pid-mismatch";
        } else if (boot_id(boot)) {
            reason = "boot-read";
            retryable = 1;
        } else if (strcmp(saved.boot, boot)) {
            reason = "boot-mismatch";
        } else {
            int rc = owner_process(saved.pid, &current, &state);
            if (rc == 1) {
                reason = "gone";
                result = 1;
            } else if (rc) {
                reason = "stat-read";
                retryable = 1;
            } else if (!same_owner(&saved, &current)) {
                reason = "identity-mismatch";
            } else if (state == 'Z' || state == 'X') {
                reason = "dead";
                result = 1;
            } else {
                if (attempt > 1) fputs("runner_check=recovered\n", stderr);
                return 0;
            }
        }
        fprintf(stderr, "runner_check=%s attempt=%d errno=%d\n", reason, attempt, errno);
        if (!retryable || attempt == 2) return result;
        const struct timespec delay = {0, 50000000};
        nanosleep(&delay, NULL);
    }
    return 2;
}
/* A dead leader alone is insufficient: descendants can still hold a grab.
   No signals are sent if that leader PID has been reused or is unidentifiable. */
static int owner_group_live(const owner *o) {
    DIR *d=opendir(proc_root);if(!d)return -1;
    int count=0,bad=0;struct dirent *de;
    while((de=read_proc_entry(d,&bad)))if(numeric(de->d_name)) {
        owner p;char state;int rc=owner_process(atoi(de->d_name),&p,&state);
        if(rc){if(rc==2)bad=1;continue;}
        if(p.group==o->group&&state!='Z'&&state!='X') {
            if(p.session!=o->session||p.start<o->start){bad=1;break;}
            count++;
        }
    }
    closedir(d);return bad?-1:count;
}
static int owner_command(const char *mode,const char *path,int expected_pid) {
    if(!strcmp(mode,"watch"))return expected_pid ? watch_owner(path,expected_pid) : 2;
    if(!strcmp(mode,"record"))return owner_capture((int)getppid(),path);
    owner o;int boot=owner_boot(path,&o);
    if(!strcmp(mode,"boot"))return boot;
    if(boot||(expected_pid&&o.pid!=expected_pid))return 2;
    char state;int identity=owner_identity(&o,&state);
    if(!strcmp(mode,"status"))return identity?identity:(state=='Z'||state=='X'?1:0);
    if(!strcmp(mode,"pause")||!strcmp(mode,"kill")) {
        if(identity)return identity;
        return kill(o.pid,!strcmp(mode,"pause")?SIGSTOP:SIGKILL)?2:0;
    }
    if(strcmp(mode,"stop"))return 2;
    for(int round=0;round<2;round++) {
        identity=owner_identity(&o,&state);if(identity==2)return 2;
        int live=owner_group_live(&o);if(live<0)return 2;if(!live)return 0;
        /* A vanished leader with surviving children is ambiguous; allow a
           later retry after bounded child exec/timeout, never kill by PGID. */
        if(identity)return 2;
        if(kill(-o.group,round?SIGKILL:SIGTERM)&&errno!=ESRCH)return 2;
        const struct timespec delay={0,10000000};
        for(int i=0;i<50;i++) {
            if(owner_identity(&o,&state)==2)return 2;
            live=owner_group_live(&o);if(live<0)return 2;if(!live)return 0;
            nanosleep(&delay,NULL);
        }
    }
    return 1;
}
/* Compare journals and firmware data without relying on the stock userland.
   Return 0 for equality, 1 for a mismatch, and 2 on an I/O error. */
static int compare_bytes(FILE *left, FILE *right) {
    unsigned char left_bytes[4096], right_bytes[4096];
    for (;;) {
        size_t left_count = fread(left_bytes, 1, sizeof(left_bytes), left);
        size_t right_count = fread(right_bytes, 1, sizeof(right_bytes), right);
        if (ferror(left) || ferror(right)) return 2;
        if (left_count != right_count || memcmp(left_bytes, right_bytes, left_count)) return 1;
        if (left_count == 0) return 0;
    }
}

static int equal_bytes(const char *left_path, const char *right_path) {
    FILE *left = fopen(left_path, "rb");
    if (!left) return 2;
    FILE *right = strcmp(right_path, "-") == 0 ? stdin : fopen(right_path, "rb");
    int result = right ? compare_bytes(left, right) : 2;
    if (right && right != stdin) fclose(right);
    fclose(left);
    return result;
}

/* Read the mount table once per watchdog pass. The stock awk has aborted
   on PW6 during these checks. Only field two is a mount point. */
static int check_mounts(const char *path, int count, char **targets) {
    if (count < 1 || count > 4) return 2;
    FILE *table = fopen(path, "r");
    if (!table) return 2;
    char *line = NULL;
    size_t cap = 0;
    unsigned seen = 0;
    while (getline(&line, &cap, table) >= 0) {
        char *save = NULL;
        if (!strtok_r(line, " \t\n", &save)) continue;
        const char *mount = strtok_r(NULL, " \t\n", &save);
        if (!mount) continue;
        for (int i = 0; i < count; ++i)
            if (!strcmp(mount, targets[i])) seen |= 1u << i;
    }
    int failed = ferror(table) || !feof(table);
    free(line);
    fclose(table);
    if (failed) return 2;
    return seen == (1u << count) - 1 ? 0 : 1;
}

/* Verify the four temporary bindings and the optional USB token in one
   process. Keep checking every watchdog pass, including during screensaver. */
static int verify_power_files(int argc, char **argv) {
    if (argc != 10 && argc != 12) return 2;
    if (argc == 12 && equal_bytes(argv[10], argv[11])) {
        fputs("power_route_verify_failed=usb-ignore-token\n", stderr);
        return 1;
    }
    int result = check_mounts(argv[2], 4, argv + 3);
    if (result) {
        fprintf(stderr, "power_route_verify_failed=%s\n", result == 1 ? "mounts" : "mount-table");
        return 1;
    }
    const char *keys[] = {"KAF", "BLANKET", "USB_IN", "USB_OUT"};
    const char *sources[] = {argv[7], argv[7], argv[8], argv[9]};
    for (int i = 0; i < 4; ++i) {
        if (equal_bytes(argv[3+i], sources[i])) {
            fprintf(stderr, "power_route_verify_failed=value-%s\n", keys[i]);
            return 1;
        }
    }
    return 0;
}

int main(int argc,char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--verify-power-files"))
        return verify_power_files(argc, argv);
    if (argc == 4 && (!strcmp(argv[1], "owner-watch") || !strcmp(argv[1], "owner-pause") ||
                      !strcmp(argv[1], "owner-kill"))) {
        if (!numeric(argv[3])) return 2;
        char *tail;
        errno = 0;
        long pid = strtol(argv[3], &tail, 10);
        if (errno || *tail || pid <= 1 || pid > INT_MAX) return 2;
        return owner_command(argv[1]+6, argv[2], (int)pid);
    }
    if (argc > 1 && !strcmp(argv[1], "--mounted"))
        return argc >= 4 ? check_mounts(argv[2], argc - 3, argv + 3) : 2;
    if (argc > 1 && strcmp(argv[1], "--equal-bytes") == 0)
        return argc == 4 ? equal_bytes(argv[2], argv[3]) : 2;
    if(argc!=3)return 2;
    if(!strcmp(argv[1],"--file-absent")){
        if(argv[2][0]!='/')return 2;
        int check=open(argv[2],O_RDONLY|O_NONBLOCK|O_NOFOLLOW);
        if(check>=0){close(check);return 1;}
        return errno==ENOENT?0:1;
    }
    if(!strcmp(argv[1],"--process-name")){
        if(!numeric(argv[2]))return 2;
        char *tail,name[32];errno=0;unsigned long pid=strtoul(argv[2],&tail,10);
        if(errno||*tail||!pid||pid>INT_MAX)return 2;
        if(process_name((int)pid,name))return 1;
        puts(name);return 0;
    }
    if(!strncmp(argv[1],"owner-",6))return owner_command(argv[1]+6,argv[2],0);
    const char *mode=argv[1];java_profile=0;cold_profile=!strncmp(mode,"cold-",5);if(cold_profile)mode+=5;usb_profile=!strncmp(mode,"usb-",4);if(usb_profile)mode+=4;
    char lock[1024]; if(snprintf(lock,sizeof(lock),"%s.lock",argv[2])>=(int)sizeof(lock))return 2;
    int fd=open(lock,O_RDWR|O_CREAT,0600); if(fd<0||flock(fd,LOCK_EX)){if(fd>=0)close(fd);return 1;}
    int rc=-1;
    if(!strcmp(mode,"portable-prepare")&&!usb_profile&&!cold_profile){
        /* The legacy topology keeps its exact required set whenever CVM exists. */
        DIR *dir=opendir(proc_root);if(!dir){close(fd);return 1;}struct dirent *de;int cvm=0,failed=0;
        while((de=read_proc_entry(dir,&failed)))if(numeric(de->d_name)){
            char name[32];
            if(!process_name(atoi(de->d_name),name)&&!strcmp(name,"cvm"))cvm=1;
        }
        closedir(dir);
        if(!failed){java_profile=!cvm;rc=pause_ui(argv[2],1);}
    }
    else if(!strcmp(mode,"portable-restore")&&!usb_profile&&!cold_profile)rc=portable_resume(argv[2],NULL);
    else if(!strcmp(mode,"prepare"))rc=pause_ui(argv[2],0);
    else if(!strcmp(mode,"verify")){journal j;if(!read_journal(argv[2],&j))rc=verify(&j,1);}
    else if(!strcmp(mode,"restore"))rc=resume_ui(argv[2]);
    close(fd); if(rc)fprintf(stderr,"framework session %s rejected or incomplete\n",argv[1]); return rc?1:0;
}
