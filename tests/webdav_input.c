#define _POSIX_C_SOURCE 200809L
#include "app_settings.h"
#include "ui/text_input.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char password[KL_DAV_VALUE_MAX_BYTES + 1];
    for (size_t i = 0; i < sizeof(password) - 1; i++) password[i] = i % 2 ? '\\' : '"';
    password[sizeof(password) - 1] = '\0';

    kl_core_text_input entry;
    assert(kl_core_text_input_init(&entry, password) == -1);
    assert(!kl_core_text_input_init_with_limit(&entry, password, KL_DAV_VALUE_MAX_BYTES));
    assert(kl_core_text_input_set_mode(&entry, KL_CORE_TEXT_ENGLISH) == 1);
    assert(kl_core_text_input_key(&entry, 'A') == -1);
    assert(kl_core_text_input_delete(&entry) == 1);
    assert(kl_core_text_input_paste(&entry, " ") == 1);
    password[sizeof(password) - 2] = ' ';
    assert(!strcmp(kl_core_text_input_query(&entry), password));

    char directory[] = "/tmp/kindle-legado-dav-input.XXXXXX";
    assert(mkdtemp(directory));
    assert(!kl_dav_set(directory, KL_DAV_PASSWORD, kl_core_text_input_query(&entry)));
    assert(!kl_dav_set(directory, KL_DAV_USER, " Reader@Example "));
    char loaded[sizeof(password)];
    assert(!kl_dav_get(directory, KL_DAV_PASSWORD, loaded, sizeof(loaded)));
    assert(!strcmp(loaded, password));
    assert(kl_dav_get(directory, KL_DAV_PASSWORD, loaded, sizeof(loaded) - 1) == KL_DAV_INVALID_VALUE);
    assert(!kl_dav_get(directory, KL_DAV_USER, loaded, sizeof(loaded)));
    assert(!strcmp(loaded, " Reader@Example "));

    assert(!kl_dav_get(directory, KL_DAV_AUTO, loaded, sizeof(loaded)) && !strcmp(loaded, "1"));
    assert(!kl_dav_set(directory, KL_DAV_AUTO, "0"));
    assert(!kl_dav_get(directory, KL_DAV_AUTO, loaded, sizeof(loaded)) && !strcmp(loaded, "0"));
    assert(!kl_dav_get(directory, KL_DAV_PASSWORD, loaded, sizeof(loaded)) && !strcmp(loaded, password));

    char config[sizeof(directory) + sizeof("/webdav.json")];
    snprintf(config, sizeof(config), "%s/webdav.json", directory);
    FILE *legacy = fopen(config, "w");
    assert(legacy);
    const char *legacy_fields = "\"androidProgress\":{\"directory\":\"reader\","
                                "\"paragraphIndent\":\"\",\"showChapterTitle\":false,\"inlineImages\":true}";
    assert(fprintf(legacy, "{\"url\":\"https://dav.example/books/\",%s}\n", legacy_fields) > 0);
    assert(!fclose(legacy));
    assert(!kl_dav_set(directory, KL_DAV_USER, "updated"));
    assert(!kl_dav_get(directory, KL_DAV_URL, loaded, sizeof(loaded)) && !strcmp(loaded, "https://dav.example/books/"));
    for (int field = KL_DAV_SYNC_LIBRARY; field < KL_DAV_FIELD_COUNT; ++field) {
        assert(!kl_dav_get(directory, field, loaded, sizeof(loaded)) && !strcmp(loaded, "1"));
        assert(!kl_dav_set(directory, field, "0"));
    }
    for (int field = KL_DAV_SYNC_LIBRARY; field < KL_DAV_FIELD_COUNT; ++field)
        assert(!kl_dav_get(directory, field, loaded, sizeof(loaded)) && !strcmp(loaded, "0"));
    assert(!kl_dav_set(directory, KL_DAV_SYNC_SHELF_DATA, "1"));
    assert(!kl_dav_get(directory, KL_DAV_SYNC_SHELF_DATA, loaded, sizeof(loaded)) && !strcmp(loaded, "1"));
    assert(!kl_dav_get(directory, KL_DAV_SYNC_LIBRARY, loaded, sizeof(loaded)) && !strcmp(loaded, "0"));
    legacy = fopen(config, "r");
    assert(legacy && fgets(loaded, sizeof(loaded), legacy));
    assert(strstr(loaded, legacy_fields));
    assert(!fclose(legacy));
    char options[sizeof(directory) + sizeof("/webdav-sync.json")];
    snprintf(options, sizeof(options), "%s/webdav-sync.json", directory);
    assert(!unlink(options));
    assert(!unlink(config) && !rmdir(directory));
    puts("WebDAV credentials, exact input, sync switches and legacy configuration preservation passed");
    return 0;
}
