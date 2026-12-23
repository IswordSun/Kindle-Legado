// Private screens of library.c. Reuse its worker queue, keyboard and painter.
static const struct { const char *key, *name; } rule_fields[] = {
    {"bookSourceName","书源名称"}, {"bookSourceGroup","分组 / 平台"}, {"searchUrl","搜索地址"},
    {"ruleSearch.bookList","搜索 · 列表"}, {"ruleSearch.name","搜索 · 书名"},
    {"ruleSearch.bookUrl","搜索 · 详情地址"}, {"ruleBookInfo.tocUrl","详情 · 目录地址"},
    {"ruleToc.chapterList","目录 · 章节列表"}, {"ruleToc.chapterName","目录 · 章节名"},
    {"ruleToc.chapterUrl","目录 · 正文地址"}, {"ruleContent.content","正文 · 内容"},
};
static const int refresh_hours[] = {0, 1, 6, 12, 24};
static const char *const storage_actions[] = {"clear_metadata", "clear_cache", "backup", "restore"};
static const char *const storage_titles[] = {"清理目录和简介", "清理缓存含离线正文", "立即备份", "恢复最近备份"};

static int editing_tool(tools_page page) {
    return page == SOURCE_ASSIGN || page == SOURCE_LINK || page == SOURCE_SUBSCRIBE || page == SOURCE_FILTER ||
           page == SOURCE_EDIT || page == SOURCE_KEYWORD;
}

static void tool_editor(library *ui, tools_page page, const char *text) {
    size_t limit = (page == SOURCE_FILTER || page == SOURCE_ASSIGN) ? sizeof(ui->tools.filter)-1 :
                   page == SOURCE_KEYWORD ? KL_CORE_TEXT_INPUT_MAX_BYTES : KL_CORE_TEXT_INPUT_STORAGE_BYTES;
    if (kl_core_text_input_init_with_limit(&ui->link.entry,text,limit)) {
        ui->notice = "字段太长，请修改 JSON 后重新导入";
        return;
    }
    if (page == SOURCE_LINK || page == SOURCE_SUBSCRIBE || (page == SOURCE_EDIT && ui->tools.field >= 2))
        kl_core_text_input_set_mode(&ui->link.entry, KL_CORE_TEXT_ENGLISH);
    ui->notice = NULL;
    ui->tools.page = page;
}

static void tool_request(library *ui, tools_job job, const char *text, const char *request) {
    ui->tools.job = job;
    enqueue(ui, TOOL_JOB, text, request);
}

static void open_schedule(library *ui, tools_page page) {
    ui->tools.page = page;
    ui->tools.offset = 0;
    ui->tools.count = 0;
    tool_request(ui, JOB_SETTINGS,"正在读取更新设置","{\"op\":\"update_settings\"}");
}

static void storage_request(library *ui, const char *action) {
    library_tools *t = &ui->tools;
    kl_worker_close(&t->timer);
    kl_worker_close(&ui->cover_worker);
    kl_worker_close(&ui->intro_worker);
    kl_download_suspend(ui->downloads);
    cancel_background_sync(ui->auto_sync);
    t->page = STORAGE_HOME;
    char request[96];
    snprintf(request,sizeof(request),"{\"op\":\"storage\",\"action\":\"%s\"}",action);
    if (action != t->storage) snprintf(t->storage,sizeof(t->storage),"%s",action);
    tool_request(ui, JOB_STORAGE, !strcmp(action,"backup") ? "正在备份并校验，请勿关机" :
        !strcmp(action,"restore") ? "正在校验并恢复，请勿关机" : "正在统计存储空间",request);
}

static int read_feed(const char *json, size_t size, void *context) {
    library_tools *t = context;
    int i = t->count;
    if (i >= 32 || kl_core_json_str(json,size,"id",t->feeds[i].id,65) ||
        strlen(t->feeds[i].id) != 64 || strspn(t->feeds[i].id,"0123456789abcdef") != 64 ||
        kl_core_json_str(json,size,"domain",t->feeds[i].host,256) ||
        kl_core_json_bool(json,size,"failed",&t->feeds[i].failed)) return -1;
    t->feeds[i].protected_count = 0;
    (void)kl_core_json_int(json,size,"protected",&t->feeds[i].protected_count);
    t->count++;
    return 0;
}

