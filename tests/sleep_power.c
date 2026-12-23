/* Host replay of the power event pipe and fallback without real radio or hardware. */
#include "power.c"
#include <assert.h>

int kl_core_lipc_set_int(const char *property,int value) {
    (void)property; (void)value; abort();
}
int kl_core_lipc_get_string(const char *property,char *out,size_t capacity) {
    (void)property; (void)out; (void)capacity; abort();
}

static void push(int pipe_fd, const char *message) {
    assert(write(pipe_fd,message,strlen(message)) == (ssize_t)strlen(message));
}

static void expire(kl_core_power *p, const char *state, kl_core_power_event want) {
    assert(setenv("MOCK_POWER",state,1)==0);
    p->state_check_ms=0;
    kl_core_power_event event;
    assert(kl_core_power_poll(p,&event)==0 && p->state_child>0);
    for(int i=0;i<250 && p->state_child;++i) {
        nanosleep(&(struct timespec){0,2000000},NULL);
        assert(kl_core_power_poll(p,&event)>=0);
    }
    assert(!p->state_child && event==want);
}

int main(void) {
    int fds[2];
    assert(!pipe(fds) && fcntl(fds[0],F_SETFL,O_NONBLOCK)==0);
    kl_core_power p={.opened=1,.fd=fds[0],.state_fd=-1};
    kl_core_power_event event;
    push(fds[1],"goingToScreenSaver 1\n");
    assert(kl_core_power_poll(&p,&event)==1 && event==KL_CORE_POWER_SLEEP);
    assert(kl_core_power_suspend_timeout(&p)<=5000);
    expire(&p,"screenSaver",KL_CORE_POWER_NONE);
    assert(kl_core_power_suspend_timeout(&p)>28000);
    assert(!kl_core_power_poll(&p,&event) && !p.state_child);
    push(fds[1],"outOfScreenSaver 1\n");
    assert(kl_core_power_poll(&p,&event)==1 && event==KL_CORE_POWER_WAKE);
    assert(!p.sleeping && kl_core_power_suspend_timeout(&p)<=5000);
    /* Both transitions can be recovered without a listener notification. */
    expire(&p,"readyToSuspend",KL_CORE_POWER_SLEEP);
    expire(&p,"unexpected",KL_CORE_POWER_NONE);
    assert(p.sleeping && kl_core_power_suspend_timeout(&p)<=5000);
    expire(&p,"suspended",KL_CORE_POWER_NONE);
    assert(kl_core_power_suspend_timeout(&p)>28000);
    expire(&p,"active",KL_CORE_POWER_WAKE);
    close(fds[0]);close(fds[1]);
    puts("Power event and reconciliation checks passed");
}
