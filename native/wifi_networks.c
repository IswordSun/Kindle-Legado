#define _GNU_SOURCE
#include "wifi_networks.h"
#include "device/lipc.h"
#include "ui/painter.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef KL_HASH_TOOL
#define KL_HASH_TOOL "/usr/bin/lipc-hash-prop"
#endif
#ifndef KL_WPA_TOOL
#define KL_WPA_TOOL "/usr/sbin/wpa_cli"
#endif
#define WIFID "com.lab126.wifid"
enum { MAX_REPLY = 65536 };

void kl_wifi_clear(void *data, size_t bytes) {
    volatile unsigned char *p = data;
    while (bytes--) *p++ = 0;
}

static long long now_ms(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return -1;
    return (long long)t.tv_sec*1000 + t.tv_nsec/1000000;
}

static int channel(int fd[2]) {
#ifdef __linux__
    return pipe2(fd, O_CLOEXEC);
#else
    if (pipe(fd)) return -1;
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    return 0;
#endif
}

/* Fixed tools, no shell. Small requests go through stdin before fork,
   never argv or files. Drain long scan replies while the process runs. */
static int run(const char *const args[], const char *input, char *out, size_t cap,
               kl_core_wifi_cancel_fn stop, void *ctx) {
    int in[2], reply[2];
    long long start = now_ms();
    if (start < 0 || stop(ctx) || channel(in)) return -1;
    size_t len = input ? strlen(input) : 0;
    if (len > 512 || (len && write(in[1], input, len) != (ssize_t)len)) {
        close(in[0]); close(in[1]); return -1;
    }
    close(in[1]);
    if (channel(reply)) { close(in[0]); return -1; }
    pid_t pid = fork();
    if (!pid) {
        int null = open("/dev/null", O_WRONLY);
        if (null < 0 || dup2(null, 2)<0 || dup2(in[0], 0)<0 || dup2(reply[1], 1)<0) _exit(126);
        close(null); close(reply[0]); close(reply[1]); close(in[0]);
        execv(args[0], (char *const *)args);
        _exit(127);
    }
    close(in[0]); close(reply[1]);
    if (pid < 0) { close(reply[0]); return -1; }
    size_t used = 0;
    int status, eof = 0, rc = -1;
    struct pollfd p = {.fd=reply[0], .events=POLLIN};
    while (!stop(ctx)) {
        long long t = now_ms();
        if (t < start || t-start >= 3000) break;
        if (!eof) {
            int ready = poll(&p, 1, 40);
            if (!ready || (ready < 0 && errno == EINTR)) continue;
            if (ready < 0 || used >= cap-1) break;
            ssize_t n = read(p.fd, out+used, cap-1-used);
            if (n < 0 && errno==EINTR) continue;
            if (n < 0) break;
            if (n) { used += n; continue; }
            eof = 1;
        }
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            pid = -1;
            if (WIFEXITED(status) && WEXITSTATUS(status)==0 && !memchr(out,0,used)) rc=0;
            break;
        }
        if (done < 0 && errno!=EINTR) { pid=-1; break; }
        nanosleep(&(struct timespec){.tv_nsec=5000000},NULL);
    }
    if (pid > 0) { kill(pid,SIGKILL); while (waitpid(pid,NULL,0)<0 && errno==EINTR) {} }
    close(p.fd);
    out[used]=0;
    return rc;
}

static int hash_read(const char *name, char *out, size_t cap, kl_core_wifi_cancel_fn stop, void *ctx) {
    const char *args[] = {KL_HASH_TOOL,"-n",WIFID,name,NULL};
    return run(args,NULL,out,cap,stop,ctx);
}
static int wpa_read(const char *name, char *out, size_t cap, kl_core_wifi_cancel_fn stop, void *ctx) {
    const char *tool = KL_WPA_TOOL;
    if (access(tool,X_OK)) tool="/usr/bin/wpa_cli";
    if (access(tool,X_OK)) return -1;
    const char *args[] = {tool,"-i","wlan0",name,NULL};
    return run(args,NULL,out,cap,stop,ctx);
}

static int valid_ssid(const char *name) {
    size_t len=strlen(name), pos=0;
    if (!len || len>=KL_SSID_SIZE) return 0;
    while (pos<len) {
        uint32_t cp;
        if (kl_core_utf8_next(name,len,&pos,&cp) || cp<32 || (cp>=127 && cp<160)) return 0;
    }
    return 1;
}