static void next_source_check(library *ui) {
    library_tools *t = &ui->tools;
    while (t->next < ui->rows.count) {
        item *entry = &ui->rows.items[t->next++];
        if (!entry->enabled || (ui->source_selected && !entry->selected)) continue;
        char key[6*KL_CORE_TEXT_INPUT_MAX_BYTES+3], name[1540], request[sizeof(key)+sizeof(name)+64];
        if (kl_core_json_quote(ui->link.entry.text,key,sizeof(key)) ||
            kl_core_json_quote(entry->source,name,sizeof(name))) { t->uncertain++; continue; }
        snprintf(request,sizeof(request),"{\"op\":\"test_source\",\"source\":%s,\"key\":%s}",name,key);
        tool_request(ui, JOB_CHECK, "检测中",request);
        if (ui->pending == TOOL_JOB) return;
        t->uncertain++;
    }
    ui->notice = NULL;
    t->page = SOURCE_REPORT;
}

enum { TOOL_ROWS = 7 };
static kl_core_ui_box tool_row(geometry g, int i);
#include "library_words.h"

// Login, verification and connectivity failures cannot establish that a
// source's extraction rules are broken. Keep them out of bulk cleanup.
static int suspect_source_failure(const char *code) {
    return !strcmp(code, "SOURCE_PARSE_FAILED") || !strcmp(code, "SOURCE_SCRIPT_FAILED") ||
           !strcmp(code, "SOURCE_TEST_NO_DETAIL") || !strcmp(code, "SOURCE_TEST_NO_TOC") ||
           !strcmp(code, "SOURCE_TEST_NO_CONTENT");
}

