#include "document.h"
#include "reader/layout.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#define DEPTH_LIMIT KL_CORE_DOCUMENT_MAX_DEPTH
#define ITEM_LIMIT 4096
#define ATTRIBUTE_LIMIT 4096
enum { REFERENCE_IMAGE = 0x56fe };
typedef struct {
    char text[KL_CORE_DOCUMENT_REFERENCE_BYTES];
    size_t bytes;
    unsigned units;
    int space_in_run;
} reference_excerpt;
typedef struct { char name[32]; int suppressed,pre,code,raw,foreign_translation,translation_reference;
    int svg_raster,svg_content,svg_inline,contains_svg;
    int reference_suppressed,reference_svg,owns_reference;
    unsigned translation_mode;int translation_css,translation_cht2s,translation_hidden;
    size_t block,resource,source,content_start,container,code_box,last_child,div_text; } frame;
typedef struct {const char *selector;size_t length;int representation,important;} cht2s_rule;
typedef struct {
    kl_core_document *doc; const char *html; size_t len;
    size_t text_cap,unit_cap,block_cap,resource_cap,anchor_cap,anchor_resolved,epub_anchor_cap,container_cap,code_cap,code_segment,crlf_cap,code_alias_cap;
    int flushing;kl_core_text_display display;const uint32_t *hidden_sources;size_t hidden_count,hidden_at;
    const kl_core_epub_translation_mark *translation_marks;size_t mark_count,mark_at;
    reference_excerpt reference;
    size_t reference_cap,reference_start,reference_source;
    int reference_open,video_tail,video_break;
    const cht2s_rule *cht2s;size_t cht2s_count,cht2s_budget;
    frame stack[DEPTH_LIMIT]; size_t depth;
    int recovering,pending,body_depth,cloud_body,cloud_untrusted,has_pre,has_code,code_final_break,text_mode,txt_line_start,epub_index;
    size_t pending_start,pending_end,txt_block,pending_anchor,last_epub_anchor,wire_replacement_cap;
    size_t layout_break_source,layout_space_source,inline_svg_end;int has_mark_break;
} parser;
static int grow(void **p,size_t *cap,size_t count,size_t unit,size_t maximum) {
    if(count<*cap) return 0;
    if(count>=maximum) return -2;
    size_t n=*cap ? *cap*2 : 64; if(n>maximum)n=maximum;
    void *v=realloc(*p,n*unit); if(!v)return -2;
    *p=v;*cap=n;return 0;
}
void kl_core_document_free(kl_core_document *d) {
    if(!d)return;
    for(size_t i=0;i<d->block_count;i++)free(d->blocks[i].id);
    for(size_t i=0;i<d->resource_count;i++){free(d->resources[i].target);free(d->resources[i].label);}
    for(size_t i=0;i<d->hidden_reference_count;i++)free(d->hidden_references[i].excerpt);
    free(d->hidden_references);
    for(size_t i=0;i<d->wire_replacement_count;i++)free(d->wire_replacements[i].text);
    free(d->wire_replacements);free(d->mark_shifts);
    free(d->text);free(d->units);free(d->cht2s_anchors);free(d->cht2s_styles);free(d->blocks);free(d->resources);
    for(size_t i=0;i<d->anchor_count;i++)free(d->anchors[i].id);
    free(d->containers);free(d->anchors);free(d->epub_anchors);free(d->epub_codes);free(d->code_crlf);free(d->code_break_aliases);free(d->glyph_styles);free(d->translation_marks);memset(d,0,sizeof(*d));
}
static int hex_digit(unsigned char c) {
    if(c>='0'&&c<='9')return c-'0';
    c=(unsigned char)tolower(c);return c>='a'&&c<='f'?c-'a'+10:-1;
}
int kl_core_document_url_decode(const char *input,size_t length,char *out,size_t capacity,int form) {
    if(!input||!length||!out||capacity<2)return -1;
    size_t used=0;
    for(size_t i=0;i<length;i++){
        unsigned char c=(unsigned char)input[i];
        if(c=='%'){
            if(length-i<3)return -1;
            int hi=hex_digit((unsigned char)input[i+1]),lo=hex_digit((unsigned char)input[i+2]);
            if(hi<0||lo<0)return -1;
            c=(unsigned char)(hi*16+lo);i+=2;
        }else if(form&&c=='+')c=' ';
        if(used>=capacity-1||(c<32&&!(form&&(c=='\n'||c=='\r'||c=='\t')))||c==127)return -1;
        out[used++]=(char)c;
    }
    for(size_t at=0;at<used;){uint32_t cp;if(kl_core_utf8_next(out,used,&at,&cp))return -1;}
    out[used]=0;return 0;
}
static unsigned utf8(uint32_t cp,char out[4]) {
    if(cp<0x80){out[0]=(char)cp;return 1;}
    if(cp<0x800){out[0]=(char)(0xc0|(cp>>6));out[1]=(char)(0x80|(cp&63));return 2;}
    if(cp<0x10000){out[0]=(char)(0xe0|(cp>>12));out[1]=(char)(0x80|((cp>>6)&63));out[2]=(char)(0x80|(cp&63));return 3;}
    out[0]=(char)(0xf0|(cp>>18));out[1]=(char)(0x80|((cp>>12)&63));out[2]=(char)(0x80|((cp>>6)&63));out[3]=(char)(0x80|(cp&63));return 4;
}
static void reference_character(reference_excerpt *excerpt,uint32_t cp){
    if(cp<32&&cp!='\t'&&cp!='\n')cp=' ';
    if(excerpt->units>KL_CORE_TRANSLATE_REFERENCE_UNITS||(!excerpt->bytes&&cp<=32))return;
    if(cp==' '&&excerpt->space_in_run)return;
    if(cp==0x2018||cp==0x2019)cp='\'';
    excerpt->bytes+=utf8(cp,excerpt->text+excerpt->bytes);
    excerpt->units+=cp>0xffff?2u:1u;
    excerpt->space_in_run=cp==' ';
}
static int reference_line(parser *p,size_t next_source){
    reference_excerpt *excerpt=&p->reference;
    kl_core_document *d=p->doc;
    if(excerpt->units>5){
        if(grow((void **)&d->hidden_references,&p->reference_cap,d->hidden_reference_count,
            sizeof(*d->hidden_references),KL_CORE_DOCUMENT_MAX_UNITS))return -2;
        char *text=malloc(excerpt->bytes+1);
        if(!text)return -2;
        memcpy(text,excerpt->text,excerpt->bytes);text[excerpt->bytes]=0;
        d->hidden_references[d->hidden_reference_count++]=
            (kl_core_document_reference){(uint32_t)p->reference_start,(uint32_t)p->reference_source,text};
    }
    excerpt->bytes=excerpt->units=0;excerpt->space_in_run=0;
    p->reference_start=d->length;p->reference_source=next_source;
    return 0;
}
static size_t active_anchor(const parser *p){
    if(!p->depth)return 0;
    const frame *tag=&p->stack[p->depth-1];
    return !strcmp(tag->name,"a")?tag->source+1:0;
}
static int emit(parser *p,uint32_t cp,size_t source,size_t end) {
    kl_core_document *d=p->doc;char bytes[4];unsigned n=utf8(cp,bytes);
    if(d->length+n>KL_CORE_DOCUMENT_MAX_HTML)return -2;
    if(grow((void**)&d->units,&p->unit_cap,d->unit_count,sizeof(*d->units),KL_CORE_DOCUMENT_MAX_UNITS))return -2;
    if(d->length+n+1>p->text_cap){
        size_t cap=p->text_cap ? p->text_cap*2 : 256;
        while(cap<d->length+n+1)cap*=2;
        if(cap>KL_CORE_DOCUMENT_MAX_HTML+1u)cap=KL_CORE_DOCUMENT_MAX_HTML+1u;
        char *v=realloc(d->text,cap);if(!v)return -2;d->text=v;p->text_cap=cap;
    }
    uint32_t cloud=0;
    if(!p->body_depth || (p->depth && p->stack[p->depth-1].pre)) cloud=KL_CORE_CLOUD_UNSUPPORTED;
    else if((cp=='\n'||cp==' ') && p->html[source]=='<') cloud=KL_CORE_CLOUD_SKIP;
    d->units[d->unit_count++]=(kl_core_document_unit){(uint32_t)d->length,(uint32_t)source,(uint32_t)end,d->utf16_length,cloud};
    /* Empty/container anchors belong to the next visible glyph, never the
       separator queued by the previous paragraph. Do not change source units. */
    if(!p->flushing){
        p->code_final_break=0;
        while(p->anchor_resolved<d->anchor_count)
            d->anchors[p->anchor_resolved++].text=(uint32_t)d->length;
    }
    size_t anchor=p->flushing?p->pending_anchor:active_anchor(p);
    if(cp!='\n'&&anchor){
        kl_core_epub_anchor_span *last=d->epub_anchor_count?&d->epub_anchors[d->epub_anchor_count-1]:NULL;
        if(last&&last->end==d->length&&anchor==p->last_epub_anchor)last->end+=(uint32_t)n;
        else{
            if(grow((void **)&d->epub_anchors,&p->epub_anchor_cap,d->epub_anchor_count,
                    sizeof(*d->epub_anchors),KL_CORE_DOCUMENT_MAX_UNITS))return -2;
            d->epub_anchors[d->epub_anchor_count++]=(kl_core_epub_anchor_span){(uint32_t)d->length,(uint32_t)(d->length+n)};
        }
        p->last_epub_anchor=anchor;
    }
    memcpy(d->text+d->length,bytes,n);d->length+=n;d->text[d->length]=0;
    d->utf16_length+=cp>0xffff ? 2u : 1u;return 0;
}
static void separator(parser *p,int kind,size_t start,size_t end) {
    if(p->pending<kind){p->pending=kind;p->pending_start=start;p->pending_anchor=active_anchor(p);}
    p->pending_end=end;
}
static int save_code_break_alias(parser *p,size_t source){
    kl_core_document *d=p->doc;
    size_t i=d->code_break_alias_count;
    int rc=grow((void **)&d->code_break_aliases,&p->code_alias_cap,i,
                sizeof(*d->code_break_aliases),KL_CORE_DOCUMENT_MAX_UNITS);
    if(!rc)d->code_break_aliases[d->code_break_alias_count++]=(kl_core_epub_break_alias){
        (uint32_t)source,(uint32_t)d->length};
    return rc;
}
/* Native EPUB folds runs of space/CR/LF but retains each literal tab.
   Return zero if this rendered space has no such source-only change. */
static size_t native_tab_run(const char *raw,size_t length,char *out){
    if(!memchr(raw,'\t',length))return 0;
    size_t count=0;
    int space=0;
    for(size_t i=0;i<length;i++){
        char ch=raw[i];
        if(ch=='\t')space=0;
        else{
            if(ch!=' '&&ch!='\r'&&ch!='\n')return 0;
            if(space)continue;
            ch=' ';space=1;
        }
        if(out)out[count]=ch;
        count++;
    }
    return count;
}
static char *wire_replacement(parser *p,size_t length,size_t rendered){
    kl_core_document *d=p->doc;
    size_t i=d->wire_replacement_count;
    if(grow((void **)&d->wire_replacements,&p->wire_replacement_cap,i,
            sizeof(*d->wire_replacements),KL_CORE_DOCUMENT_MAX_UNITS))return NULL;
    char *text=malloc(length?length:1);
    if(!text)return NULL;
    d->wire_replacements[i]=(kl_core_epub_wire_replacement){(uint32_t)d->length,(uint32_t)length,rendered,text};
    d->wire_replacement_count++;
    return text;
}
static int save_note_image_wire(parser *p){
    char *glyph=wire_replacement(p,3,sizeof("注")-1);
    if(!glyph)return -2;
    memcpy(glyph,"\xef\x84\x80",3);
    return 0;
}
static int save_wire_space(parser *p){
    const char *raw=p->html+p->pending_start;
    size_t length=p->pending_end-p->pending_start;
    size_t count=native_tab_run(raw,length,NULL);
    if(!count)return 0;
    char *text=wire_replacement(p,count,1);
    if(!text)return -2;
    native_tab_run(raw,length,text);
    return 0;
}
static int collapsed_text_space(const char *html,size_t from,size_t to){
    for(size_t at=from;at<to;at++)if(!strchr(" \r\n",html[at]))return 0;
    return 1;
}
static int save_collapsed_wire_space(parser *p){
    char *space=wire_replacement(p,1,0);
    if(!space)return -2;
    *space=' ';
    return 0;
}
static int layout_only_leading_space(const parser *p){
    const kl_core_document *d=p->doc;
    if(d->text[d->length-1]!='\n'||p->pending_end>=p->len||p->html[p->pending_end]!='<')return 0;
    if(!collapsed_text_space(p->html,p->pending_start,p->pending_end))return 0;
    for(size_t i=p->depth;i>0;i--){
        const frame *node=&p->stack[i-1];
        if(node->pre||node->code)return 0;
        if(node->block!=SIZE_MAX)return d->blocks[node->block].start==d->length;
        /* The index keeps a blank node inside an inline wrapper. */
        if(node->content_start<=p->pending_start)return 0;
    }
    return 0;
}
/* In the paragraph's first inline subtree the native index omits a blank
   text node directly inside a noteref before its image. Layout still keeps
   that source unit for selections and saved anchors. */
static int nested_note_padding(const parser *p){
    if(p->depth<3||p->pending_end>=p->len||p->html[p->pending_end]!='<'||!collapsed_text_space(p->html,p->pending_start,p->pending_end))return 0;
    int note=0;
    for(size_t i=p->depth;i>0;i--){
        const frame *f=&p->stack[i-1];
        if(f->resource!=SIZE_MAX&&f->content_start==p->pending_start&&
           p->doc->resources[f->resource].kind==KL_CORE_RESOURCE_NOTEREF)note=1;
        if(f->block!=SIZE_MAX)
            return note&&i<p->depth&&f->content_start==p->stack[i].source&&
                (!strcmp(p->stack[i].name,"span")||!strcmp(p->stack[i].name,"b")||!strcmp(p->stack[i].name,"sup"));
    }
    return 0;
}
static int flush(parser *p) {
    int rc=0;
    p->flushing=1;
    kl_core_document *d=p->doc;
    if(p->pending==2&&d->length&&d->text[d->length-1]=='\n'&&(p->has_pre||p->has_code)){
        /* Preserve local positions saved at the old duplicate separator. */
        rc=save_code_break_alias(p,p->pending_start);
    }else if(p->pending&&d->length){
        /* Keep layout-only whitespace in the document's source map. */
        int discard=p->pending==2?p->pending_start==p->layout_break_source&&d->text[d->length-1]=='\n':
            !p->text_mode&&(layout_only_leading_space(p)||p->pending_start==p->layout_space_source||nested_note_padding(p));
        if(discard){if(!wire_replacement(p,0,1))rc=-2;}
        else if(p->pending==1&&!p->text_mode)rc=save_wire_space(p);
        if(!rc)rc=emit(p,p->pending==2?'\n':' ',p->pending_start,p->pending_end);
    }
    p->flushing=0;
    p->pending=0;p->video_break=0;return rc;
}
static int next_inline_image(const char *html,size_t len,size_t at){
    return at<=len&&len-at>=5&&!memcmp(html+at,"<img",4)&&isspace((unsigned char)html[at+4]);
}
/* Preserve a tab-only indentation node in the wire text. Block boundaries
   split that text into a line; an immediately following image stays on it. */
static int save_block_indent(parser *p,size_t start,size_t end,size_t width,int raster_tail){
    int image=next_inline_image(p->html,p->len,end);
    if(image){
        p->pending_end=end;
        if(flush(p))return -2;
    }
    const kl_core_document *d=p->doc;
    int before=!image&&!raster_tail&&d->length&&d->text[d->length-1]!='\n';
    int after=!image&&!d->length;
    char *run=wire_replacement(p,width+before+after,0);
    if(!run)return -2;
    if(before)*run++='\n';
    native_tab_run(p->html+start,end-start,run);
    if(after)run[width]='\n';
    return 0;
}
static int txt_block(parser *p,size_t source) {
    kl_core_document *d=p->doc;
    if(d->block_count>=ITEM_LIMIT){d->warnings|=KL_CORE_DOC_UNSUPPORTED;return 0;}
    if(grow((void**)&d->blocks,&p->block_cap,d->block_count,sizeof(*d->blocks),ITEM_LIMIT))return -2;
    size_t i=d->block_count++;
    d->blocks[i]=(kl_core_document_block){(uint32_t)d->length,(uint32_t)d->length,(uint32_t)source,KL_CORE_BLOCK_PARAGRAPH,0,NULL,{0}};
    p->txt_block=i;return 0;
}
static int visible(parser *p,uint32_t cp,size_t start,size_t end,int pre) {
    if(!pre && (cp==' '||cp=='\t'||cp=='\r'||cp=='\n'||cp=='\f')){
        if(!p->pending)separator(p,1,start,end);else p->pending_end=end;
        return 0;
    }
    if(cp<32 && cp!='\t' && cp!='\r' && cp!='\n')return -1;
    if(flush(p))return -2;
    return emit(p,cp=='\r'&&(!pre||p->html[end-1]=='\n')?'\n':cp,start,end);
}
static int same(const char *s,size_t n,const char *word) {
    if(n!=strlen(word))return 0;
    for(size_t i=0;i<n;i++)if(tolower((unsigned char)s[i])!=word[i])return 0;
    return 1;
}
// Semicolon-required named subset. Unknown names are preserved literally.
static int entity(const char *s,size_t len,size_t *used,uint32_t *cp) {
    if(len<3 || s[0]!='&')return 0;
    size_t end=1;while(end<len && end<32 && s[end]!=';' && s[end]!='<' && !isspace((unsigned char)s[end]))end++;
    if(end==len || end>=32 || s[end]!=';')return 0;
    if(s[1]=='#'){
        size_t i=2;unsigned base=10;uint32_t v=0;
        if(i<end && (s[i]=='x'||s[i]=='X')){base=16;i++;}
        if(i==end)return -1;
        for(;i<end;i++){
            unsigned char c=(unsigned char)s[i];unsigned digit;
            if(c>='0'&&c<='9')digit=c-'0';
            else if(base==16 && c>='a'&&c<='f')digit=c-'a'+10;
            else if(base==16 && c>='A'&&c<='F')digit=c-'A'+10;
            else return -1;
            if(v>(0x10ffffu-digit)/base)return -1;
            v=v*base+digit;
        }
        if(!v || v>0x10ffff || (v>=0xd800&&v<=0xdfff))return -1;
        *cp=v;*used=end+1;return 1;
    }
    static const struct { const char *name;uint32_t value; } names[]={
        {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},{"nbsp",0xa0},{"shy",0xad},
        {"ensp",0x2002},{"emsp",0x2003},{"ndash",0x2013},{"mdash",0x2014},
        {"lsquo",0x2018},{"rsquo",0x2019},{"ldquo",0x201c},{"rdquo",0x201d},
        {"hellip",0x2026},{"copy",0xa9},{"reg",0xae},{"trade",0x2122},
        {"times",0xd7},{"divide",0xf7},{"bull",0x2022},{"middot",0xb7}
    };
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++)
        if(end-1==strlen(names[i].name) && !memcmp(s+1,names[i].name,end-1)){
            *cp=names[i].value;*used=end+1;return 1;
        }
    return 2;
}
int kl_core_document_decode_attribute(const char *html,size_t end,char **out,unsigned *warnings) {
    if(end>ATTRIBUTE_LIMIT)return -2;
    char *value=malloc(end*4+1);if(!value)return -2;
    size_t at=0;
    size_t n=0;
    while(at<end){
        size_t used=0,next=at;uint32_t cp;int rc=entity(html+at,end-at,&used,&cp);
        if(rc<0){free(value);return -1;}
        if(rc==1)at+=used;
        else {
            if(rc==2&&warnings)*warnings|=KL_CORE_DOC_UNKNOWN_ENTITY;
            if(kl_core_utf8_next(html,end,&next,&cp)){free(value);return -1;}at=next;
        }
        char bytes[4];unsigned count=utf8(cp,bytes);memcpy(value+n,bytes,count);n+=count;
    }
    value[n]=0;*out=value;return 0;
}
static int attribute(parser *p,size_t at,size_t end,char **out) {
    return kl_core_document_decode_attribute(p->html+at,end-at,out,p->doc?&p->doc->warnings:NULL);
}
typedef struct { char name[32];char *id,*anchor_name,*target,*label,*type,*style,*classes,*role;int closing,self,hidden,width,height,data_width,ratio,keepfit,fullpage,stylesheet,preferred_stylesheet,image_active,image_align;size_t end; int32_t ordinal; int has_ordinal; } tag;
static void tag_free(tag *t){free(t->id);free(t->anchor_name);free(t->target);free(t->label);free(t->type);free(t->style);free(t->classes);free(t->role);}
static int name_char(unsigned char c){return isalnum(c)||c=='-'||c=='_'||c==':';}
/* In HTML text, '<' followed by a space, digit or other non-tag-start is
   literal. Keep closing/declaration/instruction forms on the strict path so
   this does not turn malformed markup into ordinary text. */