/* Decode quoted LIPC strings and the printable escapes from wpa_cli.
   Never join a truncated name or accept embedded control characters. */
static int decode(const char *s, size_t len, char *out, size_t cap) {
    size_t n=0;
    for (size_t i=0;i<len;i++) {
        unsigned char ch=s[i];
        if (ch=='\\') {
            if (++i==len) return -1;
            ch=s[i];
            if (ch=='x' && i+2<len && isxdigit((unsigned char)s[i+1]) && isxdigit((unsigned char)s[i+2])) {
                char pair[]={s[i+1],s[i+2],0};
                ch=strtoul(pair,NULL,16); i+=2;
            } else if (ch!='"' && ch!='\\') return -1;
        }
        if (ch<32 || n+1>=cap) return -1;
        out[n++]=ch;
    }
    out[n]=0;
    return 0;
}

static enum kl_wifi_security security(const char *flags) {
    if (strcasestr(flags,"PSK")) return KL_SECURITY_PSK;
    if (strcasestr(flags,"EAP") || strcasestr(flags,"WEP") || strcasestr(flags,"SAE") ||
        strcasestr(flags,"OWE") || strcasestr(flags,"WPA")) return KL_SECURITY_OTHER;
    if (!strcasecmp(flags,"NONE") || !strcasecmp(flags,"OPEN")) return KL_SECURITY_OPEN;
    /* wpa_cli may add capabilities before or after [ESS]. Only ignore
       known metadata: protected networks also advertise [ESS]. */
    static const char *const metadata[]={
        "[UTF-8]", "[WPS]", "[WPS-PBC]", "[WPS-PIN]", "[WPS-AUTH]"
    };
    int ess=0;
    while (*flags) {
        if (!strncmp(flags,"[ESS]",5)) {
            ess=1;
            flags+=5;
            continue;
        }
        size_t i=0;
        while (i<sizeof(metadata)/sizeof(metadata[0]) &&
               strncmp(flags,metadata[i],strlen(metadata[i]))) ++i;
        if (i==sizeof(metadata)/sizeof(metadata[0])) return KL_SECURITY_UNKNOWN;
        flags+=strlen(metadata[i]);
    }
    return ess ? KL_SECURITY_OPEN : KL_SECURITY_UNKNOWN;
}

/* Saved profiles only annotate live results. Never insert a network from
   history or substitute a display name in a connection request. */
static void merge(kl_wifi_list *list, const kl_wifi_entry *row, int profile, int current) {
    if (!valid_ssid(row->ssid)) return;
    int i=0;
    while (i<list->count && strcmp(list->items[i].ssid,row->ssid)) ++i;
    if (i==list->count) {
        if (profile || i==KL_WIFI_LIMIT) return;
        list->items[list->count++]=*row;
    }
    kl_wifi_entry *entry=&list->items[i];
    if (!profile && (entry->security==KL_SECURITY_UNKNOWN || row->security==KL_SECURITY_PSK))
        entry->security=row->security;
    if (row->network_id) entry->network_id=row->network_id;
    entry->saved |= profile || row->network_id!=0;
    if (current) list->current_row=i+1;
}

/* Compare presentation only. Keep the original bytes for authentication,
   saved-profile matching and verification of a requested connection. */
static size_t visible_length(const char *s) {
    size_t n=strlen(s);
    while (n) {
        if (s[n-1]==' ') --n;
        else if (n>=3 && !memcmp(s+n-3,"\xe2\x80\x8b",3)) n-=3;
        else break;
    }
    return n;
}

int kl_wifi_other(const kl_wifi_list *list, int index, const char *ssid) {
    if (!*ssid) return 1;
    if (list->current_row==index+1) return 0;
    const char *candidate=list->items[index].ssid;
    size_t len=visible_length(ssid);
    return len!=visible_length(candidate) || memcmp(candidate,ssid,len);
}

static void parse_wpa(char *text, kl_wifi_list *list, int saved) {
    for (char *line; (line=strsep(&text,"\n"));) {
        if (!isdigit((unsigned char)*line) && (saved || !isxdigit((unsigned char)*line))) continue;
        char *field[5];
        int n=saved ? 4 : 5;
        for (int i=0;i<n;++i) field[i]=strsep(&line,"\t");
        if (!field[n-1] || line) continue;
        const char *encoded=field[saved ? 1 : 4];
        kl_wifi_entry item={0};
        if (decode(encoded,strlen(encoded),item.ssid,sizeof(item.ssid))) continue;
        if (!saved) item.security=security(field[3]);
        merge(list,&item,saved,saved && strstr(field[3],"[CURRENT]")!=NULL);
    }
}