static int tools_receipt(library *ui, int valid, const char *json, size_t size) {
    library_tools *t = &ui->tools;
    ui->notice = NULL;
    if (t->job == JOB_UPGRADE) {
        memset(&t->upgrade, 0, sizeof(t->upgrade));
        if (valid) {
            (void)kl_core_json_str(json,size,"result.current",t->upgrade.current,sizeof(t->upgrade.current));
            (void)kl_core_json_str(json,size,"result.version",t->upgrade.version,sizeof(t->upgrade.version));
            (void)kl_core_json_str(json,size,"result.status",t->upgrade.status,sizeof(t->upgrade.status));
            (void)kl_core_json_str(json,size,"result.route",t->upgrade.route,sizeof(t->upgrade.route));
            (void)kl_core_json_int(json,size,"result.bytes",&t->upgrade.bytes);
        }
        cancel(ui);
        return 1;
    }
    if (t->job == JOB_DICTIONARY) {
        words_receipt(ui,valid,json,size);
        cancel(ui);
        return 1;
    }
    if (t->job == JOB_CHECK) {
        item *entry = &ui->rows.items[t->next-1];
        long passed = 0;
        char code[64] = "";
        if (valid) {
            (void)kl_core_json_int(json,size,"result.passed",&passed);
            (void)kl_core_json_str(json,size,"result.failure",code,sizeof(code));
        }
        entry->check = passed == 4 ? "正常" : valid ? source_test_problem(code) : "检测中断";
        entry->suspect = suspect_source_failure(code);
        t->checked++;
        t->failed += entry->suspect;
        t->uncertain += !entry->suspect && passed != 4;
        cancel(ui);
        next_source_check(ui);
        return 1;
    }
    if (!valid) {
        ui->notice = t->job == JOB_STORAGE ? "操作未完成，请检查剩余空间、备份或后台任务" :
                     t->job == JOB_WRITE_RULE ? "未保存，请核对规则或重新打开书源" :
                     t->job == JOB_UPDATE ? "更新失败，请检查网络和订阅地址" : "读取失败，请重试";
    } else if (t->job == JOB_SETTINGS) {
        long hours = 0;
        t->count = 0;
        if (kl_core_json_int(json,size,"result.hours",&hours) ||
            kl_core_json_array_view(json,size,"result.subscriptions",read_feed,t)) ui->notice = "设置读取失败";
        else {
            t->hours = (int)hours;
            t->next_poll = 0;
            if (t->page == SUBSCRIPTIONS && !t->count) ui->notice = "暂无订阅，可从导入菜单添加";
        }
    } else if (t->job == JOB_STORAGE) {
        if (!strcmp(t->storage,"restore")) t->page = RESTORED;
        else if (!strcmp(t->storage,"backup")) {
            t->ready = 1;
            ui->notice = "已校验备份 · backups/latest";
            (void)kl_core_json_int64(json,size,"result.backups",&t->sizes[4]);
        } else {
            const char *keys[] = {"result.books","result.chapters","result.metadata","result.covers","result.backups"};
            for (int i = 0; i < 5; ++i) (void)kl_core_json_int64(json,size,keys[i],&t->sizes[i]);
            (void)kl_core_json_bool(json,size,"result.ready",&t->ready);
            if (!strcmp(t->storage,"clear_cache")) kl_download_reset_all(ui->downloads);
            if (strcmp(t->storage,"info")) ui->notice = "缓存已清理";
        }
    } else if (t->job == JOB_READ_RULE) {
        char value[KL_CORE_TEXT_INPUT_STORAGE_BYTES+1];
        if (kl_core_json_str(json,size,"result.revision",t->revision,sizeof(t->revision)) ||
            kl_core_json_str(json,size,"result.value",value,sizeof(value))) ui->notice = "字段过长或格式复杂，请编辑 JSON 后导入";
        else tool_editor(ui, SOURCE_EDIT, value);
    } else {
        t->next_poll = 0;
        if (t->job == JOB_UPDATE) {
            long added = 0, updated = 0;
            (void)kl_core_json_int(json,size,"result.added",&added);
            (void)kl_core_json_int(json,size,"result.updated",&updated);
            if (added || updated) ui->auto_sync->returned_to_shelf = 1;
            open_schedule(ui, SUBSCRIPTIONS);
            return 1;
        }
        ui->auto_sync->returned_to_shelf = 1;
        int grouped = t->page == SOURCE_ASSIGN || t->field == 1;
        if (grouped) t->filter[0] = 0;
        show(ui, SOURCES);
        snprintf(ui->import_notice,sizeof(ui->import_notice),"%s",grouped ? "已保存书源分组" : "已保存书源规则");
        return 1;
    }
    cancel(ui);
    return 1;
}

static void submit_tool(library *ui) {
    library_tools *t = &ui->tools;
    if (kl_core_text_input_confirm(&ui->link.entry) < 0) { ui->notice = "请先确认候选字"; return; }
    const char *text = ui->link.entry.text;
    char value[6*KL_CORE_TEXT_INPUT_STORAGE_BYTES+3], name[1540], request[sizeof(value)+sizeof(name)+256];
    if (kl_core_json_quote(text,value,sizeof(value))) return;
    if (t->page == SOURCE_ASSIGN) {
        change_selected_sources(ui, value);
    } else if (t->page == SOURCE_EDIT) {
        if (kl_core_json_quote(t->source,name,sizeof(name))) return;
        snprintf(request,sizeof(request),"{\"op\":\"source_edit\",\"source\":%s,\"field\":\"%s\",\"revision\":\"%s\",\"value\":%s}",
                 name,rule_fields[t->field].key,t->revision,value);
        tool_request(ui,JOB_WRITE_RULE,"正在保存",request);
    } else if (t->page == SOURCE_FILTER) {
        if (strlen(text) >= sizeof(t->filter)) return;
        strcpy(t->filter,text);
        show(ui,SOURCES);
    } else if (t->page == SOURCE_KEYWORD) {
        if (!*text) { ui->notice = "请输入检测用书名"; return; }
        t->checked = t->next = t->total = t->uncertain = t->failed = 0;
        for (size_t i = 0; i < ui->rows.count; i++) {
            item *row = &ui->rows.items[i];
            row->check = NULL;
            row->suspect = 0;
            if (row->enabled && (!ui->source_selected || row->selected)) t->total++;
        }
        if (!t->total) { ui->notice = "没有选中已启用的书源"; return; }
        t->page = SOURCE_CHECKS;
        next_source_check(ui);
    } else {
        if (strncmp(text,"https://",8) && strncmp(text,"http://",7)) { ui->notice = "请输入 HTTP 或 HTTPS 地址"; return; }
        snprintf(request,sizeof(request),"{\"op\":\"import_sources_url\",\"url\":%s,\"subscribe\":%s}",
                 value,t->page == SOURCE_SUBSCRIBE ? "true" : "false");
        t->next_poll = 0;
        enqueue(ui,IMPORT,"正在下载并解析书源",request);
    }
}