static int markup_open(const char *html,size_t len,size_t at){
    if(html[at]!='<'||at+1>=len)return 0;
    unsigned char c=(unsigned char)html[at+1];
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='/'||c=='!'||c=='?';
}
static int dimension(const char *v,int decimal) {
    uint64_t n=0;unsigned digits=0,scale=1;
    for(;*v;v++) {
        if(!decimal&&n&&tolower((unsigned char)v[0])=='p'&&tolower((unsigned char)v[1])=='x'&&!v[2])break;
        if(*v=='.'&&decimal&&scale==1) {scale=10;continue;}
        if(*v<'0'||*v>'9')return 0;
        if(n>655350000u)return 0;n=n*10+(unsigned)(*v-'0');
        if(scale>1){scale*=10;if(++digits>4)return 0;}
    }
    if(decimal) { unsigned divisor=scale>1?scale/10:1; n=n*10000/divisor; }
    return n&&n<=655350000u?(int)n:0;
}
static int image_tag(const char *name){return !strcmp(name,"img")||!strcmp(name,"image");}
static int video_tag(const char *name){return !strcmp(name,"video");}
static int read_tag(parser *p,size_t start,tag *t){
    size_t i=start+1,n=0;memset(t,0,sizeof(*t));
    if(i<p->len && p->html[i]=='/'){t->closing=1;i++;}
    while(i<p->len && name_char((unsigned char)p->html[i])){
        if(n+1>=sizeof(t->name))return -1;t->name[n++]=(char)tolower((unsigned char)p->html[i++]);
    }
    if(!n)return -1;
    int image=image_tag(t->name),video=video_tag(t->name);
    static const char *const image_keys[]={"src","data-src","xlink:href","href"};
    size_t image_starts[4]={0},image_ends[4]={0};
    size_t image_key_count=!strcmp(t->name,"image")?4:3;
    while(i<p->len){
        while(i<p->len && isspace((unsigned char)p->html[i]))i++;
        if(i==p->len)return -1;
        if(p->html[i]=='>'){t->end=i+1;break;}
        if(p->html[i]=='/' && i+1<p->len && p->html[i+1]=='>'){t->self=1;t->end=i+2;break;}
        if(t->closing)return -1;
        size_t key=i;while(i<p->len && name_char((unsigned char)p->html[i]))i++;
        size_t key_len=i-key;if(!key_len)return -1;
        while(i<p->len && isspace((unsigned char)p->html[i]))i++;
        size_t value=i,end=i;
        if(i<p->len && p->html[i]=='='){
            i++;while(i<p->len && isspace((unsigned char)p->html[i]))i++;
            if(i==p->len)return -1;
            char quote=p->html[i];
            if(quote=='\'' || quote=='"'){
                value=++i;while(i<p->len && p->html[i]!=quote)i++;
                if(i==p->len)return -1;end=i++;
            } else {
                value=i;while(i<p->len && !isspace((unsigned char)p->html[i]) && p->html[i]!='>')i++;
                end=i;if(value==end)return -1;
            }
        }
        /* Skip just the attribute. The public decoder keeps its hard limit
           and real allocation failures still abort the parse. */
        if(end-value>ATTRIBUTE_LIMIT){
            if(p->doc)p->doc->warnings|=KL_CORE_DOC_UNSUPPORTED;
            if(same(p->html+key,key_len,"hidden"))t->hidden=1;
            continue;
        }
        if(same(p->html+key,key_len,"width")||same(p->html+key,key_len,"height")||
           same(p->html+key,key_len,"data-w")||same(p->html+key,key_len,"data-ratio")) {
            char *v=NULL; int rc=attribute(p,value,end,&v);if(rc)return rc;
            int ratio=same(p->html+key,key_len,"data-ratio"),n=dimension(v,ratio);free(v);
            if(ratio)t->ratio=n;
            else if(n<=65535) {
                if(same(p->html+key,key_len,"height"))t->height=n;
                else if(same(p->html+key,key_len,"data-w"))t->data_width=n;
                else t->width=n;
            }
        }
        if(image){
            if(same(p->html+key,key_len,"align")){
                if(same(p->html+value,end-value,"left"))t->image_align=1;
                else if(same(p->html+value,end-value,"right"))t->image_align=2;
            }
            if(same(p->html+key,key_len,"keepfit"))t->keepfit=end-value==1&&p->html[value]=='1';
            if(same(p->html+key,key_len,"isfullpage"))t->fullpage=end-value==1&&p->html[value]=='1';
            if(same(p->html+key,key_len,"active"))t->image_active=end-value==4&&!memcmp(p->html+value,"true",4);
            /* The EPUB indexer chooses the first nonempty source in this order. */
            for(size_t k=0;k<image_key_count;k++)if(same(p->html+key,key_len,image_keys[k])){
                if(image_starts[k])return -1;
                image_starts[k]=value;image_ends[k]=end;break;
            }
        }
        if((!strcmp(t->name,"ol")&&same(p->html+key,key_len,"start"))||
           (!strcmp(t->name,"li")&&same(p->html+key,key_len,"value"))){
            char *v=NULL;
            if(!attribute(p,value,end,&v)){
                char *last;long long ordinal=strtoll(v,&last,10);
                if(last!=v){
                    while(isspace((unsigned char)*last))last++;
                    if(!*last&&ordinal>INT32_MIN&&ordinal<=INT32_MAX){t->ordinal=(int32_t)ordinal;t->has_ordinal=1;}
                }
                free(v);
            }
        }
        char **slot=NULL;
        if(same(p->html+key,key_len,"id"))slot=&t->id;
        else if(!strcmp(t->name,"a")&&same(p->html+key,key_len,"name"))slot=&t->anchor_name;
        else if(video&&same(p->html+key,key_len,"poster"))slot=&t->target;
        else if(!image&&!video&&(same(p->html+key,key_len,"href")||
            (strcmp(t->name,"link")&&same(p->html+key,key_len,"src"))))slot=&t->target;
        else if(same(p->html+key,key_len,"alt"))slot=&t->label;
        else if(same(p->html+key,key_len,"epub:type"))slot=&t->type;
        else if(same(p->html+key,key_len,"role"))slot=&t->role;
        else if(!strcmp(t->name,"link")&&same(p->html+key,key_len,"rel")) {
            t->preferred_stylesheet=end-value==10&&!memcmp(p->html+value,"stylesheet",10);
            for(size_t start=value;start<end;){
                while(start<end&&isspace((unsigned char)p->html[start]))start++;
                size_t stop=start;
                while(stop<end&&!isspace((unsigned char)p->html[stop]))stop++;
                if(same(p->html+start,stop-start,"stylesheet"))t->stylesheet=1;
                start=stop;
            }
        }
        else if(same(p->html+key,key_len,"style"))slot=&t->style;
        else if(same(p->html+key,key_len,"class"))slot=&t->classes;
        else if(same(p->html+key,key_len,"hidden"))t->hidden=1;
        if(slot){if(*slot)return -1;int rc=attribute(p,value,end,slot);if(rc)return rc;}
    }
    if(!t->end)return -1;
    for(size_t k=0;k<image_key_count;k++)
        if(image_ends[k]>image_starts[k])return attribute(p,image_starts[k],image_ends[k],&t->target);
    return 0;
}
static int one_of(const char *name,const char *list){
    size_t len=strlen(name);
    for(const char *s=list;*s;){const char *e=strchr(s,' ');size_t n=e?(size_t)(e-s):strlen(s);if(n==len&&!memcmp(s,name,n))return 1;if(!e)break;s=e+1;}
    return 0;
}
static const char *svg_local_name(const char *name){
    const char *prefix=strchr(name,':');
    return prefix?prefix+1:name;
}
static int svg_geometry(const char *name){
    return one_of(svg_local_name(name),
        "path rect circle ellipse line polyline polygon defs use clippath mask symbol pattern lineargradient radialgradient stop");
}
static int svg_text_paragraph(const char *name){
    return one_of(name,"p h1 h2 h3 h4 h5 h6");
}
static size_t paired_svg_image_end(const parser *p,const tag *t){
    if(t->self)return 0;
    size_t at=t->end;
    while(at<p->len&&p->html[at]&&strchr(" \t\r\n",p->html[at]))at++;
    if(p->len-at<8||!same(p->html+at,7,"</image"))return 0;
    at+=7;
    while(at<p->len&&isspace((unsigned char)p->html[at]))at++;
    return at<p->len&&p->html[at]=='>'?at+1:0;
}
static size_t find_close(const char *html,size_t len,size_t from,const char *name){
    size_t n=strlen(name);
    for(size_t i=from;i+n+3<=len;i++)
        if(html[i]=='<'&&html[i+1]=='/'&&same(html+i+2,n,name) &&
           (html[i+2+n]=='>'||isspace((unsigned char)html[i+2+n])))return i;
    return len;
}
static int hidden_style(const char *style){
    if(!style)return 0;
    char value[4099];size_t n=0;value[n++]=';';
    for(;*style && n<sizeof(value)-2;style++)if(!isspace((unsigned char)*style))value[n++]=(char)tolower((unsigned char)*style);
    value[n++]=';';value[n]=0;
    return strstr(value,";display:none;") || strstr(value,";visibility:hidden;") ||
           strstr(value,";display:none!important;") || strstr(value,";visibility:hidden!important;");
}
static int add_resource(parser *p,tag *t,size_t source,kl_core_resource_kind kind,size_t *index){
    kl_core_document *d=p->doc;
    if(d->resource_count>=ITEM_LIMIT){
        d->warnings|=KL_CORE_DOC_UNSUPPORTED;
        *index=SIZE_MAX; /* The tag retains ownership of its label and target. */
        return 0;
    }
    if(grow((void**)&d->resources,&p->resource_cap,d->resource_count,sizeof(*d->resources),ITEM_LIMIT))return -2;
    *index=d->resource_count++;
    d->resources[*index]=(kl_core_document_resource){(uint32_t)d->length,(uint32_t)d->length,(uint32_t)source,kind,t->target,t->label,t->width,t->height};
    uint64_t height=t->data_width&&t->ratio?(uint64_t)t->data_width*t->ratio/10000:0;
    if(height&&height<10000){
        d->resources[*index].width=t->data_width;
        d->resources[*index].height=(int)height;
    }
    t->target=t->label=NULL;return 0;
}
static int add_anchor(parser *p,const char *id,size_t text) {
    if(!id||!*id)return 0;
    if(p->doc->anchor_count>=ITEM_LIMIT){p->doc->warnings|=KL_CORE_DOC_UNSUPPORTED;return 0;}
    for(size_t i=0;i<p->doc->anchor_count;i++)if(!strcmp(p->doc->anchors[i].id,id))return 0;
    if(grow((void**)&p->doc->anchors,&p->anchor_cap,p->doc->anchor_count,sizeof(*p->doc->anchors),ITEM_LIMIT))return -2;
    size_t length=strlen(id)+1;
    char *copy=malloc(length);if(!copy)return -2;
    memcpy(copy,id,length);
    p->doc->anchors[p->doc->anchor_count++]=(kl_core_document_anchor_map){.id=copy,.text=(uint32_t)text};
    return 0;
}
static int cht2s_representation(parser *p,const tag *t);
static int class_token(const char *list,const char *key,size_t n);
static int specialized_caption(const tag *t){
    static const char name[]="eepub-single-image-title";
    return class_token(t->classes,name,sizeof(name)-1);
}
static const kl_core_epub_translation_mark *translation_at(const kl_core_epub_translation_mark *marks,size_t count,size_t *cursor,size_t source){
    while(*cursor<count&&marks[*cursor].source<source)(*cursor)++;
    return *cursor<count&&marks[*cursor].source==source?&marks[*cursor]:NULL;
}
static int translation_hidden(unsigned mode,kl_core_text_display display,kl_core_epub_original_mode original){
    if(display==KL_CORE_TEXT_ORIGINAL){
        if(mode==KL_CORE_MARK_NORMAL)return original==KL_CORE_EPUB_ORIGINAL_LEGACY||original==KL_CORE_EPUB_ORIGINAL_FOREIGN;
        if(mode==KL_CORE_MARK_SIMPLIFIED)return original==KL_CORE_EPUB_ORIGINAL_LEGACY||original==KL_CORE_EPUB_ORIGINAL_TRADITIONAL;
        return 0;
    }
    return display==KL_CORE_TEXT_SIMPLIFIED&&mode==KL_CORE_MARK_TRADITIONAL;
}
static int first_block_child(parser *p,const tag *t,const char *names){
    if(t->closing||t->self)return 0;
    size_t at=t->end;
    while(at<p->len&&isspace((unsigned char)p->html[at]))at++;
    if(at>=p->len||p->html[at]!='<')return 0;
    tag child={0};
    int wrapped=!read_tag(p,at,&child)&&!child.closing&&one_of(child.name,names);
    tag_free(&child);
    return wrapped;
}
static int note_wrapper(parser *p,const tag *t){
    return one_of(t->name,"div section")||(!strcmp(t->name,"aside")&&first_block_child(p,t,"ol ul p"));
}
static int plain_break_tag(parser *p,size_t at,const char *name,tag *t){
    return at<p->len&&p->html[at]=='<'&&!read_tag(p,at,t)&&!t->closing&&!strcmp(t->name,name)&&
        !t->hidden&&!t->style&&!t->id&&!t->anchor_name&&!t->target&&!t->type&&!t->role;
}
static int native_wbr(const char *html,size_t start,size_t end){
    size_t length=end-start;
    return (length==5&&!memcmp(html+start,"<wbr>",5))||
        (length==6&&!memcmp(html+start,"<wbr/>",6))||
        (length==7&&!memcmp(html+start,"<wbr />",7));
}
static size_t skip_epub_spaces(const parser *p,size_t at){
    while(at<p->len&&(p->html[at]==' '||p->html[at]=='\r'||p->html[at]=='\n'))at++;
    return at;
}
static size_t direct_block_text(const parser *p,const tag *opening){
    if(opening->closing||opening->self)return 0;
    size_t at=skip_epub_spaces(p,opening->end);
    return at<p->len&&p->html[at]!='<'&&!isspace((unsigned char)p->html[at])?at:0;
}
static int inline_block_text(parser *p,const tag *opening){
    if(opening->closing||opening->self)return 0;
    size_t at=skip_epub_spaces(p,opening->end);
    if(at>=p->len||p->html[at]!='<')return 0;
    tag child={0};
    int text=!read_tag(p,at,&child)&&!child.closing&&!child.self&&
        one_of(child.name,"span b strong i em u a small big s strike sub sup");
    if(text){
        at=skip_epub_spaces(p,child.end);
        text=at<p->len&&p->html[at]!='<'&&!isspace((unsigned char)p->html[at]);
    }
    tag_free(&child);
    return text;
}
/* The index drops an empty paragraph containing only BR, including a
   publisher's inline class wrapper. DIV also drops surrounding indentation. */
static size_t empty_epub_break_end(parser *p,const tag *opening,size_t *break_source){
    int div=!strcmp(opening->name,"div");
    if(opening->closing||opening->self||(!div&&strcmp(opening->name,"p"))||
       opening->hidden||hidden_style(opening->style))return 0;
    size_t at=div?skip_epub_spaces(p,opening->end):opening->end;
    if(p->len-at<8)return 0;
    const char *html=p->html;
    size_t wrappers=0;
    while(!div&&wrappers<DEPTH_LIMIT&&p->len-at>=6&&!memcmp(html+at,"<span",5)){
        tag span={0};
        int ok=plain_break_tag(p,at,"span",&span)&&!span.self;
        at=span.end;tag_free(&span);
        if(!ok)return 0;
        wrappers++;
    }
    if(p->len-at<4||memcmp(html+at,"<br",3))return 0;
    tag br={0};
    int ok=plain_break_tag(p,at,"br",&br)&&(br.self||br.end-at==4);
    size_t source=at;at=br.end;tag_free(&br);
    if(!ok)return 0;
    for(;wrappers;wrappers--){
        if(p->len-at<7||memcmp(html+at,"</span>",7))return 0;
        at+=7;
    }
    if(div)at=skip_epub_spaces(p,at);
    const char *close=div?"</div>":"</p>";
    size_t close_size=strlen(close);
    if(p->len-at<close_size||memcmp(html+at,close,close_size))return 0;
    if(break_source)*break_source=source;
    return at+close_size;
}
/* Tabs directly after a raster stay on its index line until the next block. */
static int raster_indent_before_block(parser *p,const kl_core_document_resource *image,
                                      size_t image_end,size_t at,size_t next){
    if(!image||image->kind!=KL_CORE_RESOURCE_IMAGE||image->video||image_end!=at||
       !next_inline_image(p->html,p->len,image->source)||next>=p->len)return 0;
    tag boundary={0};
    int block=!read_tag(p,next,&boundary)&&!boundary.hidden&&
        !hidden_style(boundary.style)&&one_of(boundary.name,"body div p h1 h2 h3 h4 h5 h6");
    tag_free(&boundary);
    return block;
}
static int empty_tag(const tag *t){
    return t->self||one_of(t->name,"br img hr meta link input source area base col embed param track wbr");
}
static int handle_tag(parser *p,tag *t,size_t source){
    kl_core_document *d=p->doc;int rc=0;
    int caption=specialized_caption(t);
    int typed_note=(t->type&&(one_of("footnote",t->type)||one_of("endnote",t->type)))||
        (t->role&&(one_of("doc-footnote",t->role)||one_of("doc-endnote",t->role)))||
        (!strcmp(t->name,"aside")&&t->id&&!strncmp(t->id,"footnote",8));
    int caption_div=caption&&!strcmp(t->name,"div");
    int note_container=typed_note&&!caption_div&&note_wrapper(p,t);
    int side=one_of(t->name,"aside address");
    int side_wrapper=side&&!typed_note&&first_block_child(p,t,"ol ul p");
    int block=one_of(t->name,"p h1 h2 h3 h4 h5 h6 li blockquote pre figcaption")||
        (side&&!side_wrapper)||caption_div||note_container;
    int boundary=side||block||one_of(t->name,"div section article body hr");
    if(t->closing){
        if(!p->depth || strcmp(p->stack[p->depth-1].name,t->name)){
            if(!p->recovering)return -1;
            size_t found=p->depth;
            while(found && strcmp(p->stack[found-1].name,t->name))found--;
            if(!found)return 0; /* Stray closer: preserve original visible source. */
            while(p->depth>found){
                tag close={.closing=1,.end=t->end};
                strcpy(close.name,p->stack[p->depth-1].name);
                int rc=handle_tag(p,&close,source);if(rc)return rc;
            }
        }
        if(p->pending==1&&p->pending_end==source&&!strcmp(t->name,"a")&&nested_note_padding(p)){
            p->layout_space_source=p->pending_start;p->has_mark_break=1;
        }
        frame f=p->stack[--p->depth];
        if(f.svg_inline&&!strcmp(svg_local_name(f.name),"svg")&&
           (!p->depth||!p->stack[p->depth-1].svg_content))p->inline_svg_end=t->end;
        /* A text node's trailing space is kept by the index even when the
           paragraph boundary replaces it in the visible layout. */
        if(p->pending==1&&p->pending_end==source&&p->pending_start>f.source&&
           p->html[p->pending_start-1]!='>'&&!f.suppressed&&!f.translation_hidden&&
           (f.div_text||(one_of(t->name,"p h1 h2 h3 h4 h5 h6")&&f.block!=SIZE_MAX&&d->blocks[f.block].start<d->length))&&
           collapsed_text_space(p->html,p->pending_start,p->pending_end)&&save_collapsed_wire_space(p))return -2;
        if(!strcmp(t->name,"body")) p->body_depth--;
        if(f.block!=SIZE_MAX)d->blocks[f.block].end=(uint32_t)d->length;
        if(f.code_box)d->epub_codes[f.code_box-1].end=(uint32_t)d->length;
        if(!f.suppressed&&!f.translation_hidden&&one_of(t->name,"code pre"))p->code_segment=d->length;
        if(f.container!=SIZE_MAX)d->containers[f.container].style.end=d->length;
        if(f.resource!=SIZE_MAX)d->resources[f.resource].end=(uint32_t)d->length;
        if(f.owns_reference){
            if(reference_line(p,source))return -2;
            p->reference_open=0;
        }
        if(boundary&&!f.suppressed&&!f.translation_hidden){
            if(block||!strcmp(t->name,"div"))p->code_final_break=1;
            separator(p,2,source,t->end);
            /* An empty SVG paragraph may leave a local blank row. Its
               duplicate newline is absent from the native text stream. */
            if(f.contains_svg&&f.block!=SIZE_MAX&&d->blocks[f.block].start==d->length)
                p->layout_break_source=p->pending_start;
        }
        return 0;
    }
    if(!strcmp(t->name,"body")) {
        p->body_depth++;
        if(t->self || memcmp(p->html+source,"<body",5)) p->cloud_untrusted=1;
        else p->cloud_body=1;
    }
    /* Raw-content and non-HTML renderers are outside this coordinate subset. */
    int video=video_tag(t->name);
    /* Older imported markup can omit the closing tag. Keep subsequent
       chapter text readable when the strict parse has failed. */
    if(video&&p->recovering&&!t->self&&
       (p->video_tail||find_close(p->html,p->len,t->end,t->name)==p->len)){
        p->video_tail=1;t->self=1;
    }
    if(p->body_depth && one_of(t->name,"script style math object iframe canvas template noscript")) p->cloud_untrusted=1;
    int parent=p->depth ? p->stack[p->depth-1].suppressed : 0;
    /* The service keeps generated translations and simplified counterparts in
       the carrier. They are optional representations, not extra body text.
       Keep original source bytes/coordinates; this reader displays originals. */
    const kl_core_epub_translation_mark *mark_at=translation_at(p->translation_marks,p->mark_count,&p->mark_at,source);
    frame *inherited=p->depth?&p->stack[p->depth-1]:NULL;
    size_t previous_child=inherited?inherited->last_child:0;
    if(inherited){
        if(previous_child&&previous_child!=SIZE_MAX)
            d->epub_codes[previous_child-1].edges&=~KL_CORE_CODE_MARGIN_BOTTOM;
        inherited->last_child=SIZE_MAX;
    }
    int styled=mark_at||(inherited&&inherited->translation_css);
    unsigned mark=mark_at?mark_at->mode:inherited?inherited->translation_mode:0;
    int cht2s=mark_at?mark_at->cht2s:inherited?inherited->translation_cht2s:0;
    /* These class names come from imported EPUBs and remain part of their format. */
    int foreign=styled?mark==KL_CORE_MARK_NORMAL:class_token(t->classes,"wr-translation",14);
    int reference=styled?mark==KL_CORE_MARK_TRADITIONAL:class_token(t->classes,"wr-traditional",14);
    if(!styled&&inherited){
        foreign|=inherited->foreign_translation;
        reference|=inherited->translation_reference;
    }
    if(foreign&&p->body_depth&&!parent&&!t->hidden&&!hidden_style(t->style))d->native_foreign=1;
    if((mark==KL_CORE_MARK_SIMPLIFIED||(mark==KL_CORE_MARK_TRADITIONAL&&cht2s))&&p->body_depth&&!parent&&!t->hidden&&!hidden_style(t->style)&&
       p->doc->original_mode!=KL_CORE_EPUB_ORIGINAL_FOREIGN&&p->doc->original_mode!=KL_CORE_EPUB_ORIGINAL_NONE)
        d->native_cht2s=1;
    int simplified=!styled&&p->display!=KL_CORE_TEXT_SIMPLIFIED&&class_token(t->classes,"wr-simplified",13);
    if(p->epub_index&&simplified&&p->body_depth&&!parent&&!t->hidden&&!hidden_style(t->style))
        d->index_legacy_variants=1;
    int generated=!styled&&((p->display!=KL_CORE_TEXT_WITH_TRANSLATION&&p->display!=KL_CORE_TEXT_TRANSLATION_ONLY&&foreign)||
        (!p->epub_index&&simplified)||
        (p->display==KL_CORE_TEXT_SIMPLIFIED&&class_token(t->classes,"wr-traditional",14)));
    int variant=styled?(mark==KL_CORE_MARK_SIMPLIFIED||(mark==KL_CORE_MARK_TRADITIONAL&&cht2s)?(int)mark:0):
        p->cht2s_count&&!parent?cht2s_representation(p,t):0;
    if(variant<0)return -2;
    if(!styled)generated|=(variant==2&&p->display==KL_CORE_TEXT_SIMPLIFIED)||
                        (variant==3&&p->display!=KL_CORE_TEXT_SIMPLIFIED);
    while(p->hidden_at<p->hidden_count&&p->hidden_sources[p->hidden_at]<source)p->hidden_at++;
    if(p->hidden_at<p->hidden_count&&p->hidden_sources[p->hidden_at]==source)generated=1;
    int hidden=generated||t->hidden||hidden_style(t->style);
    int image=image_tag(t->name),svg_image=!strcmp(t->name,"image");
    int svg=p->depth?p->stack[p->depth-1].svg_raster:0;
    /* An SVG can reference ordinary raster resources. Walk visible groups
       within it, retaining the direct HTML img form used by some imports. */
    int raster=svg&&image&&(svg_image||svg==1)&&t->target;
    const char *svg_name=svg_local_name(t->name);
    int svg_tag=!strcmp(svg_name,"svg"),group_tag=!strcmp(svg_name,"g");
    int svg_content=inherited&&inherited->svg_content;
    int group=svg&&group_tag;
    int svg_root=svg_tag&&p->body_depth&&!parent&&!svg_content&&!hidden;
    size_t paired_end=raster&&svg_image?paired_svg_image_end(p,t):0;
    int svg_leaf=raster&&svg_image&&(t->self||paired_end)&&!hidden;
    int svg_supported=svg_root||svg_leaf||
        (svg_content&&!hidden&&(svg_tag||group_tag||svg_geometry(t->name)));
    if(svg_root){
        d->native_svg=1;
        for(int i=p->depth-1;i>=0;i--)if(p->stack[i].block!=SIZE_MAX){
            p->stack[i].contains_svg=svg_text_paragraph(p->stack[i].name);
            break;
        }
    }
    if(p->body_depth&&(svg_tag||svg_image||svg_content)&&!svg_supported)p->cloud_untrusted=1;
    int suppressed=(parent&&!raster)||hidden||svg_tag||one_of(t->name,"head script style template noscript iframe object math");
    int pre=(inherited&&inherited->pre)||!strcmp(t->name,"pre");
    int is_code=!strcmp(t->name,"code"),code=is_code||(inherited&&inherited->code);
    frame f={.suppressed=suppressed,.pre=pre,.code=code,.raw=video||one_of(t->name,"script style"),.block=SIZE_MAX,.resource=SIZE_MAX,.source=source,.container=SIZE_MAX};
    f.foreign_translation=foreign;f.translation_reference=reference||variant==KL_CORE_MARK_TRADITIONAL;
    f.translation_mode=mark;f.translation_css=styled;f.translation_cht2s=cht2s;
    f.translation_hidden=translation_hidden(mark,p->display,d->original_mode);
    int reference_svg=inherited&&inherited->reference_svg;
    f.reference_suppressed=(inherited&&inherited->reference_suppressed)||t->hidden||hidden_style(t->style)||
        one_of(t->name,"head script style template noscript iframe object math")||
        (reference_svg&&!svg_tag&&!group_tag&&!(image&&t->target));
    f.reference_svg=svg_tag||(reference_svg&&group_tag);
    if(p->reference_open&&!f.reference_suppressed){
        /* The native cursor splits explicit breaks and block media into
           paragraphs. Its single-glyph video paragraph is below the limit. */
        if((video||!strcmp(t->name,"br"))&&reference_line(p,t->end))return -2;
        if(image)reference_character(&p->reference,REFERENCE_IMAGE);
    }
    if(p->body_depth&&block&&!t->self&&f.translation_reference&&!f.reference_suppressed&&!p->reference_open&&
       (suppressed||f.translation_hidden)){
        f.owns_reference=1;
        p->reference_open=1;p->reference_start=d->length;p->reference_source=source;
        p->reference.bytes=p->reference.units=0;
        p->reference.space_in_run=0;
    }
    if(!hidden)f.svg_raster=group?2:p->body_depth&&(svg||!parent)&&svg_tag;
    f.svg_content=svg_tag||svg_content;
    /* In a direct paragraph child the native index keeps indentation only
       after the paragraph already has visible content. */
    f.svg_inline=svg_content?inherited->svg_inline:
        svg_root&&inherited&&inherited->block!=SIZE_MAX&&
        svg_text_paragraph(inherited->name)&&!pre&&!code&&
        d->blocks[inherited->block].start<d->length;
    if(svg_root&&f.svg_inline&&p->pending==1&&flush(p))return -2;
    f.content_start=t->end;
    memcpy(f.name,t->name,sizeof(f.name));
    /* SVG containers suppress their own text, but their raster children still
       provide the reading position for a link to the container. */
    if((svg_root||(!hidden&&svg&&(svg_tag||group_tag)))&&!f.translation_hidden&&
       add_anchor(p,t->id,d->length))return -2;
    if(t->style||t->stylesheet||!strcmp(t->name,"style"))d->warnings|=KL_CORE_DOC_STYLES_IGNORED;
    if(t->preferred_stylesheet&&t->target&&*t->target)d->warnings|=KL_CORE_DOC_LINKED_STYLES;
    if(one_of(t->name,"iframe object math canvas")||
       ((svg_tag||svg_content)&&!svg_supported))d->warnings|=KL_CORE_DOC_UNSUPPORTED;
    if(!suppressed&&!f.translation_hidden){
        if(one_of(t->name,"pre blockquote code"))d->quote_code_theme=1;
        if(p->body_depth&&!pre&&!code&&!strcmp(t->name,"div"))f.div_text=direct_block_text(p,t);
        if(!strcmp(t->name,"pre"))p->has_pre=1;
        if(is_code)p->has_code=1;
        if(boundary)separator(p,2,source,t->end);
        if(is_code&&pre&&inherited&&!inherited->code&&!t->self&&d->epub_code_count<ITEM_LIMIT){
            if(grow((void **)&d->epub_codes,&p->code_cap,d->epub_code_count,sizeof(*d->epub_codes),ITEM_LIMIT))return -2;
            unsigned edges=KL_CORE_CODE_MARGIN_BOTTOM|(previous_child?0:KL_CORE_CODE_MARGIN_TOP);
            d->epub_codes[d->epub_code_count++]=(kl_core_epub_code_box){(uint32_t)p->code_segment,
                (uint32_t)d->length,(uint32_t)source,700,(uint8_t)edges,KL_CORE_ALIGN_LEFT};
            f.code_box=inherited->last_child=d->epub_code_count;
        }
        if(is_code&&!t->self)p->code_segment=d->length;
        if(!block&&!t->self&&(side_wrapper||one_of(t->name,"body div section article"))&&d->container_count<ITEM_LIMIT){
            if(grow((void**)&d->containers,&p->container_cap,d->container_count,sizeof(*d->containers),ITEM_LIMIT))return -2;
            f.container=d->container_count++;
            d->containers[f.container]=(kl_core_document_container){.style={.start=d->length,.end=d->length},.source=(uint32_t)source};
        }
        if(block){
            /* A note wrapper groups its descendants without emitting an extra
               separator or changing the existing source coordinates. */
            if(inherited&&inherited->block!=SIZE_MAX&&one_of(inherited->name,"blockquote li")&&
               d->blocks[inherited->block].start==d->length)p->layout_break_source=p->pending_start;
            if(!note_container&&flush(p))return -2;
            if(!strcmp(t->name,"pre"))p->code_segment=d->length;
            if(t->id&&add_anchor(p,t->id,d->length))return -2;
            if(d->block_count>=ITEM_LIMIT)d->warnings|=KL_CORE_DOC_UNSUPPORTED;
        }
        if(block&&d->block_count<ITEM_LIMIT){
            if(grow((void**)&d->blocks,&p->block_cap,d->block_count,sizeof(*d->blocks),ITEM_LIMIT))return -2;
            f.block=d->block_count++;
            kl_core_block_kind kind=!strcmp(t->name,"pre")?KL_CORE_BLOCK_PRE:t->name[0]=='h'?KL_CORE_BLOCK_HEADING:
                typed_note||
                (t->classes&&(one_of("duokan-footnote-item",t->classes)||
                             (!strcmp(t->name,"p")&&(one_of("note",t->classes)||one_of("fncontent",t->classes)))))?KL_CORE_BLOCK_NOTE:
                (caption||!strcmp(t->name,"figcaption")||(t->classes&&(one_of("tuzhu",t->classes)||one_of("image-caption",t->classes)||one_of("caption",t->classes))))?KL_CORE_BLOCK_CAPTION:KL_CORE_BLOCK_PARAGRAPH;
            d->blocks[f.block]=(kl_core_document_block){(uint32_t)d->length,(uint32_t)d->length,(uint32_t)source,kind,
                kind==KL_CORE_BLOCK_HEADING?(unsigned)(t->name[1]-'0'):0,t->id};t->id=NULL;
            d->blocks[f.block].parent_source=p->depth?(uint32_t)p->stack[p->depth-1].source:UINT32_MAX;
            d->blocks[f.block].cht2s_variant=(unsigned)variant;
            d->blocks[f.block].foreign_translation=(unsigned)f.foreign_translation;
            d->blocks[f.block].translation_reference=(unsigned)f.translation_reference;
            if(kind==KL_CORE_BLOCK_HEADING){
                unsigned level=(unsigned)(t->name[1]-'0');
                const int sizes[]={1500,1300,1150,1000,1000,1000};
                d->blocks[f.block].style=(kl_core_heading_style){.level=level,.scale=sizes[level-1],.line_height=1800,
                    .align=1,.after=-500,.weight=6,.publisher=1};
            }
            if(kind==KL_CORE_BLOCK_CAPTION)d->blocks[f.block].style=(kl_core_heading_style){.level=1,.scale=750,.line_height=1000,.align=1,.paragraph=1};
        }
        if(p->body_depth&&!pre&&!code)empty_epub_break_end(p,t,&p->layout_break_source);
        if(!block && t->id && add_anchor(p,t->id,d->length))return -2;
        if(t->anchor_name && add_anchor(p,t->anchor_name,d->length))return -2;
        if(!pre&&!code&&p->pending==1&&p->pending_end==source&&native_wbr(p->html,source,t->end)){
            size_t after=t->end;
            while(after<p->len&&isspace((unsigned char)p->html[after]))after++;
            /* The native index keeps one collapsed whitespace run on each
               side of WBR. Keep their source ranges separate in layout too. */
            if(after>t->end&&after<p->len&&p->html[after]!='<'&&flush(p))return -2;
        }
        if(!strcmp(t->name,"br")){
            if(t->self&&t->end<p->len&&p->html[t->end]!='<'&&!pre&&!code)p->has_mark_break=1;
            if(p->pending==2&&!p->video_break){
                size_t prior=p->pending_start;
                int consecutive=prior<source&&source-prior>=3&&!memcmp(p->html+prior,"<br",3)&&
                    (p->html[prior+3]=='>'||p->html[prior+3]=='/'||isspace((unsigned char)p->html[prior+3]));
                if(flush(p))return -2;
                /* A standalone BR between blocks leaves a blank layout line,
                   while the native index has a single paragraph separator. */
                if(!pre&&!code&&(consecutive||(inherited&&one_of(inherited->name,"body div"))))
                    p->layout_break_source=source;
            }
            separator(p,2,source,t->end);
        }
        if(video)separator(p,2,source,t->end);
        if(image||video){
            int note=image&&t->classes&&one_of("qqreader-footnote",t->classes);
            /* Duokan imported EPUBs put a note.png image inside the noteref
               anchor. It is decoration, not a second image resource. */
            int under_note=0;
            for(int i=p->depth-1;i>=0;i--) if(p->stack[i].resource!=SIZE_MAX) {
                under_note=d->resources[p->stack[i].resource].kind==KL_CORE_RESOURCE_NOTEREF;break;
            }
            if(under_note) {
                /* Duokan wraps the visible note marker in an <img> whose alt is
                   the only text. Emit a compact marker so the resource has a
                   non-empty source span for layout hit-testing. */
                if(flush(p))return -2;
                const char *label="注";size_t at=0,len=strlen(label);uint32_t cp;
                if(!strcmp(t->name,"img")&&t->target&&*t->target&&save_note_image_wire(p))return -2;
                while(at<len){if(kl_core_utf8_next(label,len,&at,&cp))return -1;if(emit(p,cp,source,t->end))return -2;}
                f.resource=SIZE_MAX;
            } else {
                if(flush(p)||add_resource(p,t,source,note?KL_CORE_RESOURCE_NOTEREF:KL_CORE_RESOURCE_IMAGE,&f.resource))return -2;
                kl_core_document_resource *picture=f.resource==SIZE_MAX?NULL:&d->resources[f.resource];
                if(picture)picture->video=video;
                d->native_video|=video;
                if(picture&&!note){
                    picture->image_active=t->image_active;
                    for(int depth=p->depth-1;depth>=0;depth--){
                        if(!strcmp(p->stack[depth].name,"a")){picture->image_linked=1;break;}
                    }
                }
                const char *label=picture?picture->label:t->label;
                /* Both EPUB note encodings render a single marker. Keep the
                   image's alt in resource.label for the note popup, not in the
                   selected body text; each marker maps to its original img tag. */
                if(note&&t->self&&!strcmp(t->name,"img")&&picture&&picture->target&&*picture->target&&save_note_image_wire(p))return -2;
                const char *parts[]={video?"【视频】":note?"注":"【图片",!video&&!note&&label&&*label?"：":"",
                    !video&&!note&&label?label:"",video||note?"":"】"};
                for(unsigned i=0;i<4;i++){
                    size_t at=0,len=strlen(parts[i]);uint32_t cp;
                    while(at<len){
                        if(kl_core_utf8_next(parts[i],len,&at,&cp))return -1;
                        if(emit(p,cp,source,paired_end?paired_end:t->end))return -2;
                        if(raster)d->units[d->unit_count-1].cloud=KL_CORE_CLOUD_UNSUPPORTED;
                    }
                }
                if(picture)picture->end=(uint32_t)d->length;
                f.resource=SIZE_MAX;
            }
            if(video){separator(p,2,source,t->end);p->video_break=1;}
        } else if(!strcmp(t->name,"a")&&t->target){
            if(flush(p))return -2;
            int note=t->classes&&(one_of("duokan-footnote",t->classes)||
                one_of("noteref",t->classes)||one_of("fnanchor",t->classes));
            kl_core_resource_kind kind=(t->type&&one_of("noteref",t->type))||
                (t->role&&one_of("doc-noteref",t->role))||note?KL_CORE_RESOURCE_NOTEREF:KL_CORE_RESOURCE_LINK;
            const char prefix[]="footnote://";
            if(!strncmp(t->target,prefix,sizeof(prefix)-1)){
                const char *encoded=t->target+sizeof(prefix)-1;size_t length=strlen(encoded);
                char *decoded=malloc(length+1);if(!decoded)return -2;
                if(kl_core_document_url_decode(encoded,length,decoded,length+1,1))free(decoded);
                else{free(t->label);t->label=decoded;kind=KL_CORE_RESOURCE_TEXT_NOTE;}
            }
            rc=add_resource(p,t,source,kind,&f.resource);
            if(rc)return rc;
        }
    }
    if(paired_end)f.suppressed=1;
    if(empty_tag(t)){
        if(f.block!=SIZE_MAX)d->blocks[f.block].end=(uint32_t)d->length;
        if(f.resource!=SIZE_MAX)d->resources[f.resource].end=(uint32_t)d->length;
    } else {
        if(p->depth>=DEPTH_LIMIT)return -2;p->stack[p->depth++]=f;
    }
    return 0;
}
/* Match the official parser's span grouping: entities, lowercase ligature
   letters, and punctuation runs share one coordinate. No DOM text count is
   substituted for a source coordinate. This pass is linear in source+units. */
