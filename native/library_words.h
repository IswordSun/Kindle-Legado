// Private screens reached from Settings. All hit targets share the drawing geometry.
static void words_free(word_tools *w) {
    free(w->dicts);
    free(w->list);
    *w=(word_tools){0};
}

static void dictionary_request(library *ui, const char *action, const char *id) {
    word_tools *w=&ui->tools.words;
    char request[192];
    snprintf(request,sizeof(request),"{\"op\":\"dictionary\",\"action\":\"%s\",\"id\":\"%s\"}",action,id ? id : "");
    snprintf(w->action,sizeof(w->action),"%s",action);
    tool_request(ui,JOB_DICTIONARY,!strcmp(action,"import") ? "正在建立索引，请稍候" : "正在读取词典",request);
}

static void open_words(library *ui) {
    words_free(&ui->tools.words);
    ui->tools.page=WORD_TOOLS;
    dictionary_request(ui,"list",NULL);
}

static int read_dictionary(const char *json,size_t size,void *context) {
    word_tools *w=context;
    dictionary_row row={0};
    if (w->count>=LIST_LIMIT || kl_core_json_str(json,size,"id",row.id,sizeof(row.id)) ||
        strlen(row.id)!=64 || strspn(row.id,"0123456789abcdef")!=64 ||
        kl_core_json_str(json,size,"name",row.name,sizeof(row.name)) ||
        kl_core_json_bool(json,size,"enabled",&row.enabled) || kl_core_json_int(json,size,"count",&row.entries)) return -1;
    if (w->count%16==0) {
        dictionary_row *items=realloc(w->dicts,(w->count+16)*sizeof(row));
        if (!items) return -1;
        w->dicts=items;
    }
    w->dicts[w->count++]=row;
    return 0;
}

static void words_receipt(library *ui,int valid,const char *json,size_t size) {
    word_tools *w=&ui->tools.words;
    int browse=!strcmp(w->action,"browse"), importing=!strcmp(w->action,"import");
    word_tools next={0};
    if (!valid || kl_core_json_array_view(json,size,"result.items",read_dictionary,&next)) {
        free(next.dicts);
        if (w->page==WORD_REPLACE) w->page=WORD_IMPORT;
        ui->notice=importing ? "导入失败，请检查格式、配套文件和空间" : "词典读取或更新失败，请重试";
        char code[40];
        if (importing && json && !kl_core_json_str(json,size,"errorCode",code,sizeof(code))) {
            if (!strcmp(code,"DICTIONARY_SYN_MISSING")) ui->notice="请放入同名 .syn 别名文件后重试";
            else if (!strcmp(code,"DICTIONARY_SYN_INVALID")) ui->notice=".syn 别名文件损坏或与词典不匹配";
            else if (!strcmp(code,"DICTIONARY_ENTRY_LIMIT")) ui->notice="词条和别名合计不能超过 50 万条";
            else if (!strcmp(code,"DICTIONARY_INTEGRITY")) ui->notice="词典索引校验失败，请重新导入";
        }
        return;
    }
    free(w->dicts);
    w->dicts=next.dicts;
    w->count=next.count;
    w->current=w->offset=0;
    ui->notice=NULL;
    if (browse) {
        w->page=WORD_IMPORT;
        if (!w->count) ui->notice="请先将词典放入 inbox/dictionaries/";
        return;
    }
    (void)kl_core_json_bool(json,size,"result.manual",&w->manual);
    w->page=(!strcmp(w->action,"list") || !strcmp(w->action,"auto")) ? WORD_HOME : WORD_INSTALLED;
    if (importing) {
        long skipped=0;
        (void)kl_core_json_int(json,size,"result.skipped",&skipped);
        if (skipped) snprintf(w->status,sizeof(w->status),"已导入 · 跳过 %ld 条无效或过长的词条",skipped);
        else strcpy(w->status,"导入完成，已启用");
        ui->notice=w->status;
    }
}

