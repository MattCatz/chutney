/* nsrun NIXROOT CMD...: run CMD in a mount namespace where /nix exists.
 *
 * As root only a mount namespace is made (all capabilities kept: Onion does
 * its own bind mounts). Exit 125 on any setup failure so callers can tell it
 * apart from CMD's own status. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>

static void die(const char *m) { perror(m); exit(125); }
static void wr(const char *p, const char *s) {
    int fd = open(p, O_WRONLY); if (fd < 0) die(p);
    if (write(fd, s, strlen(s)) < 0) die(p);
    close(fd);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: nsrun NIXROOT CMD [ARGS...]\n"); return 2; }
    const char *nixroot = argv[1];
    if (getenv("DROP")) { if (setgid(1000) || setuid(1000)) die("setuid"); prctl(PR_SET_DUMPABLE, 1); }
    uid_t u = getuid(); gid_t g = getgid();

    if (u == 0) {
        if (unshare(CLONE_NEWNS)) die("unshare(NEWNS)");
    } else {
        char m[64];
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS)) die("unshare(NEWUSER|NEWNS)");
        wr("/proc/self/setgroups", "deny");
        snprintf(m, sizeof m, "0 %d 1", u); wr("/proc/self/uid_map", m);
        snprintf(m, sizeof m, "0 %d 1", g); wr("/proc/self/gid_map", m);
    }
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) die("make / private");

    const char *root = "/tmp/.nsroot";          /* one shared, always-empty mountpoint */
    if (mkdir(root, 0755) && errno != EEXIST) die(root);
    if (mount("tmpfs", root, "tmpfs", 0, "size=1m,mode=755")) die("tmpfs root");
    if (chdir(root)) die("chdir root");

    DIR *d = opendir("/"); if (!d) die("opendir /");
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *n = e->d_name;
        if (!strcmp(n, ".") || !strcmp(n, "..") || !strcmp(n, "nix")) continue;
        char src[300]; snprintf(src, sizeof src, "/%s", n);
        struct stat st; if (lstat(src, &st)) continue;
        if (S_ISLNK(st.st_mode)) {
            char tgt[300]; ssize_t k = readlink(src, tgt, sizeof tgt - 1); if (k < 0) continue;
            tgt[k] = 0; if (symlink(tgt, n)) die(n);
        } else if (S_ISDIR(st.st_mode)) {
            if (mkdir(n, 0755)) die(n);
            if (mount(src, n, NULL, MS_BIND | MS_REC, NULL)) die(src);
        }
    }
    closedir(d);

    if (mkdir("nix", 0755)) die("mkdir nix");
    if (mount(nixroot, "nix", NULL, MS_BIND, NULL)) die(nixroot);
    if (chroot(root) || chdir("/")) die("chroot");
    execvp(argv[2], argv + 2);
    die(argv[2]);
}
