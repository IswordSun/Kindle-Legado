/* Exercise the same page boundaries used for drawing and touch navigation. */
#include <assert.h>
#include "reviews.c"

/* The worker rejects extra fields. Exercise the actual native serializer. */
static char sent[1024];
int kl_worker_start(kl_worker *worker, const char *program, const char *state,
                    const char *request, size_t length) {
    (void)worker; (void)program; (void)state;
    assert(length < sizeof(sent));
    memcpy(sent, request, length + 1);
    return 0;
}
void kl_worker_close(kl_worker *worker) { assert(!worker->pid); }
int kl_worker_poll(kl_worker *worker) {
    assert(worker->pid == 1);
    worker->pid = 0;
    return 1;
}

static void verify_requests(void) {
    kl_book book = {.source = "sample.legado.json", .book_url = "https://example.org/book"};
    kl_comments c = {.book = &book, .url = "https://example.org/1", .paragraph = 2};
    request_comments(&c, NULL, NULL, 1, 0);
    assert(strstr(sent, "\"source\":\"sample.legado.json\""));
    assert(strstr(sent, "\"book_url\":\"https://example.org/book\""));
    assert(strstr(sent, "\"paragraph\":2"));
    const char *legacy = "{\"id\":7,\"body\":\"主评\",\"replies\":12}";
    const char *count_only = "{\"body\":\"书评\",\"replies\":4}";
    comment_batch batch = {0};
    assert(!add_item(legacy, strlen(legacy), &batch));
    assert(!add_item(count_only, strlen(count_only), &batch));
    show_batch(&c.list, &batch, KL_COMMENT_BATCH_SIZE, 0);
    sent[0] = 0;
    open_replies(&c, NULL, NULL, 1);
    assert(!sent[0] && !c.thread_comment);
    open_replies(&c, NULL, NULL, 0);
    assert(c.thread_comment == 7 && c.thread.total == 12);
    assert(strstr(sent, "\"comment\":7,\"page\":1"));
    request_comments(&c, NULL, NULL, 2, 0);
    assert(!strcmp(sent, "{\"op\":\"review_replies\",\"url\":\"https://example.org/1\",\"comment\":7,\"page\":2}"));
    kl_comments_close(&c);
}

static void verify_inline_replies(void) {
    char json[4096];
    size_t length = snprintf(json, sizeof(json),
        "{\"body\":\"海风\",\"author\":\"阿青\",\"replies\":23,\"inlineReplies\":[");
    for (int i = 1; i <= 23; i++) {
        length += snprintf(json + length, sizeof(json) - length,
                           "%s{\"body\":\"回复 %d\",\"author\":\"小满\",\"time\":\"今天\"}", i > 1 ? "," : "", i);
    }
    length += snprintf(json + length, sizeof(json) - length, "]}");
    assert(length < sizeof(json));
    comment_batch batch = {0};
    assert(!add_item(json, length, &batch));
    kl_comments c = {.active = 1};
    show_batch(&c.list, &batch, KL_COMMENT_BATCH_SIZE, 0);
    c.list.screen = 2;
    c.list.detail = 1;
    c.list.anchor = 71;
    sent[0] = 0;
    open_replies(&c, NULL, NULL, 0);
    assert(c.thread_comment && c.thread.count == 10 && c.thread.total == 23 && c.thread.more);
    comment_text text = {0};
    assert(!text_of(&c.thread.items[0], &text));
    assert(!strcmp(text.author, "小满") && !strcmp(text.caption, "今天") && !strcmp(text.body, "回复 1"));
    kl_comments_turn(&c, NULL, NULL, 1);
    assert(c.thread.page == 2 && !strcmp(c.thread.items[0].body, "回复 11"));
    kl_comments_turn(&c, NULL, NULL, 1);
    assert(c.thread.count == 3 && !c.thread.more && !strcmp(c.thread.items[2].body, "回复 23"));
    kl_comments_turn(&c, NULL, NULL, -1);
    assert(c.thread.page == 2 && c.thread.land_at_end && !strcmp(c.thread.items[9].body, "回复 20"));
    c.thread.detail = 1;
    kl_comments_back(&c);
    assert(!c.thread.detail && c.thread_comment && c.thread.page == 2);
    kl_comments_back(&c);
    assert(!c.thread_comment && c.list.screen == 2 && c.list.detail == 1 && c.list.anchor == 71);
    assert(!strcmp(c.list.items[0].body, "海风") && !sent[0]);
    kl_comments_close(&c);
}