/* Hasharray rows contain key=value pairs. Skip unrelated fields (including
   credentials) without copying them into the UI model. */
static void parse_hash(const char *text, kl_wifi_list *list, int saved) {
    kl_wifi_entry item={0};
    while (*text) {
        if (*text=='}' || *text=='{') {
            if (*item.ssid) merge(list,&item,saved,0);
            item=(kl_wifi_entry){0}; ++text; continue;
        }
        if (!isalpha((unsigned char)*text)) { ++text; continue; }
        const char *key=text;
        while (isalnum((unsigned char)*text) || *text=='_') ++text;
        size_t k=text-key;
        while (*text && strchr(" \t\"",*text)) ++text;
        if (*text!='=' && *text!=':') continue;
        ++text;
        while (*text && strchr(" \t(",*text)) ++text;
        int quoted=*text=='"';
        if (quoted) ++text;
        const char *v=text;
        while (*text && (quoted ? *text!='"' : !strchr(",}\r\n)",*text))) {
            if (*text=='\\' && text[1]) ++text;
            ++text;
        }
        size_t len=text-v;
        if (quoted && !*text) return;
        if (quoted) ++text;
        if (k==5 && !strncasecmp(key,"essid",k)) {
            if (*item.ssid) {
                merge(list,&item,saved,0);
                item=(kl_wifi_entry){0};
            }
            if (decode(v,len,item.ssid,sizeof(item.ssid))) item.ssid[0]=0;
        } else if (k==8 && !strncasecmp(key,"key_mgmt",k)) {
            char flags[96];
            if (!decode(v,len,flags,sizeof(flags))) item.security=security(flags);
        } else if (k==5 && !strncasecmp(key,"netid",k) && len && isdigit((unsigned char)*v)) {
            char *end;
            unsigned long id=strtoul(v,&end,10);
            if (end==v+len && id<=0x7fffffffUL) item.network_id=(unsigned)id+1;
        }
    }
    if (*item.ssid) merge(list,&item,saved,0);
}

/* A fresh status can supersede the scan's earlier [CURRENT] marker. */
static void match_current(kl_wifi_list *scan, const char *ssid, unsigned network_id) {
    if (!scan) return;
    for (int i=0;i<scan->count;i++) {
        if (!strcmp(scan->items[i].ssid,ssid)) {
            scan->current_row=i+1;
            return;
        }
        if (network_id && scan->items[i].network_id==network_id)
            scan->current_row=i+1;
    }
}

int kl_wifi_current(char *ssid, kl_wifi_list *scan, kl_core_wifi_cancel_fn stop, void *ctx) {
    char buf[4096];
    *ssid=0;
    if (!hash_read("currentEssid",buf,sizeof(buf),stop,ctx)) {
        kl_wifi_list current={0};
        parse_hash(buf,&current,0);
        if (current.count) {
            const kl_wifi_entry *active=&current.items[0];
            strcpy(ssid,active->ssid);
            match_current(scan,ssid,active->network_id);
            return 0;
        }
    }
    if (!wpa_read("status",buf,sizeof(buf),stop,ctx)) {
        char *cursor=buf;
        for (char *line; (line=strsep(&cursor,"\n"));)
            if (!strncmp(line,"ssid=",5) && !decode(line+5,strlen(line+5),ssid,KL_SSID_SIZE) &&
                valid_ssid(ssid)) {
                match_current(scan,ssid,0);
                return 0;
            }
    }
    if (scan && scan->current_row && !stop(ctx)) {
        strcpy(ssid,scan->items[scan->current_row-1].ssid);
        return 0;
    }
    *ssid=0;
    return -1;
}

static int pause_job(int ms, kl_core_wifi_cancel_fn stop, void *ctx) {
    while (ms>0 && !stop(ctx)) {
        nanosleep(&(struct timespec){.tv_nsec=50000000},NULL);
        ms-=50;
    }
    return stop(ctx);
}

