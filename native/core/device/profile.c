#include "profile.h"
#include <string.h>
/* Model-code facts cross-checked against KOReader's Kindle device table.
   See release/compatibility.md for pinned source provenance and test status. */
typedef struct {const char *codes,*name;kl_core_driver driver;int light,fsr,reverse;} entry;
static const entry models[]={
 {" D4 5A D5 D6 D7 D8 F2 17 60 F4 F9 62 61 5F ","Paperwhite2",KL_CORE_DRIVER_CLASSIC,1,0,0},
 {" C6 DD ","Basic2014",KL_CORE_DRIVER_CLASSIC,0,0,0},
 {" 13 54 2A 4F 52 53 ","Voyage",KL_CORE_DRIVER_CLASSIC,1,1,0},
 {" 0G1 0G2 0G4 0G5 0G6 0G7 0KB 0KC 0KD 0KE 0KF 0KG 0LK 0LL ","Paperwhite3",KL_CORE_DRIVER_CLASSIC,1,0,0},
 {" 0GC 0GD 0GR 0GS 0GT 0GU ","Oasis1",KL_CORE_DRIVER_CLASSIC,1,0,0},
 {" 0DU 0K9 0KA ","Basic2016",KL_CORE_DRIVER_CLASSIC,0,0,0},
 {" 0LM 0LN 0LP 0LQ 0P1 0P2 0P6 0P7 0P8 0S1 0S2 0S3 0S4 0S7 0SA ","Oasis2",KL_CORE_DRIVER_ZELDA,1,0,0},
 {" 11L 0WQ 0WP 0WN 0WM 0WL ","Oasis3",KL_CORE_DRIVER_ZELDA,1,0,0},
 {" 0PP 0T1 0T2 0T3 0T4 0T5 0T6 0T7 0TJ 0TK 0TL 0TM 0TN 102 103 16Q 16R 16S 16T 16U 16V ","Paperwhite4",KL_CORE_DRIVER_REX,1,0,0},
 {" 10L 0WF 0WG 0WH 0WJ 0VB ","Basic2019",KL_CORE_DRIVER_REX,1,0,0},
 {" 1Q0 1PX 1VD 21A 2BJ 2DK 1LG 219 2BH ","Paperwhite5",KL_CORE_DRIVER_MTK,1,0,0},
 {" 22D 25T 23A 2AQ 2AP 1XH 22C ","Basic2022",KL_CORE_DRIVER_MTK,1,0,0},
 {" 24 1B 1D 1F 1C 20 ","Paperwhite1",KL_CORE_DRIVER_PEARL,1,0,0},
 {" 0F 11 10 12 ","Touch2011",KL_CORE_DRIVER_PEARL,0,0,0},
 {" 27J 2BL 263 227 2BM 23L 23M 270 3V0 3V1 3X5 3UV 3X4 3X3 41E 41D ","Scribe",KL_CORE_DRIVER_MTK,1,0,0},
 {" 454 4FA 4F8 4PE 4PG ","Scribe2025",KL_CORE_DRIVER_MTK,1,0,0},
 {" 4PL ","Scribe2025",KL_CORE_DRIVER_MTK,0,0,0},
 {" 33W 33X 346 349 3H3 3H5 3H8 3HA 3J5 3JS ","Paperwhite6",KL_CORE_DRIVER_MTK,1,0,0},
 {" 3H2 3H4 3H6 3H7 3H9 3JT 3J6 455 456 4EP 34X 3HB ","Colorsoft",KL_CORE_DRIVER_MTK,1,0,0},
 {" 5R6 5R7 5R8 5R9 5RA 5RB 65R 65S 65T ","Colorsoft2",KL_CORE_DRIVER_MTK,1,0,0},
 {" 4VX 4PF 4PH 4F9 4FB 46P ","ScribeColorsoft",KL_CORE_DRIVER_MTK,1,0,0},
 {" A89 3L2 3L3 3L4 3L5 3L6 3KM ","Basic2024",KL_CORE_DRIVER_MTK,1,0,0},
 /* Prosecco standard and aluminium variants ship the same board firmware. */
 {" 56S 56T 56U 56V 5W5 5W6 6HN 6HP 6HQ 6HR ","Basic2026",KL_CORE_DRIVER_MTK,1,0,0},
 {" 5R0 5R1 5R2 5R3 5R4 5R5 65N 65P 65Q ","Paperwhite7",KL_CORE_DRIVER_MTK,1,0,0},
 /* Identified for diagnostics only; outside the supported Kindle scope. */
 {" 0NG ","KindleXMigu",KL_CORE_DRIVER_UNSUPPORTED,0,0,0},
};
kl_core_device_profile kl_core_device_identify(const char *serial){
 kl_core_device_profile unknown={"Unknown",KL_CORE_DRIVER_UNSUPPORTED,0,0,0};
 if(!serial||strlen(serial)<6||strlen(serial)>64)return unknown;
 int old=serial[0]=='B'||serial[0]=='9';char code[6]={' ',0,0,0,0,0};
 size_t n=old?2:3;memcpy(code+1,serial+(old?2:3),n);code[n+1]=' ';
 for(size_t i=0;i<sizeof(models)/sizeof(*models);i++)if(strstr(models[i].codes,code))return (kl_core_device_profile){models[i].name,models[i].driver,models[i].light,models[i].fsr,models[i].reverse};
 return unknown;
}
const char *kl_core_device_driver_name(kl_core_driver driver){static const char *names[]={"classic","zelda","rex","mtk","pearl","unsupported"};if(driver==KL_CORE_DRIVER_SUNXI)return "sunxi";return (unsigned)driver<=KL_CORE_DRIVER_UNSUPPORTED?names[driver]:"unsupported";}
int kl_core_device_driver_parse(const char *name,kl_core_driver *driver){if(!name||!driver)return -1;for(unsigned i=0;i<KL_CORE_DRIVER_UNSUPPORTED;i++)if(!strcmp(name,kl_core_device_driver_name((kl_core_driver)i))){*driver=(kl_core_driver)i;return 0;}return -1;}
int kl_core_device_model_has_color(const char *model){
 return model&&(!strcmp(model,"Colorsoft")||!strcmp(model,"Colorsoft2")||!strcmp(model,"ScribeColorsoft"));
}
unsigned kl_core_device_model_ppi(const char *model){
 if(!model)return 0;
 /* The panel density also applies to diagnostic builds with the launch gate closed. */
 if(!strcmp(model,"Paperwhite1"))return 212;
 if(!strcmp(model,"KoboSage"))return 300;
 for(size_t i=0;i<sizeof(models)/sizeof(*models);i++)if(models[i].driver!=KL_CORE_DRIVER_UNSUPPORTED&&!strcmp(model,models[i].name)){
  if(!strcmp(model,"Touch2011")||!strcmp(model,"Basic2014")||!strcmp(model,"Basic2016")||!strcmp(model,"Basic2019"))return 167;
  return !strcmp(model,"Paperwhite2")?212u:300u;
 }return 0;
}
