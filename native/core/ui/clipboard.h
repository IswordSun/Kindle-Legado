#ifndef KL_CORE_UI_CLIPBOARD_H
#define KL_CORE_UI_CLIPBOARD_H
#include <stddef.h>
#define KL_CORE_CLIPBOARD_BYTES 4096u
/* Process-local plain text. Never serialized, uploaded, or shared across accounts. */
void kl_core_clipboard_owner(const char *account);
void kl_core_clipboard_clear(void);
int kl_core_clipboard_copy(const char *text,size_t length);
const char *kl_core_clipboard_text(void);
int kl_core_clipboard_available(void);
#endif
