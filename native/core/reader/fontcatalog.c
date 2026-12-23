#include "fontcatalog.h"
#include "font.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *const names[KL_CORE_FONT_REFERENCE_CHOICES]={
    "系统字体","仓耳今楷04","仓耳今楷05","思源宋体","京华老宋体","方正兰亭黑","仓耳玄三04",
    "仓耳玄三05","思源黑体","寒蝉活宋体","方正兰亭圆","仓耳云黑04","仓耳云黑05","寒蝉正楷体",
    "汉仪空山楷","方正宋三","仓耳明楷04","仓耳明楷05","汇文正楷","霞鹜文楷","方正悠宋","仓耳兰楷",
    "仓耳玉楷","AI楷","方正盛世楷书","方正聚珍新仿","仓耳状元楷","仓耳华新","方正欧蝶正楷"
};
/* Only filenames identifying the actual face are accepted. Unknown fonts are
   shown under their own filenames; an unavailable reference never gets a substitute. */
static const char *const aliases[KL_CORE_FONT_REFERENCE_CHOICES][9]={
    {NULL},
    {"TsangerJinKai04-W04.ttf","CangErJinKai04-W04.ttf","仓耳今楷04.ttf",NULL},
    {"TsangerJinKai05-W05.ttf","CangErJinKai05-W05.ttf","仓耳今楷05.ttf",NULL},
    {"SourceHanSerif-Regular.ttf","SourceHanSerifSC-Regular.otf","SourceHanSerifCN-Regular.otf","SourceHanSerif-Regular.otf","思源宋体.ttf",NULL},
    {"KingHwa_OldSong.ttf","KingHwaOldSong.ttf","京华老宋体.ttf",NULL},
    {"FZLTHProGBK_DB.TTF","FZLanTingHei-R-GBK.ttf","FZLTHJW.TTF","方正兰亭黑.ttf",NULL},
    {"TsangerXuanSan04-W04.ttf","CangErXuanSan04-W04.ttf","仓耳玄三04.ttf",NULL},
    {"TsangerXuanSan05-W05.ttf","CangErXuanSan05-W05.ttf","仓耳玄三05.ttf",NULL},
    {"SourceHanSans-Light.ttf","SourceHanSansSC-Light.otf","SourceHanSansCN-Light.otf","SourceHanSans-Light.otf","SourceHanSans-Regular.ttf","SourceHanSansSC-Regular.otf","思源黑体.ttf","source_han_sans_cn_regular.otf",NULL},
    {"ChillHuoSong.ttf","ChillHuoSong-Regular.ttf","寒蝉活宋体.ttf",NULL},
    {"FZLTYProGBK_R.TTF","FZLanTingYuan-R-GBK.ttf","FZLTYJW.TTF","方正兰亭圆.ttf",NULL},
    {"TsangerYunHei04-W04.ttf","CangErYunHei04-W04.ttf","仓耳云黑04.ttf",NULL},
    {"TsangerYunHei05-W05.ttf","CangErYunHei05-W05.ttf","仓耳云黑05.ttf",NULL},
    {"ChillKai.ttf","ChillKai-Regular.ttf","ChillKai-RE.ttf","寒蝉正楷体.ttf",NULL},
    {"汉仪空山楷.ttf",NULL},
    {"方正宋三.ttf",NULL},
    {"仓耳明楷04.ttf",NULL},
    {"仓耳明楷05.ttf",NULL},
    {"汇文正楷.ttf",NULL},
    {"LXGWWenKai-Regular.ttf","LXGWWenKaiLite-Regular.ttf","LXGWWenKaiScreen.ttf","霞鹜文楷.ttf",NULL},
    {"方正悠宋.ttf","FZYouSK_509R.TTF",NULL},
    {"仓耳兰楷.ttf",NULL},
    {"仓耳玉楷.ttf",NULL},
    {"AI楷.ttf",NULL},
    {"方正盛世楷书.ttf",NULL},
    {"方正聚珍新仿.ttf",NULL},
    {"仓耳状元楷.ttf",NULL},
    {"仓耳华新.ttf",NULL},
    {"方正欧蝶正楷.ttf",NULL}
};
static int safe_path(const char *s) {
    if(!s||!s[0])return 0;
    size_t n=strlen(s);if(n>=sizeof(((kl_core_font_choice *)0)->path))return 0;
    for(size_t i=0;i<n;i++)if((unsigned char)s[i]<32||(unsigned char)s[i]==127)return 0;
    return 1;
}
static int regular(const char *path) {
    struct stat st;return safe_path(path)&&!lstat(path,&st)&&S_ISREG(st.st_mode);
}
const char *kl_core_font_catalog_preferred(const char *shared,const char *legacy) {
    return regular(shared)?shared:legacy;
}
static int reading_font(const char *path) {
    if(!safe_path(path))return 0;
    kl_core_font *body=kl_core_font_open(path,42),*chrome=kl_core_font_open(path,24);
    int valid=body&&chrome;kl_core_font_close(body);kl_core_font_close(chrome);return valid;
}
const char *kl_core_font_catalog_reading_font(const kl_core_font_catalog *c,const char *preferred,const char *menu) {
    if(reading_font(preferred))return preferred;
    if(menu&&(!preferred||strcmp(preferred,menu))&&reading_font(menu))return menu;
    if(c)for(size_t i=0;i<c->count&&i<KL_CORE_FONT_CHOICES;i++){
        const kl_core_font_choice *item=&c->items[i];
        if(item->available&&(!preferred||strcmp(preferred,item->path))&&
           (!menu||strcmp(menu,item->path))&&reading_font(item->path))return item->path;
    }
    return NULL;
}
static int extension(const char *name) {
    if(name[0]=='.')return 0;
    const char *dot=strrchr(name,'.');return dot&&(!strcasecmp(dot,".ttf")||!strcasecmp(dot,".otf")||!strcasecmp(dot,".ttc"));
}
static int valid_menu_font(const char *path) {
    if(!regular(path))return 0;
    kl_core_font *font=kl_core_font_open_plain(path,32);
    int valid=font&&kl_core_font_has_primary(font,0x4e2d);
    kl_core_font_close(font);
    return valid;
}
const char *kl_core_font_catalog_menu(const char *shared,const char *preferred,char path[512]) {
    if(valid_menu_font(preferred))return preferred;
    DIR *dir=shared?opendir(shared):NULL;
    if(!dir)return NULL;
    int best=0;
    struct dirent *entry;
    while((entry=readdir(dir))){
        const char *file=entry->d_name;
        if(!extension(file))continue;
        char key[512],full[512];
        size_t n=0;
        for(const unsigned char *p=(const unsigned char *)file;*p&&n+1<sizeof(key);++p)
            if(*p!='-'&&*p!='_'&&*p!=' ')key[n++]=(char)tolower(*p);
        key[n]=0;
        if(strncmp(key,"alibabapuhuiti",14)&&strncmp(key,"puhuiti",7)&&
           !strstr(key,"阿里巴巴普惠体"))continue;
        int rank=strstr(key,"regular")||strstr(key,"常规")?3:strstr(key,"medium")?2:1;
        int len=snprintf(full,sizeof(full),"%s/%s",shared,file);
        if(len<=0||(size_t)len>=sizeof(full)||rank<best||(rank==best&&strcmp(full,path)>=0))continue;
        if(valid_menu_font(full)){strcpy(path,full);best=rank;}
    }
    closedir(dir);
    return best?path:NULL;
}
static void display_name(char *out,size_t size,const char *file) {
    const char *name=file;
    if(!strcasecmp(file,"LXGWWenKai-Regular.ttf")||!strcasecmp(file,"LXGWWenKaiLite-Regular.ttf")||
       !strcasecmp(file,"LXGWWenKaiScreen.ttf"))name="霞鹜文楷";
    else if(!strcasecmp(file,"LXGWWenKaiMono-Regular.ttf"))name="霞鹜文楷等宽";
    size_t n=strlen(name);if(n>=size){n=size-1;while(n&&((unsigned char)name[n]&0xc0)==0x80)n--;}
    memcpy(out,name,n);out[n]=0;
}
static const char *base(const char *path) {const char *slash=strrchr(path,'/');return slash?slash+1:path;}
static int find_path(const kl_core_font_catalog *c,const char *path) {
    for(size_t i=0;i<c->count;i++)if(c->items[i].available&&!strcmp(c->items[i].path,path))return (int)i;
    return -1;
}
static int reference_index(const char *file,unsigned *rank) {
    const char *dot=strrchr(file,'.');if(!dot)return -1;size_t stem=(size_t)(dot-file);
    for(unsigned i=1;i<KL_CORE_FONT_REFERENCE_CHOICES;i++)for(unsigned j=0;aliases[i][j];j++) {
        const char *alias_dot=strrchr(aliases[i][j],'.');
        if(alias_dot&&(size_t)(alias_dot-aliases[i][j])==stem&&!strncasecmp(file,aliases[i][j],stem)) {*rank=j;return (int)i;}
    }
    return -1;
}
static void set_path(kl_core_font_choice *item,const char *path) {
    memcpy(item->path,path,strlen(path)+1);item->available=1;
}
/* Keep the lexicographically first local fonts without allocating in proportion
   to the size of an arbitrary directory. */
