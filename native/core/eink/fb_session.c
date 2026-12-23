#define _POSIX_C_SOURCE 200809L
/* Recover framebuffer panning before the stock framework takes the screen.
   Run only while framework is stopped, via kindle-session.sh. Never reads pixels. */
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
int main(int argc,char **argv) {
    int repair=argc==1 && strstr(argv[0],"home_repair")!=NULL;
    if(!repair && argc!=3) return 2;
    int fd=open("/dev/fb0",O_RDWR); if(fd<0) return 1;
    struct fb_var_screeninfo v; int rc=1;
    if(ioctl(fd,FBIOGET_VSCREENINFO,&v)<0) goto done;
    if(repair) {
        printf("FB repair offsets before=%u,%u\n",v.xoffset,v.yoffset);
        v.xoffset=v.yoffset=0;
        if(ioctl(fd,FBIOPAN_DISPLAY,&v)<0) goto done;
        if(ioctl(fd,FBIOGET_VSCREENINFO,&v)<0 || v.xoffset || v.yoffset) goto done;
        puts("FB stock base viewport selected");
    } else if(!strcmp(argv[1],"prepare")) {
        char temp[1024]; int n=snprintf(temp,sizeof(temp),"%s.new",argv[2]);
        if(n<0 || (size_t)n>=sizeof(temp)) goto done;
        int state=open(temp,O_WRONLY|O_CREAT|O_EXCL,0600); if(state<0) goto done;
        FILE *f=fdopen(state,"w"); if(!f) { close(state); unlink(temp); goto done; }
        int good=fprintf(f,"WRFB1 %u %u %u %u %u %u %u\n",v.xres,v.yres,v.xres_virtual,v.yres_virtual,
                         v.bits_per_pixel,v.xoffset,v.yoffset)>0 && !fflush(f) && !fsync(state);
        if(fclose(f)) good=0;
        if(!good || rename(temp,argv[2])) { unlink(temp); goto done; }
        printf("FB offsets saved=%u,%u\n",v.xoffset,v.yoffset);
    } else if(!strcmp(argv[1],"restore")) {
        unsigned x,y,xv,yv,bpp,xo,yo; char magic[16];
        FILE *f=fopen(argv[2],"r"); if(!f) goto done;
        int good=fscanf(f,"%15s %u %u %u %u %u %u %u",magic,&x,&y,&xv,&yv,&bpp,&xo,&yo)==8;
        char tail[2]; if(fscanf(f,"%1s",tail)==1) good=0;
        fclose(f);
        if(!good || strcmp(magic,"WRFB1") || x!=v.xres || y!=v.yres || xv!=v.xres_virtual ||
           yv!=v.yres_virtual || bpp!=v.bits_per_pixel || (uint64_t)xo+x>xv || (uint64_t)yo+y>yv) goto done;
        /* MTK may reject PAN entirely. The initial read is sufficient when
           the recorded viewport is already selected; never ignore a mismatch. */
        if(v.xoffset!=xo || v.yoffset!=yo) {
            v.xoffset=xo; v.yoffset=yo;
            if(ioctl(fd,FBIOPAN_DISPLAY,&v)<0 || ioctl(fd,FBIOGET_VSCREENINFO,&v)<0 || v.xoffset!=xo || v.yoffset!=yo) goto done;
        }
        printf("FB offsets restored=%u,%u\n",xo,yo);
    } else { rc=2; goto done; }
    rc=0;
done:
    if(rc==1) perror("FB session recovery");
    close(fd); return rc;
}
