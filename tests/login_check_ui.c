/* Build with the device flags, native/book.c, core/protocol/json_util.c and --gc-sections. */
#include "library.c"
#undef NDEBUG
#include <assert.h>

int main(void) {
    static library ui;
    static const struct {
        const char *code, *label, *field, *notice;
    } cases[] = {
        {"SOURCE_LOGIN_CHECK_FAILED", "书源登录检查失败", "loginCheckFailed", "1 源登录检查失败"},
        {"SOURCE_VERIFICATION_REQUIRED", "书源需要验证码", "verificationRequired", "1 源需验证码"},
        {"SOURCE_LOGIN_REQUIRED", "书源要求登录", "loginRequired", "1 源需登录"},
        {"WEBVIEW_REQUIRED", "书源需要 WebView", "webViewRequired", "1 需 WebView"},
        {"SOURCE_PAGE_INCOMPLETE", "书源页面不完整，请重试", "incompleteResponses", "1 源页面不完整"},
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        assert(!suspect_source_failure(cases[i].code));
        assert(!strcmp(source_test_problem(cases[i].code), cases[i].label));
        char reply[160];
        snprintf(reply, sizeof(reply), "{\"result\":{\"total\":1,\"failed\":1,\"%s\":1}}", cases[i].field);
        search_summary(&ui, reply, strlen(reply), 0);
        assert(ui.notice && strstr(ui.notice, cases[i].notice));
    }
    assert(suspect_source_failure("SOURCE_PARSE_FAILED"));
    assert(suspect_source_failure("SOURCE_TEST_NO_CONTENT"));
    puts("Login, incomplete page diagnostics and source cleanup eligibility passed");
    return 0;
}