static void add_local(kl_core_font_catalog *c,const char *path) {
    if(find_path(c,path)>=0)return;
    size_t at=KL_CORE_FONT_REFERENCE_CHOICES;
    const char *file=base(path);
    while(at<c->count&&strcmp(base(c->items[at].path),file)<0)at++;
    if(at>=KL_CORE_FONT_CHOICES)return;
    size_t end=c->count<KL_CORE_FONT_CHOICES?c->count++:KL_CORE_FONT_CHOICES-1;
    for(size_t i=end;i>at;i--)c->items[i]=c->items[i-1];
    kl_core_font_choice *item=&c->items[at];memset(item,0,sizeof(*item));
    display_name(item->name,sizeof(item->name),file);set_path(item,path);item->icon=KL_CORE_FONT_REFERENCE_CHOICES;
}
static int scan(kl_core_font_catalog *c,const char *directory) {
    DIR *dir=NULL;
    if(directory&&directory[0]) {
        struct stat st;
        if(lstat(directory,&st)) {if(errno!=ENOENT)return -1;}
        else {if(!S_ISDIR(st.st_mode))return -1;dir=opendir(directory);if(!dir)return -1;}
    }
    if(dir) {
        unsigned ranks[KL_CORE_FONT_REFERENCE_CHOICES];for(unsigned i=0;i<KL_CORE_FONT_REFERENCE_CHOICES;i++)ranks[i]=~0u;
        struct dirent *entry;
        for(;;) {
            errno=0;entry=readdir(dir);if(!entry){if(errno){closedir(dir);return -1;}break;}
            const char *file=entry->d_name;if(!extension(file))continue;
            char path[512];int n=snprintf(path,sizeof(path),"%s%s%s",directory,directory[strlen(directory)-1]=='/'?"":"/",file);
            if(n<0||(size_t)n>=sizeof(path)||!regular(path))continue;
            unsigned rank=0;int index=reference_index(file,&rank);
            if(index>=0) {
                int existing=find_path(c,path);if(existing>=0&&existing!=index)continue;
                kl_core_font_choice *item=&c->items[index];
                if(rank<ranks[index]||(rank==ranks[index]&&strcmp(path,item->path)<0)){set_path(item,path);ranks[index]=rank;}
            }
        }
        /* The second pass excludes paths selected for fixed reference slots. */
        rewinddir(dir);
        for(;;) {
            errno=0;entry=readdir(dir);if(!entry){if(errno){closedir(dir);return -1;}break;}
            const char *file=entry->d_name;if(!extension(file))continue;
            char path[512];int n=snprintf(path,sizeof(path),"%s%s%s",directory,directory[strlen(directory)-1]=='/'?"":"/",file);
            if(n<0||(size_t)n>=sizeof(path)||!regular(path))continue;
            /* Every other actual file, including extra weights, stays available
               under More even if another face filled its reference slot. */
            add_local(c,path);
        }
        closedir(dir);
    }
    return 0;
}
int kl_core_font_catalog_load_shared(kl_core_font_catalog *out,const char *directory,const char *shared,const char *default_font) {
    if(!out||(directory&&directory[0]&&!safe_path(directory))||(shared&&shared[0]&&!safe_path(shared))||
       (default_font&&default_font[0]&&!safe_path(default_font)))return -1;
    if(default_font&&base(default_font)[0]=='.')default_font=NULL;
    kl_core_font_catalog c={0};c.count=KL_CORE_FONT_REFERENCE_CHOICES;
    for(size_t i=0;i<c.count;i++){snprintf(c.items[i].name,sizeof(c.items[i].name),"%s",names[i]);c.items[i].icon=(unsigned)i;}
#ifdef KL_DEVICE
    const char *system="/usr/java/lib/fonts/STSongMedium.ttf";
    if(regular(system))set_path(&c.items[0],system);
    else
#endif
    if(regular(default_font))set_path(&c.items[0],default_font);
    if(scan(&c,directory))return -1;
    if(shared&&shared[0]&&(!directory||strcmp(directory,shared))) {
        /* Prefer user files with the same basename, including unknown faces. */
        kl_core_font_catalog user={0};user.count=KL_CORE_FONT_REFERENCE_CHOICES;
        for(size_t i=0;i<user.count;i++){user.items[i].icon=(unsigned)i;snprintf(user.items[i].name,sizeof(user.items[i].name),"%s",names[i]);}
        if(scan(&user,shared))return -1;
        for(size_t i=1;i<user.count;i++)if(user.items[i].available) {
            const kl_core_font_choice *item=&user.items[i];
            for(size_t j=KL_CORE_FONT_REFERENCE_CHOICES;j<c.count;) {
                if(!strcmp(base(c.items[j].path),base(item->path))){memmove(&c.items[j],&c.items[j+1],(c.count-j-1)*sizeof(c.items[0]));c.count--;}
                else j++;
            }
            if(i<KL_CORE_FONT_REFERENCE_CHOICES)c.items[i]=*item;
            else add_local(&c,item->path);
        }
    }
    if(regular(default_font)&&find_path(&c,default_font)<0) {
        unsigned rank=0;int index=reference_index(base(default_font),&rank);
        if(index>=0&&!c.items[index].available)set_path(&c.items[index],default_font);
        else if(index<0)add_local(&c,default_font);
    }
    *out=c;return 0;
}
int kl_core_font_catalog_load(kl_core_font_catalog *out,const char *directory,const char *default_font) {
    return kl_core_font_catalog_load_shared(out,directory,NULL,default_font);
}
const char *kl_core_font_catalog_name(const kl_core_font_catalog *c,const char *path) {
    if(!path||!path[0])return "系统字体";
    if(c)for(size_t i=0;i<c->count&&i<KL_CORE_FONT_CHOICES;i++)
        if(c->items[i].available&&!strcmp(c->items[i].path,path))return c->items[i].name;
    return base(path);
}

unsigned kl_core_font_catalog_group(const kl_core_font_choice *choice) {
    static const unsigned groups[KL_CORE_FONT_REFERENCE_CHOICES]={
        0,1,1,3,3,2,1,1,3,3,2,1,1,3,3,2,1,1,3,3,2,1,1,3,2,2,1,1,2
    };
    if(!choice)return 3;
    for(unsigned i=0;i<KL_CORE_FONT_REFERENCE_CHOICES;i++)if(!strcmp(choice->name,names[i]))return groups[i];
    return choice->icon<KL_CORE_FONT_REFERENCE_CHOICES?groups[choice->icon]:3;
}
