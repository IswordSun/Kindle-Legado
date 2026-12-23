// Private settings screen, included by library_tools.h.
static void upgrade_request(library *ui, int install) {
    library_tools *t = &ui->tools;
    char request[96] = "{\"op\":\"app_update\"}";
    if (install) {
        snprintf(request, sizeof(request), "{\"op\":\"app_update\",\"install\":\"%s\"}", t->upgrade.version);
    } else {
        memset(&t->upgrade, 0, sizeof(t->upgrade));
    }
    t->page = APP_UPGRADE;
    t->upgrade.progress = -1;
    t->upgrade.downloading = install;
    t->upgrade.status[0] = 0;
    tool_request(ui, JOB_UPGRADE, NULL, request);
}

static int upgrade_draw(painter *p, geometry g, library *ui) {
    const library_tools *t = &ui->tools;
    const char *state = t->upgrade.status;
    const char *headline = "检查未完成", *action = "重新检查", *hint = "请稍后重试";
    char size[32], version[80] = "", progress[64];
    int busy = ui->pending == TOOL_JOB;
    int percent = t->upgrade.progress;
    if (busy) {
        headline = "正在检查新版本";
        hint = "连接失败会自动切换线路";
        action = "取消检查";
        if (t->upgrade.downloading) {
            action = "取消下载";
            headline = "正在连接下载线路";
            if (percent >= 0) {
                snprintf(progress, sizeof(progress), "正在下载  %d%%", percent);
                headline = percent == 100 ? "正在校验并准备安装" : progress;
            }
        }
    } else if (!strcmp(state, "available")) {
        headline = "发现新版本";
        action = "下载更新";
        hint = "下次启动时安装，保留书籍和阅读记录";
    } else if (!strcmp(state, "current")) {
        headline = "已是最新版本";
        action = "再次检查";
        hint = "仅在打开本页时检查更新";
    } else if (!strcmp(state, "ready")) {
        headline = "更新已就绪";
        action = "退出应用";
        hint = "退出后重新打开即可安装，也可以继续阅读";
    } else if (!strcmp(state, "network")) {
        headline = "无法连接更新服务";
        hint = "请检查 Wi-Fi 和设备时间后重试";
    } else if (!strcmp(state, "space") || !strcmp(state, "storage")) {
        headline = !strcmp(state, "space") ? "存储空间不足" : "无法保存更新";
        hint = "请检查存储空间，原版本仍可使用";
    } else if (!strcmp(state, "invalid")) {
        headline = "更新校验失败";
        hint = "未安装，请稍后重试或手动升级";
    } else if (!strcmp(state, "unknown")) {
        headline = "无法识别当前版本";
        hint = "请使用正式版安装包手动升级";
    }
    if (draw_link_header(p,g,arrange_link(g),"在线升级") ||
        kl_core_font_size(p->font,kl_core_ui_text_size(p->w,42)) ||
        label(p,tool_row(g,0),headline,1,0) ||
        kl_core_font_size(p->font,kl_core_ui_text_size(p->w,30))) return -1;
    if (t->upgrade.current[0] && app_row(p,tool_row(g,1),"当前版本",t->upgrade.current,0)) return -1;
    if (t->upgrade.version[0] && strcmp(state,"current")) {
        if (t->upgrade.bytes > 0) {
            format_bytes(size,t->upgrade.bytes);
            snprintf(version,sizeof(version),"%s  ·  %s",t->upgrade.version,size);
        } else snprintf(version,sizeof(version),"%s",t->upgrade.version);
        if (app_row(p,tool_row(g,2),"新版本",version,0)) return -1;
    }
    if (busy && t->upgrade.downloading) {
        kl_core_ui_box track = tool_row(g,3);
        int h = kl_core_ui_unit(g.width,14);
        track.y += (track.h-h)/2;
        track.h = h;
        rounded(p,track,h/2,224);
        if (percent > 0) {
            track.w = track.w * percent / 100;
            rounded(p,track,track.w < h ? track.w/2 : h/2,0);
        }
    } else if (t->upgrade.route[0]) {
        const char *route = !strcmp(t->upgrade.route,"github") ? "GitHub" :
                            !strcmp(t->upgrade.route,"custom") ? "自定义镜像" : "加速镜像";
        if (app_row(p,tool_row(g,3),"更新来源",route,0)) return -1;
    }
    return kl_core_font_size(p->font,kl_core_ui_text_size(p->w,26)) ||
           label(p,tool_row(g,4),hint,1,0) ||
           kl_core_font_size(p->font,kl_core_ui_text_size(p->w,31)) ||
           app_row(p,tool_row(g,5),action,NULL,!busy);
}
