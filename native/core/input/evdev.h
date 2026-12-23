#ifndef KL_CORE_EVDEV_DISCOVERY_H
#define KL_CORE_EVDEV_DISCOVERY_H
/* Capability discovery is read-only. No grabs, writes or event reads here. */
#include <linux/input.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#define KL_CORE_BITS(n) (((n)+8*sizeof(unsigned long))/(8*sizeof(unsigned long)))
static int kl_core_has_bit(const unsigned long *bits,unsigned n){return !!(bits[n/(8*sizeof(unsigned long))]&(1UL<<(n%(8*sizeof(unsigned long)))));}
#ifdef KL_CORE_KOBO_SAGE
/* This Sage's combined Elan node advertises PEN on its finger Type B node.
   Keep the exception bound to its measured name, axes and ten-slot contract;
   a pen-only/different digitizer must still be rejected. No device writes. */
static int kl_core_evdev_sage_combined_touch(int fd,const unsigned long *abs,const unsigned long *keys){
 if(!kl_core_has_bit(keys,BTN_TOUCH)||!kl_core_has_bit(abs,ABS_MT_POSITION_X)||
    !kl_core_has_bit(abs,ABS_MT_POSITION_Y)||!kl_core_has_bit(abs,ABS_MT_TRACKING_ID)||
    !kl_core_has_bit(abs,ABS_MT_SLOT))return 0;
 char name[128]={0};struct input_absinfo x,y,slot;
 return ioctl(fd,EVIOCGNAME(sizeof(name)-1),name)>=0&&!strcmp(name,"Elan Touchscreen")&&
     ioctl(fd,EVIOCGABS(ABS_MT_POSITION_X),&x)>=0&&x.minimum==0&&x.maximum==1919&&
     ioctl(fd,EVIOCGABS(ABS_MT_POSITION_Y),&y)>=0&&y.minimum==0&&y.maximum==1439&&
     ioctl(fd,EVIOCGABS(ABS_MT_SLOT),&slot)>=0&&slot.minimum==0&&slot.maximum==9;
}
#endif
/* 0: Type B; 1: ABS_X/Y+BTN_TOUCH; 2: MT_X/Y+BTN_TOUCH (Snow);
   3: Type A with tracking IDs and BTN_TOUCH (Basic2019 cyttsp5). */
static int kl_core_evdev_touch(int fd,int *protocol,struct input_absinfo *x,struct input_absinfo *y){
 unsigned long abs[KL_CORE_BITS(ABS_MAX)]={0},keys[KL_CORE_BITS(KEY_MAX)]={0};
 if(ioctl(fd,EVIOCGBIT(EV_ABS,sizeof(abs)),abs)<0)return -1;
 (void)ioctl(fd,EVIOCGBIT(EV_KEY,sizeof(keys)),keys);
 int type_a=kl_core_has_bit(keys,BTN_TOUCH)&&kl_core_has_bit(keys,BTN_TOOL_FINGER)&&
     kl_core_has_bit(abs,ABS_MT_POSITION_X)&&kl_core_has_bit(abs,ABS_MT_POSITION_Y)&&
     kl_core_has_bit(abs,ABS_MT_TRACKING_ID)&&!kl_core_has_bit(abs,ABS_MT_SLOT);
 /* Basic2019's cyttsp5 finger node also advertises PEN. Its complete Type A
    finger contract is distinct from a pen-only digitizer. */
 if(kl_core_has_bit(keys,BTN_TOOL_RUBBER))return -1;
 if(kl_core_has_bit(keys,BTN_TOOL_PEN)&&!type_a){
#ifdef KL_CORE_KOBO_SAGE
  if(!kl_core_evdev_sage_combined_touch(fd,abs,keys))return -1;
#else
  return -1;
#endif
 }
 int a,b;
 if(kl_core_has_bit(abs,ABS_MT_POSITION_X)&&kl_core_has_bit(abs,ABS_MT_POSITION_Y)&&kl_core_has_bit(abs,ABS_MT_SLOT)&&kl_core_has_bit(abs,ABS_MT_TRACKING_ID)){
  *protocol=0;a=ABS_MT_POSITION_X;b=ABS_MT_POSITION_Y;
 }else if(type_a){
  *protocol=3;a=ABS_MT_POSITION_X;b=ABS_MT_POSITION_Y;
 }else if(kl_core_has_bit(keys,BTN_TOUCH)&&!kl_core_has_bit(abs,ABS_MT_TRACKING_ID)){
  if(kl_core_has_bit(abs,ABS_MT_POSITION_X)&&kl_core_has_bit(abs,ABS_MT_POSITION_Y)){*protocol=2;a=ABS_MT_POSITION_X;b=ABS_MT_POSITION_Y;}
  else if(kl_core_has_bit(abs,ABS_X)&&kl_core_has_bit(abs,ABS_Y)){*protocol=1;a=ABS_X;b=ABS_Y;}
  else return -1;
 }else return -1;
 if(ioctl(fd,EVIOCGABS(a),x)<0||ioctl(fd,EVIOCGABS(b),y)<0||x->maximum<=x->minimum||y->maximum<=y->minimum)return -1;
 return 0;
}
static int kl_core_evdev_find(int kind,int *protocol,struct input_absinfo *x,struct input_absinfo *y){
 for(int i=0;i<32;i++){
  char path[64];snprintf(path,sizeof(path),"/dev/input/event%d",i);
  int fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0)continue;
  unsigned long keys[KL_CORE_BITS(KEY_MAX)]={0};int match=0;
  if(kind==0)match=!kl_core_evdev_touch(fd,protocol,x,y);
  else if(kind==3){
   unsigned long abs[KL_CORE_BITS(ABS_MAX)]={0};struct input_absinfo pressure;
   if(ioctl(fd,EVIOCGBIT(EV_ABS,sizeof(abs)),abs)>=0&&kl_core_has_bit(abs,ABS_PRESSURE)&&
      ioctl(fd,EVIOCGBIT(EV_KEY,sizeof(keys)),keys)>=0&&
      !kl_core_has_bit(keys,BTN_TOUCH)&&!kl_core_has_bit(keys,BTN_TOOL_PEN)&&!kl_core_has_bit(keys,BTN_TOOL_RUBBER)&&
      ioctl(fd,EVIOCGABS(ABS_PRESSURE),&pressure)>=0&&pressure.minimum==15&&pressure.maximum==22)match=1;
  }else if(ioctl(fd,EVIOCGBIT(EV_KEY,sizeof(keys)),keys)>=0){
#ifdef KL_CORE_KOBO_SAGE
   match=kind==1?(kl_core_has_bit(keys,193)&&kl_core_has_bit(keys,194)):kl_core_has_bit(keys,KEY_POWER);
#else
   match=kind==1?(kl_core_has_bit(keys,KEY_PAGEUP)&&kl_core_has_bit(keys,KEY_PAGEDOWN)):kl_core_has_bit(keys,KEY_POWER);
#endif
  }
  if(match)return fd;
  close(fd);
 }
 return -1;
}
#endif
