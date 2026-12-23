// Build as the device reader, replacing reader.c with this test entry point.
// Its child process stands in for a release server, through the real worker IPC.
#include "library.c"
#undef NDEBUG
#include <assert.h>

static int respond(void) {
    char request[128] = {0};
    assert(fread(request,1,sizeof(request)-1,stdin)>0);
    int install = strstr(request,"\"install\":\"0.7.1\"") != NULL;
    assert(strstr(request,"\"op\":\"app_update\""));
    if (install) {
        unsigned char value = 63;
        assert(pwrite(3,&value,1,0)==1);
        poll(NULL,0,400);
    }
    printf("{\"ok\":true,\"result\":{\"status\":\"%s\",\"version\":\"0.7.1\","
           "\"current\":\"0.7.0\",\"bytes\":45321710,\"route\":\"mirror\"}}\n",install?"ready":"available");
    return 0;
}

static void finish_update(library *ui, int downloading) {
    int progress = 0;
    for (int i=0; i<500 && ui->pending!=IDLE; ++i) {
        receipt(ui);
        if (ui->tools.upgrade.progress==63) progress=1;
        poll(NULL,0,10);
    }
    assert(ui->pending==IDLE && progress==downloading);
    assert(!strcmp(ui->tools.upgrade.status,downloading?"ready":"available"));
    assert(!strcmp(ui->tools.upgrade.version,"0.7.1"));
    assert(ui->tools.upgrade.bytes==45321710);
}

int main(int argc, char **argv) {
    if (argc==2) return respond();
    static library ui;
    ui.program=argv[0];
    ui.state="/tmp";
    ui.settings_page=APP_SETTINGS;
    ui.dav_field=-1;
    int screens[][2]={{600,800},{758,1024},{1072,1448},{1236,1648},{1264,1680},{1272,1696},{1860,2480},{1986,2648}};
    for (size_t i=0; i<sizeof(screens)/sizeof(screens[0]); ++i) {
        for (int landscape=0;landscape<=1;landscape++) {
            geometry g=layout(&(kl_core_eink){.xres=screens[i][landscape],.yres=screens[i][!landscape]});
            app_geometry panel=arrange_app(g);
            arrange_settings_home(g,&panel);
            for (int j=0;j<=SETTINGS_ROWS;j++) {
                kl_core_ui_box box=panel.rows[j];
                assert(box.h>0 && box.y+box.h<=g.height);
                if (j) assert(panel.rows[j-1].y+panel.rows[j-1].h<box.y);
            }
            kl_core_ui_box action=tool_row(g,5);
            assert(action.h>0 && action.y+action.h<=g.height);
        }
    }
    geometry g=layout(&(kl_core_eink){.xres=758,.yres=1024});
    app_geometry panel=arrange_app(g);
    arrange_settings_home(g,&panel);
    kl_core_ui_box row=panel.rows[6], action=tool_row(g,5);
    int x=action.x+action.w/2,y=action.y+action.h/2;
    assert(tap_app_settings(&ui,NULL,g,row.x+row.w/2,row.y+row.h/2));
    assert(ui.tools.page==APP_UPGRADE && ui.pending==TOOL_JOB);
    finish_update(&ui,0);
    assert(tap(&ui,NULL,NULL,g,x,y));
    finish_update(&ui,1);
    assert(!tap(&ui,NULL,NULL,g,x,y));
    tools_back(&ui);
    assert(!ui.tools.page && ui.settings_page==APP_SETTINGS);
    upgrade_request(&ui,0);
    tools_back(&ui);
    assert(!ui.tools.page && ui.pending==IDLE && !ui.worker.pid);
    puts("Update screen, progress, confirmation, cancel and exit passed");
    return 0;
}