static void tools_back(library *ui) {
    library_tools *t = &ui->tools;
    if (ui->pending != IDLE) {
        if (ui->pending != TOOL_JOB || (t->job != JOB_CHECK && t->job != JOB_READ_RULE && t->job != JOB_UPGRADE)) return;
        cancel(ui);
    }
    ui->notice = NULL;
    if (t->page == WORD_TOOLS) { words_back(ui); return; }
    if (t->page == SOURCE_EDIT) t->page = SOURCE_FIELDS;
    else if (t->page == SOURCE_LINK || t->page == SOURCE_SUBSCRIBE || t->page == SUBSCRIPTIONS) t->page = SOURCE_TOOLS;
    else if (t->page == SUBSCRIPTION_ACTIONS) t->page = SUBSCRIPTIONS;
    else if (t->page == STORAGE_CONFIRM) t->page = STORAGE_HOME;
    else {
        if (t->page == SOURCE_CHECKS || t->page == SOURCE_REPORT) select_all_sources(ui,0);
        t->page = TOOLS_CLOSED;
    }
}

static int tool_count(const library_tools *t) {
    switch (t->page) {
    case SOURCE_TOOLS: return 5;
    case SOURCE_FIELDS: return sizeof(rule_fields)/sizeof(rule_fields[0]);
    case SUBSCRIPTIONS: return t->count;
    case SUBSCRIPTION_ACTIONS: return 2;
    case REFRESH_TIMER: return 5;
    case SOURCE_REPORT: return 2;
    case STORAGE_HOME: return 7;
    case STORAGE_CONFIRM: return 2;
    default: return 0;
    }
}

static kl_core_ui_box tool_row(geometry g, int i) {
    int w = g.width, pad = kl_core_ui_unit(w,48), gap = kl_core_ui_unit(w,12);
    int h = (g.height - 3*g.header)/TOOL_ROWS;
    if (h > kl_core_ui_unit(w,120)) h = kl_core_ui_unit(w,120);
    return (kl_core_ui_box){pad,2*g.header+i*h,w-2*pad,h-gap};
}

static void format_bytes(char out[32], int64_t bytes) {
    if (bytes < 1024) snprintf(out,32,"%lld B",(long long)bytes);
    else if (bytes < 1048576) snprintf(out,32,"%.1f KiB",bytes/1024.0);
    else if (bytes < 1073741824) snprintf(out,32,"%.1f MiB",bytes/1048576.0);
    else snprintf(out,32,"%.2f GiB",bytes/1073741824.0);
}

static kl_core_ui_box tool_clear(link_geometry panel) {
    kl_core_ui_box clear = panel.paste;
    clear.w = (clear.w - (panel.match.x - clear.x - clear.w)) / 2;
    clear.x += panel.paste.w - clear.w;
    return clear;
}

static const char *const source_kinds[] = {"小说", "音频", "漫画", "文件", "段评", "章评", "未分组"};
enum { KIND_COUNT = sizeof(source_kinds) / sizeof(source_kinds[0]) };

static kl_core_ui_box kind_filter_box(const library *ui, geometry g, link_geometry panel, int i) {
    kl_core_text_keyboard_layout keyboard;
    int gap = kl_core_ui_unit(g.width, 12), w = (panel.hint.w + gap) / KIND_COUNT;
    int y = panel.hint.y + panel.hint.h + gap;
    if (kl_core_text_keyboard_geometry_with_options(&ui->link.entry,g.width,g.height,0,&keyboard) ||
        y + panel.match.h + gap > keyboard.panel.y) return (kl_core_ui_box){0};
    return (kl_core_ui_box){panel.hint.x+i*w,y,w-gap,panel.match.h};
}

