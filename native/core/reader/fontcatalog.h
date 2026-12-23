#ifndef KL_CORE_FONT_CATALOG_H
#define KL_CORE_FONT_CATALOG_H
#include <stddef.h>
#define KL_CORE_FONT_CHOICES 64
#define KL_CORE_FONT_PRIMARY_CHOICES 14
#define KL_CORE_FONT_REFERENCE_CHOICES 29
typedef struct {char name[96],path[512];int available;unsigned icon;} kl_core_font_choice;
typedef struct {kl_core_font_choice items[KL_CORE_FONT_CHOICES];size_t count;} kl_core_font_catalog;
/* Fourteen primary entries and 29 fixed faces in the full reference list. */
int kl_core_font_catalog_load(kl_core_font_catalog *catalog,const char *directory,const char *default_font);
/* Shared USB fonts override bundled reference faces. Both roots are retained;
   no file is copied, modified or removed. Missing roots are allowed. */
int kl_core_font_catalog_load_shared(kl_core_font_catalog *catalog,const char *bundled,const char *shared,const char *default_font);
/* Prefer a regular shared font; legacy path remains available on upgrades. */
const char *kl_core_font_catalog_preferred(const char *shared,const char *legacy);
/* Returns preferred, the alias stored in path, or NULL for the reader fallback. */
const char *kl_core_font_catalog_menu(const char *shared,const char *preferred,char path[512]);
/* Validate actual reader/chrome faces before choosing a startup fallback.
   Returns a borrowed path, or NULL when no candidate can be opened. */
const char *kl_core_font_catalog_reading_font(const kl_core_font_catalog *catalog,const char *preferred,const char *menu);
const char *kl_core_font_catalog_name(const kl_core_font_catalog *catalog,const char *path);
/* 0 system, 1 Tsanger, 2 Founder, 3 other (including unknown local faces). */
unsigned kl_core_font_catalog_group(const kl_core_font_choice *choice);
#endif