static int ligature(uint32_t cp) { return cp=='i'||cp=='f'||cp=='t'||cp=='j'||cp=='l'; }
static int punctuation(uint32_t cp) {
    const uint32_t list[]={0x3001,0x3002,0xff0c,0xff1a,0xff1b,0xff1f,'[',']',0x3010,0x3011,0x300c,0x300d,0xff08,0xff09,0x201c,0x201d,0x300a,0x300b};
    for(size_t i=0;i<sizeof(list)/sizeof(list[0]);i++) if(cp==list[i]) return 1;
    return 0;
}
static int entity_group(const char *html,size_t len,size_t at,size_t *end) {
    if(html[at]!='&') return 0;
    size_t i=at+1; int numeric=i<len && html[i]=='#'; if(numeric) i++;
    while(i<len && (numeric?(html[i]>='0'&&html[i]<='9'):
          ((html[i]>='a'&&html[i]<='z')||(html[i]>='A'&&html[i]<='Z')||(html[i]>='0'&&html[i]<='9')||html[i]=='_'))) i++;
    if(i<len && html[i]==';') { *end=i+1; return 1; } return 0;
}
static int js_space(uint32_t cp) {
    return cp==' '||cp=='\t'||cp=='\r'||cp=='\n'||cp=='\f'||cp==0xb||cp==0xa0||cp==0x1680||
           (cp>=0x2000&&cp<=0x200a)||cp==0x2028||cp==0x2029||cp==0x202f||cp==0x205f||cp==0x3000||cp==0xfeff;
}
static int cloud_white_tag(const char *name) {
    return one_of(name,"body abbr address area article aside audio b bdi bdo big blockquote br caption center cite code col colgroup dd del details div dl dt em font footer h1 h2 h3 h4 h5 h6 header hr i img ins li mark nav ol p pre s section small span sub sup strong table tbody td tfoot th thead tr tt u ul video");
}
static uint32_t source_units(const char *html,size_t first,size_t last) {
    uint32_t count=0,cp; while(first<last) { if(kl_core_utf8_next(html,last,&first,&cp)) return 0; count+=cp>0xffff?2u:1u; } return count;
}
static void cloud_assign(kl_core_document *d,size_t *index,size_t source,uint32_t coordinate,int white_only) {
    while(*index<d->unit_count && d->units[*index].source==source) {
        kl_core_document_unit *u=&d->units[(*index)++];
        if(u->cloud!=KL_CORE_CLOUD_SKIP && u->cloud!=KL_CORE_CLOUD_UNSUPPORTED) u->cloud=white_only?KL_CORE_CLOUD_SKIP:coordinate;
    }
}
static void cloud_index(kl_core_document *d,const char *html,size_t len) {
    size_t at=0,index=0,group_end=0,segment_start=SIZE_MAX,segment_end=0;
    uint32_t source16=0,canonical=0,group16=0,run16=0; int run=0,all_space=0;
    parser input={.doc=d,.html=html,.len=len};
    while(at<len) {
        if(html[at]=='<') {
            if(!markup_open(html,len,at)){
                /* FilterXSS's handling of literal '<' has not been proved for
                   cloud offsets. Local byte anchors remain exact. */
                d->cloud_supported=0;
                for(size_t i=0;i<d->unit_count;i++)d->units[i].cloud=KL_CORE_CLOUD_UNSUPPORTED;
                return;
            }
            cloud_assign(d,&index,at,source16,0);
            size_t end=at+1;
            if(at+4<=len && !memcmp(html+at,"<!--",4)) {
                end=at+4; while(end+3<=len && memcmp(html+end,"-->",3)) end++;
                end+=3;
            } else if(at+2<len && (html[at+1]=='!'||html[at+1]=='?')) {
                char quote=0; while(end<len) { char c=html[end++]; if(quote) { if(c==quote)quote=0; }
                    else if(c=='\''||c=='"')quote=c; else if(c=='>')break; }
            } else {
                tag t; int rc=read_tag(&input,at,&t);
                if(rc) { tag_free(&t); d->cloud_supported=0; return; }
                end=t.end; int white=cloud_white_tag(t.name); tag_free(&t);
                if(white) { source16+=source_units(html,at,end); canonical=source16;
                    run=0; group_end=0; at=end; continue; }
            }
            if(end>len) { d->cloud_supported=0; return; }
            uint32_t count=source_units(html,at,end); source16+=count;
            /* Unknown tags and comments are removed by this FilterXSS configuration.
               Coordinates restart from the original position at each known tag. */
            at=end; continue;
        }
        size_t end=at; uint32_t cp; if(kl_core_utf8_next(html,len,&end,&cp)) return;
        int type=ligature(cp)?1:punctuation(cp)?2:0;
        if(!type||type!=run) run16=canonical;
        run=type;
        size_t entity_end=0;
        if(entity_group(html,len,at,&entity_end)) { group_end=entity_end; group16=canonical; }
        uint32_t coordinate=at<group_end?group16:type?run16:canonical;
        int white_only=0;
        if(js_space(cp)||cp=='&') {
            if(at<segment_start||at>=segment_end) {
                segment_start=at;
                while(segment_start && html[segment_start-1]!='>' && html[segment_start-1]!='<') segment_start--;
                segment_end=at; while(segment_end<len && html[segment_end]!='<') segment_end++;
                all_space=1; size_t scan=segment_start;
                while(scan<segment_end) {
                    uint32_t value; size_t used=0,next=scan;
                    int decoded=entity(html+scan,segment_end-scan,&used,&value);
                    if(decoded==1) next=scan+used;
                    else if(kl_core_utf8_next(html,segment_end,&next,&value)) { all_space=0; break; }
                    if(!js_space(value)) { all_space=0; break; } scan=next;
                }
            }
            white_only=all_space;
        }
        cloud_assign(d,&index,at,coordinate,white_only);
        uint32_t width=cp>0xffff?2u:1u; source16+=width; canonical+=width; at=end;
    }
    d->source_utf16_length=source16;
}
typedef struct { int align,align_explicit,before,after;unsigned spacing,flags;int rank[28]; int scale,line_height,weight,rule,right_rule_width,vertical,image_baseline,italic,family,gray,kl_core_translate,kl_core_cht2s,float_side,margin_left,margin_right,decoration,indent_units,hyphens; kl_core_image_sizing sizing; int list_kind; unsigned list_depth,list_owner; int32_t list_next; unsigned quote_theme,code_theme,flow_scale;
    } image_css;
static int css_list_kind(const char *value,int shorthand){
    static const struct { const char *name;int kind; } types[]={
        {"none",KL_CORE_LIST_NONE},{"disc",KL_CORE_LIST_DISC},{"circle",KL_CORE_LIST_CIRCLE},{"square",KL_CORE_LIST_SQUARE},
        {"decimal",KL_CORE_LIST_DECIMAL},{"decimal-leading-zero",KL_CORE_LIST_DECIMAL_ZERO},
        {"lower-alpha",KL_CORE_LIST_LOWER_ALPHA},{"lower-latin",KL_CORE_LIST_LOWER_ALPHA},
        {"upper-alpha",KL_CORE_LIST_UPPER_ALPHA},{"upper-latin",KL_CORE_LIST_UPPER_ALPHA},
        {"lower-greek",KL_CORE_LIST_LOWER_GREEK},{"lower-roman",KL_CORE_LIST_LOWER_ROMAN},{"upper-roman",KL_CORE_LIST_UPPER_ROMAN}
    };
    while(*value){
        size_t len=strcspn(value," \t\r\n");
        for(size_t i=0;i<sizeof(types)/sizeof(*types);i++)
            if(same(value,len,types[i].name)&&(shorthand||!value[len]))return types[i].kind;
        if(!shorthand)return KL_CORE_LIST_UNSET;
        value+=len;while(isspace((unsigned char)*value))value++;
    }
    return KL_CORE_LIST_UNSET;
}
static int class_token(const char *list,const char *key,size_t n) {
    if(!list)return 0;while(*list){while(isspace((unsigned char)*list))list++;const char *end=list;while(*end&&!isspace((unsigned char)*end))end++;if((size_t)(end-list)==n&&!memcmp(list,key,n))return 1;list=end;}return 0;
}
static int selector_rank(const char *s,size_t n,const tag *t) {
    while(n&&isspace((unsigned char)*s)){s++;n--;}while(n&&isspace((unsigned char)s[n-1]))n--;
    if(!n)return 0;
    size_t at=0;int rank=0;
    if(at<n&&s[at]=='*')at++;
    else if(at<n&&isalpha((unsigned char)s[at])){size_t start=at;while(at<n&&name_char((unsigned char)s[at]))at++;if(t&&!same(s+start,at-start,t->name))return 0;rank=1;}
    while(at<n){char kind=s[at++];if(kind!='.'&&kind!='#')return 0;size_t start=at;while(at<n&&(isalnum((unsigned char)s[at])||s[at]=='_'||s[at]=='-'))at++;if(at==start)return 0;
        if(kind=='.'){if(t&&!class_token(t->classes,s+start,at-start))return 0;rank+=10;}
        else {if(t&&(!t->id||strlen(t->id)!=at-start||memcmp(t->id,s+start,at-start)))return 0;rank+=100;}
    }return rank?rank:1;
}
/* Lengths are nonnegative px or milli-em encoded as a negative integer. */
static int css_length(const char *s,int *out) {
    uint64_t value=0;unsigned decimals=0;int point=0,digits=0;
    while(*s&&((*s>='0'&&*s<='9')||*s=='.')){if(*s=='.'){if(point)return -1;point=1;s++;continue;}digits=1;if(value>512000)return -1;value=value*10+(unsigned)(*s++-'0');if(point&&++decimals>3)return -1;}
    if(!digits)return -1;while(decimals++<3)value*=10;
    if(!strcmp(s,"em")){if(value>8000)return -1;*out=-(int)value;return 0;}
    if(*s&&strcmp(s,"px"))return -1;if(!*s&&value)return -1;if(value>512000)return -1;*out=(int)(value/1000);return 0;
}
static void css_set(image_css *c,unsigned property,int value,int rank) {
    if(c->rank[property]>rank)return;c->rank[property]=rank;
    if(!property){c->align=value;c->align_explicit=1;}else if(property==1){c->before=value;c->spacing|=1;}else {c->after=value;c->spacing|=2;}
}
static int css_line_height(const char *s,int *out) {
    if(!strcmp(s,"normal")){*out=1200;return 0;}
    char *end;double value=strtod(s,&end);if(end==s||!(value>0))return -1;
    if(!strcmp(end,"%"))value*=10;
    else if(!strcmp(end,"em")||!strcmp(end,"rem")||!*end)value*=1000;
    else return -1;
    if(value<500||value>4000)return -1;*out=(int)(value+0.5);return 0;
}
static int css_font_scale(const char *s,int *out) {
    static const struct {const char *name;int scale;} sizes[]={
        {"xx-small",600},{"x-small",750},{"small",889},{"medium",1000},
        {"large",1200},{"x-large",1500},{"xx-large",2000}
    };
    for(size_t i=0;i<sizeof(sizes)/sizeof(*sizes);i++){
        if(!strcmp(s,sizes[i].name)){*out=sizes[i].scale;return 0;}
    }
    char *end;
    double value=strtod(s,&end);
    if(end==s||!(value>=0))return -1;
    if(!strcmp(end,"px")||!strcmp(end,"pt")){
        /* APK default_epub.css starts at 14px, equivalent to 10.5pt.
           Use the same ratio to let the reader's font size and PPI scale it. */
        double relative=value/(!strcmp(end,"px")?14.0:10.5);
        if(relative>3.0)return -1;
        *out=relative<8.0/14.0?571:(int)(relative*1000+0.5);
        return 0;
    }
    if(!strcmp(end,"%"))value/=100;
    else if(strcmp(end,"em")&&strcmp(end,"rem"))return -1;
    if(value<0.5||value>3.0)return -1;
    *out=(int)(value*1000+0.5);
    return 0;
}
static int css_text_indent(const char *s,int *out) {
    char *unit;
    double cells=strtod(s,&unit);
    if(unit==s||!(cells>=-1e6&&cells<=1e6))return -1;
    if(!strcmp(unit,"px"))cells/=14.0;
    else if(!strcmp(unit,"pt"))cells/=10.5;
    else if(strcmp(unit,"em")&&strcmp(unit,"rem")&&(*unit||cells!=0))return -1;
    if(cells<0)cells=0;
    if(cells>8)cells=8;
    *out=1+(int)(cells*1000+0.5);
    return 0;
}
static int css_image_length(const char *s,int *out,int *percent) {
    *percent=0;
    if(!strcmp(s,"auto")||!strcmp(s,"none")){*out=0;return 0;}
    char *end;double value=strtod(s,&end);
    if(end==s||!(value>0))return -1;
    if(!strcmp(end,"%")&&value<=1000){*percent=1;*out=-(int)(value*1000+0.5);return 0;}
    if(!strcmp(end,"em")&&value<=64){*out=-(int)(value*1000+0.5);return 0;}
    if(!strcmp(end,"px")&&value<=65535){*out=(int)(value+0.5);return 0;}
    return -1;
}
static int css_font_family(const char *name){
    static const char *const families[KL_CORE_GLYPH_FAMILY_COUNT]={
        [KL_CORE_GLYPH_FAMILY_BODY]="系统字体",
        [KL_CORE_GLYPH_FAMILY_DEFAULT]="默认字体",
        [KL_CORE_GLYPH_FAMILY_SANS]="思源黑体",
        [KL_CORE_GLYPH_FAMILY_SERIF]="思源宋体",
        [KL_CORE_GLYPH_FAMILY_MONO]="monospace",
        [KL_CORE_GLYPH_FAMILY_FANG_SONG]="方正仿宋",
        [KL_CORE_GLYPH_FAMILY_FANG_ZI_JI]="方正字迹",
        [KL_CORE_GLYPH_FAMILY_YOU_SONG]="方正悠宋",
        [KL_CORE_GLYPH_FAMILY_JIN_KAI]="仓耳今楷",
        [KL_CORE_GLYPH_FAMILY_YUN_HEI]="仓耳云黑"
    };
    for(unsigned i=0;i<KL_CORE_GLYPH_FAMILY_COUNT;i++)
        if(!strcmp(name,families[i]))return (int)i;
    if(one_of(name,"serif songti Songti simsun SimSun 宋体 宋體 华文中宋 華文中宋 DK-SONGTI"))
        return KL_CORE_GLYPH_FAMILY_SERIF;
    if(one_of(name,"sans-serif heiti Heiti simhei SimHei songhei 黑体 黑體 DK-HEITI")||
       !strcmp(name,"PingFang SC"))
        return KL_CORE_GLYPH_FAMILY_SANS;
    if(one_of(name,"kaiti simkai 楷体 FZKai-Z03S"))return KL_CORE_GLYPH_FAMILY_JIN_KAI;
    if(one_of(name,"fangsong 仿宋 FZFangSong-Z02S"))return KL_CORE_GLYPH_FAMILY_FANG_SONG;
    return -1;
}
static int css_text_gray(const char *value){
    if(!strcmp(value,"gray")||!strcmp(value,"grey"))return 128;
    if(!strcmp(value,"black"))return 0;
    if(!strcmp(value,"white"))return 255;
    if(*value!='#')return -1;
    size_t n=strlen(++value);
    if(n!=3&&n!=6)return -1;
    unsigned rgb[3];
    for(int i=0;i<3;i++){
        int a=hex_digit((unsigned char)*value++),b=n==6?hex_digit((unsigned char)*value++):a;
        if(a<0||b<0)return -1;
        rgb[i]=(unsigned)(16*a+b);
    }
    return (int)((299*rgb[0]+587*rgb[1]+114*rgb[2]+500)/1000);
}
static void css_side_margin(image_css *c,unsigned side,const char *value,int priority){
    int distance;
    if(priority<c->rank[21+side]||css_length(value,&distance))return;
    c->rank[21+side]=priority;
    if(side)c->margin_right=distance;else c->margin_left=distance;
}
static void css_declarations(image_css *c,const char *s,size_t n,int rank,int ignore_font_family,int glyph_only) {
    size_t at=0;
    while(at<n){while(at<n&&(isspace((unsigned char)s[at])||s[at]==';'))at++;size_t key=at;while(at<n&&s[at]!=':'&&s[at]!=';')at++;if(at==n)break;if(s[at]!=':'){at++;continue;}
        size_t key_end=at;while(key_end>key&&isspace((unsigned char)s[key_end-1]))key_end--;at++;while(at<n&&isspace((unsigned char)s[at]))at++;size_t first=at;while(at<n&&s[at]!=';')at++;size_t end=at;while(end>first&&isspace((unsigned char)s[end-1]))end--;
        if(end-first>=128)continue;char value[128];memcpy(value,s+first,end-first);value[end-first]=0;
        char *important=strstr(value,"!important");int priority=rank;if(important){*important=0;while(important>value&&isspace((unsigned char)important[-1]))*--important=0;priority+=100000;}
        int font_family=same(s+key,key_end-key,"font-family");
        if(font_family&&ignore_font_family)continue;
        if(glyph_only&&!font_family&&!same(s+key,key_end-key,"font-style")&&
           !same(s+key,key_end-key,"font-weight")&&!same(s+key,key_end-key,"text-decoration"))continue;
        if(!font_family)for(char *v=value;*v;v++)*v=(char)tolower((unsigned char)*v);
        if(same(s+key,key_end-key,"float")&&priority>=c->rank[20]){
            int side=!strcmp(value,"left")?1:!strcmp(value,"right")?2:!strcmp(value,"none")?0:-1;
            if(side>=0){c->rank[20]=priority;c->float_side=side;}
        }
        for(unsigned i=0;i<2;i++){
            const char *margin=i?"margin-right":"margin-left";
            if(same(s+key,key_end-key,margin))css_side_margin(c,i,value,priority);
        }
        if(same(s+key,key_end-key,"wr-translate")||same(s+key,key_end-key,"wr-cht2s")){
            int mode=!strcmp(value,"traditional")?KL_CORE_MARK_TRADITIONAL:
                !strcmp(value,"simplified")?KL_CORE_MARK_SIMPLIFIED:!strcmp(value,"normal")?KL_CORE_MARK_NORMAL:0;
            int foreign=same(s+key,key_end-key,"wr-translate");
            unsigned field=foreign?18:19;
            if(priority>=c->rank[field]){
                if(foreign)c->kl_core_translate=mode;else c->kl_core_cht2s=mode;
                c->rank[field]=priority;
            }
        }
        const char *dimensions[]={"width","height","max-width","max-height"};
        int *lengths[]={&c->sizing.width,&c->sizing.height,&c->sizing.max_width,&c->sizing.max_height};
        for(unsigned i=0;i<4;i++)if(same(s+key,key_end-key,dimensions[i])&&priority>=c->rank[10+i]){
            int length,percent;if(!css_image_length(value,&length,&percent)){
                *lengths[i]=length;c->sizing.percent=(c->sizing.percent&~(1u<<i))|((unsigned)percent<<i);c->rank[10+i]=priority;
            }
        }
        if(same(s+key,key_end-key,"font-style")&&priority>=c->rank[15]&&
           (!strcmp(value,"italic")||!strcmp(value,"oblique")||!strcmp(value,"normal"))){
            c->italic=strcmp(value,"normal")!=0;c->rank[15]=priority;
        }
        if(font_family&&priority>=c->rank[16]){
            char *v=value;int family=-1;
            while(*v){
                char *end=v+strcspn(v,",");
                char *a=v,*b=end;while(a<b&&isspace((unsigned char)*a))a++;
                while(b>a&&isspace((unsigned char)b[-1]))b--;
                if(b-a>=2&&(*a=='"'||*a==39)&&b[-1]==*a){a++;b--;}
                char saved=*b;*b=0;
                family=css_font_family(a);
                *b=saved;
                if(family>=0)break;
                v=*end?end+1:end;
            }
            if(family>=0){c->family=family;c->rank[16]=priority;}
        }
        if(same(s+key,key_end-key,"color")&&priority>=c->rank[17]){
            int gray=css_text_gray(value);
            if(gray>=0){c->gray=gray;c->rank[17]=priority;}
        }
        int factor;
        if(same(s+key,key_end-key,"font-size")&&priority>=c->rank[6]&&!css_font_scale(value,&factor)){c->scale=factor;c->rank[6]=priority;}
        if(same(s+key,key_end-key,"vertical-align")&&priority>=c->rank[14]){
            c->vertical=!strcmp(value,"super")?KL_CORE_GLYPH_RAISED:
                !strcmp(value,"sub")?KL_CORE_GLYPH_LOWERED:0;
            c->image_baseline=!strcmp(value,"baseline");
            c->rank[14]=priority;
        }
        if(same(s+key,key_end-key,"text-decoration")&&priority>=c->rank[23]){
            unsigned decoration=0;
            if(class_token(value,"underline",9))decoration|=KL_CORE_GLYPH_UNDERLINE;
            if(class_token(value,"line-through",12))decoration|=KL_CORE_GLYPH_STRIKE;
            if(decoration||!strcmp(value,"none")){c->decoration=(int)decoration;c->rank[23]=priority;}
        }
        if(same(s+key,key_end-key,"line-height")&&!css_line_height(value,&factor)&&priority>=c->rank[7]){c->line_height=factor;c->rank[7]=priority;}
        if(same(s+key,key_end-key,"font-weight")&&priority>=c->rank[8]){
            int weight=one_of(value,"normal lighter")?0:one_of(value,"bold bolder")?6:-1;
            if(*value&&strlen(value)<=4&&value[strspn(value,"0123456789")]==0) {
                int numeric=atoi(value);
                if(numeric>=1&&numeric<=1000)weight=numeric>=600?6:0;
            }
            if(weight>=0){c->weight=weight;c->rank[8]=priority;}
        }
        if((same(s+key,key_end-key,"border-left")||same(s+key,key_end-key,"border-left-width"))&&priority>=c->rank[9]){
            char first[128];size_t length=strcspn(value," ");memcpy(first,value,length);first[length]=0;int width;
            if(!strcmp(first,"none")||!css_length(first,&width)){
                c->rule=(c->rule&~KL_CORE_HEADING_RULE_LEFT)|(strcmp(first,"none")&&width?KL_CORE_HEADING_RULE_LEFT:0);
                c->rank[9]=priority;
            }
        }
        if((same(s+key,key_end-key,"border-right")||same(s+key,key_end-key,"border-right-width"))&&priority>=c->rank[27]){
            int width=0,found=0,disabled=0;
            for(const char *at=value;*at;){
                at+=strspn(at," \t");if(!*at)break;
                size_t length=strcspn(at," \t");
                char part[128];memcpy(part,at,length);part[length]=0;
                if(!strcmp(part,"none")||!strcmp(part,"hidden"))disabled=1;
                if(!css_length(part,&width))found=1;
                at+=length;
            }
            if(disabled||found){
                c->right_rule_width=disabled?0:width;
                c->rule=(c->rule&~KL_CORE_HEADING_RULE_RIGHT)|(c->right_rule_width?KL_CORE_HEADING_RULE_RIGHT:0);
                c->rank[27]=priority;
            }
        }
        unsigned flag=0,mask=0,property=0;
        if(same(s+key,key_end-key,"qrfullpage")){
            mask=KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_STRETCH|KL_CORE_IMAGE_CROP;property=3;
            if(!strcmp(value,"1"))flag=KL_CORE_IMAGE_FULL_PAGE;
            else if(!strcmp(value,"2"))flag=KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_STRETCH;
            else if(!strcmp(value,"3"))flag=KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_CROP;
        }
        if(same(s+key,key_end-key,"qrbleed")){
            mask=KL_CORE_IMAGE_BLEED_LEFT|KL_CORE_IMAGE_BLEED_RIGHT|KL_CORE_IMAGE_BLEED_TOP|KL_CORE_IMAGE_BLEED_BOTTOM;property=4;
            if(class_token(value,"left",4))flag|=KL_CORE_IMAGE_BLEED_LEFT;
            if(class_token(value,"right",5))flag|=KL_CORE_IMAGE_BLEED_RIGHT;
            if(class_token(value,"top",3))flag|=KL_CORE_IMAGE_BLEED_TOP;
            if(class_token(value,"bottom",6))flag|=KL_CORE_IMAGE_BLEED_BOTTOM;
        }
        if(mask&&priority>=c->rank[property]){c->flags=(c->flags&~mask)|flag;c->rank[property]=priority;}
        if(same(s+key,key_end-key,"text-align")){
            int align=!strcmp(value,"left")||!strcmp(value,"start")?KL_CORE_ALIGN_LEFT:
                !strcmp(value,"right")||!strcmp(value,"end")?KL_CORE_ALIGN_RIGHT:
                !strcmp(value,"center")?KL_CORE_ALIGN_CENTER:!strcmp(value,"justify")?KL_CORE_ALIGN_JUSTIFY:-1;
            if(align>=0)css_set(c,0,align,priority);
        }
        else if(same(s+key,key_end-key,"text-indent")&&priority>=c->rank[24]){
            int indent;if(!css_text_indent(value,&indent)){c->indent_units=indent;c->rank[24]=priority;}
        }
        else if(same(s+key,key_end-key,"hyphens")&&priority>=c->rank[25]){
            int mode=!strcmp(value,"auto")?1:
                !strcmp(value,"none")||!strcmp(value,"manual")?2:!strcmp(value,"inherit")?0:-1;
            if(mode>=0){c->hyphens=mode;c->rank[25]=priority;}
        }
        else if((same(s+key,key_end-key,"list-style-type")||same(s+key,key_end-key,"list-style"))&&priority>=c->rank[26]){
            int kind=css_list_kind(value,same(s+key,key_end-key,"list-style"));
            if(kind||!strcmp(value,"inherit")){c->list_kind=kind;c->rank[26]=priority;}
        }
        else if(same(s+key,key_end-key,"margin-top")||same(s+key,key_end-key,"margin-bottom")){int gap;if(!css_length(value,&gap))css_set(c,same(s+key,key_end-key,"margin-top")?1:2,gap,priority);}
        else if(same(s+key,key_end-key,"margin")){char *tokens[4];unsigned count=0;char *v=value;while(*v&&count<4){while(isspace((unsigned char)*v))v++;if(!*v)break;tokens[count++]=v;while(*v&&!isspace((unsigned char)*v))v++;if(*v)*v++=0;}while(isspace((unsigned char)*v))v++;
            if(count&&!*v){int gap;if(!css_length(tokens[0],&gap))css_set(c,1,gap,priority);if(!css_length(tokens[count>=3?2:0],&gap))css_set(c,2,gap,priority);
                const char *right=tokens[count>=2?1:0],*left=tokens[count==4?3:count>=2?1:0];
                css_side_margin(c,0,left,priority);css_side_margin(c,1,right,priority);
                if(count>=2){int l=!strcmp(left,"auto"),r=!strcmp(right,"auto");if(l||r)css_set(c,0,l&&r?0:l?2:1,priority);}}
        }
    }
}
typedef struct {const char *selector,*body;size_t selector_len,body_len;int glyph_only;} css_rule;
static size_t css_rules(const char *sheet,size_t n,css_rule *out,size_t capacity) {
    size_t count=0;
    size_t at=n>=3&&!memcmp(sheet,"\xef\xbb\xbf",3)?3:0,rules=0;
    while(at<n&&rules++<2048){while(at<n&&isspace((unsigned char)sheet[at]))at++;if(at+2<=n&&!memcmp(sheet+at,"/*",2)){at+=2;while(at+2<=n&&memcmp(sheet+at,"*/",2))at++;at=at+2<=n?at+2:n;continue;}
        if(n-at>=8&&same(sheet+at,8,"@charset")){
            const char *end=memchr(sheet+at,';',n-at);
            if(!end)break;at=(size_t)(end-sheet)+1;continue;
        }
        size_t selector=at;while(at<n&&sheet[at]!='{')at++;if(at==n)break;size_t open=at++,body=at;int depth=1;char quote=0;
        while(at<n&&depth){char ch=sheet[at++];if(quote){if(ch=='\\'&&at<n)at++;else if(ch==quote)quote=0;}else if(ch=='\''||ch=='"')quote=ch;else if(ch=='{')depth++;else if(ch=='}')depth--;}
        if(depth)break;if(sheet[selector]=='@')continue;
        size_t item=selector;while(item<open){size_t end=item;while(end<open&&sheet[end]!=',')end++;if(count==capacity)return count;out[count++]=(css_rule){sheet+item,sheet+body,end-item,at-body-1};item=end+1;}
    }return count;
}
/* Bound selector/attribute/declaration bytes inspected across the chapter,
   not elapsed host time. Repeated tag identities reuse the computed cascade. */