#include "library_upgrade.h"

static int draw_tools(painter *p, geometry g, library *ui) {
    if (ui->tools.page == APP_UPGRADE) return upgrade_draw(p,g,ui);
    if (ui->tools.page == WORD_TOOLS) return words_draw(p,g,ui);
    const library_tools *t = &ui->tools;
    const char *titles[] = {"","导入与订阅","分组筛选","编辑书源","修改规则","链接导入","添加订阅",
        "批量检测","正在检测","检测结果","订阅管理","管理订阅","连载更新","存储与备份","确认操作","恢复完成","批量设置分组"};
    link_geometry panel = arrange_link(g);
    const char *title = t->page == SOURCE_EDIT ? rule_fields[t->field].name : titles[t->page];
    if (draw_link_header(p,g,panel,title)) return -1;
    const char *hint = NULL;
    char message[256] = "";
    if (editing_tool(t->page)) {
        const char *placeholder = "输入或粘贴书源 JSON 链接";
        const char *submit = "导入";
        hint = "仅导入可信来源，可读取 inbox/source-link.txt";
        if (t->page == SOURCE_KEYWORD) {
            submit = "检测";
            placeholder = "输入用于检测的书名";
            hint = ui->source_selected ? "仅检测选中的已启用书源" : "检测列表中所有已启用书源";
        } else if (t->page == SOURCE_FILTER) {
            submit = "筛选";
            placeholder = "输入平台、分组或类型";
            hint = "输入分组关键词，或点选下方类型";
        } else if (t->page == SOURCE_SUBSCRIBE) {
            submit = "订阅";
            hint = "仅订阅可信来源 · 每天更新，保留本机修改";
        } else if (t->page == SOURCE_ASSIGN) {
            submit = "保存";
            placeholder = "输入分组名，多个分组用逗号分隔";
            hint = "将替换所选书源的分组，留空可移出所有分组";
        } else if (t->page == SOURCE_EDIT) {
            submit = "保存";
            placeholder = "输入新规则";
            hint = t->field == 1 ? "多个平台或分组用逗号分隔" : "只修改此字段，保留其他规则";
        }
        kl_core_ui_box clear = tool_clear(panel);
        panel.paste.w = clear.w;
        if (draw_search_field(p,panel.field,ui->link.entry.text,placeholder) ||
            app_row(p,clear,"清空",NULL,0) ||
            app_row(p,panel.paste,"粘贴",NULL,0) || app_row(p,panel.match,submit,NULL,1) ||
            kl_ellipsized_label(p,panel.hint,ui->notice ? ui->notice : hint,0,58)) return -1;
        if (t->page == SOURCE_FILTER) for (int i=0; i<KIND_COUNT; ++i) {
            kl_core_ui_box key = kind_filter_box(ui,g,panel,i);
            if (key.w && app_row(p,key,source_kinds[i],NULL,0)) return -1;
        }
        return kl_core_text_keyboard_render_with_options(&ui->link.entry,p->font,p->c,p->w,p->h,p->s,submit,0);
    }
    int count = tool_count(t);
    if (t->page == SOURCE_CHECKS || t->page == SOURCE_REPORT) {
        snprintf(message,sizeof(message),"已测 %zu / %zu · 疑似失效 %zu · 待复查 %zu",t->checked,t->total,t->failed,t->uncertain);
        hint = message;
        if (t->page == SOURCE_CHECKS && t->next &&
            (app_row(p,tool_row(g,0),"正在检测",ui->rows.items[t->next-1].name,0) ||
             app_row(p,tool_row(g,1),"停止检测",NULL,0))) return -1;
    } else if (t->page == REFRESH_TIMER) hint = "仅在书架空闲且已联网时检查，跳过已排除的书";
    else if (t->page == STORAGE_HOME) hint = "保留原书、封面和阅读记录";
    else if (t->page == STORAGE_CONFIRM) {
        hint = t->active == 3 ? "校验通过后替换数据并退出，保留恢复前副本" :
               t->active == 2 ? "备份 data 全部内容，不含收件箱与云端密码" :
               t->active == 1 ? "删除离线章节和下载任务，需要重新下载" : "删除缓存的目录、简介和详情";
    } else if (t->page == SUBSCRIPTION_ACTIONS) hint = t->feeds[t->active].protected_count ?
        "已跳过本机改过或删除的书源" : t->feeds[t->active].host;
    else if (t->page == SUBSCRIPTIONS && count) hint = "每日自动检查 · 点订阅可更新或移除";
    if (ui->notice && t->page != SOURCE_CHECKS) hint = ui->notice;
    kl_core_ui_box caption = {panel.field.x,g.header,panel.field.w,g.header};
    if (hint && kl_ellipsized_label(p,caption,hint,0,62)) return -1;
    if (!hint && t->page == SOURCE_FIELDS && draw_source_rules(p,caption,t->rules)) return -1;
    int offset = t->page == SOURCE_FIELDS || t->page == SUBSCRIPTIONS ? t->offset : 0;
    for (int i = 0; i < TOOL_ROWS && offset+i < count; ++i) {
        int idx = offset+i, dark = 0;
        const char *name = "", *value = NULL;
        char buf[256];
        switch (t->page) {
        case SOURCE_TOOLS: {
            const char *names[] = {"链接导入", "本地文件", "Wi-Fi 上传", "添加订阅", "订阅管理"};
            const char *values[] = {"仅导入一次","inbox/sources.json","书籍和书源 JSON","导入并每日更新","立即更新或移除"};
            name = names[i]; value = values[i]; break;
        }
        case SUBSCRIPTIONS:
            if (!t->feeds[idx].failed && t->feeds[idx].protected_count)
                snprintf(buf,sizeof(buf),"%d · 保留 %ld 项",idx+1,t->feeds[idx].protected_count);
            else snprintf(buf,sizeof(buf),"%d · %s",idx+1,t->feeds[idx].failed ? "待重试" : "已更新");
            name = buf; value = t->feeds[idx].host; break;
        case SUBSCRIPTION_ACTIONS: name = i ? "取消订阅，保留书源" : "立即更新"; break;
        case SOURCE_FIELDS: name = rule_fields[idx].name; break;
        case SOURCE_REPORT: name = i ? "查看全部结果" : "勾选疑似失效项，逐条复核"; dark = !i && t->failed; break;
        case REFRESH_TIMER:
            snprintf(buf,sizeof(buf),i ? "每 %d 小时" : "关闭自动更新",refresh_hours[i]);
            name = buf; dark = refresh_hours[i] == t->hours; break;
        case STORAGE_HOME:
            if (i < 3) {
                char first[32], second[32];
                name = i == 2 ? "备份与旧数据" : i == 1 ? "正文 / 目录" : "书籍 / 封面";
                if (i == 2) format_bytes(buf,t->sizes[4]);
                else {
                    format_bytes(first,t->sizes[i]);
                    format_bytes(second,t->sizes[i ? 2 : 3]);
                    snprintf(buf,sizeof(buf),"%s / %s",first,second);
                }
                value = buf;
            } else { name = i == 6 && !t->ready ? "暂无备份" : storage_titles[i-3]; dark = i == 5; }
            break;
        case STORAGE_CONFIRM: name = i ? "取消" : storage_titles[t->active]; dark = !i; break;
        default: break;
        }
        if (app_row(p,tool_row(g,i),name,value,dark)) return -1;
    }
    if (count > TOOL_ROWS && ((offset && label(p,g.previous,"上一页",1,32)) ||
        (offset+TOOL_ROWS<count && label(p,g.next,"下一页",1,32)))) return -1;
    return 0;
}

