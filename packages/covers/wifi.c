/* wpa_supplicant's control interface, as wpa_cli speaks it: a datagram to
 * its socket from one bound in /tmp, one reply back. SSIDs come escaped
 * (printf_encode: \" \\ \e \n \r \t \xNN) in every listing, so they are
 * matched escaped and set as hex, which needs no quoting. */
#include "wifi.h"

#include <errno.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define CTRL "/var/run/wpa_supplicant/wlan0"

extern char **environ;

static bool request(const char *cmd, char *reply, size_t size)
{
    static unsigned serial;
    struct sockaddr_un local = { .sun_family = AF_UNIX }, remote = { .sun_family = AF_UNIX };
    struct pollfd p;
    bool ok = false;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    snprintf(local.sun_path, sizeof local.sun_path, "/tmp/covers-wpa-%d-%u", (int)getpid(), serial++);
    snprintf(remote.sun_path, sizeof remote.sun_path, CTRL);
    unlink(local.sun_path);
    if (!bind(fd, (struct sockaddr *)&local, sizeof local) && !connect(fd, (struct sockaddr *)&remote, sizeof remote) &&
        send(fd, cmd, strlen(cmd), 0) == (ssize_t)strlen(cmd)) {
        p = (struct pollfd){ .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 1000) == 1) {
            ssize_t n = recv(fd, reply, size - 1, 0);
            if (n > 0) {
                reply[n] = 0;
                ok = true;
            }
        }
    }
    close(fd);
    unlink(local.sun_path);
    return ok;
}

static bool command(const char *cmd)
{
    char reply[64];
    bool ok = request(cmd, reply, sizeof reply) && !strcmp(reply, "OK\n");
    if (!ok) fprintf(stderr, "covers: wpa_supplicant refused %.*s\n", (int)strcspn(cmd, " "), cmd);
    return ok;
}

static int unescape(const char *s, char *out, int max)
{
    int n = 0;
    while (*s && n < max) {
        if (*s != '\\' || !s[1]) {
            out[n++] = *s++;
            continue;
        }
        s++;
        switch (*s) {
        case 'n': out[n++] = '\n'; s++; break;
        case 'r': out[n++] = '\r'; s++; break;
        case 't': out[n++] = '\t'; s++; break;
        case 'e': out[n++] = 033; s++; break;
        case 'x': {
            unsigned v;
            if (sscanf(s + 1, "%2x", &v) == 1) out[n++] = (char)v;
            s += 3;
            break;
        }
        default: out[n++] = *s++; break;
        }
    }
    return n;
}

static bool field(const char *line, int f, char *out, size_t size)
{
    for (; f > 0; f--) {
        line = strpbrk(line, "\t\n");
        if (!line || *line == '\n') return false;
        line++;
    }
    size_t n = strcspn(line, "\t\n");
    if (n >= size) n = size - 1;
    memcpy(out, line, n);
    out[n] = 0;
    return true;
}

/* LIST_NETWORKS: "network id / ssid / bssid / flags", then a line a network.
 * Calls fn on each whose ssid is essid, or on every one when essid is NULL. */
static void each_saved(const char *essid, void (*fn)(int id, const char *flags, void *ctx), void *ctx)
{
    char list[8192], s[136], flags[64], id[16];
    if (!request("LIST_NETWORKS", list, sizeof list) || strncmp(list, "network id", 10)) return;
    for (char *line = strchr(list, '\n'); line && *++line; line = strchr(line, '\n')) {
        if (!field(line, 0, id, sizeof id) || !field(line, 1, s, sizeof s)) continue;
        if (!field(line, 3, flags, sizeof flags)) *flags = 0;
        if (!essid || !strcmp(s, essid)) fn(atoi(id), flags, ctx);
    }
}

void wifi_status(wifi_status_t *st)
{
    char reply[2048];
    memset(st, 0, sizeof *st);
    if (!request("STATUS", reply, sizeof reply)) return;
    for (char *line = reply; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        size_t n = strcspn(line, "\n");
        if (!strncmp(line, "wpa_state=", 10)) snprintf(st->state, sizeof st->state, "%.*s", (int)n - 10, line + 10);
        else if (!strncmp(line, "ssid=", 5)) snprintf(st->essid, sizeof st->essid, "%.*s", (int)n - 5, line + 5);
        else if (!strncmp(line, "ip_address=", 11)) snprintf(st->ip, sizeof st->ip, "%.*s", (int)n - 11, line + 11);
    }
    if (!*st->state) snprintf(st->state, sizeof st->state, "UNKNOWN");
}

void wifi_scan(void)
{
    char reply[64];
    request("SCAN", reply, sizeof reply);   /* FAIL-BUSY: one is running already */
}

static void mark_saved(int id, const char *flags, void *ctx)
{
    (void)id;
    (void)flags;
    *(bool *)ctx = true;
}