#define CSS_WORK_BUDGET (8u*1024u*1024u)
#define CSS_MEMO_SLOTS 32u
typedef struct {char name[32],*id,*classes;int valid,parent_align,parent_explicit;image_css value;} css_memo;
static int cht2s_declaration(const char *s,size_t n,int *important){
    int result=0;*important=0;
    while(n){
        const char *end=memchr(s,';',n);size_t len=end?(size_t)(end-s):n;
        const char *colon=memchr(s,':',len);
        const char *key=s;while(colon&&key<colon&&isspace((unsigned char)*key))key++;
        const char *key_end=colon;while(key_end&&key_end>key&&isspace((unsigned char)key_end[-1]))key_end--;
        if(colon&&same(key,(size_t)(key_end-key),"wr-cht2s")){
            const char *value=colon+1,*stop=s+len;
            while(value<stop&&isspace((unsigned char)*value))value++;
            while(stop>value&&isspace((unsigned char)stop[-1]))stop--;
            int priority=stop-value>=10&&same(stop-10,10,"!important");
            if(priority){stop-=10;while(stop>value&&isspace((unsigned char)stop[-1]))stop--;}
            int parsed=same(value,(size_t)(stop-value),"traditional")?KL_CORE_MARK_TRADITIONAL:
                same(value,(size_t)(stop-value),"simplified")?KL_CORE_MARK_SIMPLIFIED:
                same(value,(size_t)(stop-value),"normal")?KL_CORE_MARK_NORMAL:KL_CORE_MARK_NO_TRANSLATION;
            if(parsed&&priority>=*important){result=parsed;*important=priority;}
        }
        if(!end)break;n-=len+1;s=end+1;
    }
    return result;
}
static int cht2s_representation(parser *p,const tag *t){
    size_t attributes=strlen(t->name)+(t->id?strlen(t->id):0)+(t->classes?strlen(t->classes):0)+1;
    int best=0,result=0;
    for(size_t i=0;i<p->cht2s_count;i++){
        const cht2s_rule *rule=p->cht2s+i;size_t cost=rule->length+attributes;
        if(cost>p->cht2s_budget)return -1;p->cht2s_budget-=cost;
        int rank=selector_rank(rule->selector,rule->length,t);
        if(!rank)continue;
        if(rule->important)rank+=100000;
        if(rank>=best){best=rank;result=rule->representation;}
    }
    int important=0,inline_variant=t->style?cht2s_declaration(t->style,strlen(t->style),&important):0;
    if(inline_variant&&10000+important*100000>=best)result=inline_variant;
    return result;
}
static void css_memo_free(css_memo *memo){for(unsigned i=0;i<CSS_MEMO_SLOTS;i++){free(memo[i].id);free(memo[i].classes);}}
static int descendant_rank(const css_rule *rule,const tag *current,const tag *ancestors,size_t depth){
    const char *s=rule->selector;size_t end=rule->selector_len;
    while(end&&isspace((unsigned char)s[end-1]))end--;
    int rank=0;const tag *t=current;
    while(end){
        size_t begin=end;
        while(begin&&!isspace((unsigned char)s[begin-1]))begin--;
        int part=selector_rank(s+begin,end-begin,t);
        while(!part&&t!=current&&depth){t=&ancestors[--depth];part=selector_rank(s+begin,end-begin,t);}
        if(!part||rank>50000-part)return 0;
        rank+=part;end=begin;while(end&&isspace((unsigned char)s[end-1]))end--;
        if(end){
            if(!depth)return 0;
            t=&ancestors[--depth];
        }
    }
    return rank;
}
static int css_sheet(image_css *c,const css_rule *rules,size_t count,const tag *t,
                     const tag *ancestors,size_t depth,int descendants,size_t *budget,int reader_prose){
    size_t attributes=strlen(t->name)+(t->id?strlen(t->id):0)+(t->classes?strlen(t->classes):0)+1;
    for(size_t i=0;i<count;i++){
        size_t cost=rules[i].selector_len+rules[i].body_len+attributes;
        if(descendants){
            for(size_t j=0;j<depth;j++){
                const tag *a=&ancestors[j];
                cost+=strlen(a->name)+(a->id?strlen(a->id):0)+(a->classes?strlen(a->classes):0)+rules[i].selector_len;
            }
        }
        if(cost>*budget){*budget=0;return -1;}*budget-=cost;
        int rank=descendants?descendant_rank(&rules[i],t,ancestors,depth):
            selector_rank(rules[i].selector,rules[i].selector_len,t);
        if(rank)css_declarations(c,rules[i].body,rules[i].body_len,rank,reader_prose&&rank==1,rules[i].glyph_only);
    }return 0;
}
static int css_cached(image_css *c,const css_rule *rules,size_t count,const tag *t,
                      const tag *ancestors,size_t depth,int descendants,size_t *budget,css_memo *memo,unsigned *next,
                      int reader_prose){
    if(!count)return 0;if(!*budget)return -1;
    if(descendants)return css_sheet(c,rules,count,t,ancestors,depth,1,budget,reader_prose);
    const char *id=t->id?t->id:"",*classes=t->classes?t->classes:"";int parent=c->align,explicit=c->align_explicit;
    for(unsigned i=0;i<CSS_MEMO_SLOTS;i++)if(memo[i].valid&&memo[i].parent_align==parent&&memo[i].parent_explicit==explicit&&
        !strcmp(memo[i].name,t->name)&&!strcmp(memo[i].id,id)&&!strcmp(memo[i].classes,classes)){*c=memo[i].value;return 0;}
    if(css_sheet(c,rules,count,t,NULL,0,0,budget,reader_prose))return -1;
    char *saved_id=malloc(strlen(id)+1),*saved_classes=malloc(strlen(classes)+1);
    if(!saved_id||!saved_classes){free(saved_id);free(saved_classes);return 0;}
    strcpy(saved_id,id);strcpy(saved_classes,classes);css_memo *entry=&memo[(*next)++%CSS_MEMO_SLOTS];
    free(entry->id);free(entry->classes);*entry=(css_memo){.id=saved_id,.classes=saved_classes,.valid=1,.parent_align=parent,.parent_explicit=explicit,.value=*c};strcpy(entry->name,t->name);return 0;
}
static int add_glyph_style(kl_core_glyph_style_span **spans,size_t *count,size_t *capacity,
                           size_t start,size_t end,kl_core_glyph_style_span style){
    kl_core_glyph_style_span *last=*count?&(*spans)[*count-1]:NULL;
    if(last&&last->end==start&&last->scale==style.scale&&last->flags==style.flags&&
       last->family==style.family&&last->gray==style.gray&&last->translated==style.translated&&
       last->line_height==style.line_height&&last->paragraph==style.paragraph&&
       last->code_align==style.code_align&&last->code_crlf==style.code_crlf){
        last->end=(uint32_t)end;return 0;
    }
    if(grow((void **)spans,capacity,*count,sizeof(**spans),KL_CORE_DOCUMENT_MAX_UNITS))return -1;
    style.start=(uint32_t)start;style.end=(uint32_t)end;
    (*spans)[(*count)++]=style;return 0;
}
static int prose_ink(const kl_core_document *doc,size_t start,size_t end,size_t *resource){
    while(start<end){
        /* Replaced content has its own drawing style. A marker emitted by
           an image or footnote tag may have no corresponding text style run. */
        if(*resource<doc->resource_count){
            const kl_core_document_resource *r=&doc->resources[*resource];
            if(r->end<=start||r->kind==KL_CORE_RESOURCE_LINK){(*resource)++;continue;}
            if(r->start<=start){start=r->end;continue;}
        }
        uint32_t cp;
        if(kl_core_utf8_next(doc->text,end,&start,&cp))return 1;
        if(!js_space(cp))return 1;
    }
    return 0;
}

/* A publisher span that wraps an entire ordinary paragraph sets its base
   face. Localized runs beside body text keep their authored family. */
static void normalize_paragraph_families(const kl_core_document *doc,kl_core_glyph_style_span *spans,size_t count){
    size_t first=0,resource=0;
    for(size_t i=0;i<doc->block_count;i++){
        const kl_core_document_block *block=&doc->blocks[i];
        if(!block->reader_prose_family||block->start>=block->end)continue;
        while(first<count&&spans[first].end<=block->start)first++;
        size_t j=first,at=block->start;
        unsigned family=0;
        for(;j<count&&spans[j].start<block->end;j++){
            const kl_core_glyph_style_span *span=&spans[j];
            if(span->start<at||span->end>block->end||prose_ink(doc,at,span->start,&resource))break;
            if(prose_ink(doc,span->start,span->end,&resource)){
                if(!span->family||span->family==KL_CORE_GLYPH_FAMILY_MONO||(family&&family!=span->family))break;
                family=span->family;
            }
            at=span->end;
        }
        if(family&&(j==count||spans[j].start>=block->end)&&!prose_ink(doc,at,block->end,&resource))
            for(size_t k=first;k<j;k++)if(spans[k].family==family)spans[k].family=KL_CORE_GLYPH_FAMILY_BODY;
    }
}

