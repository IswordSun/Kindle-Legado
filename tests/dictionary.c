#include "dictionary.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static kl_word select_term(const char *builtin, const char *state, const char *text, size_t end, int expected) {
    kl_core_text_page page={.next=strlen(text)};
    kl_core_reader reader={.text=text,.length=strlen(text),.layout={.pages=&page,.page_count=1}};
    kl_core_selection selection={.end=end,.active=1};
    kl_word word;
    int found=kl_dictionary_lookup(builtin,state,&reader,&selection,"夜航手记",&word);
    assert(found==expected);
    return word;
}

int main(int argc,char **argv) {
    assert(argc==4);
    const char *state=argv[1], *builtin=argv[2];
    kl_word_row *list=NULL;
    size_t count=0;
    if (!strcmp(argv[3],"aliases")) {
        kl_word w=select_term(builtin,state,"FLARE at sea",5,1);
        assert(!strcmp(w.term,"flare") && w.manual);
        assert(strstr(w.meaning,"灯塔\n火炬") && !strstr(w.meaning,"<b>") && strstr(w.meaning,"航海"));
        assert(!kl_word_store(state,&w) && w.saved);
        w=select_term(builtin,state,"灯火通明",3,1);
        assert(!strcmp(w.term,"灯火") && strstr(w.meaning,"火炬"));
        w=select_term(builtin,state,"Lamp",4,1);
        assert(strstr(w.meaning,"光亮"));
        w=select_term(builtin,state,"BEACON",6,1);
        assert(!strcmp(w.meaning,"灯塔\n\n航海"));
        select_term(builtin,state,"coast",5,0);
    } else if (!strcmp(argv[3],"alias-saved")) {
        kl_word w=select_term(builtin,state,"FLARE",5,1);
        assert(w.saved && !strcmp(w.term,"flare") && strstr(w.meaning,"灯塔\n火炬"));
    } else if (!strcmp(argv[3],"maximum")) {
        kl_word w=select_term(builtin,state,"alias00000",10,1);
        assert(strstr(w.meaning,"meaning399999"));
        w=select_term(builtin,state,"alias99999",10,1);
        assert(strstr(w.meaning,"meaning000003"));
        w=select_term(builtin,state,"word000000",10,1);
        assert(strstr(w.meaning,"meaning000000"));
    } else if (!strcmp(argv[3],"auto")) {
        kl_word w=select_term(builtin,state,"海風穿过港口。",3,1);
        assert(!strcmp(w.term,"海风") && strstr(w.meaning,"第一义") && strstr(w.meaning,"第二义"));
        assert(w.saved && w.hits==1 && !w.manual);
        w=select_term(builtin,state,"海风吹帆。",6,1);
        assert(w.hits==2 && kl_word_master(state,&w)==0 && w.mastered);
        assert(!kl_words_list(state,&list,&count) && count==1 && list[0].mastered);
        assert(!kl_word_read(state,&list[0],&w) && !strcmp(w.example,"海风吹帆。") && !strcmp(w.book,"夜航手记"));
        w=select_term(builtin,state,"LIGHTHOUSE",10,1);
        assert(!strcmp(w.term,"lighthouse") && strstr(w.meaning,"塔") && !strstr(w.meaning,"<b>") && strstr(w.meaning,"English"));
        w=select_term(builtin,state,"辭典",6,1);
        assert(strstr(w.meaning,"dictionary"));
        w=select_term(builtin,state,"长句的最后一行",9,1);
        assert(strstr(w.meaning,"CC-CEDICT"));
        select_term(builtin,state,"未知",6,0);
        assert(!kl_words_list(state,&list,&count) && count==4 && list[3].mastered);
    } else if (!strcmp(argv[3],"manual")) {
        kl_word w=select_term(builtin,state,"One word",8,1);
        assert(w.manual && !w.saved && kl_word_store(state,&w)==0 && w.saved);
        assert(!kl_words_list(state,&list,&count) && count==5);
        assert(!kl_word_remove(state,&w));
        w=select_term(builtin,state,"海风",6,1);
        assert(w.mastered && w.hits==2 && kl_word_master(state,&w)==0 && !w.mastered);
    } else if (!strcmp(argv[3],"restored")) {
        kl_word w=select_term(builtin,state,"海风",6,1);
        assert(w.manual && w.saved && !w.mastered && w.hits==2);
        assert(strstr(w.meaning,"第一义") && strstr(w.meaning,"第二义"));
        assert(!kl_words_list(state,&list,&count) && count==4);
    } else {
        kl_word w=select_term(builtin,state,"海风",6,1);
        assert(strstr(w.meaning,"CC-CEDICT"));
        assert(!kl_words_list(state,&list,&count) && count==4);
        size_t i=0;
        while (i<count && strcmp(list[i].term,"海风")) ++i;
        assert(i<count && !kl_word_read(state,&list[i],&w) && strstr(w.meaning,"第一义"));
    }
    free(list);
}