static int by_signal(const void *a, const void *b)
{
    return ((const wifi_net_t *)b)->signal - ((const wifi_net_t *)a)->signal;
}

/* SCAN_RESULTS: "bssid / frequency / signal level / flags / ssid", then a
 * line an access point; hidden networks have an empty ssid */
int wifi_networks(wifi_net_t *out, int max)
{
    char list[16384], essid[136], sig[16], flags[256];
    int n = 0;
    if (!request("SCAN_RESULTS", list, sizeof list) || strncmp(list, "bssid", 5)) return 0;
    for (char *line = strchr(list, '\n'); line && *++line; line = strchr(line, '\n')) {
        if (!field(line, 2, sig, sizeof sig) || !field(line, 3, flags, sizeof flags) ||
            !field(line, 4, essid, sizeof essid) || !*essid)
            continue;
        int s = atoi(sig), i;
        for (i = 0; i < n && strcmp(out[i].essid, essid); i++) {}
        if (i < n) {
            if (s > out[i].signal) out[i].signal = s;
            continue;
        }
        if (n == max) continue;
        wifi_net_t *w = &out[n++];
        memset(w, 0, sizeof *w);
        snprintf(w->essid, sizeof w->essid, "%s", essid);
        w->ssid_len = unescape(essid, w->ssid, 32);
        w->signal = s;
        w->supported = !strstr(flags, "WEP") && !strstr(flags, "EAP");
        w->secured = strstr(flags, "PSK") || strstr(flags, "SAE");
    }
    qsort(out, n, sizeof *out, by_signal);
    for (int i = 0; i < n; i++) each_saved(out[i].essid, mark_saved, &out[i].saved);
    return n;
}

static void remove_one(int id, const char *flags, void *ctx)
{
    char cmd[32];
    (void)flags;
    (void)ctx;
    snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", id);
    command(cmd);
}

static void find_id(int id, const char *flags, void *ctx)
{
    (void)flags;
    *(int *)ctx = id;
}

/* SELECT_NETWORK disables every other saved network, and the saved file
 * would keep them so: enable them again, without connecting to them */
static void enable_other(int id, const char *flags, void *ctx)
{
    char cmd[48];
    if (id == *(int *)ctx || !strstr(flags, "[DISABLED]")) return;
    snprintf(cmd, sizeof cmd, "ENABLE_NETWORK %d no-connect", id);
    command(cmd);
}

bool wifi_connect(const wifi_net_t *n, const char *password)
{
    char reply[64], cmd[256];
    int id = -1;
    bool ok;

    if (!password) {
        each_saved(n->essid, find_id, &id);
        if (id < 0) return false;
        snprintf(cmd, sizeof cmd, "SELECT_NETWORK %d", id);
        if (!command(cmd)) return false;
        each_saved(NULL, enable_other, &id);
        return true;
    }

    each_saved(n->essid, remove_one, NULL);   /* the new password replaces the old */
    if (!request("ADD_NETWORK", reply, sizeof reply) || sscanf(reply, "%d", &id) != 1) return false;
    int len = snprintf(cmd, sizeof cmd, "SET_NETWORK %d ssid ", id);
    for (int i = 0; i < n->ssid_len; i++) len += snprintf(cmd + len, sizeof cmd - len, "%02x", (unsigned char)n->ssid[i]);
    ok = command(cmd);
    if (!*password) {
        snprintf(cmd, sizeof cmd, "SET_NETWORK %d key_mgmt NONE", id);
    } else {
        /* 64 hex digits are the key itself, anything else a passphrase */
        bool hex = strlen(password) == 64 && strspn(password, "0123456789abcdefABCDEF") == 64;
        snprintf(cmd, sizeof cmd, hex ? "SET_NETWORK %d psk %s" : "SET_NETWORK %d psk \"%s\"", id, password);
    }
    ok = ok && command(cmd);
    memset(cmd, 0, sizeof cmd);
    snprintf(cmd, sizeof cmd, "SELECT_NETWORK %d", id);
    ok = ok && command(cmd);
    if (!ok) {
        snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", id);
        command(cmd);
        return false;
    }
    each_saved(NULL, enable_other, &id);
    command("SAVE_CONFIG");
    return true;
}

bool wifi_forget(const wifi_net_t *n)
{
    each_saved(n->essid, remove_one, NULL);
    return command("SAVE_CONFIG");
}

static void temp_disabled(int id, const char *flags, void *ctx)
{
    (void)id;
    if (strstr(flags, "[TEMP-DISABLED]")) *(bool *)ctx = true;
}

bool wifi_refused(const char *essid)
{
    bool r = false;
    each_saved(essid, temp_disabled, &r);
    return r;
}

void wifi_renew(void)
{
    char *argv[] = { "s6-svc", "-1", "/run/service/udhcpc", NULL };   /* SIGUSR1: udhcpc renews */
    pid_t pid;
    posix_spawnp(&pid, "s6-svc", NULL, NULL, argv, environ);
}