static kl_core_glyph_style_span glyph_style(const tag *t,const image_css *css,kl_core_glyph_style_span inherited,int block){
    kl_core_glyph_style_span span=inherited;
    unsigned scale=span.scale?span.scale:1000;
    unsigned vertical=KL_CORE_GLYPH_RAISED|KL_CORE_GLYPH_LOWERED;
    if(css->rank[14])span.flags=(span.flags&~vertical)|css->vertical;
    else if(!strcmp(t->name,"sup"))span.flags=(span.flags&~vertical)|KL_CORE_GLYPH_RAISED;
    else if(!strcmp(t->name,"sub"))span.flags=(span.flags&~vertical)|KL_CORE_GLYPH_LOWERED;
    if(!block&&css->rank[6])scale=scale*(unsigned)css->scale/1000;
    else if(one_of(t->name,"sup sub"))scale=scale*800/1000;
    if(scale<500)scale=500;
    if(scale>2400)scale=2400;
    span.scale=scale==1000?0:scale;
    if(css->rank[8])
        span.flags=(span.flags&~(KL_CORE_GLYPH_BOLD|KL_CORE_GLYPH_NORMAL_WEIGHT))|
            (css->weight?KL_CORE_GLYPH_BOLD:KL_CORE_GLYPH_NORMAL_WEIGHT);
    else if(one_of(t->name,"b strong")){
        span.flags &= ~KL_CORE_GLYPH_NORMAL_WEIGHT;
        span.flags |= KL_CORE_GLYPH_BOLD;
    }
    if(css->rank[15])span.flags=(span.flags&~KL_CORE_GLYPH_ITALIC)|(css->italic?KL_CORE_GLYPH_ITALIC:0);
    else if(one_of(t->name,"i em"))span.flags|=KL_CORE_GLYPH_ITALIC;
    unsigned decoration=KL_CORE_GLYPH_UNDERLINE|KL_CORE_GLYPH_STRIKE;
    if(css->rank[23])span.flags=(span.flags&~decoration)|css->decoration;
    else if(one_of(t->name,"a u"))span.flags|=KL_CORE_GLYPH_UNDERLINE;
    else if(!strcmp(t->name,"del"))span.flags|=KL_CORE_GLYPH_STRIKE;
    if(specialized_caption(t))span.family=KL_CORE_GLYPH_FAMILY_FANG_SONG;
    else if(css->rank[16])span.family=(uint8_t)css->family;
    else if(one_of(t->name,"code pre tt kbd samp"))span.family=KL_CORE_GLYPH_FAMILY_MONO;
    if(css->rank[7])span.line_height=(uint16_t)css->line_height;
    span.paragraph=!strcmp(t->name,"p");
    if(specialized_caption(t)){
        span.flags|=KL_CORE_GLYPH_COLOR;span.gray=128;
    }else if(css->rank[17]){
        span.flags|=KL_CORE_GLYPH_COLOR;span.gray=(uint8_t)css->gray;
    }else if(!strcmp(t->name,"a")){
        span.flags|=KL_CORE_GLYPH_COLOR;span.gray=css_text_gray("#2262a3");
    }
    return span;
}
static kl_core_heading_style paragraph_style(const image_css *css){
    if(!css->align_explicit&&!css->indent_units&&css->hyphens!=2&&!css->spacing&&
       !css->rank[21]&&!css->rank[22]&&!css->rule)return (kl_core_heading_style){0};
    return (kl_core_heading_style){.level=1,.scale=1000,.line_height=1000,
        .align=css->align_explicit?css->align:KL_CORE_ALIGN_JUSTIFY,
        .before=css->before,.after=css->after,.spacing=css->spacing,.paragraph=1,
        .indent_units=css->indent_units,.ordinary=1,.no_hyphens=css->hyphens==2,
        .left_margin=css->margin_left,.right_margin=css->margin_right,
        .rule=css->rule,.right_rule_width=css->right_rule_width,
        .side_spacing=(css->rank[21]?1u:0u)|(css->rank[22]?2u:0u)};
}
static int scan_styles(kl_core_document *document,const char *html,size_t len,char **embedded,size_t *embedded_len,
                       kl_core_stylesheet_link_fn visit,void *context) {
    /* Walk actual tags: a style-looking string in a comment, attribute or
       script is not a stylesheet. read_tag also handles quoted '>' bytes. */
    parser scan={.doc=document,.html=html,.len=len};
    for(size_t at=0;at<len;){
        if(!markup_open(html,len,at)){at++;continue;}
        if(at+4<=len&&!memcmp(html+at,"<!--",4)){at+=4;while(at+3<=len&&memcmp(html+at,"-->",3))at++;at=at+3<=len?at+3:len;continue;}
        if(at+2<=len&&(html[at+1]=='!'||html[at+1]=='?')){const char *end=memchr(html+at,'>',len-at);at=end?(size_t)(end-html)+1:len;continue;}
        tag t;if(read_tag(&scan,at,&t)){tag_free(&t);return -1;}at=t.end;
        if(visit&&!t.closing&&t.preferred_stylesheet&&t.target&&*t.target&&
           visit(t.target,context)){tag_free(&t);return -1;}
        if(!t.closing&&!t.self&&one_of(t.name,"script style")){
            size_t end=find_close(html,len,at,t.name);
            if(embedded&&!strcmp(t.name,"style")&&end<len){
                size_t n=end-at;
                if(n+1>512u*1024-*embedded_len){tag_free(&t);return -1;}
                char *next=realloc(*embedded,*embedded_len+n+1);
                if(!next){tag_free(&t);return -1;}
                *embedded=next;memcpy(next+*embedded_len,html+at,n);
                *embedded_len+=n;next[(*embedded_len)++]='\n';
            }at=end;
        }tag_free(&t);
    }
    return 0;
}
int kl_core_document_stylesheet_links(const char *html,size_t len,kl_core_stylesheet_link_fn visit,void *context) {
    kl_core_document document={0};
    return !html||len>KL_CORE_DOCUMENT_MAX_HTML||!visit?-1:scan_styles(&document,html,len,NULL,NULL,visit,context);
}
static int document_styles(kl_core_document *d,const char *html,size_t len,const char *css,size_t css_len,
                           int collect,int theme,int use_reader_base,int book_styles,const char *publisher,size_t publisher_len) {
    if(!d||!html||len>KL_CORE_DOCUMENT_MAX_HTML||css_len>512u*1024||(!css&&css_len)||
       publisher_len>96u*1024||(!publisher&&publisher_len))return -1;
    d->warnings&=~KL_CORE_DOC_STYLE_BUDGET;
    char *embedded=NULL;size_t embedded_len=0;
    if(scan_styles(d,html,len,&embedded,&embedded_len,NULL,NULL)){free(embedded);return -1;}
    /* Native EPUBs have a small set of publisher styles ahead of book CSS. */
    static const char epub_theme[]=
        "h1{font-size:1.5em}h2{font-size:1.4em}h3{font-size:1.3em}"
        "h4{font-size:1.2em}h5{font-size:1.1em}h6{font-size:1em}"
        "center{text-align:center}"
        ".copyRightTitle{font-size:1.5em!important;font-family:思源宋体!important;color:#373737!important}"
        ".firstTitle{font-size:1.5em!important;font-family:思源宋体!important}"
        ".secondTitle{font-size:1.4em!important;margin-top:.83em!important;font-family:思源宋体!important}"
        ".thirdTitle{font-size:1.3em!important;margin-top:1em!important;font-family:思源宋体!important}"
        ".fourthTitle{font-size:1.2em!important;margin-top:1.33em!important;font-family:思源宋体!important}"
        ".fifthTitle{font-size:1.1em!important;margin-top:1.67em!important;font-family:思源宋体!important}"
        ".sixthTitle{font-size:1em!important;margin-top:2.33em!important;font-family:思源宋体!important}"
        ".conQuot{font-weight:normal!important;margin:0 0 .2em!important;font-family:方正仿宋!important}"
        ".subHead{text-indent:2em!important}";
    enum { author_rules=2048, theme_rules=16 };
    css_rule *rules=calloc(author_rules+theme_rules,sizeof(*rules));if(!rules){free(embedded);return -1;}
    size_t theme_count=theme?css_rules(epub_theme,sizeof(epub_theme)-1,rules,theme_rules):0;
    size_t rule_count=css_rules(css,css_len,rules+theme_count,author_rules);
    size_t glyph_start=theme_count+rule_count;
    rule_count+=css_rules(publisher,publisher_len,rules+theme_count+rule_count,author_rules-rule_count);
    rule_count+=css_rules(embedded,embedded_len,rules+theme_count+rule_count,author_rules-rule_count);
    rule_count+=theme_count;
    if(!book_styles){
        size_t kept=glyph_start;
        for(size_t i=glyph_start;i<rule_count;i++){
            image_css text={0};
            css_declarations(&text,rules[i].body,rules[i].body_len,1,0,1);
            if(!text.rank[8]&&!text.rank[15]&&!text.rank[16]&&!text.rank[23])continue;
            rules[kept]=rules[i];
            rules[kept++].glyph_only=1;
        }
        rule_count=kept;
    }
    int descendants=0;
    for(size_t i=0;i<rule_count&&!descendants;i++){
        const char *key=rules[i].selector;size_t n=rules[i].selector_len;
        while(n&&isspace((unsigned char)*key)){key++;n--;}
        while(n&&isspace((unsigned char)key[n-1]))n--;
        for(size_t j=0;j<n;j++)if(isspace((unsigned char)key[j])){descendants=1;break;}
    }
    css_memo memo[CSS_MEMO_SLOTS]={0};unsigned memo_next=0;size_t budget=CSS_WORK_BUDGET;
    image_css stack[DEPTH_LIMIT],block[DEPTH_LIMIT];
    unsigned char font_scope[DEPTH_LIMIT];tag ancestors[DEPTH_LIMIT];kl_core_glyph_style_span inline_style[DEPTH_LIMIT]={0};
    kl_core_glyph_style_span *spans=NULL;size_t span_count=0,span_cap=0,unit=0;
    size_t depth=0,at=0,index=0,block_index=0,container_index=0,code_index=0,crlf_index=0,mark_cap=0;parser input={.doc=d,.html=html,.len=len};int result=0;
    while(at<len){
        if(!markup_open(html,len,at)){
            size_t start=at;do{at++;}while(at<len&&!markup_open(html,len,at));
            kl_core_glyph_style_span run=depth?inline_style[depth-1]:(kl_core_glyph_style_span){0};
            unsigned base=depth?stack[depth-1].flow_scale:0;
            if(base&&base!=1000){
                unsigned scale=(run.scale?run.scale:1000)*1000u/base;
                run.scale=scale==1000?0:scale<500?500:scale>2400?2400:scale;
            }
            int verbatim=theme&&depth&&(stack[depth-1].code_theme||run.code_align);
            if(run.scale||run.flags||run.family||run.gray||run.translated||verbatim){
                while(unit<d->unit_count&&d->units[unit].source<start)unit++;
                while(unit<d->unit_count&&d->units[unit].source<at){
                    const kl_core_document_unit *u=&d->units[unit++];
                    size_t from=u->text,to=unit<d->unit_count?d->units[unit].text:d->length;
                    while(crlf_index<d->code_crlf_count&&d->code_crlf[crlf_index]<from)crlf_index++;
                    run.code_crlf=verbatim&&crlf_index<d->code_crlf_count&&d->code_crlf[crlf_index]==from;
                    if(add_glyph_style(&spans,&span_count,&span_cap,from,to,run)){result=-1;break;}
                }
                if(result)break;
            }
            continue;
        }
        if(at+4<=len&&!memcmp(html+at,"<!--",4)){at+=4;while(at+3<=len&&memcmp(html+at,"-->",3))at++;at=at+3<=len?at+3:len;continue;}
        if(at+2<=len&&(html[at+1]=='!'||html[at+1]=='?')){const char *end=memchr(html+at,'>',len-at);at=end?(size_t)(end-html)+1:len;continue;}
        tag t;int rc=read_tag(&input,at,&t);if(rc){tag_free(&t);result=-1;break;}size_t source=at;at=t.end;
        if(t.closing){
            if(depth&&strcmp(ancestors[depth-1].name,t.name)){
                size_t match=depth;while(match&&strcmp(ancestors[match-1].name,t.name))match--;
                if(match)while(depth>match)tag_free(&ancestors[--depth]);
                else{tag_free(&t);continue;}
            }
            if(depth)tag_free(&ancestors[--depth]);
            tag_free(&t);continue;
        }
        int inherited=depth?stack[depth-1].align:1,explicit=depth?stack[depth-1].align_explicit:0;
        image_css style={.align=inherited,.align_explicit=explicit};
        /* Ignore default paragraph font rules before the cascade so even
           important defaults cannot hide a more specific publisher family. */
        int reader_prose=use_reader_base&&!strcmp(t.name,"p");
        if(css_cached(&style,rules,rule_count,&t,ancestors,depth,descendants,&budget,memo,&memo_next,reader_prose)){
            style=(image_css){.align=inherited,.align_explicit=explicit};d->warnings|=KL_CORE_DOC_STYLE_BUDGET|KL_CORE_DOC_STYLES_IGNORED;
        }
        /* The theme's important rules outrank inline attributes. A
           publisher stylesheet can replace them with an important rule. */
        int important_size=style.rank[6]>=100000?style.scale:0;
        int pre_before=style.rank[1]>=100000?style.before:-1000;
        int pre_after=style.rank[2]>=100000?style.after:-1000;
        int quote_indent=style.rank[24]>=100000?style.indent_units:1;
        if(t.style)css_declarations(&style,t.style,strlen(t.style),10000,0,!book_styles);
        /* The reader sets the imported EPUB's base size and font. Keep
           local styles for titles, captions and other authored emphasis. */
        if(use_reader_base&&one_of(t.name,"html body"))style.rank[6]=style.rank[16]=0;
        int special_font=(depth&&font_scope[depth-1])||
            one_of(t.name,"h1 h2 h3 h4 h5 h6 blockquote figcaption caption cite pre code kbd samp tt");
        if(!book_styles&&!special_font&&style.family!=KL_CORE_GLYPH_FAMILY_MONO&&
           one_of(t.name,"html body main article section div p li dl dt dd table tr th td"))
            style.rank[16]=0;
        if(depth&&!style.rank[24])style.indent_units=stack[depth-1].indent_units;
        if(depth&&!style.hyphens)style.hyphens=stack[depth-1].hyphens;
        int ol=!strcmp(t.name,"ol"),ul=!strcmp(t.name,"ul"),li=!strcmp(t.name,"li");
        if(depth){
            style.list_depth=stack[depth-1].list_depth;style.list_owner=stack[depth-1].list_owner;
            if(!style.list_kind&&((!ol&&!ul)||style.rank[26]))style.list_kind=stack[depth-1].list_kind;
        }
        if(ol||ul){
            style.list_depth++;style.list_owner=(unsigned)depth;
            style.list_next=t.has_ordinal?t.ordinal:1;
            if(!style.list_kind)style.list_kind=ol?KL_CORE_LIST_DECIMAL:KL_CORE_LIST_DISC;
        }
        int32_t ordinal=0;
        if(li){
            image_css *list=style.list_depth?&stack[style.list_owner]:NULL;
            ordinal=t.has_ordinal?t.ordinal:list?list->list_next:0;
            if(list)list->list_next=ordinal<INT32_MAX?ordinal+1:ordinal;
        }
        int quote=theme&&!strcmp(t.name,"blockquote"),pre=theme&&!strcmp(t.name,"pre");
        int code=theme&&!strcmp(t.name,"code");
        if(code&&!style.rank[0]){style.align=KL_CORE_ALIGN_LEFT;style.align_explicit=1;}
        if(theme&&depth){
            style.quote_theme=stack[depth-1].quote_theme;
            style.code_theme=stack[depth-1].code_theme;
            style.flow_scale=stack[depth-1].flow_scale;
        }
        style.quote_theme|=quote;
        style.code_theme|=pre;
        if(quote||pre){
            if(!style.rank[0]){style.align=KL_CORE_ALIGN_LEFT;style.align_explicit=1;}
            if(!style.rank[16]){style.family=KL_CORE_GLYPH_FAMILY_MONO;style.rank[16]=1;}
            if(!style.rank[25])style.hyphens=2;
            if(!style.indent_units)style.indent_units=1;
        }
        if(style.quote_theme&&!strcmp(t.name,"p"))style.indent_units=quote_indent;
        if(pre){style.before=pre_before;style.after=pre_after;style.spacing|=3u;}
        int local_translation=style.rank[18]||style.rank[19];
        int inherited_translation=depth&&(stack[depth-1].rank[18]||stack[depth-1].rank[19]);
        /* Each property inherits independently, including an explicit value
           the APK parsed as null. Resolve priority after finding both. */
        if(depth&&!style.rank[18]){
            style.kl_core_translate=stack[depth-1].kl_core_translate;style.rank[18]=stack[depth-1].rank[18];
        }
        if(depth&&!style.rank[19]){
            style.kl_core_cht2s=stack[depth-1].kl_core_cht2s;style.rank[19]=stack[depth-1].rank[19];
        }
        unsigned mode=style.kl_core_translate?style.kl_core_translate:style.kl_core_cht2s;
        if(collect&&local_translation){
            if(grow((void **)&d->translation_marks,&mark_cap,d->translation_mark_count,sizeof(*d->translation_marks),KL_CORE_DOCUMENT_MAX_UNITS)){
                tag_free(&t);result=-1;break;
            }
            d->translation_marks[d->translation_mark_count++]=(kl_core_epub_translation_mark){(uint32_t)source,mode,!style.kl_core_translate&&style.kl_core_cht2s};
        }

        image_css parent=depth?block[depth-1]:(image_css){.align=1};
        if(image_tag(t.name)||video_tag(t.name)){
            while(index<d->resource_count&&d->resources[index].source<source)index++;
            if(index<d->resource_count&&d->resources[index].source==source&&d->resources[index].kind==KL_CORE_RESOURCE_IMAGE){
                kl_core_document_resource *r=&d->resources[index];
                r->flags=(style.flags|parent.flags)&~KL_CORE_IMAGE_FIT_WIDTH;
                if(style.image_baseline)r->flags|=KL_CORE_IMAGE_BASELINE;
                if(style.sizing.width==-100000&&(style.sizing.percent&1))r->flags|=KL_CORE_IMAGE_FIT_WIDTH;
                if((t.id&&!strcmp(t.id,"fullscreen"))||
                   (!style.rank[3]&&(t.fullpage||class_token(t.classes,"qqreader-fullimg",16))))
                    r->flags|=KL_CORE_IMAGE_FULL_PAGE;
                if(t.keepfit&&!style.rank[3]){
                    r->flags &= ~KL_CORE_IMAGE_CROP;
                    r->flags |= KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_STRETCH;
                }
                r->align=style.align_explicit&&style.align!=KL_CORE_ALIGN_JUSTIFY?style.align:KL_CORE_ALIGN_CENTER;
                r->spacing=style.spacing|parent.spacing;
                r->space_before=style.spacing&1?style.before:parent.before;r->space_after=style.spacing&2?style.after:parent.after;
                r->sizing=style.sizing;
                r->float_side=style.rank[20]?style.float_side:t.image_align;
                if(r->float_side){
                    int inside=r->float_side==1;
                    int distance=inside?style.margin_right:style.margin_left;
                    r->float_gap=style.rank[21+inside]?distance:t.image_align==r->float_side?3:10;
                    r->align=r->float_side;
                }else r->float_gap=0;
            }
        }
        while(block_index<d->block_count&&d->blocks[block_index].source<source)block_index++;
        if(block_index<d->block_count&&d->blocks[block_index].source==source&&d->blocks[block_index].kind==KL_CORE_BLOCK_HEADING){
            size_t b=block_index;
            kl_core_heading_style *h=&d->blocks[b].style;
            /* Reapply from semantic defaults so repeated style loads are stable. */
            const int sizes[]={1500,1300,1150,1000,1000,1000};
            h->scale=style.rank[6]?style.scale:sizes[h->level-1];
            h->line_height=style.rank[7]?style.line_height:1800;
            h->weight=style.rank[8]?style.weight:6;h->align=style.align;h->rule=style.rule;
            h->right_rule_width=style.right_rule_width;
            h->before=style.spacing&1?style.before:0;h->after=style.spacing&2?style.after:-500;h->spacing=style.spacing;
            h->indent_units=style.indent_units;
            h->no_hyphens=style.hyphens==2;
        }
        kl_core_heading_style *flow=NULL;
        if(block_index<d->block_count&&d->blocks[block_index].source==source&&
           (d->blocks[block_index].kind==KL_CORE_BLOCK_PARAGRAPH||d->blocks[block_index].kind==KL_CORE_BLOCK_PRE)){
            flow=&d->blocks[block_index].style;
            *flow=paragraph_style(&style);flow->preformatted=pre;
            d->blocks[block_index].reader_prose_family=!book_styles&&!special_font&&
                d->blocks[block_index].kind==KL_CORE_BLOCK_PARAGRAPH;
            flow->reader_indent=reader_prose&&!style.quote_theme&&!style.code_theme&&!style.list_depth&&
                                (book_styles||!style.indent_units);
        }
        if(li&&block_index<d->block_count&&d->blocks[block_index].source==source){
            kl_core_heading_style *box=&d->blocks[block_index].style;
            box->list=(kl_core_epub_list_item){ordinal,style.list_kind?style.list_kind:KL_CORE_LIST_DISC,style.list_depth};
        }
        while(container_index<d->container_count&&d->containers[container_index].source<source)container_index++;
        if(container_index<d->container_count&&d->containers[container_index].source==source){
            kl_core_heading_style *box=&d->containers[container_index].style;
            size_t start=box->start,end=box->end;
            *box=paragraph_style(&style);box->start=start;box->end=end;flow=box;
        }
        if(block_index<d->block_count&&d->blocks[block_index].source==source&&d->blocks[block_index].kind==KL_CORE_BLOCK_CAPTION){
            if(specialized_caption(&t)){
                /* The bundled reader theme marks these publisher captions as important. */
                d->blocks[block_index].style=(kl_core_heading_style){.level=1,.scale=750,.line_height=1400,
                    .align=0,.before=-400,.after=-1000,.spacing=3,.paragraph=1,.gray=128,
                    .line_height_explicit=1,.caption_margin=-400,.no_hyphens=style.hyphens==2};
            }else{
                int default_scale=theme&&!strcmp(t.name,"figcaption")?1000:750;
                int scale=style.rank[6]?style.scale:default_scale;
                d->blocks[block_index].style=(kl_core_heading_style){.level=1,.scale=scale,
                    .line_height=style.rank[7]?style.line_height:1000,.align=style.align,.before=style.before,
                    .after=style.after,.spacing=style.spacing,.paragraph=1,.line_height_explicit=style.rank[7]!=0,
                    .indent_units=style.indent_units,.no_hyphens=style.hyphens==2};
            }
        }
        int block_style=block_index<d->block_count&&d->blocks[block_index].source==source&&
            (d->blocks[block_index].kind==KL_CORE_BLOCK_HEADING||d->blocks[block_index].kind==KL_CORE_BLOCK_CAPTION);
        kl_core_glyph_style_span run=glyph_style(&t,&style,depth?inline_style[depth-1]:(kl_core_glyph_style_span){0},block_style);
        if(quote&&!style.rank[6])run.scale=900;
        if(pre)run.scale=important_size?important_size:700;
        if(style.code_theme&&!pre&&one_of(t.name,"code span")){
            /* A PRE's font rule also covers its code and span children. */
            run.scale=important_size?important_size:700;
        }
        if(code||run.code_align)run.code_align=(uint8_t)(style.align+1);
        if(code){
            while(code_index<d->epub_code_count&&d->epub_codes[code_index].source<source)code_index++;
            if(code_index<d->epub_code_count&&d->epub_codes[code_index].source==source){
                d->epub_codes[code_index].scale=(uint16_t)(run.scale?run.scale:1000);
                d->epub_codes[code_index].align=(uint8_t)style.align;
            }
        }
        if(block_style)style.flow_scale=0;
        if(flow&&flow->level&&(style.quote_theme||style.code_theme)){
            flow->scale=run.scale?run.scale:1000;
            style.flow_scale=(unsigned)flow->scale;
        }
        if(local_translation||inherited_translation)run.translated=mode==KL_CORE_MARK_NORMAL;
        else if(class_token(t.classes,"wr-translation",14))run.translated=1;
        int raw=one_of(t.name,"script style");if(raw)at=find_close(html,len,at,t.name);
        if(!t.self&&!one_of(t.name,"br img hr meta link input source area base col embed param track wbr")){
            if(depth>=DEPTH_LIMIT){tag_free(&t);result=-1;break;}stack[depth]=style;block[depth]=one_of(t.name,"p div figure")?style:parent;inline_style[depth]=run;
            font_scope[depth]=(unsigned char)special_font;
            ancestors[depth++]=t;continue;
        }tag_free(&t);
    }
    while(depth)tag_free(&ancestors[--depth]);
    if(result)free(spans);
    else{
        if(!book_styles)normalize_paragraph_families(d,spans,span_count);
        free(d->glyph_styles);d->glyph_styles=spans;d->glyph_style_count=span_count;
    }
    css_memo_free(memo);free(rules);free(embedded);return result;
}
int kl_core_document_image_styles(kl_core_document *d,const char *html,size_t len,const char *css,size_t css_len) {
    return document_styles(d,html,len,css,css_len,0,0,0,1,NULL,0);
}
int kl_core_document_epub_styles(kl_core_document *d,const char *html,size_t len,const char *css,size_t css_len) {
    return document_styles(d,html,len,css,css_len,0,1,0,1,NULL,0);
}
int kl_core_document_imported_epub_styles(kl_core_document *d,const char *html,size_t len,const char *css,size_t css_len) {
    return document_styles(d,html,len,css,css_len,0,d&&d->quote_code_theme,1,1,NULL,0);
}
int kl_core_document_epub_stylesheet(kl_core_document *d,const char *html,size_t len,const char *css,size_t css_len,
                               const char *publisher,size_t publisher_len) {
    return document_styles(d,html,len,css,css_len,0,0,1,0,publisher,publisher_len);
}

static void cloud_index_text(kl_core_document *d,const char *text,size_t len){
    size_t at=0,index=0;uint32_t coordinate=0,cp;
    while(at<len){
        size_t source=at;
        if(kl_core_utf8_next(text,len,&at,&cp)){d->cloud_supported=0;return;}
        cloud_assign(d,&index,source,coordinate,0);
        coordinate+=cp>0xffff?2u:1u;
    }
    d->source_utf16_length=coordinate;
}
static int empty_code_break(const parser *p,size_t next){
    const kl_core_document *d=p->doc;
    if(p->pending==1||d->length!=p->code_segment||
       (p->pending!=2&&d->length&&d->text[d->length-1]!='\n'))return 0;
    /* LF-only code buffers can end directly or through inline closers.
       An additional real character belongs to the buffer and is kept. */
    const char *html=p->html;
    for(unsigned depth=0;depth<DEPTH_LIMIT&&next<p->len&&html[next]=='<';depth++){
        size_t name=next+1;
        int closing=name<p->len&&html[name]=='/';
        name+=(unsigned)closing;
        size_t end=name;
        while(end<p->len&&isalpha((unsigned char)html[end]))end++;
        if(end==p->len||end==name||!(isspace((unsigned char)html[end])||html[end]=='>'||html[end]=='/'))return 0;
        if(same(html+name,end-name,"code")||same(html+name,end-name,"pre"))return 1;
        if(!closing)return 0;
        while(end<p->len&&isspace((unsigned char)html[end]))end++;
        if(end==p->len||html[end]!='>')return 0;
        next=end+1;
    }
    return 0;
}
static void index_mark_breaks(kl_core_document *doc,const char *html,size_t len);
static int document_parse(const char *html,size_t len,kl_core_document *out,int literal_text,int recovering,kl_core_text_display display,
    kl_core_epub_original_mode original,const uint32_t *hidden,size_t hidden_count,const cht2s_rule *cht2s,size_t cht2s_count,
    const kl_core_epub_translation_mark *marks,size_t mark_count,int epub_index){
    if(!out)return -1;memset(out,0,sizeof(*out));
    if(!html||len>KL_CORE_DOCUMENT_MAX_HTML)return len>KL_CORE_DOCUMENT_MAX_HTML?-2:-1;
    out->original_mode=original;
    size_t at=0;uint32_t cp;
    while(at<len)if(kl_core_utf8_next(html,len,&at,&cp))return -1;
    int text_mode=literal_text||memchr(html,'<',len)==NULL;
    parser p={.layout_space_source=SIZE_MAX,.doc=out,.html=html,.len=len,.text_mode=text_mode,.txt_line_start=1,.txt_block=SIZE_MAX,.recovering=recovering,.display=display,.hidden_sources=hidden,.hidden_count=hidden_count,
        .cht2s=cht2s,.cht2s_count=cht2s_count,.cht2s_budget=CSS_WORK_BUDGET,
        .translation_marks=marks,.mark_count=mark_count,.epub_index=epub_index};out->html_length=len;int rc=-1;
    if(text_mode){p.body_depth=1;p.cloud_body=1;}
    at=0;
    /* Beyond the frame budget, balance excess tags without popping live
       frames. Keep visible text and boundaries, never script or hidden text. */
    size_t excess=0,hidden_depth=0;
    while(at<len){
        if(p.depth && p.stack[p.depth-1].raw){
            at=find_close(html,len,at,p.stack[p.depth-1].name);if(at==len)goto failed;
        }
        if(!literal_text&&markup_open(html,len,at)){
            if(p.reference_open)p.reference.space_in_run=0;
            if(at+4<=len&&!memcmp(html+at,"<!--",4)){
                size_t end=at+4;while(end+3<=len&&memcmp(html+end,"-->",3))end++;
                if(end+3>len)goto failed;at=end+3;continue;
            }
            if(at+2<len && html[at+1]=='?'){
                size_t end=at+2;while(end+2<=len&&memcmp(html+end,"?>",2))end++;
                if(end+2>len)goto failed;at=end+2;continue;
            }
            if(at+9<=len&&html[at+1]=='!'&&same(html+at+2,7,"doctype")){
                size_t end=at+9;char quote=0;
                while(end<len){char c=html[end++];if(quote){if(c==quote)quote=0;}else if(c=='\''||c=='"')quote=c;else if(c=='[')goto failed;else if(c=='>')break;}
                if(end>len||html[end-1]!='>')goto failed;at=end;continue;
            }
            tag t;rc=read_tag(&p,at,&t);
            if(rc){tag_free(&t);goto failed;}
            size_t next=t.end;
            if(excess||(p.depth==DEPTH_LIMIT&&!t.closing&&!empty_tag(&t))){
                out->warnings|=KL_CORE_DOC_UNSUPPORTED;
                p.cloud_untrusted=1;
                if(t.closing){
                    if(excess==hidden_depth)hidden_depth=0;
                    excess--;
                }else{
                    int raw=video_tag(t.name)||one_of(t.name,"script style");
                    int skip=raw||t.hidden||hidden_style(t.style)||one_of(t.name,"head template noscript iframe object math");
                    if(!hidden_depth&&!skip&&!p.stack[p.depth-1].suppressed&&
                       one_of(t.name,"br p div li section article pre h1 h2 h3 h4 h5 h6"))separator(&p,2,at,next);
                    if(!empty_tag(&t)){
                        excess++;
                        if(skip&&!hidden_depth)hidden_depth=excess;
                        if(raw)next=find_close(html,len,next,t.name);
                    }
                }
            }else rc=handle_tag(&p,&t,at);
            tag_free(&t);if(rc)goto failed;at=next;continue;
        }
        if(hidden_depth){at++;continue;}
        if(!literal_text&&html[at]=='<')p.cloud_untrusted=1;
        size_t end=at,used=0;int decoded=literal_text?0:entity(html+at,len-at,&used,&cp);
        if(decoded<0){rc=-1;goto failed;}
        if(decoded==1)end=at+used;
        else {if(decoded==2)out->warnings|=KL_CORE_DOC_UNKNOWN_ENTITY;if(kl_core_utf8_next(html,len,&end,&cp))goto failed;}
        /* Verified TXT carriers may contain legacy nonprinting formatting.
           Keep every printable character and the untouched carrier; the raw
           UTF-16 index below still counts these source code points. Other
           forbidden controls (including NUL) remain invalid. */
        if(literal_text&&(cp==1||cp==14||cp==15)){
            out->warnings|=KL_CORE_DOC_TEXT_CONTROLS;at=end;continue;
        }
        if(cp=='\r'&&end<len&&html[end]=='\n')end++;
        /* Concatenated native members can each carry a BOM. Keep source bytes
           intact, but do not render an inter-document BOM as body text. */
        if(!literal_text&&!p.body_depth&&cp==0xfeff){p.cloud_untrusted=1;at=end;continue;}
        if(!literal_text && p.body_depth && cp=='>' && html[at]!='&') p.cloud_untrusted=1;
        if(p.body_depth && decoded==1 && used>3 && html[at+1]=='#' && (html[at+2]=='x'||html[at+2]=='X')) p.cloud_untrusted=1;
        if(p.text_mode && (cp=='\r'||cp=='\n')){
            if(p.txt_block!=SIZE_MAX){out->blocks[p.txt_block].end=(uint32_t)out->length;p.txt_block=SIZE_MAX;}
            p.pending=0;p.txt_line_start=1;
            /* Paragraph separators are real layout breaks. A plain-text source
               has no tags to create them, so emit one newline per source line
               break while keeping the original UTF-16 source coordinate. */
            if(end<len && out->length && out->text[out->length-1]!='\n'){
                if(emit(&p,'\n',at,end))goto failed;
            }
            at=end;continue;
        }
        /* TXT sources carry two full-width ideographic spaces as a visual
           first-line indent. The reader applies its own indent; keep only the
           layout indent and let cloud_index retain the raw source coordinate. */
        if(p.text_mode && p.txt_line_start && (cp==0x3000||cp==' '||cp=='\t')){at=end;continue;}
        if(p.text_mode && p.txt_line_start && p.txt_block==SIZE_MAX){
            if(txt_block(&p,at))goto failed;
            p.txt_line_start=0;
        }
        const frame *node=p.depth?&p.stack[p.depth-1]:NULL;
        if(!p.text_mode&&node&&!strcmp(node->name,"rt")){at=end;continue;}
        if(node&&(node->svg_content||(at==p.inline_svg_end&&
           !p.pending&&out->length&&out->text[out->length-1]==' '))){
            size_t stop=at;
            while(stop<len&&html[stop]&&strchr(" \t\r\n",html[stop]))stop++;
            if(stop>at){
                if(!node->svg_content||node->svg_inline){
                    if(p.pending==1||!collapsed_text_space(html,at,stop))out->warnings|=KL_CORE_DOC_UNSUPPORTED;
                    else {
                        if(flush(&p)||save_collapsed_wire_space(&p))goto failed;
                    }
                }
                at=stop;continue;
            }
            if(node->svg_content)out->warnings|=KL_CORE_DOC_UNSUPPORTED;
        }
        if(p.body_depth&&node&&!node->suppressed&&!node->translation_hidden&&p.pending!=1&&
           at&&html[at-1]=='>'&&(cp==' '||cp=='\t'||cp=='\r'||cp=='\n')&&one_of(node->name,"body div aside figure ol ul blockquote")){
            size_t stop=at;
            while(stop<len&&html[stop]&&strchr(" \t\r\n",html[stop]))stop++;
            size_t width=stop<len&&html[stop]=='<'?native_tab_run(html+at,stop-at,NULL):0;
            const kl_core_document_resource *previous=out->resource_count?&out->resources[out->resource_count-1]:NULL;
            int raster_tail=width&&!p.pending&&previous&&previous->end==out->length&&out->unit_count&&
                raster_indent_before_block(&p,previous,out->units[out->unit_count-1].end,at,stop);
            if(width&&(p.pending==2||raster_tail)){
                if(save_block_indent(&p,at,stop,width,raster_tail))goto failed;
                if(raster_tail)separator(&p,1,at,stop);
                if(p.pending)p.pending_end=stop;
                at=stop;continue;
            }
        }
        if(p.reference_open&&node&&!node->reference_suppressed)
            reference_character(&p.reference,cp=='\r'||cp=='\n'?' ':cp);
        if(!(node&&(node->suppressed||node->translation_hidden))){
            int verbatim=node&&(node->pre||node->code);
            /* A paragraph break consumes leading whitespace in the local layout.
               The native index keeps one space for a nonempty text node. */
            int leading=node&&!verbatim&&p.pending&&(p.pending==2||!out->length)&&
                at&&strchr(" \r\n",html[at-1])&&cp>32&&
                one_of(node->name,"p h1 h2 h3 h4 h5 h6");
            if(leading||(node&&node->div_text&&node->div_text==at&&strchr(" \r\n",html[at-1]))){
                rc=flush(&p);
                if(!rc)rc=save_collapsed_wire_space(&p);
                if(rc)goto failed;
            }
            if(verbatim&&cp=='\n'&&empty_code_break(&p,end)){
                rc=flush(&p);
                if(!rc)rc=save_code_break_alias(&p,at);
                if(rc)goto failed;
                at=end;continue;
            }
            rc=visible(&p,cp,at,end,verbatim);if(rc)goto failed;
            if(verbatim&&cp=='\r'&&html[end-1]=='\n'){
                size_t i=out->code_crlf_count;
                rc=grow((void **)&out->code_crlf,&p.crlf_cap,i,sizeof(*out->code_crlf),KL_CORE_DOCUMENT_MAX_UNITS);
                if(rc)goto failed;
                out->code_crlf[out->code_crlf_count++]=out->units[out->unit_count-1].text;
            }
        }
        at=end;
    }
    if(p.depth && !recovering){rc=-1;goto failed;}
    while(p.depth){
        tag close={.closing=1,.end=len};strcpy(close.name,p.stack[p.depth-1].name);
        rc=handle_tag(&p,&close,len);if(rc)goto failed;
    }
    if(p.text_mode){
        if(p.txt_block!=SIZE_MAX){out->blocks[p.txt_block].end=(uint32_t)out->length;p.txt_block=SIZE_MAX;}
        p.body_depth=0;
    }
    while(out->unit_count && out->text[out->units[out->unit_count-1].text]=='\n' &&
          html[out->units[out->unit_count-1].source]=='<'){
        out->length=out->units[--out->unit_count].text;out->utf16_length=out->units[out->unit_count].utf16;
    }
    if(!out->text){out->text=calloc(1,1);if(!out->text){rc=-2;goto failed;}}
    out->text[out->length]=0;
    while(p.anchor_resolved<out->anchor_count)out->anchors[p.anchor_resolved++].text=(uint32_t)out->length;
    for(size_t i=0;i<out->block_count;i++){if(out->blocks[i].start>out->length)out->blocks[i].start=(uint32_t)out->length;if(out->blocks[i].end>out->length)out->blocks[i].end=(uint32_t)out->length;}
    for(size_t i=0;i<out->container_count;i++){
        kl_core_heading_style *s=&out->containers[i].style;
        if(s->start>out->length)s->start=out->length;if(s->end>out->length)s->end=out->length;
    }
    size_t codes=0;
    for(size_t i=0;i<out->epub_code_count;i++){
        kl_core_epub_code_box box=out->epub_codes[i];
        if(box.end>out->length)box.end=(uint32_t)out->length;
        if(codes&&box.start<out->epub_codes[codes-1].end)box.start=out->epub_codes[codes-1].end;
        if(box.start<box.end)out->epub_codes[codes++]=box;
    }
    out->epub_code_count=codes;
    for(size_t i=0;i<out->code_break_alias_count;i++)
        if(out->code_break_aliases[i].byte>out->length)out->code_break_aliases[i].byte=(uint32_t)out->length;
    for(size_t i=0;i<out->hidden_reference_count;i++){
        if(out->hidden_references[i].text>out->length)out->hidden_references[i].text=(uint32_t)out->length;
    }
    int complete=p.cloud_body&&!p.cloud_untrusted&&!p.body_depth&&!recovering;
    out->native_code=complete&&(p.has_pre||p.has_code);
    out->code_final_break=p.code_final_break;
    out->cloud_supported=complete&&!p.has_pre;
    out->empty_page=!recovering&&!literal_text&&!p.text_mode&&out->cloud_supported&&!out->length&&!out->resource_count;
    if(literal_text)cloud_index_text(out,html,len);
    else{
        cloud_index(out,html,len);
        if(kl_core_document_image_styles(out,html,len,NULL,0))out->warnings|=KL_CORE_DOC_STYLES_IGNORED;
    }
    if(recovering){
        out->warnings|=KL_CORE_DOC_MARKUP_RECOVERED;out->cloud_supported=0;
        for(size_t i=0;i<out->unit_count;i++)out->units[i].cloud=KL_CORE_CLOUD_UNSUPPORTED;
    }
    /* Native EPUB verifies videos with its own index. Legacy Web offsets
       have no verified mapping for these block placeholders. */
    if(out->native_video){
        out->native_video=complete;
        out->cloud_supported=0;
    }
    if(out->native_svg){
        out->native_svg=complete&&!(out->warnings&KL_CORE_DOC_UNSUPPORTED);
        out->cloud_supported=0;
        out->empty_page=0;
    }
    if(complete&&(p.has_mark_break||out->native_svg)&&!p.mark_count&&!p.cht2s_count&&!literal_text&&!out->source_reordered)
        index_mark_breaks(out,html,len);
    out->full_foreign=out->native_foreign&&display==KL_CORE_TEXT_WITH_TRANSLATION;
    out->full_cht2s=out->native_cht2s&&display==KL_CORE_TEXT_WITH_TRANSLATION;
    return 0;
failed:
    kl_core_document_free(out);return rc?rc:-1;
}
int kl_core_document_parse(const char *html,size_t len,kl_core_document *out){
    return kl_core_document_parse_display(html,len,KL_CORE_TEXT_ORIGINAL,out);
}
static int has_style_token(const char *css,size_t length,const char *token);
typedef struct {uint32_t units,removed,inserted,*positions;size_t replacement;int newline;} epub_report_stream;
typedef enum {EPUB_INDEX_EMPTY,EPUB_INDEX_TEXT,EPUB_INDEX_BREAK} epub_index_state;
enum { EPUB_BREAK_NONE=-1, EPUB_BREAK_BARE=-2 };
typedef struct {kl_core_epub_mark_shift *runs;size_t count,capacity,paragraph_start;} mark_shift_builder;
static void cht2s_coordinates(const char *html,size_t len,const cht2s_rule *rules,size_t count,kl_core_text_display display,
    kl_core_document *d,epub_report_stream *report,mark_shift_builder *shifts);