static void words_back(library *ui) {
    word_tools *w=&ui->tools.words;
    switch (w->page) {
    case WORD_HOME: words_free(w); ui->tools.page=TOOLS_CLOSED; break;
    case WORD_IMPORT:
        free(w->dicts);
        w->dicts=NULL;
        w->count=w->offset=0;
        w->page=WORD_HOME;
        dictionary_request(ui,"list",NULL);
        break;
    case WORD_ACTIONS: w->page=WORD_INSTALLED; break;
    case WORD_UNINSTALL: w->page=WORD_ACTIONS; break;
    case WORD_REPLACE: w->page=WORD_IMPORT; break;
    case WORD_DELETE: w->page=WORD_CARD; break;
    case WORD_CARD: w->page=WORD_LIST; w->offset=w->index/TOOL_ROWS*TOOL_ROWS; break;
    default: w->page=WORD_HOME; w->offset=0; break;
    }
}

static void open_card(library *ui,size_t index) {
    word_tools *w=&ui->tools.words;
    if (index>=w->words) return;
    if (kl_word_read(ui->state,&w->list[index],&w->card)) { ui->notice="无法读取这条生词"; return; }
    w->page=WORD_CARD;
    w->index=index;
    w->revealed=0;
    w->part=w->parts=0;
}

static kl_core_ui_box card_button(geometry g,int i) {
    int gap=kl_core_ui_unit(g.width,12), inset=kl_core_ui_unit(g.width,48);
    int width=(g.width-2*inset-2*gap)/3;
    return (kl_core_ui_box){inset+i*(width+gap),g.height-2*g.header,width,g.header-gap};
}

static int draw_card(painter *p,geometry g,word_tools *w) {
    kl_word *word=&w->card;
    (void)kl_core_font_add_fallback(p->font,getenv("KL_FONT"));
    char caption[384];
    int h=g.header, pad=kl_core_ui_unit(g.width,48);
    kl_core_ui_box box={pad,h,g.width-2*pad,h};
    snprintf(caption,sizeof(caption),"%zu / %zu   ·   查询 %d 次%s%s",w->index+1,w->words,word->hits,
             *word->book ? "   ·   " : "",word->book);
    if (kl_ellipsized_label(p,box,caption,0,75)) return -1;
    box.y+=h;
    if (kl_core_font_size(p->font,kl_core_ui_text_size(g.width,48)) || kl_ellipsized_label(p,box,word->term,0,18)) return -1;
    box.y+=h;
    int compact=g.height<g.header*11;
    if (!compact) {
        box.h=h*3/2;
        if (kl_core_font_size(p->font,kl_core_ui_text_size(g.width,27)) ||
            wrapped(p,box,word->example,3,64)) return -1;
        box.y+=box.h;
    }
    fill(p,(kl_core_ui_box){pad,box.y,box.w,1},198);
    box.y+=h/4;
    box.h=g.height-2*h-box.y-h/5;
    if (kl_core_font_size(p->font,kl_core_ui_text_size(g.width,30))) return -1;
    if (w->revealed) {
        if (kl_reader_draw_text_page(p,box,word->meaning,&w->part,&w->parts)) return -1;
    } else if (compact ? wrapped(p,box,word->example,3,56) : label(p,box,"先回想词义，再查看释义",1,94)) return -1;
    const char *next="隐藏释义";
    if (w->revealed && w->parts>1) {
        snprintf(caption,sizeof(caption),"释义 %zu/%zu ›",w->part+1,w->parts);
        if (w->part+1<w->parts) next=caption;
    }
    return app_row(p,card_button(g,0),w->revealed ? next : "查看释义",NULL,1) ||
           app_row(p,card_button(g,1),word->mastered ? "重新学习" : "已掌握",NULL,0) ||
           app_row(p,card_button(g,2),"移除",NULL,0) ||
           (w->index && label(p,g.previous,"‹ 上一词",1,28)) ||
           (w->index+1<w->words && label(p,g.next,"下一词 ›",1,28));
}

static int word_list_row(painter *p,kl_core_ui_box box,const char *name,const char *value) {
    int inset=kl_core_ui_unit(p->w,22), caption=box.w*35/100;
    rounded(p,box,kl_core_ui_unit(p->w,15),244);
    kl_core_ui_box left={box.x+inset,box.y,box.w-caption-2*inset,box.h};
    kl_core_ui_box right={box.x+box.w-caption,box.y,caption-inset,box.h};
    return kl_ellipsized_label(p,left,name,0,22) || kl_ellipsized_label(p,right,value,1,62);
}

