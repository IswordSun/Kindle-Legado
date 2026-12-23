// Voyage FSR session routing. ioctl semantics verified against shipped kernel.
// Never touches calibration, firmware, pressure or key mapping.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdint.h>
#define GET_GROUP_13 0x80044219UL
#define GET_GROUP_24 0x8004421bUL
#define SET_GROUP_13 0x4004421aUL
#define SET_GROUP_24 0x4004421cUL
#define SET_REPORT 0x40044203UL
#define SET_TOUCH_ACTIVE 0x40044204UL
static int set(int fd,unsigned long request,int value) { return ioctl(fd,request,&value); }
int main(int argc,char **argv) {
    if(argc!=3) return 2;
    int fd=open("/dev/keypad",O_RDONLY);
    if(fd<0) { perror("FSR misc open"); return 1; }
    int a=-1,b=-1,rc=1;
    if(!strcmp(argv[1],"prepare")) {
        if(ioctl(fd,GET_GROUP_13,&a)<0 || ioctl(fd,GET_GROUP_24,&b)<0 ||
           (a!=0 && a!=1) || (b!=0 && b!=1)) goto done;
        // Commit recovery state before changing a single driver bit.
        char temp[1024];
        int n=snprintf(temp,sizeof(temp),"%s.new",argv[2]);
        if(n<0 || (size_t)n>=sizeof(temp)) goto done;
        int save=open(temp,O_CREAT|O_EXCL|O_WRONLY,0600);
        if(save<0) goto done;
        char state[16]; n=snprintf(state,sizeof(state),"%d %d\n",a,b);
        int good=write(save,state,(size_t)n)==n && fsync(save)==0;
        if(close(save)<0) good=0;
        if(!good || rename(temp,argv[2])<0) { unlink(temp); goto done; }
        printf("FSR groups before=%d,%d; enable raw key reporting\n",a,b);
        if(set(fd,SET_TOUCH_ACTIVE,0)<0 || set(fd,SET_GROUP_13,1)<0 ||
           set(fd,SET_GROUP_24,1)<0 || set(fd,SET_REPORT,1)<0) goto done;
    } else if(!strcmp(argv[1],"restore")) {
        FILE *f=fopen(argv[2],"r"); if(!f) goto done;
        int valid=fscanf(f,"%d %d",&a,&b)==2 && (a==0 || a==1) && (b==0 || b==1);
        fclose(f); if(!valid) goto done;
        // Stop this app's event routing before stock framework takes over.
        // REPORT has no read ioctl; its off-session state is deliberately 0.
        int ok=1;
        if(set(fd,SET_REPORT,0)<0) ok=0;
        if(set(fd,SET_TOUCH_ACTIVE,0)<0) ok=0;
        if(set(fd,SET_GROUP_13,a)<0) ok=0;
        if(set(fd,SET_GROUP_24,b)<0) ok=0;
        if(!ok) goto done;
        printf("FSR groups restored=%d,%d; raw reporting disabled\n",a,b);
    } else { rc=2; goto done; }
    rc=0;
done:
    close(fd); return rc;
}