const char *kl_wifi_scan(kl_wifi_list *list, kl_core_wifi_cancel_fn stop, void *ctx) {
    char *buf=malloc(MAX_REPLY);
    if (!buf) return "可用内存不足";
    *list=(kl_wifi_list){0};
    int requested=!kl_core_lipc_service_set_string(KL_CORE_LIPC_WIFID,"scan","");
    int finished=0, nearby=0;
    long long until=now_ms()+8500;
    for (int n=0;requested && n<24 && now_ms()<until && !pause_job(350,stop,ctx);++n) {
        char state[32];
        if (kl_core_lipc_service_get_string(KL_CORE_LIPC_WIFID,"scanState",state,sizeof(state))) break;
        if (!strcmp(state,"idle")) { finished=1; break; }
    }
    if (!stop(ctx)) {
        if (!wpa_read("scan_results",buf,MAX_REPLY,stop,ctx)) parse_wpa(buf,list,0);
        if (!list->count && !hash_read("scanList",buf,MAX_REPLY,stop,ctx)) parse_hash(buf,list,0);
        nearby=list->count;
        if (nearby) {
            if (!wpa_read("list_networks",buf,MAX_REPLY,stop,ctx) && strstr(buf,"network id"))
                parse_wpa(buf,list,1);
            else if (!hash_read("profileData",buf,MAX_REPLY,stop,ctx)) parse_hash(buf,list,1);
        }
    }
    kl_wifi_clear(buf,MAX_REPLY);
    free(buf);
    printf("library wifi scan requested=%d complete=%d nearby=%d total=%d\n",
           requested,finished,nearby,list->count);
    if (!finished) return list->count ? "扫描未确认，显示已有列表" : "未获取到网络，请刷新";
    return list->count ? NULL : "未发现网络，请刷新";
}

static int quote(char *dest, const char *text) {
    int n=0;
    for (;*text;++text) {
        if (*text=='"' || *text=='\\') dest[n++]='\\';
        dest[n++]=*text;
    }
    dest[n]=0;
    return n;
}

static int profile(const kl_wifi_entry *entry, const char *password, kl_core_wifi_cancel_fn stop, void *ctx) {
    char name[KL_SSID_SIZE*2], key[130], request[384], reply[1024];
    if (strlen(password)>64) return -1;
    for (const unsigned char *p=(const unsigned char *)password; *p; ++p)
        if (*p<32 || *p>126) return -1;
    quote(name,entry->ssid);
    quote(key,password);
    if (*password)
        snprintf(request,sizeof(request),"{essid=\"%s\", secured=\"yes\", psk=\"%s\", store_nw_user_pref=(0)}\n",name,key);
    else snprintf(request,sizeof(request),"{essid=\"%s\", secured=\"no\"}\n",name);
    const char *args[]={KL_HASH_TOOL,WIFID,"createProfile",NULL};
    int rc=run(args,request,reply,sizeof(reply),stop,ctx);
    if (!rc && (strcasestr(reply,"error") || strcasestr(reply,"failed"))) rc=-1;
    kl_wifi_clear(key,sizeof(key)); kl_wifi_clear(request,sizeof(request)); kl_wifi_clear(reply,sizeof(reply));
    return rc;
}

const char *kl_wifi_join(const kl_wifi_entry *entry, const char *password, int create,
                         kl_core_wifi_cancel_fn stop, void *ctx) {
    if (!valid_ssid(entry->ssid) || stop(ctx)) return "无法连接此网络";
    if (create && profile(entry,password,stop,ctx)) return "系统未接受网络配置";
    char target[KL_SSID_SIZE+5];
    snprintf(target,sizeof(target),"wifi:%s",entry->ssid);
    if (stop(ctx)) return NULL;
    int sent=!kl_core_lipc_service_set_string(KL_CORE_LIPC_CONNECTION_MANAGER,"ensureConnection",target);
    long long until=now_ms()+12000;
    for (int n=0;n<24 && now_ms()<until && !pause_job(500,stop,ctx);++n) {
        char ssid[KL_SSID_SIZE], state[32];
        if (!kl_core_lipc_service_get_string(KL_CORE_LIPC_WIFID,"cmState",state,sizeof(state)) &&
            (!strcmp(state,"CONNECTED") || !strcmp(state,"CONNECTED_LOCAL")) &&
            !kl_wifi_current(ssid,NULL,stop,ctx) && !strcmp(ssid,entry->ssid)) return NULL;
    }
    return sent ? "未连上，请检查密码或信号" : "系统未确认连接请求";
}
