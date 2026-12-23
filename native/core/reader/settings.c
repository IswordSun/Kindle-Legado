#include "settings.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

enum { LEGACY_SIZE_MAX = 76 };

unsigned kl_core_reader_refresh_pages(const kl_core_reader_style *s) {return s&&s->refresh_pages?s->refresh_pages:KL_CORE_READER_REFRESH_DEFAULT;}
unsigned kl_core_reader_style_ppi(const kl_core_reader_style *s){return s&&s->ppi?s->ppi:300u;}
unsigned kl_core_reader_scale_pixels(unsigned reference,unsigned ppi){
    if(!ppi)ppi=300;
    if(ppi!=167&&ppi!=212&&ppi!=300)return 0;
    return (unsigned)(((uint64_t)reference*ppi+150u)/300u);
}
unsigned kl_core_reader_size_at(unsigned index) {
    return KL_CORE_READER_SIZE_MIN+KL_CORE_READER_SIZE_STEP*(index<KL_CORE_READER_SIZE_STEPS?index:KL_CORE_READER_SIZE_STEPS-1);
}
unsigned kl_core_reader_size_index(unsigned px) {
    if(px<KL_CORE_READER_SIZE_MIN)return 0;
    if(px>KL_CORE_READER_SIZE_MAX)return KL_CORE_READER_SIZE_STEPS-1;
    return (px-KL_CORE_READER_SIZE_MIN+KL_CORE_READER_SIZE_STEP/2)/KL_CORE_READER_SIZE_STEP;
}
unsigned kl_core_reader_size_label(unsigned px) {return px;}
unsigned kl_core_reader_size_step(unsigned px,int direction) {
    if(px<KL_CORE_READER_SIZE_MIN)px=KL_CORE_READER_SIZE_MIN;
    if(px>KL_CORE_READER_SIZE_MAX)px=KL_CORE_READER_SIZE_MAX;
    if(direction>0&&px<KL_CORE_READER_SIZE_MAX)return px+2>KL_CORE_READER_SIZE_MAX?KL_CORE_READER_SIZE_MAX:px+2;
    if(direction<0&&px>KL_CORE_READER_SIZE_MIN)return px<KL_CORE_READER_SIZE_MIN+2?KL_CORE_READER_SIZE_MIN:px-2;
    return px;
}
unsigned kl_core_reader_line_at(unsigned px,unsigned index) {return px*(index<6?index:6)/8;}
unsigned kl_core_reader_line_index(unsigned px,unsigned spacing) {if(!px)return 0;unsigned index=(spacing*8+px/2)/px;return index<6?index:6;}
static const unsigned margins[]={16,28,40,52,64,80,96};
unsigned kl_core_reader_margin_at(unsigned index) {return margins[index<6?index:6];}
unsigned kl_core_reader_margin_index(unsigned margin) {
    unsigned best=0,distance=UINT_MAX;
    for(unsigned i=0;i<7;i++){unsigned d=margin>margins[i]?margin-margins[i]:margins[i]-margin;if(d<distance){best=i;distance=d;}}
    return best;
}
void kl_core_reader_style_default(kl_core_reader_style *s,const char *font,unsigned px) {
    if(!s)return;
    memset(s,0,sizeof(*s));s->refresh_pages=KL_CORE_READER_REFRESH_DEFAULT;s->px=px;s->line_spacing=px*2/8;s->margin=52;s->top_margin=52;s->bottom_margin=52;s->indent=1;s->paragraph_gap=1;s->paragraph_spacing=px/3;
    if(font) {size_t n=strlen(font);if(n<sizeof(s->font))memcpy(s->font,font,n+1);}
}
int kl_core_reader_style_valid(const kl_core_reader_style *s) {
    if(!s||(s->ppi&&s->ppi!=167&&s->ppi!=212&&s->ppi!=300)||s->px<KL_CORE_READER_STYLE_MIN||s->px>KL_CORE_READER_SIZE_MAX||s->weight>6||s->line_spacing>KL_CORE_READER_LINE_SPACING_MAX||s->margin<KL_CORE_READER_MARGIN_MIN||s->margin>KL_CORE_READER_MARGIN_MAX||
       s->top_margin<KL_CORE_READER_MARGIN_MIN||s->top_margin>KL_CORE_READER_MARGIN_MAX||
       s->bottom_margin<KL_CORE_READER_MARGIN_MIN||s->bottom_margin>KL_CORE_READER_MARGIN_MAX||s->paragraph_spacing>KL_CORE_READER_PARAGRAPH_SPACING_MAX||s->refresh_mode>2||s->refresh_pages>KL_CORE_READER_REFRESH_MAX||
       (s->indent!=0&&s->indent!=1)||(s->paragraph_gap!=0&&s->paragraph_gap!=1)||
       (s->skip_blank_lines!=0&&s->skip_blank_lines!=1)||(s->page_animation!=0&&s->page_animation!=1))return 0;
    const char *end=memchr(s->font,0,sizeof(s->font));
    if(!end||end==s->font)return 0;
    for(const unsigned char *p=(const unsigned char *)s->font;*p;p++)if(*p<32||*p==127)return 0;
    return 1;
}
int kl_core_reader_style_save(const char *path,const kl_core_reader_style *s) {
    if(!path||!path[0]||!kl_core_reader_style_valid(s))return -1;
    char tmp[1024];int n=snprintf(tmp,sizeof(tmp),"%s.tmp.XXXXXX",path);
    if(n<0||(size_t)n>=sizeof(tmp))return -1;
    int fd=mkstemp(tmp);if(fd<0)return -1;
    FILE *f=fdopen(fd,"w");if(!f){close(fd);unlink(tmp);return -1;}
    char options[16]="";
    int version=6;
    if(s->bottom_margin!=s->top_margin||s->px>LEGACY_SIZE_MAX){
        version=9;
        snprintf(options,sizeof(options)," %d %d %u",s->skip_blank_lines,s->page_animation,s->bottom_margin);
    }else if(s->page_animation){version=8;snprintf(options,sizeof(options)," %d 1",s->skip_blank_lines);}
    else if(s->skip_blank_lines){version=7;strcpy(options," 1");}
    int ok=fprintf(f,"WRSTYLE%d\n%u %u %u %u %d %d %u %u %u %u%s\n%s\n",
                   version,s->px,s->weight,s->line_spacing,
                   s->margin,s->indent,s->paragraph_gap,s->refresh_mode,s->paragraph_spacing,
                   s->refresh_pages,s->top_margin,options,s->font)>0&&
                   fflush(f)==0&&fsync(fd)==0;
    if(fclose(f))ok=0;
    if(!ok||rename(tmp,path)){unlink(tmp);return -1;}
    return 0;
}
/* Decimal only: reject signs, overflow, missing and extra fields. */
static int number(const char **p,unsigned *out,char delimiter) {
    const char *s=*p;unsigned v=0;
    if(*s<'0'||*s>'9')return -1;
    do {unsigned digit=(unsigned)(*s-'0');if(v>(UINT_MAX-digit)/10)return -1;v=v*10+digit;s++;}while(*s>='0'&&*s<='9');
    if(*s!=delimiter)return -1;
    *p=s+1;*out=v;return 0;
}
static int load_style(const char *path,kl_core_reader_style *out,unsigned legacy_ppi) {
    if(!path||!out)return -1;
    int fd=open(path,O_RDONLY|O_NOFOLLOW);if(fd<0)return -1;
    struct stat st;if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<1||st.st_size>1023){close(fd);return -1;}
    FILE *f=fdopen(fd,"r");if(!f){close(fd);return -1;}
    char buf[1024];size_t n=fread(buf,1,sizeof(buf),f);int bad=ferror(f)||n==sizeof(buf);fclose(f);
    if(bad||n<9||memcmp(buf,"WRSTYLE",7)||buf[7]<'1'||buf[7]>'9'||buf[8]!='\n'||memchr(buf,0,n))return -1;
    int version=buf[7]-'0';
    buf[n]=0;const char *p=buf+9;kl_core_reader_style s={0};unsigned indent,gap;
    if(number(&p,&s.px,' ')||number(&p,&s.weight,' ')||number(&p,&s.line_spacing,' ')||
       number(&p,&s.margin,' ')||number(&p,&indent,' ')||number(&p,&gap,version==1?'\n':' ')||indent>1||gap>1)return -1;
    if(version>=2&&number(&p,&s.refresh_mode,version>=3?' ':'\n'))return -1;
    if(version>=3&&number(&p,&s.paragraph_spacing,version>=4?' ':'\n'))return -1;
    if(version>=4&&number(&p,&s.refresh_pages,version>=6?' ':'\n'))return -1;
    if(version<5&&(s.px<26||s.px>66))return -1;
    /* Old zero/missing intervals meant six pages, not the new-user default. */
    if(!s.refresh_pages)s.refresh_pages=6;
    if(version<3) {
        static const unsigned margins[]={16,28,40,52,64,80,96};
        /* Validate before mapping; every legacy layout converts at its saved
           font size, retaining exactly the same integer layout dimensions. */
        if(s.px<26||s.px>66||s.line_spacing>6||s.margin>6)return -1;
        s.line_spacing=s.px*s.line_spacing/8;s.margin=margins[s.margin];
        s.paragraph_spacing=s.px/3;
    }
    if(version>=6){if(number(&p,&s.top_margin,version>=7?' ':'\n'))return -1;}
    else s.top_margin=s.margin;
    s.bottom_margin=s.top_margin;
    if(version>=7){
        unsigned skip_blank_lines;
        if(number(&p,&skip_blank_lines,version>=8?' ':'\n')||skip_blank_lines>1)return -1;
        s.skip_blank_lines=(int)skip_blank_lines;
    }
    if(version>=8){
        unsigned page_animation;
        if(number(&p,&page_animation,version==9?' ':'\n')||page_animation>1)return -1;
        s.page_animation=(int)page_animation;
    }
    if(version==9&&number(&p,&s.bottom_margin,'\n'))return -1;
    s.indent=(int)indent;s.paragraph_gap=(int)gap;
    size_t len=strlen(p);if(len<2||len>sizeof(s.font)||p[len-1]!='\n')return -1;
    memcpy(s.font,p,len-1);s.font[len-1]=0;
    if(!kl_core_reader_style_valid(&s))return -1;
    if(version<5&&legacy_ppi){
        s.px=kl_core_reader_reference_pixels(s.px,legacy_ppi);
        if(s.px>LEGACY_SIZE_MAX)s.px=LEGACY_SIZE_MAX;
        s.line_spacing=kl_core_reader_reference_pixels(s.line_spacing,legacy_ppi);
        if(s.line_spacing>KL_CORE_READER_LINE_SPACING_MAX)s.line_spacing=KL_CORE_READER_LINE_SPACING_MAX;
        s.paragraph_spacing=kl_core_reader_reference_pixels(s.paragraph_spacing,legacy_ppi);
        if(s.paragraph_spacing>KL_CORE_READER_PARAGRAPH_SPACING_MAX)s.paragraph_spacing=KL_CORE_READER_PARAGRAPH_SPACING_MAX;
    }
    *out=s;return 0;
}
int kl_core_reader_style_load(const char *path,kl_core_reader_style *out){return load_style(path,out,0);}
int kl_core_reader_style_load_for_ppi(const char *path,kl_core_reader_style *out,unsigned ppi){
    if(!ppi)ppi=300;
    if(ppi!=167&&ppi!=212&&ppi!=300)return -1;
    return load_style(path,out,ppi);
}