static void tap_tools(library *ui, geometry g, int x, int y) {
    library_tools *t = &ui->tools;
    link_geometry panel = arrange_link(g);
    if (hit(panel.back,x,y) || (t->page == SOURCE_CHECKS && hit(tool_row(g,1),x,y))) { tools_back(ui); return; }
    if (t->page == APP_UPGRADE) {
        if (hit(tool_row(g,5),x,y)) {
            if (ui->pending != IDLE) tools_back(ui);
            else upgrade_request(ui, !strcmp(t->upgrade.status, "available"));
        }
        return;
    }
    if (ui->pending != IDLE) return;
    if (t->page == WORD_TOOLS) { words_tap(ui,g,x,y); return; }
    if (editing_tool(t->page)) {
        if (t->page == SOURCE_FILTER) for (int i=0; i<KIND_COUNT; ++i) {
            if (hit(kind_filter_box(ui,g,panel,i),x,y)) {
                strcpy(t->filter,source_kinds[i]);
                show(ui,SOURCES);
                return;
            }
        }
        kl_core_text_keyboard_action a = kl_core_text_keyboard_hit_with_options(&ui->link.entry,g.width,g.height,x,y,0);
        if (hit(panel.match,x,y) || a.kind == KL_CORE_TEXT_KEYBOARD_SUBMIT) submit_tool(ui);
        else if (hit(tool_clear(panel),x,y)) { kl_core_text_input_clear(&ui->link.entry); ui->notice = NULL; }
        else if (hit(panel.paste,x,y) || a.kind == KL_CORE_TEXT_KEYBOARD_PASTE) {
            const char *text = kl_core_clipboard_text();
            char *file = NULL;
            if (!*text && (t->page == SOURCE_LINK || t->page == SOURCE_SUBSCRIBE)) {
                char path[1024]; size_t length;
                int n = snprintf(path,sizeof(path),"%s/source-link.txt",ui->inbox);
                if (n > 0 && (size_t)n < sizeof(path)) file = kl_read_text(path,KL_CORE_TEXT_INPUT_STORAGE_BYTES,&length);
                if (file) { file[strcspn(file,"\r\n")] = 0; text = file; }
            }
            ui->notice = !*text ? "没有可粘贴的内容" :
                kl_core_text_input_paste(&ui->link.entry,text) < 0 ? "内容过长或包含无效字符" : NULL;
            free(file);
        } else if (a.kind == KL_CORE_TEXT_KEYBOARD_HIDE) tools_back(ui);
        else ui->notice = kl_core_text_keyboard_edit(&ui->link.entry,a) < 0 ? "输入已达上限" : NULL;
        return;
    }
    int count = tool_count(t), start = t->page == SOURCE_FIELDS || t->page == SUBSCRIPTIONS ? t->offset : 0;
    if (count > TOOL_ROWS && hit(g.previous,x,y) && start) { t->offset -= TOOL_ROWS; return; }
    if (count > TOOL_ROWS && hit(g.next,x,y) && start+TOOL_ROWS<count) { t->offset += TOOL_ROWS; return; }
    int i = 0;
    while (i < TOOL_ROWS && !hit(tool_row(g,i),x,y)) i++;
    if (i >= TOOL_ROWS || start+i >= count) return;
    char request[2048];
    switch (t->page) {
    case SOURCE_TOOLS:
        if (!i) tool_editor(ui,SOURCE_LINK,"");
        if (i == 1) { t->filter[0] = 0; t->page = TOOLS_CLOSED; import_sources(ui); }
        if (i == 2) {
            start_upload(ui);
            if (ui->importing == IMPORT_WIFI) t->page = TOOLS_CLOSED;
            else ui->notice = ui->upload_notice;
        }
        if (i == 3) tool_editor(ui,SOURCE_SUBSCRIBE,"");
        if (i == 4) open_schedule(ui,SUBSCRIPTIONS);
        break;
    case SOURCE_FIELDS: {
        char name[1540];
        t->field = start+i;
        if (kl_core_json_quote(t->source,name,sizeof(name))) return;
        snprintf(request,sizeof(request),"{\"op\":\"source_edit\",\"source\":%s,\"field\":\"%s\"}",name,rule_fields[t->field].key);
        tool_request(ui,JOB_READ_RULE,"正在读取规则",request);
        break;
    }
    case SUBSCRIPTIONS: t->active = start+i; t->page = SUBSCRIPTION_ACTIONS; break;
    case SUBSCRIPTION_ACTIONS:
        if (i) {
            snprintf(request,sizeof(request),"{\"op\":\"update_settings\",\"remove\":\"%s\"}",t->feeds[t->active].id);
            t->page = SUBSCRIPTIONS; t->offset = 0;
            tool_request(ui,JOB_SETTINGS,"正在移除订阅",request);
        } else {
            snprintf(request,sizeof(request),"{\"op\":\"update_tick\",\"subscription\":\"%s\"}",t->feeds[t->active].id);
            tool_request(ui,JOB_UPDATE,"正在更新订阅",request);
        }
        break;
    case SOURCE_REPORT:
        select_all_sources(ui,0);
        if (!i) for (size_t n=0; n<ui->rows.count; n++) {
            ui->rows.items[n].selected = ui->rows.items[n].suspect;
            ui->source_selected += ui->rows.items[n].selected;
        }
        t->page = TOOLS_CLOSED; ui->page = 0;
        ui->notice = ui->source_selected ? "已勾选疑似失效项，核对后再删除" : "检测结果在各书源下方";
        break;
    case REFRESH_TIMER:
        snprintf(request,sizeof(request),"{\"op\":\"update_settings\",\"hours\":%d}",refresh_hours[i]);
        tool_request(ui,JOB_SETTINGS,"正在保存",request); break;
    case STORAGE_HOME:
        if (i < 3 || (i == 6 && !t->ready)) return;
        t->active = i-3;
        t->page = STORAGE_CONFIRM;
        ui->notice = NULL;
        break;
    case STORAGE_CONFIRM:
        if (i) tools_back(ui);
        else storage_request(ui,storage_actions[t->active]);
        break;
    default: break;
    }
}

