#include "text_input.h"
#include "pinyin_data.h"
#include <string.h>

static size_t length(const char *s,size_t capacity){
    if(!s)return SIZE_MAX;
    for(size_t i=0;i<capacity;i++)if(!s[i])return i;return SIZE_MAX;
}
static int decode(const unsigned char *s,size_t n,uint32_t *cp,size_t *bytes){
    if(!n)return -1;
    unsigned char a=s[0];uint32_t value;size_t count;
    if(a<0x80){value=a;count=1;}
    else if(a>=0xc2&&a<=0xdf){value=a&31u;count=2;}
    else if(a>=0xe0&&a<=0xef){value=a&15u;count=3;}
    else if(a>=0xf0&&a<=0xf4){value=a&7u;count=4;}
    else return -1;
    if(count>n)return -1;
    for(size_t i=1;i<count;i++){
        if((s[i]&0xc0)!=0x80)return -1;
        value=(value<<6)|(s[i]&63u);
    }
    if((count==2&&value<0x80)||(count==3&&value<0x800)||(count==4&&value<0x10000)||
       value>0x10ffff||(value>=0xd800&&value<=0xdfff))return -1;
    *cp=value;*bytes=count;return 0;
}
static int valid_text(const char *text,size_t max_bytes,size_t *bytes){
    size_t n=length(text,max_bytes+1);if(n==SIZE_MAX)return 0;
    for(size_t at=0;at<n;){
        uint32_t cp;size_t count;
        if(decode((const unsigned char *)text+at,n-at,&cp,&count)||cp<32||
           (cp>=127&&cp<=159)||cp==0x2028||cp==0x2029)return 0;
        at+=count;
    }
    if(bytes)*bytes=n;return 1;
}
static int mode_valid(kl_core_text_input_mode mode){return mode>=KL_CORE_TEXT_PINYIN&&mode<=KL_CORE_TEXT_SYMBOL;}
static int state_valid(const kl_core_text_input *input){
    if(!input||!mode_valid(input->mode)||(input->language!=KL_CORE_TEXT_PINYIN&&input->language!=KL_CORE_TEXT_ENGLISH))return 0;
    if(!input->max_bytes||input->max_bytes>KL_CORE_TEXT_INPUT_STORAGE_BYTES||
       !valid_text(input->text,input->max_bytes,NULL))return 0;
    size_t n=length(input->composition,sizeof(input->composition));if(n==SIZE_MAX)return 0;
    for(size_t i=0;i<n;i++)if((input->composition[i]<'a'||input->composition[i]>'z')&&input->composition[i]!='\'')return 0;
    if(length(input->context,sizeof(input->context))==SIZE_MAX||input->suggestion_count>KL_CORE_TEXT_INPUT_SUGGESTIONS)return 0;
    return 1;
}
static size_t syllable(const char *pinyin){
    size_t lo=0,hi=sizeof(kl_core_pinyin_entries)/sizeof(*kl_core_pinyin_entries);
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;int c=strcmp(pinyin,kl_core_pinyin_entries[mid].pinyin);
        if(!c)return mid;
        if(c<0)hi=mid;else lo=mid+1;
    }
    return SIZE_MAX;
}
static const kl_core_pinyin_entry *entry(const kl_core_text_input *input){
    if(input&&input->mode==KL_CORE_TEXT_PINYIN&&input->composition[0]&&
       input->syllable_index<sizeof(kl_core_pinyin_entries)/sizeof(*kl_core_pinyin_entries))return &kl_core_pinyin_entries[input->syllable_index];
    return NULL;
}
static void suggest(kl_core_text_input *in,const char *text,size_t consumed,uint32_t weight){
    size_t n=strlen(text);if(!n||n>=KL_CORE_TEXT_INPUT_CANDIDATE_BYTES)return;
    for(size_t i=0;i<in->suggestion_count;i++)if(!strcmp(in->suggestions[i].text,text))return;
    size_t at=0;while(at<in->suggestion_count&&in->suggestions[at].weight>=weight)at++;
    if(at==KL_CORE_TEXT_INPUT_SUGGESTIONS)return;
    if(in->suggestion_count<KL_CORE_TEXT_INPUT_SUGGESTIONS)in->suggestion_count++;
    for(size_t i=in->suggestion_count-1;i>at;i--)in->suggestions[i]=in->suggestions[i-1];
    kl_core_text_suggestion *s=&in->suggestions[at];memcpy(s->text,text,n+1);s->consumed=consumed;s->weight=weight;
}
static size_t phrase_lower(const char *key,int by_word){
    size_t lo=0,hi=sizeof(kl_core_pinyin_phrases)/sizeof(*kl_core_pinyin_phrases);
    while(lo<hi){size_t mid=lo+(hi-lo)/2;
        const kl_core_pinyin_phrase *p=&kl_core_pinyin_phrases[by_word?kl_core_pinyin_phrase_words[mid]:mid];
        if(strcmp(by_word?p->word:p->pinyin,key)<0)lo=mid+1;else hi=mid;
    }return lo;
}
/* Initials are derived from the existing phrase boundaries. Only visit the
   first letter's sorted range, and never displace a complete syllable. */