static int words_draw(painter *p,geometry g,library *ui) {
    word_tools *w=&ui->tools.words;
    const char *titles[]={"词典与生词本","导入离线词典","已安装词典","管理词典","更新词典","移除词典",
                          "生词本","复习生词","移出生词本"};
    if (draw_link_header(p,g,arrange_link(g),titles[w->page])) return -1;
    if (w->page==WORD_CARD && !ui->notice) return draw_card(p,g,w);
    kl_core_ui_box info=tool_row(g,0);
    info.y=g.header;
    info.h=g.header;
    char summary[192];
    const char *hint="优先查自定义词典，未命中时查内置中英词典";
    if (w->page==WORD_IMPORT) hint="inbox/dictionaries/  ·  StarDict、TSV、TXT、U8";
    if (w->page==WORD_INSTALLED) hint=w->count ? "同一词条优先使用排在前面的词典" : "暂无自定义词典，内置中英词典可用";
    if (w->page==WORD_ACTIONS || w->page==WORD_REPLACE || w->page==WORD_UNINSTALL) hint=w->dicts[w->current].name;
    if (w->page==WORD_DELETE) hint=w->card.term;
    if (w->page==WORD_LIST) {
        size_t learned=0;
        for (size_t i=0;i<w->words;i++) learned+=w->list[i].mastered;
        snprintf(summary,sizeof(summary),"待复习 %zu   ·   已掌握 %zu",w->words-learned,learned);
        hint=w->words ? summary : "长按正文选词，点「词典」查询并收录";
    }
    if (kl_ellipsized_label(p,info,ui->notice ? ui->notice : hint,0,59)) return -1;
    if (w->page==WORD_CARD) return app_row(p,tool_row(g,1),"返回生词本",NULL,0);
    if (w->page==WORD_HOME) {
        snprintf(summary,sizeof(summary),"自定义 %zu 部",w->count);
        return app_row(p,tool_row(g,0),"生词本","查看与复习  ›",0) ||
               app_row(p,tool_row(g,1),"查词自动收录",w->manual ? "关" : "开",0) ||
               app_row(p,tool_row(g,2),"已安装词典",summary,0) ||
               app_row(p,tool_row(g,3),"导入离线词典",NULL,1);
    }
    if (w->page==WORD_ACTIONS)
        return app_row(p,tool_row(g,0),"优先使用",NULL,1) ||
               app_row(p,tool_row(g,1),w->dicts[w->current].enabled ? "停用" : "启用",NULL,0) ||
               app_row(p,tool_row(g,2),"移除词典",NULL,0);
    if (w->page==WORD_REPLACE || w->page==WORD_DELETE || w->page==WORD_UNINSTALL) {
        const char *prompt=w->page==WORD_REPLACE ? "替换同名词典" :
                           w->page==WORD_DELETE ? "确认移除这条生词" : "移除词典，保留源文件和生词";
        return app_row(p,tool_row(g,0),prompt,NULL,1) || app_row(p,tool_row(g,1),"取消",NULL,0);
    }
    size_t count=w->page==WORD_LIST ? w->words : w->count;
    for (int i=0;i<TOOL_ROWS && w->offset+i<count;i++) {
        size_t at=w->offset+i;
        const char *name,*value;
        if (w->page==WORD_LIST) {
            name=w->list[at].term;
            value=w->list[at].mastered ? "已掌握" : "复习  ›";
        } else {
            dictionary_row *d=&w->dicts[at];
            name=d->name;
            snprintf(summary,sizeof(summary),"%ld 条",d->entries);
            value=w->page==WORD_IMPORT ? (d->enabled ? "更新" : "导入") : (d->enabled ? summary : "已停用");
        }
        if (word_list_row(p,tool_row(g,i),name,value)) return -1;
    }
    if (count>TOOL_ROWS) {
        snprintf(summary,sizeof(summary),"%zu / %zu",w->offset/TOOL_ROWS+1,(count+TOOL_ROWS-1)/TOOL_ROWS);
        kl_core_ui_box center={g.width/3,g.previous.y,g.width/3,g.header};
        return (w->offset && label(p,g.previous,"‹ 上一页",1,32)) || label(p,center,summary,1,50) ||
               (w->offset+TOOL_ROWS<count && label(p,g.next,"下一页 ›",1,32));
    }
    return 0;
}

