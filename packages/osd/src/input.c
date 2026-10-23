#include "input.h"

#include <fcntl.h>
#include <linux/input.h>
#include <string.h>
#include <unistd.h>

static int fd = -1, wfd = -1;
static unsigned char state[KEY_MAX + 1];
static struct { int code, value; } ignore[8];
static int ignore_count;

bool input_open(void)
{
    fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    memset(state, 0, sizeof(state));
    return fd >= 0;
}

int input_fd(void) { return fd; }

bool input_next(gs_key *key)
{
    struct input_event ev;
    while (fd >= 0 && read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type != EV_KEY || ev.code > KEY_MAX || ev.value > KEY_REPEAT)
            continue;
        bool skip = false;
        for (int i = 0; i < ignore_count && !skip; i++)
            if (ignore[i].code == ev.code && ignore[i].value == (int)ev.value) {
                memmove(&ignore[i], &ignore[i + 1], (ignore_count - i - 1) * sizeof(ignore[0]));
                ignore_count--;
                skip = true;
            }
        if (skip)
            continue;
        state[ev.code] = ev.value;
        key->code = ev.code;
        key->value = ev.value;
        return true;
    }
    return false;
}

bool input_other_held(int code)
{
    for (int c = 0; c <= KEY_MAX; c++)
        if (c != code && state[c] != KEY_RELEASED)
            return true;
    return false;
}

int input_state(int code)
{
    return code >= 0 && code <= KEY_MAX ? state[code] : KEY_RELEASED;
}

void input_inject(int code, int value)
{
    if (wfd < 0)
        wfd = open("/dev/input/event0", O_WRONLY | O_CLOEXEC);
    if (wfd < 0)
        return;
    if (ignore_count < (int)(sizeof(ignore) / sizeof(ignore[0]))) {
        ignore[ignore_count].code = code;
        ignore[ignore_count].value = value;
        ignore_count++;
    }
    struct input_event ev[2] = {{.type = EV_KEY, .code = code, .value = value}, {.type = EV_SYN, .code = SYN_REPORT}};
    if (write(wfd, ev, sizeof(ev)) != (ssize_t)sizeof(ev))
        ignore_count--;
}

void input_close(void)
{
    if (fd >= 0)
        close(fd);
    if (wfd >= 0)
        close(wfd);
    fd = wfd = -1;
}