static void initial_matches(kl_core_text_input *in, const char *key, size_t n, size_t count) {
    if (n < 2 || n > 6) return;
    char prefix[] = {key[0], 0};
    for (size_t i = phrase_lower(prefix, 0); i < count; i++) {
        const kl_core_pinyin_phrase *p = &kl_core_pinyin_phrases[i];
        if (p->pinyin[0] != key[0]) break;
        size_t k = 1;
        uint64_t stops = p->boundaries;
        while (k < n && stops) {
            unsigned offset = (unsigned)__builtin_ctzll(stops);
            if (p->pinyin[offset] != key[k]) break;
            stops &= stops - 1;
            k++;
        }
        if (k == n && stops && !(stops & (stops - 1))) suggest(in, p->word, n, p->weight);
    }
}

static void candidates(kl_core_text_input *in){
    in->suggestion_count=0;in->syllable_index=SIZE_MAX;in->syllable_bytes=0;in->candidate_page=0;
    if(in->mode!=KL_CORE_TEXT_PINYIN)return;
    size_t count=sizeof(kl_core_pinyin_phrases)/sizeof(*kl_core_pinyin_phrases);
    if(!in->composition[0]){
        /* Longest committed suffix first. Suggestions contain only the new tail. */
        size_t bytes=strlen(in->context);
        for(size_t start=0;start<bytes;){
            const char *prefix=in->context+start;size_t n=bytes-start;
            for(size_t at=phrase_lower(prefix,1);at<count;at++){
                const kl_core_pinyin_phrase *p=&kl_core_pinyin_phrases[kl_core_pinyin_phrase_words[at]];
                if(strncmp(p->word,prefix,n))break;
                suggest(in,p->word+n,0,p->weight);
            }
            if(in->suggestion_count)break;
            start++;while(start<bytes&&((unsigned char)in->context[start]&0xc0)==0x80)start++;
        }return;
    }
    char key[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES];size_t positions[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES],n=0,first=SIZE_MAX;
    uint64_t boundaries=0;
    for(size_t i=0;in->composition[i];i++){
        if(in->composition[i]=='\''){boundaries|=UINT64_C(1)<<n;if(first==SIZE_MAX)first=n;}
        else {key[n]=in->composition[i];positions[++n]=i+1;}
    }key[n]=0;if(!n)return;
    int exact=first==SIZE_MAX&&syllable(key)!=SIZE_MAX;
    if(!exact){
        for(size_t cut=n;cut>1;cut--){
            char saved=key[cut];key[cut]=0;
            uint64_t required=boundaries&((UINT64_C(1)<<cut)-1);
            for(size_t at=phrase_lower(key,0);at<count&&!strcmp(kl_core_pinyin_phrases[at].pinyin,key);at++){
                const kl_core_pinyin_phrase *p=&kl_core_pinyin_phrases[at];
                if((p->boundaries&required)==required){size_t consumed=positions[cut];while(in->composition[consumed]=='\'')consumed++;suggest(in,p->word,consumed,p->weight);}
            }
            key[cut]=saved;if(in->suggestion_count)break;
        }
        if(!in->suggestion_count&&n>=4){
            for(size_t at=phrase_lower(key,0);at<count&&!strncmp(kl_core_pinyin_phrases[at].pinyin,key,n);at++){
                const kl_core_pinyin_phrase *p=&kl_core_pinyin_phrases[at];
                if((p->boundaries&boundaries)==boundaries)suggest(in,p->word,strlen(in->composition),p->weight);
            }
        }
    }
    if (!exact && !boundaries && !in->suggestion_count) initial_matches(in, key, n, count);
    size_t limit=first==SIZE_MAX?n:first;
    for(size_t cut=limit;cut;cut--){
        char saved=key[cut];key[cut]=0;size_t index=syllable(key);key[cut]=saved;
        if(index!=SIZE_MAX){in->syllable_index=index;in->syllable_bytes=positions[cut];while(in->composition[in->syllable_bytes]=='\'')in->syllable_bytes++;break;}
    }
}
static void context_add(kl_core_text_input *in,const char *text){
    char joined[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES*2];size_t used=strlen(in->context),n=strlen(text),start=0;
    memcpy(joined,in->context,used);memcpy(joined+used,text,n+1);
    while(used+n-start>=sizeof(in->context)){start++;while(((unsigned char)joined[start]&0xc0)==0x80)start++;}
    strcpy(in->context,joined+start);
}
static int finish_composition(kl_core_text_input *in, int literal_fallback){
    while(in->composition[0]){
        if(!kl_core_text_input_candidate_count(in)){
            if (!literal_fallback) return -1;
            char raw[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES];strcpy(raw,in->composition);
            if(kl_core_text_input_commit_ascii(in,raw)<0)return -1;
        }else {
            size_t per_page=kl_core_text_input_candidates_per_page(in);
            if(in->candidate_page>SIZE_MAX/per_page||kl_core_text_input_choose(in,in->candidate_page*per_page)<0)return -1;
        }
    }return 0;
}
int kl_core_text_input_confirm(kl_core_text_input *input) {
    if (!state_valid(input)) return -1;
    if (!input->composition[0]) return 0;
    kl_core_text_input next = *input;
    if (finish_composition(&next, 0)) return -1;
    *input = next;
    return 1;
}