static void verify_remote_replies(void) {
    kl_book book = {.source = "sample.legado.json", .book_url = "https://example.org/book"};
    kl_comments c = {.book = &book, .url = "https://example.org/1", .paragraph = 2};
    const char *parent = "{\"body\":\"海风\",\"replies\":123,\"replyTo\":{\"id\":\"r/\\\"7&x\",\"paragraphData\":\"a/b\"}}";
    comment_batch batch = {0};
    assert(!add_item(parent, strlen(parent), &batch));
    show_batch(&c.list, &batch, KL_COMMENT_BATCH_SIZE, 0);
    c.list.screen = 3;
    comment_text text = {0};
    assert(!text_of(&c.list.items[0], &text) && text.reply_link == 123);
    open_replies(&c, NULL, NULL, 0);
    assert(strstr(sent, "\"op\":\"reviews\"") && strstr(sent, "\"paragraph\":2"));
    char id[32];
    assert(!kl_core_json_str(sent, strlen(sent), "reply_to.id", id, sizeof(id)) && !strcmp(id, "r/\"7&x"));
    assert(!kl_core_json_str(sent, strlen(sent), "reply_to.paragraphData", id, sizeof(id)) && !strcmp(id, "a/b"));
    char json[4096];
    size_t len = snprintf(json, sizeof(json),
        "{\"ok\":true,\"result\":{\"snapshot\":true,\"more\":false,\"total\":123,\"items\":[");
    for (int i = 1; i <= 123; i++)
        len += snprintf(json + len, sizeof(json) - len, "%s{\"body\":\"回复 %d\"}", i > 1 ? "," : "", i);
    len += snprintf(json + len, sizeof(json) - len, "]}}");
    assert(len < sizeof(json));
    sent[0] = 0;
    c.thread.worker = (kl_worker){.pid = 1, .reply = strdup(json), .length = len};
    assert(kl_comments_poll(&c) && !c.thread.failed);
    assert(c.thread.count == KL_REPLY_BATCH_SIZE && c.thread.more && c.thread.total == 123);
    for (int page = 2; page <= 13; page++) {
        kl_comments_turn(&c, NULL, NULL, 1);
        assert(c.thread.page == (unsigned)page && c.thread.more == (page < 13));
    }
    assert(c.thread.count == 3 && !strcmp(c.thread.items[2].body, "回复 123"));
    kl_comments_turn(&c, NULL, NULL, -1);
    assert(!strcmp(c.thread.items[9].body, "回复 120") && !sent[0]);
    kl_comments_back(&c);
    assert(!c.thread_comment && c.list.screen == 3 && !c.thread.snapshot_length);
    kl_comments_close(&c);
}

static void verify_pages(size_t count, int height, int pitch, int head) {
    kl_comment_list list = {.count = count};
    comment_metrics m = {.height = height, .head = head, .inset = 5, .config = {.line_height = pitch}};
    size_t expected[] = {1, 3, 1, 28, 2, 47, 12, 1};
    for (size_t i = 0; i < count; i++) list.items[i].lines = expected[i % 8];
    size_t screens = comment_screens(&list, m, SIZE_MAX, NULL, NULL);
    assert(screens > 0);
    size_t index = 0, first = 0;
    for (size_t page = 0; page < screens; page++) {
        comment_slice slices[KL_COMMENT_ROWS_MAX];
        size_t rows = 0;
        assert(comment_screens(&list, m, page, slices, &rows) == screens);
        assert(rows && rows <= count);
        int used = 0;
        for (size_t i = 0; i < rows; i++) {
            comment_slice slice = slices[i];
            assert(slice.index == index && slice.first == first && slice.count);
            assert(i == 0 || slice.index == slices[i - 1].index + 1);
            used += m.head + 2 * m.inset + pitch * (int)slice.count;
            first += slice.count;
            assert(first <= list.items[index].lines);
            if (first == list.items[index].lines) {
                first = 0;
                index++;
            }
        }
        assert(used <= height);
    }
    assert(index == count && first == 0);
}

int main(void) {
    verify_requests();
    verify_inline_replies();
    verify_remote_replies();
    for (int h = 58; h <= 1600; h += 13) {
        verify_pages(1, h, 20, 28);
        verify_pages(8, h, 20, 28);
        verify_pages(KL_REVIEW_LIST_LIMIT, h, 20, 28);
    }
    kl_comments c = {0};
    c.list.screens = 4;
    kl_comments_turn(&c, NULL, NULL, 1);
    assert(c.list.screen == 1);
    c.thread_comment = 1;
    c.thread.screens = 2;
    kl_comments_turn(&c, NULL, NULL, 1);
    assert(c.list.screen == 1 && c.thread.screen == 1);
    kl_comments_turn(&c, NULL, NULL, -1);
    assert(c.thread.screen == 0 && c.list.screen == 1);
    puts("Variable-height comments: every line occurs exactly once, reply position independent");
    return 0;
}
