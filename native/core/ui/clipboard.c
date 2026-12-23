#include "clipboard.h"
#include "reader/layout.h"
#include <string.h>
static char owner[128],content[KL_CORE_CLIPBOARD_BYTES];
void kl_core_clipboard_clear(void){memset(content,0,sizeof(content));}
void kl_core_clipboard_owner(const char *account){
    if(!account||strnlen(account,sizeof(owner))==sizeof(owner)){kl_core_clipboard_clear();owner[0]=0;return;}
    if(strcmp(owner,account)){kl_core_clipboard_clear();memcpy(owner,account,strlen(account)+1);}
}
int kl_core_clipboard_copy(const char *text,size_t length){
    if(!text||!length||length>=sizeof(content))return -1;
    size_t at=0;uint32_t cp;
    while(at<length){
        if(kl_core_utf8_next(text,length,&at,&cp)||(!cp)||(cp<32&&cp!='\n'&&cp!='\r'&&cp!='\t')||
           (cp>=127&&cp<=159))return -1;
    }
    memmove(content,text,length);content[length]=0;return 0;
}
const char *kl_core_clipboard_text(void){return content;}
int kl_core_clipboard_available(void){return content[0]!=0;}
