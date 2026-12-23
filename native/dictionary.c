#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "dictionary.h"
#include "book.h"
#include "protocol/json_util.h"
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include "reader_script.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static size_t encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | cp >> 12);
        out[1] = (char)(0x80 | ((cp >> 6) & 63));
        out[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | cp >> 18);
    out[1] = (char)(0x80 | ((cp >> 12) & 63));
    out[2] = (char)(0x80 | ((cp >> 6) & 63));
    out[3] = (char)(0x80 | (cp & 63));
    return 4;
}

static size_t lookup(const char *data, size_t bytes, const char *key, size_t key_length, char out[4096]) {
    size_t low = 0, high = bytes;
    while (low < high) {
        size_t start = low + (high - low) / 2;
        while (start > low && data[start - 1] != '\n') start--;
        const char *newline = memchr(data + start, '\n', high - start);
        size_t end = newline ? (size_t)(newline - data) : high;
        const char *tab = memchr(data + start, '\t', end - start);
        if (!tab) return 0;
        size_t width = (size_t)(tab - data) - start;
        int order = memcmp(key, data + start, width < key_length ? width : key_length);
        if (!order && width != key_length) order = key_length < width ? -1 : 1;
        if (order < 0) high = start;
        else if (order > 0) low = end < bytes ? end + 1 : end;
        else {
            size_t result = end - ((size_t)(tab - data) + 1);
            if (result >= 4096) result = 4095;
            memcpy(out, tab + 1, result);
            out[result] = 0;
            return result;
        }
    }
    return 0;
}

