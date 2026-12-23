// Bounded JSON scanner. Each call owns its cursor; callbacks may parse again.
#include "json_util.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <math.h>

typedef struct { const char *s; size_t len; } json_view;
/* Scalar UTF-8 only: reject overlong forms, surrogates, truncation and values
   beyond U+10FFFF. This also validates strings skipped during lookup. */
static size_t utf8_span(const unsigned char *s,size_t len) {
    if(!len)return 0;
    unsigned c=s[0],count=c>=0xc2&&c<=0xdf?2:c>=0xe0&&c<=0xef?3:c>=0xf0&&c<=0xf4?4:0;
    if(!count||count>len)return 0;
    unsigned cp=c&((1u<<(7-count))-1);
    for(unsigned i=1;i<count;i++){if((s[i]&0xc0)!=0x80)return 0;cp=(cp<<6)|(s[i]&0x3f);}
    unsigned minimum=count==2?0x80:count==3?0x800:0x10000;
    return cp<minimum||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff)?0:count;
}
static void space(json_view j, size_t *p) {
    while (*p < j.len && (j.s[*p]==' ' || j.s[*p]=='\t' || j.s[*p]=='\r' || j.s[*p]=='\n')) ++*p;
}
static int hex4(json_view j, size_t *p, unsigned *out) {
    unsigned v=0;
    for (int i=0;i<4;i++) {
        if (*p>=j.len) return -1;
        unsigned char c=(unsigned char)j.s[(*p)++];
        unsigned n;
        if (c>='0' && c<='9') n=c-'0';
        else if(c>='a' && c<='f') n=c-'a'+10;
        else if(c>='A' && c<='F') n=c-'A'+10;
        else return -1;
        v=(v<<4)|n;
    }
    *out=v; return 0;
}
static int put(char *out, size_t cap, size_t *n, unsigned char c) {
    if (out) {
        if (*n+1>=cap || !c) return -1;
        out[*n]=(char)c;
    }
    ++*n; return 0;
}
static int string(json_view j, size_t *p, char *out, size_t cap) {
    if (*p>=j.len || j.s[(*p)++]!='"') return -1;
    size_t n=0;
    while (*p<j.len) {
        unsigned char c=(unsigned char)j.s[(*p)++];
        if(c=='"') { if(out) out[n]=0; return 0; }
        if(c<0x20) return -1;
        if(c>=0x80){
            size_t start=*p-1,count=utf8_span((const unsigned char *)j.s+start,j.len-start);
            if(!count)return -1;
            for(size_t i=0;i<count;i++)if(put(out,cap,&n,(unsigned char)j.s[start+i]))return -1;
            *p=start+count;continue;
        }
        if(c=='\\') {
            if(*p>=j.len) return -1;
            c=(unsigned char)j.s[(*p)++];
            switch(c) {
                case '"': case '\\': case '/': break;
                case 'b': c='\b'; break; case 'f': c='\f'; break;
                case 'n': c='\n'; break; case 'r': c='\r'; break; case 't': c='\t'; break;
                case 'u': {
                    unsigned cp;
                    if(hex4(j,p,&cp)) return -1;
                    if(cp>=0xd800 && cp<=0xdbff) {
                        unsigned low;
                        if(*p+2>j.len || j.s[*p]!='\\' || j.s[*p+1]!='u') return -1;
                        *p+=2;
                        if(hex4(j,p,&low) || low<0xdc00 || low>0xdfff) return -1;
                        cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
                    } else if(cp>=0xdc00 && cp<=0xdfff) return -1;
                    unsigned char bytes[4]; int count;
                    if(cp<0x80) { bytes[0]=(unsigned char)cp; count=1; }
                    else if(cp<0x800) { bytes[0]=(unsigned char)(0xc0|(cp>>6)); bytes[1]=(unsigned char)(0x80|(cp&63)); count=2; }
                    else if(cp<0x10000) { bytes[0]=(unsigned char)(0xe0|(cp>>12)); bytes[1]=(unsigned char)(0x80|((cp>>6)&63)); bytes[2]=(unsigned char)(0x80|(cp&63)); count=3; }
                    else { bytes[0]=(unsigned char)(0xf0|(cp>>18)); bytes[1]=(unsigned char)(0x80|((cp>>12)&63)); bytes[2]=(unsigned char)(0x80|((cp>>6)&63)); bytes[3]=(unsigned char)(0x80|(cp&63)); count=4; }
                    for(int k=0;k<count;k++) if(put(out,cap,&n,bytes[k])) return -1;
                    continue;
                }
                default: return -1;
            }
        }
        if(put(out,cap,&n,c)) return -1;
    }
    return -1;
}
static int digit(char c) { return c>='0' && c<='9'; }
static int value(json_view j, size_t *p, unsigned depth) {
    space(j,p);
    if(*p>=j.len || depth>64) return -1;
    char c=j.s[*p];
    if(c=='"') return string(j,p,NULL,0);
    if(c=='{' || c=='[') {
        char end=c=='{'?'}':']';
        ++*p; space(j,p);
        if(*p<j.len && j.s[*p]==end) { ++*p; return 0; }
        for(;;) {
            if(c=='{') {
                if(string(j,p,NULL,0)) return -1;
                space(j,p);
                if(*p>=j.len || j.s[(*p)++]!=':') return -1;
            }
            if(value(j,p,depth+1)) return -1;
            space(j,p);
            if(*p>=j.len) return -1;
            if(j.s[*p]==end) { ++*p; return 0; }
            if(j.s[(*p)++]!=',') return -1;
            space(j,p);
        }
    }
    const char *literal=c=='t'?"true":c=='f'?"false":c=='n'?"null":NULL;
    if(literal) {
        size_t n=strlen(literal);
        if(n>j.len-*p || memcmp(j.s+*p,literal,n)) return -1;
        *p+=n; return 0;
    }
    if(c=='-') ++*p;
    if(*p>=j.len || !digit(j.s[*p])) return -1;
    if(j.s[*p]=='0') ++*p;
    else while(*p<j.len && digit(j.s[*p])) ++*p;
    if(*p<j.len && j.s[*p]=='.') {
        ++*p;
        if(*p>=j.len || !digit(j.s[*p])) return -1;
        while(*p<j.len && digit(j.s[*p])) ++*p;
    }
    if(*p<j.len && (j.s[*p]=='e' || j.s[*p]=='E')) {
        ++*p;
        if(*p<j.len && (j.s[*p]=='+' || j.s[*p]=='-')) ++*p;
        if(*p>=j.len || !digit(j.s[*p])) return -1;
        while(*p<j.len && digit(j.s[*p])) ++*p;
    }
    return 0;
}
int kl_core_json_validate_object(const char *s,size_t len) {
    if(!s)return -1;
    json_view j={s,len};size_t p=0;
    space(j,&p);
    if(p>=len||s[p]!='{'||value(j,&p,0))return -1;
    space(j,&p);
    return p==len?0:-1;
}
int kl_core_json_fields(const char *s, size_t length, kl_core_json_field *fields, size_t count) {
    if (!s || !fields) return -1;
    json_view view = {s, length};
    for (size_t i = 0; i < count; i++) fields[i].value = (kl_core_json_span){0};

    size_t at = 0;
    space(view, &at);
    if (at == length || s[at++] != '{') return -1;
    space(view, &at);
    if (at < length && s[at] != '}') {
        for (;;) {
            char key[128];
            size_t key_at = at;
            int decoded = !string(view, &at, key, sizeof(key));
            if (!decoded) {
                /* Unaddressable keys still need full JSON validation. */
                at = key_at;
                if (string(view, &at, NULL, 0)) return -1;
            }
            space(view, &at);
            if (at == length || s[at++] != ':') return -1;
            space(view, &at);
            size_t start = at;
            if (value(view, &at, 1)) return -1;
            if (decoded) {
                for (size_t i = 0; i < count; i++) {
                    if (!fields[i].value.text && !strcmp(key, fields[i].key))
                        fields[i].value = (kl_core_json_span){s + start, at - start};
                }
            }
            space(view, &at);
            if (at == length || s[at] != ',') break;
            at++;
            space(view, &at);
        }
    }
    if (at == length || s[at++] != '}') return -1;
    space(view, &at);
    return at == length ? 0 : -1;
}
static int locate(json_view j, const char *path, size_t *begin, size_t *end) {
    if(!j.s || !path || !*path) return -1;
    size_t p=0;
    if(value(j,&p,0)) return -1;
    space(j,&p); if(p!=j.len) return -1;
    size_t object=0; space(j,&object);
    const char *seg=path;
    for(;;) {
        if(object>=j.len || j.s[object]!='{') return -1;
        const char *dot=strchr(seg,'.');
        size_t sl=dot?(size_t)(dot-seg):strlen(seg);
        if(!sl || sl>=128) return -1;
        p=object+1; space(j,&p);
        int found=0;
        while(p<j.len && j.s[p]!='}') {
            size_t kp=p; char key[128];
            int match=string(j,&kp,key,sizeof(key))==0 && strlen(key)==sl && !memcmp(key,seg,sl);
            if(string(j,&p,NULL,0)) return -1;
            space(j,&p); ++p; space(j,&p); // colon already validated
            size_t start=p;
            if(value(j,&p,0)) return -1;
            if(match) { *begin=start; *end=p; found=1; break; }
            space(j,&p);
            if(j.s[p]==',') { ++p; space(j,&p); }
        }
        if(!found) return -1;
        if(!dot) return 0;
        object=*begin; seg=dot+1;
    }
}
int kl_core_json_is_null(const char *s,size_t len,const char *path){
    size_t begin=0,end=0;if(locate((json_view){s,len},path,&begin,&end))return -1;
    return end-begin==4&&!memcmp(s+begin,"null",4);
}
int kl_core_json_str(const char *s,size_t len,const char *path,char *out,size_t cap) {
    if(!out || !cap) return -1;
    out[0]=0;
    size_t p,end;
    if(locate((json_view){s,len},path,&p,&end)) return -1;
    if(string((json_view){s,end},&p,out,cap)) { out[0]=0; return -1; }
    return 0;
}
int kl_core_json_string_value(const char *s,size_t len,char *out,size_t cap){
    if(!s||!out||!cap)return -1;
    size_t p=0;
    if(string((json_view){s,len},&p,out,cap)||p!=len){out[0]=0;return -1;}
    return 0;
}
int kl_core_json_span_str(kl_core_json_span span, char *out, size_t capacity) {
    if (!out || !capacity) return -1;
    out[0] = 0;
    return kl_core_json_string_value(span.text, span.length, out, capacity);
}
int kl_core_json_span_int64(kl_core_json_span span, int64_t *out) {
    char buf[32];
    if (!out || !span.text || !span.length || span.length >= sizeof(buf)) return -1;
    size_t i = span.text[0] == '-' ? 1 : 0;
    if (i == span.length) return -1;
    for (; i < span.length; i++) if (!digit(span.text[i])) return -1;
    memcpy(buf, span.text, span.length);
    buf[span.length] = 0;
    errno = 0;
    char *tail;
    long long parsed = strtoll(buf, &tail, 10);
    if (errno == ERANGE || *tail) return -1;
    *out = parsed;
    return 0;
}
int kl_core_json_int64(const char *s,size_t len,const char *path,int64_t *out) {
    size_t start, end;
    if (!out || locate((json_view){s,len},path,&start,&end)) return -1;
    return kl_core_json_span_int64((kl_core_json_span){s + start, end - start}, out);
}
int kl_core_json_number(const char *s,size_t len,const char *path,double *out) {
    size_t p,end;char buf[96];
    if(!out||locate((json_view){s,len},path,&p,&end)||!((s[p]>='0'&&s[p]<='9')||s[p]=='-')||end-p>=sizeof(buf))return -1;
    memcpy(buf,s+p,end-p);buf[end-p]=0;
    errno=0;char *tail;double v=strtod(buf,&tail);
    if(errno==ERANGE||*tail||!isfinite(v))return -1;
    *out=v;return 0;
}
int kl_core_json_span_int(kl_core_json_span span, long *out) {
    int64_t parsed;
    if (!out || kl_core_json_span_int64(span, &parsed) || parsed < LONG_MIN || parsed > LONG_MAX) return -1;
    *out = (long)parsed;
    return 0;
}
int kl_core_json_int(const char *s,size_t len,const char *path,long *out) {
    size_t start, end;
    if (!out || locate((json_view){s,len},path,&start,&end)) return -1;
    return kl_core_json_span_int((kl_core_json_span){s + start, end - start}, out);
}
int kl_core_json_truncated_int(const char *token,size_t len,int32_t *out) {
    char number[64];
    if(!token||!out||!len||len>=sizeof(number)||(token[0]!='-'&&!digit(token[0])))return -1;
    size_t end=0;
    if(value((json_view){token,len},&end,0)||end!=len)return -1;
    memcpy(number,token,len);number[len]=0;
    double parsed=strtod(number,NULL);
    if(!isfinite(parsed)||parsed<=(double)INT32_MIN-1||parsed>=(double)INT32_MAX+1)return -1;
    *out=(int32_t)parsed;
    return 0;
}
int kl_core_json_span_is_null(kl_core_json_span span) {
    return span.text && span.length == 4 && !memcmp(span.text, "null", 4);
}
int kl_core_json_span_bool(kl_core_json_span span, int *out) {
    if (!out || !span.text) return -1;
    if (span.length == 4 && !memcmp(span.text, "true", 4)) { *out = 1; return 0; }
    if (span.length == 5 && !memcmp(span.text, "false", 5)) { *out = 0; return 0; }
    return -1;
}
int kl_core_json_bool(const char *s,size_t len,const char *path,int *out) {
    size_t start, end;
    if (!out || locate((json_view){s,len},path,&start,&end)) return -1;
    return kl_core_json_span_bool((kl_core_json_span){s + start, end - start}, out);
}
int kl_core_json_has(const char *s,size_t len,const char *path) {
    size_t p,end;
    return locate((json_view){s,len},path,&p,&end)==0;
}
static int array_iter(const char *s,size_t len,const char *path,kl_core_json_iter_fn fn,void *ud,int copy) {
    size_t p,end;
    json_view j={s,len};
    if(!fn || locate(j,path,&p,&end) || s[p++]!='[') return -1;
    space(j,&p);
    while(p<end && s[p]!=']') {
        size_t start=p;
        if(value(j,&p,0)) return -1;
        size_t n=p-start;
        int rc;
        if(copy){
            char *fragment=malloc(n+1);
            if(!fragment)return -1;
            memcpy(fragment,s+start,n);fragment[n]=0;
            rc=fn(fragment,n,ud);
            free(fragment);
        }else rc=fn(s+start,n,ud);
        if(rc) return rc;
        space(j,&p);
        if(s[p]==',') { ++p; space(j,&p); }
    }
    return 0;
}
int kl_core_json_array_iter(const char *s,size_t len,const char *path,kl_core_json_iter_fn fn,void *ud){
    return array_iter(s,len,path,fn,ud,1);
}
int kl_core_json_array_view(const char *s,size_t len,const char *path,kl_core_json_iter_fn fn,void *ud){
    return array_iter(s,len,path,fn,ud,0);
}
int kl_core_json_array_prefix(const char *s,size_t len,kl_core_json_iter_fn fn,void *ud) {
    if(!s || !fn || !len || s[0]!='[') return -1;
    json_view j={s,len};
    size_t p=1;
    for(;;) {
        space(j,&p);
        size_t start=p;
        if(value(j,&p,1)) break;
        size_t end=p;
        space(j,&p);
        if(p<len && s[p]!=',' && s[p]!=']') break;
        if(fn(s+start,end-start,ud)) return -1;
        if(p==len || s[p++]!=',') break;
    }
    return 0;
}
int kl_core_json_object_iter(const char *s,size_t len,const char *path,kl_core_json_object_iter_fn fn,void *ud) {
    size_t p=0,end=0;
    json_view j={s,len};
    if(!fn || !s) return -1;
    if(path){
        if(locate(j,path,&p,&end))return -1;
    }else{
        if(value(j,&end,0))return -1;
        size_t tail=end;space(j,&tail);
        if(tail!=len)return -1;
        space(j,&p);
    }
    if(s[p++]!='{')return -1;
    space(j,&p);
    while(p<end && s[p]!='}') {
        char key[128];
        if(string(j,&p,key,sizeof(key))) return -1;
        space(j,&p);
        if(p>=end || s[p++]!=':') return -1;
        space(j,&p);
        size_t start=p;
        if(value(j,&p,0)) return -1;
        size_t n=p-start;
        char *fragment=malloc(n+1);
        if(!fragment) return -1;
        memcpy(fragment,s+start,n);fragment[n]=0;
        int rc=fn(key,fragment,n,ud);free(fragment);
        if(rc) return rc;
        space(j,&p);
        if(p<end && s[p]==',') { ++p; space(j,&p); }
    }
    return 0;
}
int kl_core_json_quote(const char *s,char *out,size_t cap) {
    if(out&&cap)out[0]=0;
    if(!s || !out || cap<3) return -1;
    size_t n=0; out[0]=0; out[n++]='"';
    size_t length=strlen(s);
    for(size_t at=0;at<length;) {
        const unsigned char *p=(const unsigned char *)s+at;
        const char *escape=NULL; char unicode[7];
        if(*p=='"') escape="\\\"";
        else if(*p=='\\') escape="\\\\";
        else if(*p<0x20) { snprintf(unicode,sizeof(unicode),"\\u%04x",*p); escape=unicode; }
        size_t bytes=*p>=0x80?utf8_span(p,length-at):1;
        if(!bytes){out[0]=0;return -1;}
        size_t count=escape?strlen(escape):bytes;
        if(count>=cap-n-1) { out[0]=0; return -1; }
        memcpy(out+n,escape?escape:(const char *)p,count);
        n+=count;at+=bytes;
    }
    out[n++]='"'; out[n]=0;
    return 0;
}