static int original_sources(const char *html,size_t len,const kl_core_epub_translation_mark *marks,size_t mark_count,
    uint32_t *hidden,size_t *count);
static int project_epub(const char *html,size_t len,kl_core_text_display display,kl_core_epub_original_mode original,
    const kl_core_epub_translation_mark *marks,size_t mark_count,kl_core_document *out,int epub_index){
    if(!out)return -1;
    memset(out,0,sizeof(*out));
    if(!html||(mark_count&&!marks)||display<KL_CORE_TEXT_ORIGINAL||display>KL_CORE_TEXT_TRANSLATION_ONLY||
       original<KL_CORE_EPUB_ORIGINAL_LEGACY||original>KL_CORE_EPUB_ORIGINAL_TRADITIONAL)return -1;
    if(len>KL_CORE_DOCUMENT_MAX_HTML||mark_count>KL_CORE_DOCUMENT_MAX_UNITS)return -2;
    uint32_t *hidden=NULL;size_t count=0;
    if(display==KL_CORE_TEXT_TRANSLATION_ONLY){
        hidden=malloc(ITEM_LIMIT*sizeof(*hidden));if(!hidden)return -2;
        int rc=original_sources(html,len,marks,mark_count,hidden,&count);if(rc){free(hidden);return rc;}
    }
    int rc=document_parse(html,len,out,0,0,display,original,hidden,count,NULL,0,marks,mark_count,epub_index);
    /* Retry only syntax errors; never multiply capacity/allocation failures. */
    if(rc==-1)rc=document_parse(html,len,out,0,1,display,original,hidden,count,NULL,0,marks,mark_count,epub_index);
    free(hidden);
    if(!rc&&mark_count){
        out->translation_marks=malloc(mark_count*sizeof(*marks));
        if(!out->translation_marks){kl_core_document_free(out);return -2;}
        memcpy(out->translation_marks,marks,mark_count*sizeof(*marks));
        out->translation_mark_count=mark_count;
        if(out->native_cht2s||out->native_foreign)cht2s_coordinates(html,len,NULL,0,display,out,NULL,NULL);
    }
    return rc;
}
int kl_core_document_project_epub(const char *html,size_t len,kl_core_text_display display,kl_core_epub_original_mode original,
    const kl_core_epub_translation_mark *marks,size_t mark_count,kl_core_document *out){
    return project_epub(html,len,display,original,marks,mark_count,out,0);
}
int kl_core_document_project_epub_index(const char *html,size_t len,kl_core_epub_original_mode original,
    const kl_core_epub_translation_mark *marks,size_t mark_count,kl_core_document *out){
    return project_epub(html,len,KL_CORE_TEXT_WITH_TRANSLATION,original,marks,mark_count,out,!mark_count);
}
int kl_core_document_parse_display(const char *html,size_t len,kl_core_text_display display,kl_core_document *out){
    return kl_core_document_parse_epub(html,len,display,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,out);
}
/* The native text position table is built before variant visibility is applied.
   Within ordinary paragraphs, each inline text run starts at its redirect and
   advances in decoded UTF-16 units. A following run can replace the exclusive
   endpoint at the same parsed position. Keep the hidden runs in that pass. */
static int cht2s_scalar(const char *html,size_t end,size_t *at,uint32_t *cp,uint32_t *numeric){
    size_t used=0;int decoded=entity(html+*at,end-*at,&used,cp);
    if(decoded==1){
        if(html[*at+1]=='#'){
            /* The APK's numeric reference scanner reports one UTF-16 unit
               and does not add the removed syntax to its source adjustment. */
            if(*cp>0xffff||(*cp>=128&&*cp<=159))return -1;
            if(numeric)*numeric+=(uint32_t)used-1;
        }
        *at+=used;return 0;
    }
    return decoded||kl_core_utf8_next(html,end,at,cp)?-1:0;
}
static int cht2s_space(uint32_t cp){return cp==' '||cp=='\n'||cp=='\r'||cp=='\t';}
static int has_style_token(const char *css,size_t length,const char *token){
    size_t size=strlen(token);
    for(size_t i=0;i+size<=length;i++)if(same(css+i,size,token))return 1;
    return 0;
}
static void epub_report_break(epub_report_stream *stream){
    if(stream&&stream->units&&!stream->newline){stream->units++;stream->newline=1;}
}
static int epub_report_unit(epub_report_stream *stream,const kl_core_document *d,size_t unit){
    const kl_core_document_unit *u=&d->units[unit];
    while(stream->replacement<d->wire_replacement_count){
        const kl_core_epub_wire_replacement *run=&d->wire_replacements[stream->replacement];
        if(run->byte>=u->text)break;
        stream->removed+=!run->length;
        stream->replacement++;
    }
    if(u->utf16+stream->inserted!=stream->units+stream->removed)return -1;
    stream->positions[unit]=stream->units;
    return 0;
}
static const kl_core_epub_wire_replacement *wire_run_at_or_after(const kl_core_document *doc,size_t byte){
    size_t lo=0,hi=doc->wire_replacement_count;
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;
        if(doc->wire_replacements[mid].byte<byte)lo=mid+1;else hi=mid;
    }
    return lo<doc->wire_replacement_count?&doc->wire_replacements[lo]:NULL;
}
int kl_core_document_note_image_at(const kl_core_document *doc,size_t byte){
    const kl_core_epub_wire_replacement *run=wire_run_at_or_after(doc,byte);
    while(run&&run<doc->wire_replacements+doc->wire_replacement_count&&run->byte==byte){
        if(run->rendered==sizeof("注")-1&&run->length==3&&!memcmp(run->text,"\xef\x84\x80",3))return 1;
        run++;
    }
    return 0;
}
/* Only equal-width literal spans can be translated in both directions
   without inventing boundaries inside a folded space or an entity. */
static int add_mark_shift(mark_shift_builder *b,uint32_t raw,uint32_t end,uint32_t index){
    if(b->count){
        kl_core_epub_mark_shift *last=&b->runs[b->count-1];
        uint32_t next=last->index+(last->end-last->raw);
        if(last->end==raw&&next==index){last->end=end;return 0;}
        if(last->end>raw||next>index)return -1;
    }
    if(grow((void **)&b->runs,&b->capacity,b->count,sizeof(*b->runs),KL_CORE_DOCUMENT_MAX_UNITS))return -1;
    b->runs[b->count++]=(kl_core_epub_mark_shift){raw,end,index};return 0;
}
static int cht2s_text_run(const char *html,size_t from,size_t to,uint32_t original,int mode,int alternate,int after_br,uint16_t group,int inline_run,
    kl_core_document *d,size_t *unit,size_t *last,int *had_text,size_t *styles_cap,
    epub_report_stream *report,uint32_t *source_end,mark_shift_builder *shifts){
    uint32_t numeric=0,leading=0;size_t leading_end=from;int spaces_only=1;
    for(size_t at=from;at<to;){
        size_t start=at;
        uint32_t cp;
        if(cht2s_scalar(html,to,&at,&cp,&numeric)||cp=='\f'||
           (cp=='\t'&&html[start]!='\t'))return -1;
        if(cht2s_space(cp)&&spaces_only){leading++;leading_end=at;}
        else spaces_only=0;
    }
    size_t leading_tabs=native_tab_run(html+from,leading_end-from,NULL);
    int inline_space=spaces_only&&!*had_text&&inline_run&&!leading_tabs;
    if(spaces_only&&!*had_text&&!inline_space)return leading_tabs?-1:0;
    if(spaces_only){
        size_t i=*unit;
        while(i<d->unit_count&&d->units[i].source<from&&!(inline_space&&d->units[i].end==to))i++;
        if(i<d->unit_count&&(d->units[i].source==from||inline_space)&&d->units[i].end==to){
            const kl_core_epub_wire_replacement *run=wire_run_at_or_after(d,d->units[i].text);
            if(run&&run->byte==d->units[i].text&&!run->length){*unit=i+1;return 0;}
        }
    }
    uint32_t folded=leading?leading-(leading_tabs?(uint32_t)leading_tabs:1):0;
    uint32_t offset=after_br>=0?(uint32_t)after_br:original+numeric+folded;
    uint32_t run_start=offset,raw=original;
    if(*last!=SIZE_MAX)d->cht2s_anchors[*last].end=offset+1;
    *last=SIZE_MAX;*had_text=1;
    for(size_t at=from;at<to;){
        size_t start=at;uint32_t cp;
        if(cht2s_scalar(html,to,&at,&cp,NULL))return -1;
        size_t tabs=0;
        if(cht2s_space(cp)){
            while(at<to&&cht2s_space((unsigned char)html[at]))at++;
            tabs=native_tab_run(html+start,at-start,NULL);
            cp=' ';
        }
        uint32_t shown_width=cp>0xffff?2u:1u;
        uint32_t width=tabs?(uint32_t)tabs:shown_width;
        /* A skipped paragraph blank and a retained inline blank can share
           one rendered space. Its native offset belongs to the inline run. */
        while(*unit<d->unit_count&&d->units[*unit].source<start&&!(inline_space&&d->units[*unit].end==at))(*unit)++;
        int mapped=0;
        if(*unit<d->unit_count&&(d->units[*unit].source==start||(inline_space&&d->units[*unit].source<start))&&d->units[*unit].end==at){
            size_t rendered=d->units[*unit].text;uint32_t shown;
            if(!kl_core_utf8_next(d->text,d->length,&rendered,&shown)&&shown==cp){
                if(report&&epub_report_unit(report,d,*unit))return -1;
                d->cht2s_anchors[*unit]=(kl_core_cht2s_anchor){offset+1,offset+width+1,group};
                mapped=1;
                if(at==to)*last=*unit;
            }
            (*unit)++;
        }
        /* The native index retains collapsed whitespace that layout drops at
           a break or between inline elements and a paragraph boundary. */
        if(!mapped){
            int omitted_space=cp==' '&&start==from&&
                (after_br!=EPUB_BREAK_NONE||(spaces_only&&at==to&&leading));
            if(report&&cp==' '&&width==1&&((start!=from&&at==to)||(start==from&&!spaces_only))){
                size_t next=*unit<d->unit_count?d->units[*unit].text:d->length;
                const kl_core_epub_wire_replacement *run=wire_run_at_or_after(d,next);
                omitted_space|=run&&run->byte==next&&!run->rendered&&run->length==1;
            }
            if(report&&omitted_space)report->inserted++;
            else if(report||(cp!=' '&&!alternate))return -1;
        }
        if(shifts&&after_br>=0){
            uint32_t next=raw+source_units(html,start,at);
            if(mapped&&next-raw==width&&raw!=offset&&add_mark_shift(shifts,raw,next,offset))return -1;
            raw=next;
        }
        if(report){
            report->units+=width;
            report->inserted+=width-shown_width;
            report->newline=0;
        }
        offset+=width;
    }
    if(mode){
        size_t i=d->cht2s_style_count;
        if(grow((void **)&d->cht2s_styles,styles_cap,i,sizeof(*d->cht2s_styles),KL_CORE_DOCUMENT_MAX_UNITS))return -1;
        d->cht2s_styles[i]=(kl_core_cht2s_style_span){run_start,offset,(unsigned char)mode};
        d->cht2s_style_count++;
    }
    *source_end=offset;
    return 0;
}
static int native_code_run(const char *html,size_t from,size_t to,uint32_t source,
    int continued,uint32_t *wire_next,epub_index_state *wire,kl_core_document *doc,
    size_t *unit,size_t *last,uint16_t group,epub_report_stream *report){
    uint32_t numeric=0;
    int lf_only=0;
    for(size_t at=from;at<to;){
        size_t begin=at;uint32_t cp;
        if(cht2s_scalar(html,to,&at,&cp,&numeric))return -1;
        lf_only=begin==from&&at==to&&cp=='\n';
    }
    while(*unit<doc->unit_count&&doc->units[*unit].source<from)(*unit)++;
    if(lf_only&&*wire!=EPUB_INDEX_TEXT&&
       (*unit==doc->unit_count||doc->units[*unit].source>=to))return 0;

    uint32_t offset=continued?*wire_next:source+numeric;
    if(*last!=SIZE_MAX)doc->cht2s_anchors[*last].end=offset+1;
    *last=SIZE_MAX;
    for(size_t at=from;at<to;){
        size_t begin=at;uint32_t cp;
        if(cht2s_scalar(html,to,&at,&cp,NULL))return -1;
        int crlf=cp=='\r'&&at<to&&html[at]=='\n';
        if(crlf){at++;cp='\n';}
        if(*unit==doc->unit_count)return -1;
        const kl_core_document_unit *u=&doc->units[*unit];
        uint32_t shown;size_t rendered=u->text;
        if(u->source!=begin||u->end!=at||
           kl_core_utf8_next(doc->text,doc->length,&rendered,&shown)||shown!=cp)return -1;
        uint32_t width=cp>0xffff||crlf?2u:1u;
        doc->cht2s_anchors[*unit]=(kl_core_cht2s_anchor){offset+1,offset+width+1,group};
        if(report){
            if(epub_report_unit(report,doc,*unit))return -1;
            report->units+=width;
            report->inserted+=(unsigned)crlf;
            report->newline=cp=='\n';
        }
        *last=(*unit)++;
        *wire=cp=='\n'?EPUB_INDEX_BREAK:EPUB_INDEX_TEXT;
        offset+=width;
    }
    *wire_next=offset;
    return 0;
}
static int epub_video_end(parser *input,const tag *video,size_t *next){
    if(video->self)return 0;
    for(size_t at=video->end;at<input->len;){
        const char *start=memchr(input->html+at,'<',input->len-at);
        if(!start)break;
        tag child={0};
        int rc=read_tag(input,(size_t)(start-input->html),&child);
        int end=!rc&&child.closing&&video_tag(child.name);
        int allowed=!rc&&!child.closing&&child.self&&one_of(child.name,"source track");
        at=child.end;tag_free(&child);
        if(end){*next=at;return 0;}
        if(!allowed)break;
    }
    return -1;
}
typedef enum { CODE_TEXT,CODE_EMPTY,CODE_LF,CODE_WRAPPED_LF } native_code_kind;

