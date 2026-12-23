#ifndef KL_CORE_DEVICE_PROFILE_H
#define KL_CORE_DEVICE_PROFILE_H
typedef enum { KL_CORE_DRIVER_CLASSIC,KL_CORE_DRIVER_ZELDA,KL_CORE_DRIVER_REX,KL_CORE_DRIVER_MTK,KL_CORE_DRIVER_PEARL,KL_CORE_DRIVER_UNSUPPORTED,KL_CORE_DRIVER_SUNXI } kl_core_driver;
typedef struct { const char *model;kl_core_driver driver;int frontlight,fsr,reverse_keys; } kl_core_device_profile;
/* Only the model code is used. Neither logs nor reports expose the serial. */
kl_core_device_profile kl_core_device_identify(const char *serial);
const char *kl_core_device_driver_name(kl_core_driver driver);
int kl_core_device_driver_parse(const char *name,kl_core_driver *driver);
int kl_core_device_model_has_color(const char *model);
/* Known supported model facts only; unknown/unsupported models return zero. */
unsigned kl_core_device_model_ppi(const char *model);
#endif
