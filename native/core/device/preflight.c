#define _POSIX_C_SOURCE 200809L
/* Read-only device check: never draws, grabs, signals, mounts or changes power. */
#include "device/profile.h"
#include "input/evdev.h"
#include "eink/mxcfb.h"
#include <linux/fb.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/sysmacros.h>
#endif
#ifndef KL_CORE_BUILD_TARGET
#define KL_CORE_BUILD_TARGET "kindlepw2"
#endif
static int delay_millis(const char *text){
 if(!text||!*text||strlen(text)>4)return 2;
 for(const char *p=text;*p;p++)if(*p<'0'||*p>'9')return 2;
 unsigned long ms=strtoul(text,NULL,10);if(!ms||ms>1000)return 2;
 struct timespec gap={(time_t)(ms/1000),(long)(ms%1000)*1000000};
 while(nanosleep(&gap,&gap)){if(errno!=EINTR)return 1;}return 0;
}
/* Basic 2016 routes its ROHM power button through kernel uevents, not
   KEY_POWER evdev. Only the observed PMIC and original KDB identity qualify;
   the launcher still verifies the paired firmware and native sleep route. */
static int power_file(const char *path,const char *expected,size_t length){
 int fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return 0;
 struct stat st;char bytes[128];ssize_t n=-1;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode))n=read(fd,bytes,sizeof(bytes));
 close(fd);return n==(ssize_t)length&&!memcmp(bytes,expected,length);
}
static int pmic_power(const char *model,const char *control,const char *key){
 static const char original[]="RG002\n40\n ROHM pmic i2c address in EANAB/Heisenberg\n<DATA>\n0-004b";
 return model&&!strcmp(model,"Basic2016")&&power_file(control,"1\n",2)&&power_file(key,original,sizeof(original)-1);
}
static int yoshi_power(const char *device,const char *sysfs,const char *key){
 static const char original[]="RG002\n40\n<DATA>\nyoshibutton";
 struct stat st;
 return !lstat(device,&st)&&S_ISCHR(st.st_mode)&&
  major(st.st_rdev)==10&&minor(st.st_rdev)==158&&power_file(sysfs,"10:158\n",7)&&power_file(key,original,sizeof(original)-1);
}
int main(int argc,char **argv){
 const char *mode=argc>1?argv[1]:"--report";
 if(!strcmp(mode,"--delay-ms"))return argc==3?delay_millis(argv[2]):2;
 if(strcmp(mode,"--report")&&strcmp(mode,"--check")&&strcmp(mode,"--driver")&&strcmp(mode,"--fsr")&&strcmp(mode,"--reverse")&&strcmp(mode,"--family")&&strcmp(mode,"--model")&&strcmp(mode,"--frontlight")&&strcmp(mode,"--launch-profile"))return 2;
 char serial[65]={0};FILE *f=fopen("/proc/usid","r");
 if(f){if(!fgets(serial,sizeof(serial),f))serial[0]=0;fclose(f);}
 serial[strcspn(serial,"\r\n")]=0;
 kl_core_device_profile p=kl_core_device_identify(serial);memset(serial,0,sizeof(serial));
 if(!strcmp(mode,"--family")){puts(access("/lib/ld-linux-armhf.so.3",F_OK)==0?"kindlehf":"kindlepw2");return 0;}
 if(!strcmp(mode,"--model")){if(p.driver==KL_CORE_DRIVER_UNSUPPORTED)return 1;puts(p.model);return 0;}
 if(!strcmp(mode,"--frontlight")){printf("%d\n",p.driver==KL_CORE_DRIVER_UNSUPPORTED?1:p.frontlight);return 0;}
 struct fb_var_screeninfo v={0};struct fb_fix_screeninfo fix={0};
 int fd=open("/dev/fb0",O_RDONLY),fb=0,mtk_api=0;
 if(fd>=0){fb=ioctl(fd,FBIOGET_VSCREENINFO,&v)==0&&ioctl(fd,FBIOGET_FSCREENINFO,&fix)==0;if(p.driver==KL_CORE_DRIVER_MTK){struct kl_core_mxcfb_panel_info info={0};mtk_api=ioctl(fd,KL_CORE_MXCFB_GET_PANEL_INFO,&info)==0;}close(fd);}
 uint64_t bytes=(uint64_t)fix.line_length*v.yres_virtual;
 if(fix.smem_len&&bytes>fix.smem_len)bytes=fix.smem_len;
 unsigned pages=v.yres&&fix.line_length?(unsigned)(bytes/((uint64_t)fix.line_length*v.yres)):0;
 unsigned bpp=v.bits_per_pixel,bytes_per=bpp/8;
 /* 8bpp grey (all e-ink Kindles) and 32bpp colour (Colorsoft) are both
    accepted; the renderer stays 8bpp and expands at publish time. */
 int layout=(bpp==8||bpp==32)&&fix.line_length>=(uint64_t)v.xres*bytes_per;
 int geometry=fb&&v.xres>=600&&v.yres>=800&&v.xres<=2048&&v.yres<=2732&&v.xres<v.yres&&layout&&v.rotate<=3&&v.xoffset==0&&v.yoffset%v.yres==0&&pages>=2&&v.yoffset/v.yres<pages;
 int driver=fb&&(p.driver==KL_CORE_DRIVER_MTK||(p.driver!=KL_CORE_DRIVER_MTK&&!strncmp(fix.id,"mxc_epdc_fb",11)));
 int protocol=-1;struct input_absinfo x,y;
 int touch=kl_core_evdev_find(0,&protocol,&x,&y);if(touch>=0)close(touch);
 int power=kl_core_evdev_find(2,NULL,NULL,NULL);if(power>=0)close(power);
 int keys=kl_core_evdev_find(1,NULL,NULL,NULL);if(keys>=0)close(keys);
 int pmic=pmic_power(p.model,"/sys/class/power_supply/bd7181x_bat/pwrkey_ctrl","/etc/kdb.src/platform/system/daemon/powerd/POWERBUTTON");
 const char *yoshi_key=NULL;
 if(!strcmp(p.model,"Paperwhite1"))yoshi_key="/etc/kdb.src/yoshime3/system/daemon/powerd/POWERBUTTON";
 if(!strcmp(p.model,"Touch2011"))yoshi_key="/etc/kdb.src/yoshi/system/daemon/powerd/POWERBUTTON";
 int yoshi=yoshi_key&&yoshi_power("/dev/yoshibutton","/sys/devices/virtual/misc/yoshibutton/dev",yoshi_key);
 int ok=p.driver!=KL_CORE_DRIVER_UNSUPPORTED&&geometry&&driver&&touch>=0&&(power>=0||pmic||yoshi)&&(!p.fsr||keys>=0);
 if(!strcmp(mode,"--driver")){if(!ok)return 1;puts(kl_core_device_driver_name(p.driver));return 0;}
 if(!strcmp(mode,"--fsr")){if(!ok)return 1;printf("%d\n",p.fsr);return 0;}
 if(!strcmp(mode,"--reverse")){if(!ok)return 1;printf("%d\n",p.reverse_keys);return 0;}
 if(!strcmp(mode,"--launch-profile")){
  if(!ok)return 1;
  printf("%s %s %d %d %d\n",p.model,kl_core_device_driver_name(p.driver),p.reverse_keys,p.fsr,p.frontlight);
  return 0;
 }
 printf("framebuffer_id_hex=");for(unsigned i=0;i<sizeof(fix.id);i++)printf("%02x",(unsigned char)fix.id[i]);printf("\nmtk_panel_info=%s\n",mtk_api?"yes":"no");
 printf("binary_target=%s\n",KL_CORE_BUILD_TARGET);
 printf("WR-COMPAT-1\nmodel=%s\nbackend=%s\nhardware_validation=%s\n",p.model,kl_core_device_driver_name(p.driver),!strcmp(p.model,"Voyage")?"Voyage-only":"not-tested");
 printf("screen=%ux%u\nbpp=%u\nstride=%u\nbuffers=%u\nrotation=%u\nframebuffer_layout=%s\ndriver_id=%s\ntouch_protocol=%d\npower_key=%s\npage_keys=%s\nhardware_preflight=%s\n",v.xres,v.yres,v.bits_per_pixel,fix.line_length,pages,v.rotate,geometry?"accepted":"rejected",driver?"recognized":"rejected",protocol,power>=0?"yes":"no",keys>=0?"yes":"no",ok?"pass":"blocked");
 printf("power_source=%s\n",power>=0?"evdev":pmic?"pmic-uevent":yoshi?"yoshibutton-uevent":"unavailable");
 /* Report intentionally contains no serial, network identifiers, account or books. */
 return !strcmp(mode,"--check")&&!ok?1:0;
}