static native_code_kind native_blank_code(parser *input,size_t at){
    unsigned depth=0;
    native_code_kind kind=CODE_EMPTY;
    while(at<input->len){
        if(input->html[at]!='<'){
            uint32_t cp;
            if(kind!=CODE_EMPTY||cht2s_scalar(input->html,input->len,&at,&cp,NULL)||cp!='\n')
                return CODE_TEXT;
            kind=depth?CODE_WRAPPED_LF:CODE_LF;
            continue;
        }
        if(at+1==input->len)return CODE_TEXT;
        tag part={0};
        int bad=read_tag(input,at,&part);
        size_t next=part.end;
        int close=part.closing,empty=part.self;
        int code=!strcmp(part.name,"code");
        int inline_tag=one_of(part.name,"span b strong i em u a small big s strike sub sup");
        tag_free(&part);
        if(bad)return CODE_TEXT;
        if(code&&close&&!depth)return kind;
        if(!inline_tag||(close&&!depth))return CODE_TEXT;
        if(close)depth--;else if(!empty)depth++;
        if(depth>=DEPTH_LIMIT)return CODE_TEXT;
        at=next;
    }
    return CODE_TEXT;
}
static int native_image_span(parser *p,const tag *outer){
    if(outer->self)return 0;
    size_t at=outer->end;
    while(at<p->len&&isspace((unsigned char)p->html[at]))at++;
    if(at>=p->len||p->html[at]!='<')return 0;
    tag child={0};
    int found=!read_tag(p,at,&child)&&!child.closing&&!strcmp(child.name,"img");
    at=child.end;
    tag_free(&child);
    if(!found)return 0;
    while(at<p->len&&isspace((unsigned char)p->html[at]))at++;
    return p->len-at>=7&&!memcmp(p->html+at,"</span>",7);
}
static void cht2s_coordinates(const char *html,size_t len,const cht2s_rule *rules,size_t count,kl_core_text_display display,
    kl_core_document *d,epub_report_stream *report,mark_shift_builder *shifts){
    if(!d->unit_count||d->warnings&(KL_CORE_DOC_MARKUP_RECOVERED|KL_CORE_DOC_UNSUPPORTED))return;
    d->cht2s_anchors=calloc(d->unit_count,sizeof(*d->cht2s_anchors));
    if(!d->cht2s_anchors)return;
    parser input={.html=html,.len=len,.cht2s=rules,.cht2s_count=count,.cht2s_budget=CSS_WORK_BUDGET};
    /* The paragraph's opening depth distinguishes an active list item from
       a list item that only wraps other paragraphs. */
    int modes[DEPTH_LIMIT],body=0,paragraph=0,invalid=0,had_text=0,after_br=-1;
    enum { SOURCE_ORDINARY, SOURCE_LIST_ITEM, SOURCE_NESTED_LIST, SOURCE_IMAGE_SPAN, SOURCE_DIV_TEXT };
    unsigned char source_scope[DEPTH_LIMIT]={0};
    unsigned char ruby_text[DEPTH_LIMIT]={0};
    size_t node_first_unit[DEPTH_LIMIT];
    size_t depth=0,unit=0,first=0,last=SIZE_MAX,styles_cap=0,first_style=0,resource=0,mark_cursor=0;
    size_t replacement=0;
    uint32_t original=0,wire_next=0;uint16_t group=1;
    epub_index_state wire=EPUB_INDEX_EMPTY;
    int after_video=0,verbatim=0,code_continuation=0,svg_depth=0;
    int svg_join=0,svg_inline=0,paragraph_svg_space=0;
    uint32_t svg_redirect=UINT32_MAX;
    size_t code_box=0;
    native_code_kind code_kind=CODE_TEXT;
    int indexed_edge=0,code_open_edge=0,code_parent_text=0,code_emitted=0;
    for(size_t at=0;at<len;){
        size_t next=at;
        if(html[at]!='<'){
            const char *stop=memchr(html+at,'<',len-at);next=stop?(size_t)(stop-html):len;
            if(svg_depth){
                if(svg_inline){
                    if(!collapsed_text_space(html,at,next))goto unsupported;
                    if(!svg_join&&svg_redirect==UINT32_MAX)wire_next=original;
                    wire_next++;
                    svg_redirect=wire_next;
                    wire=EPUB_INDEX_TEXT;
                    svg_join=1;
                    if(report){report->units++;report->inserted++;report->newline=0;}
                }else if(!paragraph)svg_redirect=original;
                original+=source_units(html,at,next);at=next;continue;
            }
            if(depth&&ruby_text[depth-1]){
                original+=source_units(html,at,next);at=next;continue;
            }
            int mode=depth?modes[depth-1]:0;
            int alternate=d->translation_mark_count?translation_hidden((unsigned)mode,display,d->original_mode):
                (mode==KL_CORE_MARK_TRADITIONAL&&display==KL_CORE_TEXT_SIMPLIFIED)||
                (mode==KL_CORE_MARK_SIMPLIFIED&&display==KL_CORE_TEXT_ORIGINAL);
            if(body&&verbatim){
                size_t previous=last;
                if(invalid||alternate||mode||
                   native_code_run(html,at,next,original,code_continuation,&wire_next,&wire,
                                   d,&unit,&last,group,report))goto unsupported;
                if(last!=previous&&last!=SIZE_MAX){
                    had_text=1;indexed_edge=0;code_emitted=1;
                }
                code_continuation=0;
            }else if(paragraph&&!invalid&&!(source_scope[paragraph-1]==SOURCE_DIV_TEXT&&
                     next<len&&len-next>=6&&!memcmp(html+next,"</div>",6)&&
                     collapsed_text_space(html,at,next))){
                uint32_t source_end=UINT32_MAX;
                if(cht2s_text_run(html,at,next,original,mode,alternate,after_br,group,depth>(size_t)paragraph,
                    d,&unit,&last,&had_text,&styles_cap,report,&source_end,shifts)){
                    if(report)goto unsupported;
                    invalid=1;
                }else if(source_end!=UINT32_MAX){
                    wire_next=source_end;wire=EPUB_INDEX_TEXT;after_video=0;indexed_edge=0;
                }
            }
            if(body&&!paragraph&&!verbatim){
                size_t nonspace=at;while(nonspace<next&&isspace((unsigned char)html[nonspace]))nonspace++;
                if(nonspace<next&&(report||++group==0))goto unsupported;
                size_t indent=native_tab_run(html+at,next-at,NULL);
                if(report&&indent){
                    int line_end=!next_inline_image(html,len,next);
                    const kl_core_document_resource *previous=resource<d->resource_count?&d->resources[resource]:NULL;
                    int raster_tail=unit&&raster_indent_before_block(&input,previous,d->units[unit-1].end,at,next);
                    report->units+=(uint32_t)indent+line_end;
                    /* The layout already has the line break after a raster. */
                    report->inserted+=(uint32_t)indent+(raster_tail?0:line_end);
                    report->newline=line_end;
                    wire=line_end?EPUB_INDEX_BREAK:EPUB_INDEX_TEXT;
                    wire_next=original+(uint32_t)indent;
                }
            }
            after_br=-1;
        }else if(at+1<len&&(html[at+1]=='!'||html[at+1]=='?')){
            const char *stop=NULL;
            if(at+4<=len&&!memcmp(html+at,"<!--",4)){
                size_t end=at+4;while(end+3<=len&&memcmp(html+end,"-->",3))end++;
                if(end+3<=len)stop=html+end+2;
            }else stop=memchr(html+at,'>',len-at);
            if(!stop||verbatim)goto unsupported;
            if(paragraph){if(report)goto unsupported;invalid=1;}
            next=(size_t)(stop-html)+1;
        }else{
            tag t={0};int bad=read_tag(&input,at,&t);next=t.end;
            if(bad){tag_free(&t);goto unsupported;}
            const char *svg_name=svg_local_name(t.name);
            if(body&&d->native_svg&&(!strcmp(svg_name,"svg")||
               (svg_depth&&(!strcmp(svg_name,"g")||svg_geometry(t.name))))){
                if(verbatim){tag_free(&t);goto unsupported;}
                if(!svg_depth){
                    if(t.closing){tag_free(&t);goto unsupported;}
                    svg_join=paragraph&&wire==EPUB_INDEX_TEXT&&!indexed_edge;
                    svg_inline=paragraph&&depth==(size_t)paragraph&&had_text&&paragraph_svg_space;
                    svg_redirect=UINT32_MAX;
                }
                /* Geometry contributes no units. A self-closing shape still
                   supplies a redirect for a following paired raster. */
                if(svg_depth&&t.self&&svg_geometry(t.name))svg_redirect=original;
                if(!t.self)svg_depth+=t.closing?-1:1;
                if(!svg_depth&&svg_join)after_br=(int)wire_next;
                tag_free(&t);original+=source_units(html,at,next);at=next;continue;
            }
            size_t empty_break=body&&!paragraph&&!verbatim?empty_epub_break_end(&input,&t,NULL):0;
            if(empty_break){
                if(wire==EPUB_INDEX_TEXT){wire_next++;wire=EPUB_INDEX_BREAK;}
                epub_report_break(report);indexed_edge=1;
                tag_free(&t);original+=source_units(html,at,empty_break);at=empty_break;continue;
            }
            int pre=!strcmp(t.name,"pre"),code=!strcmp(t.name,"code");
            int heading=one_of(t.name,"h1 h2 h3 h4 h5 h6");
            if(body&&!paragraph&&!verbatim&&!t.closing){
                if(heading&&t.self&&t.hidden){
                    tag_free(&t);original+=source_units(html,at,next);at=next;continue;
                }
                if(!strcmp(t.name,"span")&&!t.self&&t.type&&one_of("pagebreak",t.type)&&
                   len-next>=7&&!memcmp(html+next,"</span>",7)){
                    tag_free(&t);next+=7;original+=source_units(html,at,next);at=next;continue;
                }
            }
            int nested_list=body&&!verbatim&&!t.closing&&!t.self&&one_of(t.name,"ol ul")&&depth&&
                paragraph==(int)depth&&source_scope[depth-1]==SOURCE_LIST_ITEM;
            if(nested_list){
                /* Suspend the parent's text while the child list is active. */
                if(invalid||t.hidden||hidden_style(t.style)){tag_free(&t);goto unsupported;}
                paragraph=0;
                last=SIZE_MAX;
            }
            int image_span=body&&!paragraph&&!verbatim&&!strcmp(t.name,"span")&&
                (t.closing?depth&&source_scope[depth-1]==SOURCE_IMAGE_SPAN:native_image_span(&input,&t));
            int list_item=!strcmp(t.name,"li");
            int list_container=list_item&&(t.closing?paragraph!=(int)depth:first_block_child(&input,&t,"p"));
            int div_text=!strcmp(t.name,"div")&&(t.closing?depth&&source_scope[depth-1]==SOURCE_DIV_TEXT:
                !paragraph&&!verbatim&&(direct_block_text(&input,&t)||inline_block_text(&input,&t)));
            int side_text=one_of(t.name,"aside address")&&(t.closing?paragraph&&paragraph==(int)depth:
                !paragraph&&!verbatim&&(direct_block_text(&input,&t)||inline_block_text(&input,&t)));
            int is_p=pre||heading||one_of(t.name,"p figcaption")||(list_item&&!list_container)||div_text||side_text;
            int is_container=one_of(t.name,"div figure")||
                (!paragraph&&(list_container||one_of(t.name,"aside address blockquote nav ol ul section")));
            if(body&&paragraph&&!verbatim&&native_wbr(html,at,next)){
                /* XHTML WBR is transparent to the native text index. A bare
                   WBR also emits no unit, but starts a new source run. */
                if(t.self&&wire==EPUB_INDEX_TEXT)after_br=(int)wire_next;
                else if(!t.self)after_br=EPUB_BREAK_NONE;
                tag_free(&t);original+=source_units(html,at,next);at=next;continue;
            }
            int standalone_rule=!paragraph&&!verbatim&&!t.closing&&!strcmp(t.name,"hr");
            int br=!strcmp(t.name,"br");
            int bare_br=br&&!t.closing&&!t.self&&next-at==4;
            int between_blocks=br&&!paragraph&&!verbatim&&wire==EPUB_INDEX_BREAK;
            if(verbatim&&(one_of(t.name,"img image video")||(br&&(!t.self||wire!=EPUB_INDEX_TEXT)))){
                tag_free(&t);goto unsupported;
            }
            if((pre||code)&&body&&!d->native_code){tag_free(&t);goto unsupported;}
            code_continuation=verbatim&&br;
            int join_after_code=0;
            if(code&&body&&!t.self){
                if(t.closing){
                    if(verbatim==1&&paragraph&&code_parent_text&&
                       (code_kind!=CODE_TEXT&&
                        (code_emitted?code_kind==CODE_LF:!code_open_edge)))
                        join_after_code=1;
                }else{
                    code_kind=native_blank_code(&input,next);
                    code_open_edge=indexed_edge;
                    code_parent_text=depth&&unit>node_first_unit[depth-1];
                    code_emitted=0;
                    if(!verbatim&&code_kind==CODE_LF&&!indexed_edge&&wire==EPUB_INDEX_TEXT)
                        code_continuation=1;
                }
            }
            if(code&&body&&verbatim&&!t.closing&&!t.self){
                while(code_box<d->epub_code_count&&d->epub_codes[code_box].source<at)code_box++;
                if(code_box<d->epub_code_count&&d->epub_codes[code_box].source==at){
                    size_t glyph=unit;
                    while(glyph<d->unit_count&&d->units[glyph].source<next)glyph++;
                    code_continuation=glyph<d->unit_count&&
                        d->epub_codes[code_box].start<d->units[glyph].text;
                }else if(code_kind==CODE_TEXT){tag_free(&t);goto unsupported;}
                /* The APK indexes BR at the start of its current code
                   buffer, even when the CODE range starts in its prefix. */
                const char *following=code_continuation?memchr(html+next,'<',len-next):NULL;
                if(following&&(size_t)(html+len-following)>3&&same(following+1,2,"br")&&
                   (following[3]=='/'||following[3]=='>'||isspace((unsigned char)following[3])))
                    code_continuation=0;
            }
            if(body&&(pre||code)&&!t.self)verbatim+=t.closing?-1:1;
            int video=body&&!t.closing&&video_tag(t.name);
            if(video&&(!d->native_video||invalid||t.hidden||hidden_style(t.style)||epub_video_end(&input,&t,&next))){
                tag_free(&t);goto unsupported;
            }
            int svg_image=svg_depth&&!t.closing&&!strcmp(t.name,"image");
            size_t paired=svg_image?paired_svg_image_end(&input,&t):0;
            int paired_space=paired>next&&html[next]!='<';
            if(paired)next=paired;
            int img=body&&!count&&!t.closing&&(!strcmp(t.name,"img")||
                (svg_image&&(t.self||paired)))&&!t.hidden&&!hidden_style(t.style);
            if(svg_image&&!img){tag_free(&t);goto unsupported;}
            if(body&&(is_p||br||video||is_container||standalone_rule)){
                if(br&&t.self&&!verbatim&&wire!=EPUB_INDEX_EMPTY)wire_next=original;
                if(wire==EPUB_INDEX_TEXT){wire_next++;wire=EPUB_INDEX_BREAK;}
                indexed_edge=1;
                epub_report_break(report);
            }
            if(img||video){
                while(resource<d->resource_count&&d->resources[resource].source<at)resource++;
                const kl_core_document_resource *image=resource<d->resource_count?&d->resources[resource]:NULL;
                /* A standalone note image has the same one-unit index entry
                   as a raster image, although layout renders a note marker. */
                int present=image&&image->source==at&&image->video==(unsigned)video&&
                    (image->kind==KL_CORE_RESOURCE_IMAGE||(img&&t.self&&t.target&&*t.target&&image->kind==KL_CORE_RESOURCE_NOTEREF));
                if((video||svg_image)&&!present){tag_free(&t);goto unsupported;}
                if(img&&!present&&paragraph&&!invalid&&t.target&&*t.target&&
                   (t.self||(wire==EPUB_INDEX_TEXT&&last!=SIZE_MAX))){
                    size_t marker=unit;
                    while(marker<d->unit_count&&d->units[marker].source<at)marker++;
                    if(marker<d->unit_count){
                        while(replacement<d->wire_replacement_count&&
                              d->wire_replacements[replacement].byte<d->units[marker].text)replacement++;
                    }
                    if(marker<d->unit_count&&d->units[marker].source==at&&d->units[marker].end==next&&
                       replacement<d->wire_replacement_count&&
                       d->wire_replacements[replacement].byte==d->units[marker].text&&
                       d->wire_replacements[replacement].rendered==sizeof("注")-1){
                        if(report&&epub_report_unit(report,d,marker)){
                            tag_free(&t);goto unsupported;
                        }
                        /* Bare IMG consumes one index unit without redirecting
                           its source coordinate to the IMG tag. */
                        uint32_t position=t.self?original:wire_next;
                        if(last!=SIZE_MAX)d->cht2s_anchors[last].end=position+1;
                        d->cht2s_anchors[marker]=(kl_core_cht2s_anchor){position+1,position+2,group};
                        if(report){
                            report->units++;
                            report->newline=0;
                        }
                        last=marker;unit=marker+1;had_text=1;after_br=-1;
                        wire_next=position+1;wire=EPUB_INDEX_TEXT;
                        tag_free(&t);original+=source_units(html,at,next);at=next;continue;
                    }
                }
                img=img&&present;
                if(present){
                    while(unit<d->unit_count&&d->units[unit].text<image->start)unit++;
                    if(unit==d->unit_count||image->end<=image->start||d->units[unit].source!=at||d->units[unit].text!=image->start||
                       (report&&epub_report_unit(report,d,unit))){
                        tag_free(&t);goto unsupported;
                    }
                    size_t begin=unit;
                    /* Paired images inherit the index cursor or the SVG's
                       pending redirect. Self-closing images set their own. */
                    int inherit=paired||(!t.self&&(video||(depth&&source_scope[depth-1]==SOURCE_IMAGE_SPAN)));
                    uint32_t position=inherit?wire_next:original;
                    if(paired&&svg_redirect!=UINT32_MAX)position=svg_redirect;
                    if(shifts&&svg_image&&position!=original&&add_mark_shift(shifts,original,original+1,position)){
                        tag_free(&t);goto unsupported;
                    }
                    d->cht2s_anchors[unit]=(kl_core_cht2s_anchor){position+1,position+2,group};
                    while(unit<d->unit_count&&d->units[unit].text<image->end){
                        if(d->units[unit].source!=at){tag_free(&t);goto unsupported;}
                        if(report)report->positions[unit]=report->units;
                        unit++;
                    }
                    if(report){
                        uint32_t end=unit<d->unit_count?d->units[unit].utf16:d->utf16_length;
                        report->units++;report->removed+=end-d->units[begin].utf16-1;report->newline=0;
                    }
                    wire_next=position+1;wire=EPUB_INDEX_TEXT;after_video=video;
                    if(video){
                        wire_next++;wire=EPUB_INDEX_BREAK;epub_report_break(report);
                        last=SIZE_MAX;after_br=-1;
                    }else if(paragraph){
                        if(last!=SIZE_MAX)d->cht2s_anchors[last].end=(paired?position:original)+1;
                        last=begin;had_text=1;after_br=-1;
                    }
                    if(svg_image){
                        if(paired_space&&svg_inline){
                            wire_next++;
                            if(report){report->units++;report->inserted++;}
                        }
                        indexed_edge=1;
                        svg_join=0;
                        svg_redirect=UINT32_MAX;
                    }
                }
            }
            if(video||svg_image){
                tag_free(&t);original+=source_units(html,at,next);at=next;continue;
            }
            if(report&&body){
                int allowed=paragraph||verbatim?one_of(t.name,"span b strong i em u a small big s strike sub sup ruby rb rp rt"):
                    is_container||image_span||!strcmp(t.name,"body");
                if(t.hidden||hidden_style(t.style)||(!is_p&&!code&&!br&&!img&&!allowed&&!standalone_rule)||
                   (br&&((!paragraph&&!between_blocks)||t.closing||(!t.self&&!bare_br)))){
                    tag_free(&t);goto unsupported;
                }
            }
            if(paragraph&&!is_p&&!img){
                if(br&&had_text&&(t.self||bare_br)){
                    if(last!=SIZE_MAX)d->cht2s_anchors[last].end=original+1;
                    last=SIZE_MAX;
                    /* Plain BR keeps the next text run's actual source offset.
                       XHTML BR redirects that run to its opening tag. */
                    if(after_video)after_br=EPUB_BREAK_NONE;
                    else after_br=bare_br?EPUB_BREAK_BARE:(int)original+1;
                }else{
                    after_br=-1;
                    /* A whitespace-only inline note disappears entirely in the
                       index. The following literal continues the prior run. */
                    if(t.closing&&!strcmp(t.name,"a")&&depth&&unit==node_first_unit[depth-1]+1){
                        const kl_core_document_unit *blank=&d->units[unit-1];
                        const kl_core_epub_wire_replacement *run=wire_run_at_or_after(d,blank->text);
                        if(blank->end==at&&run&&run->byte==blank->text&&!run->length&&
                           collapsed_text_space(html,blank->source,at))after_br=(int)wire_next;
                    }
                    if(!code&&!one_of(t.name,"span b strong i em u a small big s strike sub sup ruby rb rp rt"))invalid=1;
                }
                if(t.hidden||hidden_style(t.style))invalid=1;
            }
            if(t.closing){
                if(!depth){tag_free(&t);goto unsupported;}
                depth--;
                if(ruby_text[depth]&&unit==node_first_unit[depth]&&wire==EPUB_INDEX_TEXT)
                    after_br=(int)wire_next;
                if(unit>node_first_unit[depth]&&!(code&&code_kind!=CODE_TEXT&&!code_emitted))
                    indexed_edge=1;
                if(join_after_code)after_br=(int)wire_next;
                if(is_p&&paragraph){
                    if(invalid){
                        if(shifts)shifts->count=shifts->paragraph_start;
                        if(report){tag_free(&t);goto unsupported;}
                        if(unit>first)memset(d->cht2s_anchors+first,0,(unit-first)*sizeof(*d->cht2s_anchors));
                        d->cht2s_style_count=first_style;
                        if(++group==0){tag_free(&t);goto unsupported;}
                    }
                    paragraph=0;
                }
                if(source_scope[depth]==SOURCE_NESTED_LIST){
                    paragraph=(int)depth;first=unit;first_style=d->cht2s_style_count;
                    last=SIZE_MAX;had_text=0;invalid=0;after_br=-1;paragraph_svg_space=0;
                }
                if(!strcmp(t.name,"body"))body=0;
            }else if(!t.self&&!one_of(t.name,"br img hr meta link input source area base col embed param track wbr")){
                if(!body&&one_of(t.name,"script style")){
                    size_t closing=find_close(html,len,next,t.name);tag end={0};
                    int valid=closing<len&&!read_tag(&input,closing,&end)&&end.closing&&
                        (!strcmp(t.name,"script")||d->translation_mark_count||((d->full_foreign||!has_style_token(html+next,closing-next,"wr-translate"))&&
                            !has_style_token(html+next,closing-next,"wr-cht2s")));
                    next=end.end;tag_free(&end);tag_free(&t);
                    if(!valid)goto unsupported;
                    original+=source_units(html,at,next);at=next;continue;
                }
                if(depth>=DEPTH_LIMIT||one_of(t.name,"script style")){tag_free(&t);goto unsupported;}
                ruby_text[depth]=!strcmp(t.name,"rt");
                const kl_core_epub_translation_mark *mark=translation_at(d->translation_marks,d->translation_mark_count,&mark_cursor,at);
                int mode=mark?(int)mark->mode:cht2s_representation(&input,&t);
                if(mode<0){tag_free(&t);goto unsupported;}
                if(!d->translation_mark_count&&!d->full_foreign&&t.style&&has_style_token(t.style,strlen(t.style),"wr-translate")){tag_free(&t);goto unsupported;}
                if(!mark&&!mode&&depth)mode=modes[depth-1];
                source_scope[depth]=nested_list?SOURCE_NESTED_LIST:list_item&&!list_container?SOURCE_LIST_ITEM:
                    image_span?SOURCE_IMAGE_SPAN:div_text?SOURCE_DIV_TEXT:SOURCE_ORDINARY;
                node_first_unit[depth]=unit;
                modes[depth++]=mode;
                if(!strcmp(t.name,"body"))body=1;
                if(is_p&&body){
                    if(shifts)shifts->paragraph_start=shifts->count;
                    if(paragraph){tag_free(&t);goto unsupported;}
                    paragraph=(int)depth;first=unit;first_style=d->cht2s_style_count;last=SIZE_MAX;
                    paragraph_svg_space=svg_text_paragraph(t.name);
                    invalid=t.hidden||hidden_style(t.style);had_text=0;after_br=-1;
                }
            }
            tag_free(&t);
        }
        original+=source_units(html,at,next);at=next;
    }
    return;
unsupported:
    free(d->cht2s_anchors);d->cht2s_anchors=NULL;
    free(d->cht2s_styles);d->cht2s_styles=NULL;d->cht2s_style_count=0;
}
static void index_mark_breaks(kl_core_document *doc,const char *html,size_t len){
    kl_core_document index=*doc;
    mark_shift_builder shifts={0};
    index.cht2s_anchors=NULL;index.cht2s_styles=NULL;index.cht2s_style_count=0;
    cht2s_coordinates(html,len,NULL,0,KL_CORE_TEXT_ORIGINAL,&index,NULL,&shifts);
    if(index.cht2s_anchors){doc->mark_shifts=shifts.runs;doc->mark_shift_count=shifts.count;}
    else free(shifts.runs);
    free(index.cht2s_anchors);free(index.cht2s_styles);
}
kl_core_cht2s_anchor *kl_core_document_epub_annotation_anchors(const kl_core_document *doc,const char *html,size_t len){
    if(!doc||!html||len!=doc->html_length||doc->source_reordered||
       doc->native_cht2s||doc->native_foreign||doc->translation_mark_count)return NULL;
    kl_core_document index=*doc;
    index.cht2s_anchors=NULL;index.cht2s_styles=NULL;index.cht2s_style_count=0;
    cht2s_coordinates(html,len,NULL,0,KL_CORE_TEXT_ORIGINAL,&index,NULL,NULL);
    free(index.cht2s_styles);
    return index.cht2s_anchors;
}
static uint32_t mark_offset(const kl_core_document *doc,uint32_t offset,int inverse){
    size_t lo=0,hi=doc->mark_shift_count;
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;
        const kl_core_epub_mark_shift *r=&doc->mark_shifts[mid];
        uint32_t start=inverse?r->index:r->raw;
        if(offset<start)hi=mid;
        else if(offset-start>=r->end-r->raw)lo=mid+1;
        else return (inverse?r->raw:r->index)+(offset-start);
    }
    return offset;
}
uint32_t kl_core_document_epub_mark_offset(const kl_core_document *doc,uint32_t raw){return mark_offset(doc,raw,0);}
uint32_t kl_core_document_epub_mark_source(const kl_core_document *doc,uint32_t indexed){return mark_offset(doc,indexed,1);}
int kl_core_document_parse_cht2s(const char *html,size_t len,kl_core_text_display display,
    const char *css,size_t css_len,kl_core_document *out){
    if(!out)return -1;
    memset(out,0,sizeof(*out));
    if(!css||!css_len||css_len>512u*1024||memchr(css,0,css_len)||
       (display!=KL_CORE_TEXT_ORIGINAL&&display!=KL_CORE_TEXT_SIMPLIFIED))return -1;
    if(css_len>=3&&!memcmp(css,"\xef\xbb\xbf",3)){css+=3;css_len-=3;}
    while(css_len&&isspace((unsigned char)*css)){css++;css_len--;}
    if(css_len>=8&&same(css,8,"@charset")){
        const char *end=memchr(css,';',css_len);
        if(!end)return -1;
        css_len-=(size_t)(end-css)+1;css=end+1;
    }
    css_rule *rules=calloc(2048,sizeof(*rules));cht2s_rule *marked=calloc(2048,sizeof(*marked));
    if(!rules||!marked){free(rules);free(marked);return -2;}
    size_t count=css_rules(css,css_len,rules,2048),used=0;
    int rc=-1,has_variant=0;
    for(size_t i=0;i<count&&count<2048;i++){
        int important,kind=cht2s_declaration(rules[i].body,rules[i].body_len,&important);
        if(!kind)continue;
        if(!selector_rank(rules[i].selector,rules[i].selector_len,NULL))goto done;
        marked[used++]=(cht2s_rule){rules[i].selector,rules[i].selector_len,kind,important};
        if(kind>1)has_variant=1;
    }
    if(has_variant){
        rc=document_parse(html,len,out,0,0,display,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,marked,used,NULL,0,0);
        if(rc==-1)rc=document_parse(html,len,out,0,1,display,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,marked,used,NULL,0,0);
        if(!rc){
            out->native_cht2s=1;
            if(!has_style_token(css,css_len,"wr-translate"))cht2s_coordinates(html,len,marked,used,display,out,NULL,NULL);
        }
    }
done:
    free(rules);free(marked);return rc;
}
static int standard_translation_sheet(const char *href,void *context){
    while(!strncmp(href,"../",3))href+=3;
    if(!strcmp(href,"wereadstyle/wrtranslation.css"))*(int *)context=1;
    return 0;
}
int kl_core_document_parse_epub(const char *html,size_t len,kl_core_text_display display,kl_core_epub_original_mode original,
    const char *css,size_t css_len,kl_core_document *out){
    if(!out)return -1;
    memset(out,0,sizeof(*out));
    if(!html||(!css&&css_len))return -1;
    if(len>KL_CORE_DOCUMENT_MAX_HTML||css_len>512u*1024)return -2;
    int foreign=has_style_token(html,len,"wr-translate")||has_style_token(css,css_len,"wr-translate");
    int standard=0;
    if(!foreign&&has_style_token(html,len,"wereadstyle/wrtranslation.css")&&
       (has_style_token(html,len,"wr-translation")||
                  (has_style_token(html,len,"wr-traditional")&&has_style_token(html,len,"wr-simplified")))&&
       !kl_core_document_stylesheet_links(html,len,standard_translation_sheet,&standard)&&standard){
        if(!has_style_token(css,css_len,"wr-cht2s")&&!has_style_token(html,len,"wr-cht2s")){
            /* Keep translation anchors when the chapter links the standard
               sheet from a nested member and its shared archive is absent. */
            static const char translation[]=".wr-translation{wr-translate:normal}"
                ".wr-traditional{wr-cht2s:traditional}.wr-simplified{wr-cht2s:simplified}";
            css=translation;css_len=sizeof(translation)-1;
        }
    }
    if(original==KL_CORE_EPUB_ORIGINAL_LEGACY&&!foreign&&!standard&&css&&(display==KL_CORE_TEXT_ORIGINAL||display==KL_CORE_TEXT_SIMPLIFIED)&&
       has_style_token(css,css_len,"wr-cht2s")){
        int rc=kl_core_document_parse_cht2s(html,len,display,css,css_len,out);
        if(rc!=-1)return rc;
    }
    if(!foreign&&!has_style_token(html,len,"wr-cht2s")&&!has_style_token(css,css_len,"wr-cht2s"))
        return kl_core_document_project_epub(html,len,display,original,NULL,0,out);
    kl_core_document styles={0};
    int rc=document_styles(&styles,html,len,css,css_len,1,0,0,1,NULL,0);
    if(!rc&&!(styles.warnings&KL_CORE_DOC_STYLE_BUDGET))rc=kl_core_document_project_epub(html,len,display,original,
        styles.translation_marks,styles.translation_mark_count,out);
    else rc=-2;
    kl_core_document_free(&styles);
    return rc;
}
static int native_epub_byte(const kl_core_document *doc,const char *html,size_t len,
    uint32_t offset,size_t *byte){
    if(!doc||!html||!byte||len!=doc->html_length||doc->source_reordered||
       offset>doc->source_utf16_length)return -1;
    if(!offset){*byte=0;return 0;}

    const kl_core_cht2s_anchor *anchors=doc->cht2s_anchors;
    kl_core_document coordinates={0};
    if(!anchors&&!doc->native_cht2s){
        coordinates=*doc;
        coordinates.cht2s_anchors=NULL;
        coordinates.cht2s_styles=NULL;
        coordinates.cht2s_style_count=0;
        cht2s_coordinates(html,len,NULL,0,KL_CORE_TEXT_ORIGINAL,&coordinates,NULL,NULL);
        anchors=coordinates.cht2s_anchors;
    }
    size_t match=SIZE_MAX;
    if(anchors){
        for(size_t i=0;i<doc->unit_count;i++){
            const kl_core_cht2s_anchor *anchor=&anchors[i];
            if(anchor->start!=offset+1||anchor->end<=anchor->start)continue;
            if(match!=SIZE_MAX){match=SIZE_MAX;break;}
            match=doc->units[i].text;
        }
    }
    free(coordinates.cht2s_anchors);
    free(coordinates.cht2s_styles);
    if(match==SIZE_MAX)return -1;
    *byte=match;
    return 0;
}
int kl_core_document_native_epub_byte(const kl_core_document *doc,const char *html,size_t len,
    uint32_t offset,size_t *byte){
    if(!doc||!html||len!=doc->html_length||!byte)return -1;
    if(!offset||(!doc->native_foreign&&!doc->translation_mark_count)||doc->full_foreign)
        return native_epub_byte(doc,html,len,offset,byte);
    if(doc->native_cht2s&&!native_epub_byte(doc,html,len,offset,byte))return 0;
    kl_core_document all={0};
    size_t anchor;
    int rc=kl_core_document_project_epub(html,len,KL_CORE_TEXT_WITH_TRANSLATION,doc->original_mode,
        doc->translation_marks,doc->translation_mark_count,&all);
    if(!rc)rc=native_epub_byte(&all,html,len,offset,&anchor);
    if(!rc)rc=kl_core_document_display_position(html,len,&all,doc,anchor,byte);
    kl_core_document_free(&all);
    return rc;
}
static int epub_layout_only_separator(const kl_core_document *doc,size_t unit){
    size_t byte=doc->units[unit].text;
    if(doc->text[byte]!='\n'&&doc->text[byte]!=' ')return 0;
    const kl_core_epub_wire_replacement *run=wire_run_at_or_after(doc,byte);
    /* Skip a layout-only unit or its immediately preceding newline. */
    return run&&run->byte<=byte+(doc->text[byte]=='\n')&&!run->length;
}
static int epub_report_separator(const kl_core_document *doc,const char *html,size_t unit){
    const kl_core_document_unit *u=&doc->units[unit];
    /* A paragraph break inserted by the renderer has no XHTML glyph. */
    return epub_layout_only_separator(doc,unit)||(doc->full_cht2s&&doc->text[u->text]=='\n'&&
        u->source<doc->html_length&&html[u->source]=='<');
}
int kl_core_document_native_epub_report_pages(const kl_core_document *doc,const char *html,size_t len,
    kl_core_native_epub_page *pages,size_t count,uint32_t *words){
    if(!doc||!html||!pages||!count||!words||len!=doc->html_length||
       (!doc->cloud_supported&&!doc->native_video&&!doc->native_code&&!doc->native_svg)||
       (doc->native_cht2s&&(!doc->full_cht2s||!doc->translation_mark_count))||doc->source_reordered||
       doc->warnings&(KL_CORE_DOC_UNKNOWN_ENTITY|KL_CORE_DOC_TEXT_CONTROLS)||
       (!doc->full_cht2s&&has_style_token(html,len,"wr-cht2s")))return -1;
    /* The source pass validates note links and their optional EPUB image
       placeholder against the rendered units. */
    for(size_t i=0;i<doc->resource_count;i++)if(doc->resources[i].kind!=KL_CORE_RESOURCE_LINK&&
        doc->resources[i].kind!=KL_CORE_RESOURCE_TEXT_NOTE&&doc->resources[i].kind!=KL_CORE_RESOURCE_NOTEREF&&
        doc->resources[i].kind!=KL_CORE_RESOURCE_IMAGE)return -1;
    kl_core_document mapped=*doc;
    mapped.cht2s_anchors=NULL;mapped.cht2s_styles=NULL;mapped.cht2s_style_count=0;
    epub_report_stream report={.positions=calloc(doc->unit_count,sizeof(uint32_t))};
    if(!report.positions)return -1;
    cht2s_coordinates(html,len,NULL,0,doc->full_cht2s?KL_CORE_TEXT_WITH_TRANSLATION:KL_CORE_TEXT_ORIGINAL,&mapped,&report,NULL);
    int rc=-1;
    int terminal=!doc->native_code||doc->code_final_break;
    uint32_t final_break=terminal&&doc->length&&doc->text[doc->length-1]!='\n';
    if(!mapped.cht2s_anchors||(terminal&&!report.newline)||
       report.units+report.removed!=doc->utf16_length+report.inserted+final_break)goto done;
    size_t unit=0,image=0;
    for(size_t i=0;i<count;i++){
        if(i&&pages[i].byte<=pages[i-1].byte)goto done;
        size_t end=pages[i].end?pages[i].end:(i+1<count?pages[i+1].byte:doc->length);
        while(unit<doc->unit_count&&doc->units[unit].text<pages[i].byte)unit++;
        if(unit==doc->unit_count||doc->units[unit].text!=pages[i].byte)goto done;
        while(unit<doc->unit_count&&doc->units[unit].text<end&&!mapped.cht2s_anchors[unit].start&&
              epub_report_separator(doc,html,unit))unit++;
        if(unit==doc->unit_count||doc->units[unit].text>=end||
           !mapped.cht2s_anchors[unit].start||mapped.cht2s_anchors[unit].start>doc->source_utf16_length)goto done;
        pages[i].byte=doc->units[unit].text;
        while(image<doc->resource_count){
            const kl_core_document_resource *r=&doc->resources[image];
            if(r->kind==KL_CORE_RESOURCE_IMAGE&&r->end>pages[i].byte)break;
            image++;
        }
        pages[i].html_offset=mapped.cht2s_anchors[unit].start-1;
        int tail_mapped=0;
        size_t tail_end=end;
        if(pages[i].end){
            if(pages[i].end<=pages[i].byte||pages[i].end>doc->length||
               (i+1<count&&pages[i].end>pages[i+1].byte)||
               !kl_core_utf8_boundary(doc->text,doc->length,pages[i].end))goto done;
            size_t last=unit;
            while(last+1<doc->unit_count&&doc->units[last+1].text<pages[i].end)last++;
            while(last>unit&&!mapped.cht2s_anchors[last].start&&epub_report_separator(doc,html,last))last--;
            size_t at=doc->units[last].text;
            uint32_t cp;
            if(kl_core_utf8_next(doc->text,pages[i].end,&at,&cp))goto done;
            tail_end=at;
            tail_mapped=!!mapped.cht2s_anchors[last].start;
            const kl_core_document_unit *tail=&doc->units[last];
            size_t spaces=0;
            if(cp==' '&&tail_mapped&&tail->source<tail->end&&tail->end<=len)
                spaces=native_tab_run(html+tail->source,tail->end-tail->source,NULL);
            pages[i].last=report.positions[last]+(spaces?(uint32_t)spaces-1:(cp>0xffff));
        }
        pages[i].text_offset=report.positions[unit];
        while(image<doc->resource_count&&doc->resources[image].start<end){
            const kl_core_document_resource *r=&doc->resources[image++];
            if(r->kind!=KL_CORE_RESOURCE_IMAGE)continue;
            if(r->start<pages[i].byte||r->end>end)goto done;
            if(r->end==tail_end)tail_mapped=1;
        }
        if(pages[i].end&&!tail_mapped)goto done;
    }
    *words=report.units;rc=0;
done:
    free(report.positions);free(mapped.cht2s_anchors);free(mapped.cht2s_styles);return rc;
}
static int append_epub_excerpt(char *out,size_t capacity,size_t *used,const char *text,size_t length){
    size_t available=capacity-1-*used,count=length;
    if(count>available){
        count=available;
        while(count&&((unsigned char)text[count]&0xc0)==0x80)count--;
    }
    memcpy(out+*used,text,count);*used+=count;
    out[*used]=0;
    return count==length;
}
static int append_epub_wire_section(const kl_core_document *d,char *out,size_t capacity,size_t *used,
    size_t from,size_t to,size_t *crlf,size_t *replacement,int review){
    while(*crlf<d->code_crlf_count||*replacement<d->wire_replacement_count){
        size_t newline=*crlf<d->code_crlf_count?d->code_crlf[*crlf]:SIZE_MAX;
        const kl_core_epub_wire_replacement *run=*replacement<d->wire_replacement_count?&d->wire_replacements[*replacement]:NULL;
        int replace=run&&run->byte<newline;
        size_t byte=replace?run->byte:newline;
        if(byte>=to)break;
        if(replace)(*replacement)++;else (*crlf)++;
        if(byte<from)continue;
        size_t rendered=replace?run->rendered:1;
        if(rendered>to-byte)return 0;
        const char *text=replace?run->text:"\r\n";
        size_t length=replace?run->length:2;
        if(review&&replace&&length==3&&!memcmp(text,"\xef\x84\x80",3)){
            text="[插图]";length=sizeof("[插图]")-1;
        }
        if(!append_epub_excerpt(out,capacity,used,d->text+from,byte-from)||
           !append_epub_excerpt(out,capacity,used,text,length))return 0;
        from=byte+rendered;
    }
    return append_epub_excerpt(out,capacity,used,d->text+from,to-from);
}
/* Zero-width wire text belongs before the following glyph, including an
   image. A page starting exactly on that glyph has already skipped it. */