static void words_tap(library *ui,geometry g,int x,int y) {
    word_tools *w=&ui->tools.words;
    int failed=ui->notice!=NULL;
    ui->notice=NULL;
    if (w->page==WORD_CARD) {
        if (failed) { words_back(ui); return; }
        if (hit(card_button(g,0),x,y)) {
            if (w->revealed && w->part+1<w->parts) w->part++;
            else { w->revealed=!w->revealed; w->part=0; }
        } else if (hit(card_button(g,1),x,y)) {
            if (kl_word_master(ui->state,&w->card)) ui->notice="修改失败，请检查存储空间";
            else {
                w->list[w->index].mastered=w->card.mastered;
                if (w->card.mastered && w->index+1<w->words && !w->list[w->index+1].mastered)
                    open_card(ui,w->index+1);
            }
        } else if (hit(card_button(g,2),x,y)) w->page=WORD_DELETE;
        else if (hit(g.previous,x,y) && w->index) open_card(ui,w->index-1);
        else if (hit(g.next,x,y)) open_card(ui,w->index+1);
        return;
    }
    if (w->page==WORD_LIST || w->page==WORD_IMPORT || w->page==WORD_INSTALLED) {
        size_t count=w->page==WORD_LIST ? w->words : w->count;
        if (hit(g.previous,x,y) && w->offset) { w->offset-=TOOL_ROWS; return; }
        if (hit(g.next,x,y) && w->offset+TOOL_ROWS<count) { w->offset+=TOOL_ROWS; return; }
    }
    int i=0;
    while (i<TOOL_ROWS && !hit(tool_row(g,i),x,y)) i++;
    if (i==TOOL_ROWS) return;
    size_t at=w->offset+i;
    switch (w->page) {
    case WORD_HOME:
        if (i==0) {
            w->page=WORD_LIST;
            w->offset=0;
            if (kl_words_list(ui->state,&w->list,&w->words)) ui->notice="生词本读取失败";
        } else if (i==1) dictionary_request(ui,"auto",NULL);
        else if (i==2) { w->page=WORD_INSTALLED; w->offset=0; }
        else if (i==3) dictionary_request(ui,"browse",NULL);
        break;
    case WORD_LIST: open_card(ui,at); break;
    case WORD_IMPORT:
    case WORD_INSTALLED:
        if (at>=w->count) break;
        w->current=at;
        if (w->page==WORD_INSTALLED) w->page=WORD_ACTIONS;
        else if (w->dicts[at].enabled) w->page=WORD_REPLACE;
        else dictionary_request(ui,"import",w->dicts[at].id);
        break;
    case WORD_ACTIONS:
        if (i==2) w->page=WORD_UNINSTALL;
        else if (i<2) dictionary_request(ui,i ? "enable" : "prefer",w->dicts[w->current].id);
        break;
    case WORD_UNINSTALL:
    case WORD_REPLACE:
        if (i==1) words_back(ui);
        else if (!i) dictionary_request(ui,w->page==WORD_UNINSTALL ? "remove" : "import",w->dicts[w->current].id);
        break;
    case WORD_DELETE:
        if (i==1) words_back(ui);
        else if (!i) {
            if (kl_word_remove(ui->state,&w->card)) { ui->notice="移除失败"; break; }
            --w->words;
            memmove(w->list+w->index,w->list+w->index+1,(w->words-w->index)*sizeof(*w->list));
            w->page=WORD_LIST;
            w->offset=(w->index && w->index==w->words ? w->index-1 : w->index)/TOOL_ROWS*TOOL_ROWS;
        }
        break;
    default: break;
    }
}
