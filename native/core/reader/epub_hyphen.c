#include "epub_hyphen.h"
#include "hyphen_patterns.h"
#include <string.h>

int kl_core_epub_hyphen_letter(uint32_t cp) {
    return (cp>='a'&&cp<='z')||(cp>='A'&&cp<='Z')||cp==0xaa||cp==0xba||
           (cp>=0xc0&&cp<=0x24f&&cp!=0xd7&&cp!=0xf7)||(cp>=0x1e00&&cp<=0x1eff)||cp==0x212a;
}

static int word_letter(uint32_t cp) {
    return kl_core_epub_hyphen_letter(cp)||cp=='\''||cp=='^';
}

static uint32_t pattern_char(uint32_t cp) {
    if(cp>='A'&&cp<='Z')return cp-'A'+'a';
    if(cp==0x212a)return 'k';
    return word_letter(cp)?cp:'.';
}

void kl_core_epub_hyphen_points(const uint32_t *word,size_t count,unsigned char *points) {
    if(count>KL_CORE_EPUB_HYPHEN_WORD_LIMIT)return;
    memset(points,0,count+1);
    if(count<4)return;
    uint32_t chars[KL_CORE_EPUB_HYPHEN_WORD_LIMIT+2];
    chars[0]=chars[count+1]='.';
    for(size_t i=0;i<count;i++)chars[i+1]=pattern_char(word[i]);
    unsigned char levels[KL_CORE_EPUB_HYPHEN_WORD_LIMIT+3]={0};
    for(size_t i=0;i<=count;i++){
        size_t node=0;
        for(size_t j=i;j<count+2;j++){
            size_t first=hyphen_nodes[node].first,end=first+hyphen_nodes[node].count;
            size_t child=first;
            while(child<end&&hyphen_nodes[child].ch<chars[j])child++;
            if(child==end||hyphen_nodes[child].ch!=chars[j])break;
            node=child;
            uint64_t weight=hyphen_weights[hyphen_nodes[node].pattern];
            for(size_t k=i;weight;k++,weight>>=4) {
                unsigned char level=weight&15u;
                if(level>levels[k])levels[k]=level;
            }
        }
    }
    for(size_t i=2;i<=count-2;i++){
        uint32_t previous=word[i-1];
        if(previous==0xad)points[i]=1;
        else if(previous=='-')
            points[i]=i>=3&&word_letter(word[i-3])&&word_letter(word[i-2])&&
                      word_letter(word[i])&&word_letter(word[i+1]);
        else
            points[i]=(levels[i+1]&1u)&&word_letter(word[i-2])&&word_letter(previous)&&
                      word_letter(word[i])&&word_letter(word[i+1]);
    }
}