static int append_epub_insertions(const kl_core_document *d,size_t byte,size_t *replacement,
        char *out,size_t capacity,size_t *used){
    while(*replacement<d->wire_replacement_count){
        const kl_core_epub_wire_replacement *run=&d->wire_replacements[*replacement];
        if(run->byte!=byte||run->rendered)break;
        (*replacement)++;
        if(!append_epub_excerpt(out,capacity,used,run->text,run->length))return 0;
    }
    return 1;
}
typedef enum { EPUB_CHAPTER_EXCERPT,EPUB_PAGE_EXCERPT,EPUB_REVIEW_EXCERPT } epub_excerpt_kind;
static int native_epub_excerpt(const kl_core_document *d,size_t from,size_t to,
        int final,epub_excerpt_kind kind,char *out,size_t capacity){
    int review=kind==EPUB_REVIEW_EXCERPT;
    if(!d||!out||from>=to||to>d->length||!capacity)return -1;
    size_t at=from,used=0,crlf=0,replacement=0,high=d->code_crlf_count;
    while(crlf<high){
        size_t middle=crlf+(high-crlf)/2;
        if(d->code_crlf[middle]<from)crlf=middle+1;else high=middle;
    }
    high=d->wire_replacement_count;
    while(replacement<high){
        size_t middle=replacement+(high-replacement)/2;
        if(d->wire_replacements[middle].byte<from)replacement=middle+1;else high=middle;
    }
    /* Wire-only characters at an exact page anchor precede its glyph. */
    while(kind!=EPUB_CHAPTER_EXCERPT&&replacement<d->wire_replacement_count&&
          d->wire_replacements[replacement].byte==from&&!d->wire_replacements[replacement].rendered)
        replacement++;
    int complete=1;
    for(size_t i=0;i<d->resource_count;i++){
        const kl_core_document_resource *image=&d->resources[i];
        if(image->kind!=KL_CORE_RESOURCE_IMAGE||image->end<=at)continue;
        if(image->start>=to)break;
        if(image->start<at||image->end>to||image->start>=image->end)return -1;
        const char *holder=image->video?"\xef\x84\x81":"\xef\x84\x80";
        if(review)holder=image->video?"[视频]":"[插图]";
        if(complete)complete=append_epub_wire_section(d,out,capacity,&used,at,image->start,&crlf,&replacement,review)&&
            append_epub_insertions(d,image->start,&replacement,out,capacity,&used)&&
            append_epub_excerpt(out,capacity,&used,holder,strlen(holder));
        at=image->end;
    }
    if(complete)complete=append_epub_wire_section(d,out,capacity,&used,at,to,&crlf,&replacement,review);
    if(complete&&(final||kind==EPUB_PAGE_EXCERPT)){
        complete=append_epub_insertions(d,to,&replacement,out,capacity,&used);
        if(complete&&final&&(!d->native_code||d->code_final_break)&&d->text[to-1]!='\n')
            append_epub_excerpt(out,capacity,&used,"\n",1);
    }
    return review&&!complete?1:0;
}
int kl_core_document_native_epub_excerpt(const kl_core_document *d,size_t from,size_t to,int final,char *out,size_t capacity){
    return native_epub_excerpt(d,from,to,final,EPUB_CHAPTER_EXCERPT,out,capacity);
}
int kl_core_document_native_epub_page_excerpt(const kl_core_document *d,size_t from,size_t to,int final,char *out,size_t capacity){
    return native_epub_excerpt(d,from,to,final,EPUB_PAGE_EXCERPT,out,capacity);
}
int kl_core_document_native_review_excerpt(const kl_core_document *d,size_t from,size_t to,char *out,size_t capacity){
    return native_epub_excerpt(d,from,to,0,EPUB_REVIEW_EXCERPT,out,capacity);
}
int kl_core_document_parse_text(const char *text,size_t len,kl_core_document *out){return document_parse(text,len,out,1,0,KL_CORE_TEXT_ORIGINAL,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,NULL,0,NULL,0,0);}
static int reference_source_tag(const char *html,size_t start,size_t end,const char *name){
    size_t length=strlen(name);
    if(end-start<=length+1||html[start]!='<'||!same(html+start+1,length,name))return 0;
    unsigned char next=(unsigned char)html[start+length+1];
    return next=='>'||next=='/'||isspace(next);
}
static int reference_whitespace(reference_excerpt *excerpt,const char *html,size_t start,size_t end){
    if(start==end)return 0;
    size_t bytes=excerpt->bytes;
    unsigned units=excerpt->units;
    int space_in_run=excerpt->space_in_run,found=0;
    size_t at=start;
    while(at<end){
        if(html[at]=='<'){
            parser input={.html=html,.len=end};tag boundary={0};
            int rc=read_tag(&input,at,&boundary);
            size_t next=boundary.end;tag_free(&boundary);
            if(rc||next<=at||next>end)break;
            excerpt->space_in_run=0;at=next;continue;
        }
        if(!html[at]||!strchr(" \t\r\n\f",html[at]))break;
        reference_character(excerpt,html[at++]=='\t'?'\t':' ');
        found=1;
    }
    if(at==end&&found)return 1;
    /* Use the rendered separator when its source spans a suppressed subtree. */
    excerpt->bytes=bytes;excerpt->units=units;excerpt->space_in_run=space_in_run;
    return 0;
}
int kl_core_document_reference_excerpt(const kl_core_document *d,const char *html,size_t len,
        size_t from,size_t to,char out[KL_CORE_DOCUMENT_REFERENCE_BYTES]){
    if(!d||!html||!out||len!=d->html_length||from>=to||to>d->length)return -1;
    size_t lo=0,hi=d->unit_count;
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;
        if(d->units[mid].text<from)lo=mid+1;else hi=mid;
    }
    if(lo==d->unit_count||d->units[lo].text!=from)return -1;
    reference_excerpt excerpt={0};
    for(size_t i=lo;i<d->unit_count&&d->units[i].text<to&&excerpt.units<=KL_CORE_TRANSLATE_REFERENCE_UNITS;i++){
        const kl_core_document_unit *unit=&d->units[i];
        size_t start=unit->source,end=unit->end;
        int mapped=start<end&&end<=len;
        uint32_t cp;size_t at=unit->text;
        if(kl_core_utf8_next(d->text,to,&at,&cp))return -1;
        if(cp!='\n'&&mapped&&(reference_source_tag(html,start,end,"img")||
            reference_source_tag(html,start,end,"image")||reference_source_tag(html,start,end,"video"))){
            /* All of the on-screen alt placeholder shares a single source tag. */
            if(!i||d->units[i-1].source!=start||d->text[d->units[i-1].text]=='\n')
                reference_character(&excerpt,REFERENCE_IMAGE);
            while(i+1<d->unit_count&&d->units[i+1].source==start&&
                d->text[d->units[i+1].text]!='\n')i++;
            continue;
        }
        if(cp!=' '||!mapped||!reference_whitespace(&excerpt,html,start,end))
            reference_character(&excerpt,cp);
    }
    memcpy(out,excerpt.text,excerpt.bytes);out[excerpt.bytes]=0;
    return 0;
}
int kl_core_document_anchor(const kl_core_document *d,size_t byte,kl_core_source_anchor *a){
    if(!d||!a||byte>d->length)return -1;
    if(byte==d->length){*a=(kl_core_source_anchor){(uint32_t)d->html_length,0};return 0;}
    size_t lo=0,hi=d->unit_count;
    while(lo<hi){size_t m=lo+(hi-lo)/2;if(d->units[m].text<byte)lo=m+1;else hi=m;}
    if(lo==d->unit_count||d->units[lo].text!=byte)return -1;
    size_t first=lo;while(first&&d->units[first-1].source==d->units[lo].source)first--;
    *a=(kl_core_source_anchor){d->units[lo].source,(uint32_t)(lo-first)};return 0;
}
int kl_core_document_find_anchor(const kl_core_document *d,const char *id,size_t *byte) {
    if(!d||!id||!*id||!byte)return -1;
    for(size_t i=0;i<d->anchor_count;i++)if(!strcmp(d->anchors[i].id,id)){*byte=d->anchors[i].text;return 0;}
    for(size_t i=0;i<d->block_count;i++)if(d->blocks[i].id&&!strcmp(d->blocks[i].id,id)){*byte=d->blocks[i].start;return 0;}
    return -1;
}
int kl_core_document_locate(const kl_core_document *d,kl_core_source_anchor a,size_t *byte){
    if(!d||!byte)return -1;
    if(a.source==d->html_length && !a.ordinal){*byte=d->length;return 0;}
    if(d->source_reordered){
        for(size_t i=0;i<d->unit_count;i++)if(d->units[i].source==a.source){
            if(!a.ordinal){*byte=d->units[i].text;return 0;}a.ordinal--;
        }
        return -1;
    }
    size_t lo=0,hi=d->unit_count;
    while(lo<hi){size_t m=lo+(hi-lo)/2;if(d->units[m].source<a.source)lo=m+1;else hi=m;}
    if(lo<d->unit_count&&a.ordinal<d->unit_count-lo&&d->units[lo+a.ordinal].source==a.source){
        *byte=d->units[lo+a.ordinal].text;return 0;
    }
    if(!a.ordinal)for(size_t i=0;i<d->code_break_alias_count;i++){
        const kl_core_epub_break_alias *alias=&d->code_break_aliases[i];
        if(alias->source==a.source&&alias->byte<=d->length){*byte=alias->byte;return 0;}
    }
    return -1;
}
static int representation(const tag *t){
    if(!t->classes)return 0;
    return class_token(t->classes,"wr-translation",14)?1:class_token(t->classes,"wr-traditional",14)?2:
        class_token(t->classes,"wr-simplified",13)?3:0;
}
static void base_classes(const char *s,char out[4097]){
    size_t n=0;if(!s)s="";
    while(*s){while(isspace((unsigned char)*s))s++;const char *first=s;while(*s&&!isspace((unsigned char)*s))s++;
        size_t len=(size_t)(s-first);if(!len)break;
        if(same(first,len,"wr-translation")||same(first,len,"wr-traditional")||same(first,len,"wr-simplified"))continue;
        if(n)out[n++]=' ';memcpy(out+n,first,len);n+=len;
    }out[n]=0;
}
static int compare_source(const void *a,const void *b){uint32_t x=*(const uint32_t *)a,y=*(const uint32_t *)b;return (x>y)-(x<y);}
static int original_sources(const char *html,size_t len,const kl_core_epub_translation_mark *marks,size_t mark_count,
    uint32_t *hidden,size_t *count){
    kl_core_document all={0};
    int rc=document_parse(html,len,&all,0,0,KL_CORE_TEXT_WITH_TRANSLATION,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,NULL,0,marks,mark_count,0);
    if(rc==-1)rc=document_parse(html,len,&all,0,1,KL_CORE_TEXT_WITH_TRANSLATION,KL_CORE_EPUB_ORIGINAL_LEGACY,NULL,0,NULL,0,marks,mark_count,0);
    if(rc)return rc;
    parser input={.html=html,.len=len};*count=0;
    for(size_t i=0;i<all.block_count;i++){
        const kl_core_document_block *translated=&all.blocks[i];tag t={0};
        if(read_tag(&input,translated->source,&t)){tag_free(&t);continue;}
        if(!translated->foreign_translation){tag_free(&t);continue;}
        char classes[4097];base_classes(t.classes,classes);
        for(size_t k=i;k>0;k--){
            const kl_core_document_block *b=&all.blocks[k-1];if(b->parent_source!=translated->parent_source)continue;
            tag candidate={0};if(read_tag(&input,b->source,&candidate)){tag_free(&candidate);break;}
            char base[4097];base_classes(candidate.classes,base);
            int paired=!b->foreign_translation&&!b->cht2s_variant&&!strcmp(t.name,candidate.name)&&
                (b->translation_reference||(!representation(&candidate)&&!strcmp(base,classes)));
            tag_free(&candidate);
            if(paired&&*count<ITEM_LIMIT)hidden[(*count)++]=b->source;
            break; /* Only an immediate original sibling is a proven pair. */
        }tag_free(&t);
    }
    kl_core_document_free(&all);qsort(hidden,*count,sizeof(*hidden),compare_source);return 0;
}
int kl_core_document_display_position(const char *html,size_t len,const kl_core_document *from,
    const kl_core_document *to,size_t anchor,size_t *byte){
    if(!html||!from||!to||!byte||from->html_length!=len||to->html_length!=len||!to->unit_count)return -1;
    kl_core_source_anchor source;
    if(kl_core_document_anchor(from,anchor,&source))return -1;
    if(!kl_core_document_locate(to,source,byte))return 0;
    const kl_core_document_block *block=NULL,*target=NULL;
    for(size_t i=0;i<from->block_count;i++){
        const kl_core_document_block *b=&from->blocks[i];
        if(b->start<=anchor&&anchor<b->end&&(!block||b->end-b->start<block->end-block->start))block=b;
    }
    parser input={.html=html,.len=len};tag old={0};int kind=0;
    if(block&&!read_tag(&input,block->source,&old))
        kind=block->cht2s_variant?(int)block->cht2s_variant:
            block->foreign_translation?KL_CORE_MARK_NORMAL:representation(&old);
    char classes[4097];base_classes(old.classes,classes);
    for(size_t i=0;kind&&i<to->block_count;i++){
        const kl_core_document_block *b=&to->blocks[i];if(b->parent_source!=block->parent_source)continue;
        if((kind==2&&b->source<block->source)||(kind!=2&&b->source>block->source))continue;
        tag candidate={0};if(read_tag(&input,b->source,&candidate)){tag_free(&candidate);continue;}
        int candidate_kind=b->cht2s_variant?(int)b->cht2s_variant:
            b->foreign_translation?KL_CORE_MARK_NORMAL:representation(&candidate);
        char base[4097];base_classes(candidate.classes,base);
        int foreign_pair=block->foreign_translation&&b->translation_reference&&!b->foreign_translation&&!b->cht2s_variant;
        int same_family=block->cht2s_variant?b->cht2s_variant!=0:foreign_pair||!strcmp(classes,base);
        int paired=!strcmp(old.name,candidate.name)&&same_family&&
            (foreign_pair||candidate_kind==(kind==2?3:kind==3?2:0));
        tag_free(&candidate);if(!paired)continue;
        if(!target||(kind==2?b->source<target->source:b->source>target->source))target=b;
    }
    tag_free(&old);
    if(target&&(block->cht2s_variant||(block->foreign_translation&&from->translation_mark_count))){
        /* The stylesheet distinguishes the views but does not identify
           pairs. Preserve offsets only for adjacent sibling blocks. */
        uint32_t first=block->source<target->source?block->source:target->source;
        uint32_t last=block->source>target->source?block->source:target->source;
        const kl_core_document *views[]={from,to};
        for(size_t j=0;target&&j<2;j++)
            for(size_t i=0;i<views[j]->block_count;i++){
                const kl_core_document_block *b=views[j]->blocks+i;
                if(b->source>first&&b->source<last&&b->parent_source==block->parent_source){
                    target=NULL;break;
                }
            }
    }
    if(target){
        /* Traditional/simplified use parsed UTF16 within the paired paragraph,
           never raw-HTML or whole-book ratios. Foreign hiding retains the
           original paragraph start: no official foreign inverse is proven. */
        uint32_t start16=0,at16=0,offset=0;int started=0;
        for(size_t i=0;kind!=1&&i<from->unit_count;i++){
            const kl_core_document_unit *u=&from->units[i];if(u->text<block->start)continue;if(u->text>anchor)break;
            if(!started){start16=u->utf16;started=1;}at16=u->utf16;
        }
        if(started)offset=at16-start16;
        started=0;*byte=target->start;
        for(size_t i=0;i<to->unit_count;i++){
            const kl_core_document_unit *u=&to->units[i];if(u->text<target->start)continue;if(u->text>=target->end)break;
            if(!started){start16=u->utf16;started=1;}
            if(u->utf16-start16>offset)break;*byte=u->text;
        }return 0;
    }
    /* Missing/unpaired publisher markup: keep the nearest visible source,
       including when an expired entitlement must hide a translated node. */
    size_t i=0;while(i<to->unit_count&&to->units[i].source<source.source)i++;
    if(i==to->unit_count)i--;*byte=to->units[i].text;return 0;
}