// KLD1 is written by engine/dictionaries.rs. Do not assume aligned index entries.
static uint32_t read32(const unsigned char *p) {
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static uint64_t hash_at(const unsigned char *table, size_t i) {
    const unsigned char *p = table + i*16;
    return read32(p) | ((uint64_t)read32(p+4)<<32);
}

static int indexed(const unsigned char *data, size_t bytes, const char *key, char out[4096]) {
    if (bytes < 12 || memcmp(data,"KLD1",4)) return 0;
    size_t start = read32(data+4), count = read32(data+8);
    if (start < 12 || start > bytes || count > 500000 || count*16 != bytes-start) return 0;
    const unsigned char *table = data + start;
    size_t n = strlen(key), low = 0, high = count;
    uint64_t hash = kl_core_reader_text_hash(key,n);
    while (low < high) {
        size_t mid = low+(high-low)/2;
        if (hash_at(table,mid) < hash) low = mid+1;
        else high = mid;
    }
    size_t used = 0;
    for (size_t i=low; i<count && hash_at(table,i)==hash; ++i) {
        size_t at = read32(table+i*16+8), len = read32(table+i*16+12);
        if (at < 12 || at >= start || len > start-at || len <= n+1 ||
            memcmp(data+at,key,n) || data[at+n]!='\t') continue;
        size_t size = len-n-1;
        if (used+1+size > 3801) break;
        const char *text = (const char *)data+at+n+1;
        size_t pos = 0;
        uint32_t cp;
        while (pos < size && !kl_core_utf8_next(text,size,&pos,&cp) && cp) {}
        if (pos != size || memchr(text,0,size)) continue;
        if (used) out[used++]='\n';
        memcpy(out+used,text,size);
        used+=size;
    }
    out[used]=0;
    return used>0;
}

typedef struct {
    const char *state;
    kl_word *word;
    char original[81], simple[81];
    size_t lengths[80], simplified[80], count, best;
    int available;
} query;

static void search_file(query *q, const char *path, const char *title) {
    if (!path || q->best == q->count) return;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    struct stat st;
    int ok = !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 530*1024*1024;
    const void *data = ok ? mmap(NULL,(size_t)st.st_size,PROT_READ,MAP_PRIVATE,fd,0) : MAP_FAILED;
    close(fd);
    if (data == MAP_FAILED) return;
    q->available = 1;
    char key[81], meaning[4096];
    for (size_t i=q->count; i>q->best; --i) {
        size_t n = q->lengths[i-1], simple = q->simplified[i-1];
        memcpy(key,q->original,n);
        key[n]=0;
        if (!title || !indexed(data,st.st_size,key,meaning)) {
            if (title && simple == n && !memcmp(q->original,q->simple,n)) continue;
            memcpy(key,q->simple,simple);
            key[simple]=0;
            if (title ? !indexed(data,st.st_size,key,meaning) : !lookup(data,st.st_size,key,simple,meaning)) continue;
        }
        q->best=i;
        strcpy(q->word->term,key);
        size_t length=strlen(meaning);
        if (length>3800) {
            length=3800;
            while (length && ((unsigned char)meaning[length]&192)==128) length--;
        }
        snprintf(q->word->meaning,sizeof(q->word->meaning),"%.*s\n\n%s",(int)length,meaning,
                 title ? title : "CC-CEDICT · 中英词条");
        break;
    }
    munmap((void *)data,(size_t)st.st_size);
}

static int search_installed(const char *json,size_t size,void *context) {
    query *q = context;
    char path[1024], name[121], file[33];
    int enabled;
    if (q->best == q->count || kl_core_json_bool(json,size,"enabled",&enabled) || !enabled ||
        kl_core_json_str(json,size,"name",name,sizeof(name)) || kl_core_json_str(json,size,"file",file,sizeof(file)) ||
        strlen(file)!=32 || strspn(file,"0123456789abcdef")!=32) return 0;
    int n = snprintf(path,sizeof(path),"%s/dictionaries/%s",q->state,file);
    if (n>0 && (size_t)n<sizeof(path)) search_file(q,path,name);
    return 0;
}

static void example(const kl_core_reader *r, size_t start, size_t end, char out[481]) {
    size_t begin=start, last=end;
    while (begin && start-begin<78 && r->text[begin-1]!='\n') begin--;
    while (begin<start && ((unsigned char)r->text[begin]&192)==128) begin++;
    while (last<r->length && last-end<192 && r->text[last]!='\n') last++;
    while (last>begin && last<r->length && ((unsigned char)r->text[last]&192)==128) last--;
    if (last>begin && last-begin<481) { memcpy(out,r->text+begin,last-begin); out[last-begin]=0; }
}

static int word_path(const char *state,const char *term,int mastered,char path[1024]) {
    if (!state || !*term || strlen(term)>80) return -1;
    int n = snprintf(path,1024,"%s/vocabulary/",state);
    if (n<=0 || n>850) return -1;
    const char *hex="0123456789abcdef";
    for (const unsigned char *p=(const unsigned char *)term; *p; ++p) {
        path[n++]=hex[*p>>4];
        path[n++]=hex[*p&15];
    }
    strcpy(path+n,mastered ? ".done" : ".json");
    return 0;
}

int kl_word_read(const char *state,const kl_word_row *row,kl_word *word) {
    char path[1024];
    if (word_path(state,row->term,row->mastered,path)) return -1;
    size_t size;
    char *json = kl_read_text(path,32768,&size);
    if (!json) return -1;
    long hits=0;
    kl_word item={.mastered=row->mastered,.saved=1};
    int bad = kl_core_json_str(json,size,"term",item.term,sizeof(item.term)) || strcmp(item.term,row->term) ||
        kl_core_json_str(json,size,"meaning",item.meaning,sizeof(item.meaning)) || !item.meaning[0] ||
        kl_core_json_str(json,size,"book",item.book,sizeof(item.book)) ||
        kl_core_json_str(json,size,"example",item.example,sizeof(item.example)) ||
        kl_core_json_int(json,size,"hits",&hits) || hits<1 || hits>100000000;
    free(json);
    if (bad) return -1;
    item.hits=(int)hits;
    *word=item;
    return 0;
}

int kl_word_store(const char *state, kl_word *word) {
    char path[1024], dir[1024];
    if (word_path(state,word->term,word->mastered,path) || !*word->meaning) return -1;
    snprintf(dir,sizeof(dir),"%s/vocabulary",state);
    if (mkdir(dir,0700) && errno!=EEXIST) return -1;
    struct stat st;
    if (lstat(dir,&st) || !S_ISDIR(st.st_mode)) return -1;
    char term[490], meaning[24580], book[1540], context[2890];
    if (kl_core_json_quote(word->term,term,sizeof(term))<0 ||
        kl_core_json_quote(word->meaning,meaning,sizeof(meaning))<0 ||
        kl_core_json_quote(word->book,book,sizeof(book))<0 ||
        kl_core_json_quote(word->example,context,sizeof(context))<0) return -1;
    char *json=malloc(32768);
    if (!json) return -1;
    int hits=word->hits<100000000 ? word->hits+1 : word->hits;
    int n = snprintf(json,32768,"{\"term\":%s,\"meaning\":%s,\"book\":%s,\"example\":%s,\"hits\":%d}\n",
                     term,meaning,book,context,hits);
    int failed = n<0 || n>=32768 || kl_storage_replace_text(path,json);
    free(json);
    if (failed) return -1;
    word->saved=1;
    word->hits=hits;
    return 0;
}

int kl_word_remove(const char *state, kl_word *word) {
    char path[1024];
    if (word_path(state,word->term,word->mastered,path) || unlink(path)) return -1;
    word->saved=word->mastered=word->hits=0;
    return 0;
}

int kl_word_master(const char *state, kl_word *word) {
    char old[1024], dest[1024];
    if (word_path(state,word->term,word->mastered,old) || word_path(state,word->term,!word->mastered,dest) ||
        !access(dest,F_OK) || rename(old,dest)) return -1;
    word->mastered=!word->mastered;
    return 0;
}

static int by_recent(const void *a,const void *b) {
    const kl_word_row *x=a,*y=b;
    if (x->mastered!=y->mastered) return x->mastered-y->mastered;
    if (x->changed!=y->changed) return x->changed>y->changed ? -1 : 1;
    return strcmp(x->term,y->term);
}

// Filenames encode the exact UTF-8 term, so opening the list never has to
// parse every stored definition. Review opens only the selected card.
int kl_words_list(const char *state, kl_word_row **list, size_t *count) {
    free(*list);
    *list=NULL;
    *count=0;
    char path[1024];
    int n=snprintf(path,sizeof(path),"%s/vocabulary",state);
    if (n<=0 || (size_t)n>=sizeof(path)) return -1;
    DIR *dir=opendir(path);
    if (!dir) return errno==ENOENT ? 0 : -1;
    size_t capacity=0;
    struct dirent *entry;
    int failed=0;
    while ((entry=readdir(dir))) {
        const char *name=entry->d_name;
        size_t bytes=strspn(name,"0123456789abcdef");
        if (!bytes || bytes>160 || (bytes&1) || (strcmp(name+bytes,".done") && strcmp(name+bytes,".json"))) continue;
        struct stat st;
        if (fstatat(dirfd(dir),name,&st,AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
        kl_word_row row={.changed=st.st_mtime,.mastered=name[bytes+1]=='d'};
        const char *digits="0123456789abcdef";
        for (size_t i=0;i<bytes;i+=2)
            row.term[i/2]=(char)((strchr(digits,name[i])-digits)*16+(strchr(digits,name[i+1])-digits));
        size_t at=0;
        uint32_t cp;
        int invalid=0;
        while (at<bytes/2 && !invalid) invalid=kl_core_utf8_next(row.term,bytes/2,&at,&cp) || cp<' ';
        if (invalid) continue;
        if (*count==capacity) {
            capacity=capacity ? capacity*2 : 64;
            kl_word_row *rows=realloc(*list,capacity*sizeof(row));
            if (!rows) { failed=1; break; }
            *list=rows;
        }
        (*list)[(*count)++]=row;
    }
    closedir(dir);
    if (*count) qsort(*list,*count,sizeof(kl_word_row),by_recent);
    return failed ? -1 : 0;
}

int kl_dictionary_lookup(const char *path,const char *state,const kl_core_reader *reader,
                         const kl_core_selection *selection,const char *book,kl_word *word) {
    *word=(kl_word){0};
    size_t start=selection->start, at=start, end=selection->end;
    if (start>=end || end>reader->length || end-start>80 || reader->page>=reader->layout.page_count) return 0;
    uint32_t first;
    size_t one=start;
    int extend=!kl_core_utf8_next(reader->text,end,&one,&first) && one==end && first>=0x3400 && first<=0x3134a;
    size_t limit=extend ? reader->layout.pages[reader->page].next : end;
    if (limit>reader->length) limit=reader->length;
    query q={.state=state,.word=word};
    size_t raw=0, simple=0;
    while (at<limit && q.count<80) {
        uint32_t cp;
        if (kl_core_utf8_next(reader->text,limit,&at,&cp) || cp<' ' ||
            (extend && (cp<0x3400 || cp>0x3134a))) break;
        if (cp>='A' && cp<='Z') cp+='a'-'A';
        char a[4],b[4];
        size_t len=encode(cp,a), slen=encode(kl_simplify_codepoint(cp),b);
        if (raw+len>80 || simple+slen>80) break;
        memcpy(q.original+raw,a,len); raw+=len;
        memcpy(q.simple+simple,b,slen); simple+=slen;
        if (extend || at==end) {
            q.lengths[q.count]=raw;
            q.simplified[q.count++]=simple;
        }
    }
    if (!q.count) return 0;
    if (state) {
        char index[1024];
        int n=snprintf(index,sizeof(index),"%s/dictionaries/index.json",state);
        size_t size=0;
        char *json=n>0 && (size_t)n<sizeof(index) ? kl_read_text(index,65536,&size) : NULL;
        if (json) {
            (void)kl_core_json_bool(json,size,"manual",&word->manual);
            kl_core_json_array_view(json,size,"installed",search_installed,&q);
            free(json);
        }
    }
    search_file(&q,path,NULL);
    if (!q.best) return q.available ? 0 : -1;
    if (book) {
        size_t n=strlen(book);
        if (n>=sizeof(word->book)) {
            n=sizeof(word->book)-1;
            while (n && ((unsigned char)book[n]&192)==128) n--;
        }
        memcpy(word->book,book,n);
    }
    example(reader,start,start+q.lengths[q.best-1],word->example);
    if (state) {
        kl_word_row row={0};
        strcpy(row.term,word->term);
        kl_word old;
        char saved[1024];
        for (int i=0;i<2;i++) {
            row.mastered=i;
            if (word_path(state,row.term,i,saved) || access(saved,F_OK)) continue;
            if (kl_word_read(state,&row,&old)) return 1;
            word->hits=old.hits;
            word->saved=1;
            word->mastered=i;
            break;
        }
        if (!word->manual) (void)kl_word_store(state,word);
    }
    return 1;
}