int kl_core_text_input_init(kl_core_text_input *input,const char *text){
    return kl_core_text_input_init_with_limit(input,text,KL_CORE_TEXT_INPUT_MAX_BYTES);
}
int kl_core_text_input_init_with_limit(kl_core_text_input *input,const char *text,size_t max_bytes){
    size_t n;
    if(!input||!max_bytes||max_bytes>KL_CORE_TEXT_INPUT_STORAGE_BYTES||!valid_text(text,max_bytes,&n))return -1;
    kl_core_text_input next={.max_bytes=max_bytes,.mode=KL_CORE_TEXT_PINYIN};
    memcpy(next.text,text,n+1);candidates(&next);*input=next;return 0;
}
int kl_core_text_input_set(kl_core_text_input *input,const char *text){
    size_t n;if(!state_valid(input)||!valid_text(text,input->max_bytes,&n))return -1;
    int changed=strcmp(input->text,text)||input->composition[0]||input->candidate_page||input->context[0];
    memmove(input->text,text,n+1);input->composition[0]=0;input->context[0]=0;candidates(input);return !!changed;
}
int kl_core_text_input_set_mode(kl_core_text_input *input,kl_core_text_input_mode mode){
    if(!state_valid(input)||!mode_valid(mode))return -1;
    if(input->mode==mode)return 0;
    /* Changing keyboard pages must not discard a pending Chinese word. */
    kl_core_text_input next=*input;
    if(finish_composition(&next, 1))return -1;
    next.upper=0;next.mode=mode;if(mode==KL_CORE_TEXT_PINYIN||mode==KL_CORE_TEXT_ENGLISH)next.language=mode;
    next.composition[0]=0;next.context[0]=0;candidates(&next);*input=next;return 1;
}
int kl_core_text_input_set_composition(kl_core_text_input *input,const char *pinyin){
    if(!state_valid(input)||input->mode!=KL_CORE_TEXT_PINYIN)return -1;
    size_t n=length(pinyin,KL_CORE_TEXT_INPUT_COMPOSITION_BYTES);if(n==SIZE_MAX)return -1;
    char next[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES];
    for(size_t i=0;i<n;i++){
        char c=pinyin[i];if(c>='A'&&c<='Z')c=(char)(c-'A'+'a');
        if((c<'a'||c>'z')&&c!='\'')return -1;
        if(c=='\''&&(!i||pinyin[i-1]=='\''))return -1;next[i]=c;
    }
    next[n]=0;int changed=strcmp(input->composition,next)||input->candidate_page;
    memcpy(input->composition,next,n+1);candidates(input);return !!changed;
}
int kl_core_text_input_cancel_composition(kl_core_text_input *input){
    if(!state_valid(input))return -1;
    int changed=input->composition[0]||input->candidate_page||input->context[0];
    input->composition[0]=0;input->context[0]=0;candidates(input);return !!changed;
}
int kl_core_text_input_clear(kl_core_text_input *input){return kl_core_text_input_set(input,"");}
const char *kl_core_text_input_query(const kl_core_text_input *input){return input?input->text:"";}
int kl_core_text_input_commit_ascii(kl_core_text_input *input,const char *ascii){
    if(!state_valid(input))return -1;
    size_t n=length(ascii,input->max_bytes+1),used=strlen(input->text);
    if(n==SIZE_MAX||n>input->max_bytes-used)return -1;
    for(size_t i=0;i<n;i++)if((unsigned char)ascii[i]<32||(unsigned char)ascii[i]>126)return -1;
    if(!n)return 0;
    memmove(input->text+used,ascii,n+1);input->composition[0]=0;input->context[0]=0;candidates(input);return 1;
}
int kl_core_text_input_paste(kl_core_text_input *input,const char *text){
    if(!state_valid(input))return -1;
    size_t n=length(text,4096);if(n==SIZE_MAX)return -1;if(!n)return 0;
    char normalized[KL_CORE_TEXT_INPUT_STORAGE_BYTES+1];size_t used=0;
    for(size_t at=0;at<n;){
        uint32_t cp;size_t count;
        if(decode((const unsigned char *)text+at,n-at,&cp,&count))return -1;
        int line=cp=='\n'||cp=='\r'||cp=='\t'||cp==0x2028||cp==0x2029;
        if((cp<32&&!line)||(cp>=127&&cp<=159))return -1;
        if(line){if(!used||normalized[used-1]!=' '){if(used==input->max_bytes)return -1;normalized[used++]=' ';}}
        else{if(count>input->max_bytes-used)return -1;memcpy(normalized+used,text+at,count);used+=count;}
        at+=count;
    }
    kl_core_text_input next=*input;if(finish_composition(&next, 1))return -1;
    size_t previous=strlen(next.text);if(used>input->max_bytes-previous)return -1;
    memcpy(next.text+previous,normalized,used);next.text[previous+used]=0;
    next.context[0]=0;candidates(&next);*input=next;return 1;
}
int kl_core_text_input_key(kl_core_text_input *input,uint32_t key){
    if(!state_valid(input)||key<32||(key>=127&&key<=159)||key>0x10ffff||
       (key>=0xd800&&key<=0xdfff)||key==0x2028||key==0x2029)return -1;
    if(input->mode==KL_CORE_TEXT_PINYIN){
        if(key==' '&&input->composition[0]){
            size_t per_page=kl_core_text_input_candidates_per_page(input);
            if(input->candidate_page>SIZE_MAX/per_page)return -1;
            return kl_core_text_input_choose(input,input->candidate_page*per_page);
        }
        if(key>='A'&&key<='Z')key=(char)(key-'A'+'a');
        if(key>='a'&&key<='z'){
            size_t n=strlen(input->composition);if(n+1>=sizeof(input->composition))return -1;
            input->composition[n]=(char)key;input->composition[n+1]=0;candidates(input);return 1;
        }
        if(key=='\''&&input->composition[0]){
            size_t n=strlen(input->composition);if(input->composition[n-1]=='\''||n+1>=sizeof(input->composition))return -1;
            input->composition[n]='\'';input->composition[n+1]=0;candidates(input);return 1;
        }
    }
    if(input->language==KL_CORE_TEXT_PINYIN)switch(key){
        case ',':key=0xff0c;break;case '.':key=0x3002;break;
        case '?':key=0xff1f;break;case '!':key=0xff01;break;
        case ':':key=0xff1a;break;case ';':key=0xff1b;break;
        case '(':key=0xff08;break;case ')':key=0xff09;break;
        case '\'':key=0x2018;break;case '"':key=0x201c;break;
        default:break;
    }
    if((input->mode==KL_CORE_TEXT_NUMBER||input->mode==KL_CORE_TEXT_SYMBOL)&&((key>='A'&&key<='Z')||(key>='a'&&key<='z')))return -1;
    kl_core_text_input next=*input;
    if(finish_composition(&next, 1))return -1;
    char literal[5];size_t n;
    if(key<0x80){literal[0]=(char)key;n=1;}
    else if(key<0x800){literal[0]=(char)(0xc0|(key>>6));literal[1]=(char)(0x80|(key&63));n=2;}
    else if(key<0x10000){literal[0]=(char)(0xe0|(key>>12));literal[1]=(char)(0x80|((key>>6)&63));literal[2]=(char)(0x80|(key&63));n=3;}
    else {literal[0]=(char)(0xf0|(key>>18));literal[1]=(char)(0x80|((key>>12)&63));literal[2]=(char)(0x80|((key>>6)&63));literal[3]=(char)(0x80|(key&63));n=4;}
    size_t used=strlen(next.text);if(n>input->max_bytes-used)return -1;
    memcpy(next.text+used,literal,n);next.text[used+n]=0;next.context[0]=0;candidates(&next);*input=next;return 1;
}
int kl_core_text_input_delete(kl_core_text_input *input){
    if(!state_valid(input))return -1;
    size_t n=strlen(input->composition);
    if(n){input->composition[n-1]=0;candidates(input);return 1;}
    n=strlen(input->text);if(!n)return 0;
    size_t start=n-1;while(start&&((unsigned char)input->text[start]&0xc0)==0x80)start--;
    input->text[start]=0;input->context[0]=0;candidates(input);return 1;
}
size_t kl_core_text_input_candidate_count(const kl_core_text_input *input){if(!input||input->suggestion_count>KL_CORE_TEXT_INPUT_SUGGESTIONS)return 0;const kl_core_pinyin_entry *e=entry(input);return input->suggestion_count+(e?e->count:0);}
size_t kl_core_text_input_candidates_per_page(const kl_core_text_input *input){
    if(input&&input->suggestion_count<=KL_CORE_TEXT_INPUT_SUGGESTIONS)
        for(size_t i=0;i<input->suggestion_count;i++)if(length(input->suggestions[i].text,KL_CORE_TEXT_INPUT_CANDIDATE_BYTES)>9)return 3;
    return KL_CORE_TEXT_INPUT_CANDIDATES_PER_PAGE;
}
size_t kl_core_text_input_candidate_pages(const kl_core_text_input *input){
    size_t n=kl_core_text_input_candidate_count(input),per_page=kl_core_text_input_candidates_per_page(input);return (n+per_page-1)/per_page;
}
int kl_core_text_input_candidate(const kl_core_text_input *input,size_t index,char utf8[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES]){
    if(!input||!utf8||input->suggestion_count>KL_CORE_TEXT_INPUT_SUGGESTIONS)return -1;
    if(index<input->suggestion_count){size_t n=length(input->suggestions[index].text,KL_CORE_TEXT_INPUT_CANDIDATE_BYTES);if(n==SIZE_MAX)return -1;memcpy(utf8,input->suggestions[index].text,n+1);return 0;}
    index-=input->suggestion_count;const kl_core_pinyin_entry *e=entry(input);if(!e||index>=e->count)return -1;
    const char *at=e->characters;
    for(size_t i=0;i<index;i++){at++;while(((unsigned char)*at&0xc0)==0x80)at++;}
    size_t n=1;while(((unsigned char)at[n]&0xc0)==0x80)n++;
    memcpy(utf8,at,n);utf8[n]=0;return 0;
}
int kl_core_text_input_choose(kl_core_text_input *input,size_t index){
    if(!state_valid(input))return -1;
    char text[KL_CORE_TEXT_INPUT_CANDIDATE_BYTES];if(kl_core_text_input_candidate(input,index,text))return -1;
    size_t used=strlen(input->text),n=strlen(text);if(n>input->max_bytes-used)return -1;
    size_t consumed=index<input->suggestion_count?input->suggestions[index].consumed:input->syllable_bytes;
    size_t composing=strlen(input->composition);if(consumed>composing||(!consumed&&composing))return -1;
    memcpy(input->text+used,text,n+1);memmove(input->composition,input->composition+consumed,composing-consumed+1);
    context_add(input,text);candidates(input);return 1;
}
int kl_core_text_input_candidate_page(kl_core_text_input *input,int direction){
    if(!state_valid(input)||(direction!=-1&&direction!=1))return -1;
    size_t pages=kl_core_text_input_candidate_pages(input);if(!pages)return 0;
    if(input->candidate_page>=pages)return -1;
    if((direction<0&&!input->candidate_page)||(direction>0&&input->candidate_page==pages-1))return 0;
    if(direction<0)input->candidate_page--;else input->candidate_page++;return 1;
}
int kl_core_text_pinyin(uint32_t codepoint,char pinyin[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES]){
    if(!pinyin)return -1;
    size_t lo=0,hi=sizeof(kl_core_pinyin_codepoints)/sizeof(*kl_core_pinyin_codepoints);
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;uint32_t cp=kl_core_pinyin_codepoints[mid];
        if(cp==codepoint){strcpy(pinyin,kl_core_pinyin_entries[kl_core_pinyin_primary[mid]].pinyin);return 0;}
        if(codepoint<cp)hi=mid;else lo=mid+1;
    }
    return -1;
}