static time_t next_update_check(const char *json, size_t size, time_t now) {
    int more = 0;
    int64_t next = 0;
    if (!kl_core_json_bool(json,size,"result.more",&more) && more) return now + 2;
    if (!kl_core_json_int64(json,size,"result.nextCheckAt",&next) &&
        next > 0 && next <= (int64_t)now + 86400 && (int64_t)(time_t)next == next)
        return next > now ? (time_t)next : now + 2;
    return now + 300;
}

static void poll_scheduled_updates(library *ui, int idle) {
    library_tools *t = &ui->tools;
    time_t now = time(NULL);
    if (now < t->last_poll) t->next_poll = 0;
    t->last_poll = now;
    if (t->timer.pid) {
        int done = kl_worker_poll(&t->timer), ok = 0;
        if (!done && now < t->deadline) return;
        const char *json = t->timer.reply;
        size_t size = t->timer.length;
        t->next_poll = now + 300;
        if (done == 1 && !kl_core_json_bool(json,size,"ok",&ok) && ok) {
            long added = 0, updated = 0;
            char source[256];
            long seconds = 0;
            if (!kl_core_json_str(json,size,"result.limitedSource",source,sizeof(source)) &&
                !kl_core_json_int(json,size,"result.retryAfterSeconds",&seconds) &&
                seconds > 0 && seconds <= KL_SOURCE_WAIT_MAX)
                kl_download_defer_source(ui->downloads, source, now + seconds + 1);
            t->next_poll = next_update_check(json, size, now);
            if (!kl_core_json_int(json,size,"result.added",&added) && added > 0) ui->auto_sync->refresh = 1;
            if (!kl_core_json_int(json,size,"result.updated",&updated) && (updated || added))
                ui->auto_sync->returned_to_shelf = 1;
        }
        kl_worker_close(&t->timer);
    }
    if (!idle || now < t->next_poll || ui->auto_sync->worker.pid || ui->auto_sync->originals_worker.pid ||
        (ui->downloads && ui->downloads->active)) return;
    t->next_poll = now + 60;
    char path[1024], address[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN];
    int n = snprintf(path,sizeof(path),"%s/kindle-updates.json",ui->state);
    if (n <= 0 || n >= (int)sizeof(path) || access(path,R_OK) || wifi_ip(address,mask)) return;
    const char request[] = "{\"op\":\"update_tick\"}";
    if (!kl_worker_start(&t->timer,ui->program,ui->state,request,sizeof(request)-1)) t->deadline = now+120;
}
