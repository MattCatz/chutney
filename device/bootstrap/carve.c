/* carve: take a partition off the end of a single-partition FAT32 card.
 *
 *   carve check  DEV [GiB]   geometry, where the cut falls, how many tail
 *                            clusters are in use (exit 0 clean, 1 dirty)
 *   carve owners DEV [GiB]   "F|D <tail clusters> <path>" for every file and
 *                            directory with a cluster at or past the cut
 *   carve apply  DEV [GiB]   when the tail is clean: shrink the FAT32 total
 *                            sector count and the MBR entry, add entry 2 as
 *                            type 0x83; print "reboot" (exit 0)
 *
 * Works on a mounted filesystem: the kernel never writes the boot sector or the
 * MBR, and the FAT is only read. The FAT tables keep their old size, which
 * Linux, dosfstools and Windows accept.
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/fs.h>

static int fd;
static uint64_t dev_sectors;
static uint32_t p1_start, p1_len;          /* sectors */
static uint32_t bps, spc, rsv, nfats, fatsz, totsec, rootclus;
static uint32_t nclus;                     /* data clusters */
static uint32_t cut_clus;                  /* first cluster of the tail */
static uint32_t new_totsec;
static uint32_t *fat;                      /* FAT1 */
static uint8_t *buf;                       /* one cluster */

static void die(const char *m) { fprintf(stderr, "carve: %s%s%s\n", m, errno ? ": " : "", errno ? strerror(errno) : ""); exit(2); }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void rd(void *b, uint64_t sector, size_t n) {
    if (pread(fd, b, n, sector * 512) != (ssize_t)n) die("read");
}
static void wr(const void *b, uint64_t sector, size_t n) {
    if (pwrite(fd, b, n, sector * 512) != (ssize_t)n) die("write");
}
static uint32_t fent(uint32_t c) { return fat[c] & 0x0FFFFFFF; }
static uint64_t clus_sector(uint32_t c) { return (uint64_t)p1_start + rsv + (uint64_t)nfats * fatsz + (uint64_t)(c - 2) * spc; }

static void open_dev(const char *path, int rw) {
    errno = 0;
    fd = open(path, rw ? O_RDWR : O_RDONLY);
    if (fd < 0) die(path);
    struct stat st; if (fstat(fd, &st)) die("stat");
    if (S_ISBLK(st.st_mode)) { uint64_t bytes; if (ioctl(fd, BLKGETSIZE64, &bytes)) die("BLKGETSIZE64"); dev_sectors = bytes / 512; }
    else dev_sectors = st.st_size / 512;
}

static void read_layout(double gib) {
    uint8_t mbr[512]; rd(mbr, 0, 512);
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) die("no MBR signature");
    int n = 0;
    for (int i = 0; i < 4; i++) if (mbr[446 + 16 * i + 4]) n++;
    if (n == 0) die("no partitions");
    if (n > 1) die("more than one partition: already carved?");
    uint8_t *e = mbr + 446; int t = e[4];
    if (t != 0x0b && t != 0x0c) { fprintf(stderr, "carve: partition 1 type 0x%02x is not FAT32\n", t); exit(2); }
    p1_start = le32(e + 8); p1_len = le32(e + 12);
    if ((uint64_t)p1_start + p1_len > dev_sectors) die("partition 1 runs past the device");

    uint8_t bs[512]; rd(bs, p1_start, 512);
    if (bs[510] != 0x55 || bs[511] != 0xAA) die("no boot sector signature");
    bps = le16(bs + 11); spc = bs[13]; rsv = le16(bs + 14); nfats = bs[16];
    fatsz = le32(bs + 36); totsec = le32(bs + 32); rootclus = le32(bs + 44);
    if (bps != 512 || !spc || !rsv || !nfats || !fatsz || !totsec || le16(bs + 22) != 0 || le16(bs + 17) != 0) die("not a FAT32 boot sector I understand (512 B sectors expected)");
    if (totsec > p1_len) die("filesystem larger than its partition");
    nclus = (totsec - rsv - nfats * fatsz) / spc;
    if ((uint64_t)fatsz * 512 / 4 < nclus + 2) die("FAT too small for the data region");

    uint64_t want = (uint64_t)(gib * 2097152.0);           /* sectors */
    uint32_t cut = (want + spc - 1) / spc;                  /* clusters */
    if (cut >= nclus / 2) die("cut would take more than half the filesystem");
    cut_clus = 2 + nclus - cut;
    new_totsec = rsv + nfats * fatsz + (nclus - cut) * spc;

    fat = malloc((size_t)fatsz * 512); if (!fat) die("malloc");
    rd(fat, (uint64_t)p1_start + rsv, (size_t)fatsz * 512);
    buf = malloc((size_t)spc * 512); if (!buf) die("malloc");
}

static uint32_t tail_used(void) {
    uint32_t n = 0;
    for (uint32_t c = cut_clus; c < nclus + 2; c++) if (fent(c)) n++;
    return n;
}

static int fats_agree(void) {
    uint32_t *f2 = malloc((size_t)fatsz * 512); if (!f2) die("malloc");
    int ok = 1;
    for (uint32_t i = 1; i < nfats && ok; i++) {
        rd(f2, (uint64_t)p1_start + rsv + (uint64_t)i * fatsz, (size_t)fatsz * 512);
        for (uint32_t c = cut_clus; c < nclus + 2; c++) if ((f2[c] & 0x0FFFFFFF) != fent(c)) { ok = 0; break; }
    }
    free(f2); return ok;
}

static uint32_t chain_tail(uint32_t c) {       /* tail clusters in the chain starting at c */
    uint32_t n = 0, steps = 0;
    while (c >= 2 && c < 0x0FFFFFF8 && c < nclus + 2 && steps++ < nclus) { if (c >= cut_clus) n++; c = fent(c); }
    return n;
}

struct dirent_q { uint32_t clus; char *path; };
static struct dirent_q *q; static size_t qn, qcap;
static void push(uint32_t c, char *p) {
    if (qn == qcap) { qcap = qcap ? qcap * 2 : 256; q = realloc(q, qcap * sizeof *q); if (!q) die("realloc"); }
    q[qn].clus = c; q[qn].path = p; qn++;
}
static void utf16_to_utf8(const uint16_t *s, int n, char *out, size_t cap) {
    size_t o = 0;
    for (int i = 0; i < n && s[i] && s[i] != 0xFFFF; i++) {
        uint32_t u = s[i];
        if (u < 0x80 && o + 1 < cap) out[o++] = u;
        else if (u < 0x800 && o + 2 < cap) { out[o++] = 0xC0 | u >> 6; out[o++] = 0x80 | (u & 0x3F); }
        else if (o + 3 < cap) { out[o++] = 0xE0 | u >> 12; out[o++] = 0x80 | ((u >> 6) & 0x3F); out[o++] = 0x80 | (u & 0x3F); }
    }
    out[o] = 0;
}
static void walk_dir(uint32_t dclus, const char *dpath) {
    uint16_t lfn[260]; int lfn_n = 0; char name[1024];
    uint32_t c = dclus, steps = 0;
    while (c >= 2 && c < 0x0FFFFFF8 && c < nclus + 2 && steps++ < nclus) {
        rd(buf, clus_sector(c), (size_t)spc * 512);
        for (uint32_t off = 0; off < (uint32_t)spc * 512; off += 32) {
            uint8_t *e = buf + off;
            if (e[0] == 0) return;
            if (e[0] == 0xE5) { lfn_n = 0; continue; }
            if (e[11] == 0x0F) {                       /* long name piece */
                int seq = (e[0] & 0x1F) - 1; if (seq < 0 || seq >= 20) { lfn_n = 0; continue; }
                uint16_t *d = lfn + seq * 13;
                for (int i = 0; i < 5; i++) d[i] = le16(e + 1 + 2 * i);
                for (int i = 0; i < 6; i++) d[5 + i] = le16(e + 14 + 2 * i);
                for (int i = 0; i < 2; i++) d[11 + i] = le16(e + 28 + 2 * i);
                if (e[0] & 0x40) { int n = (seq + 1) * 13; lfn[n < 260 ? n : 259] = 0; lfn_n = n; }
                continue;
            }
            if (lfn_n) utf16_to_utf8(lfn, lfn_n, name, sizeof name);
            else {                                     /* 8.3 with the lowercase flags of byte 12 */
                int n = 0, lb = e[12] & 0x08, lx = e[12] & 0x10;
                for (int i = 0; i < 8 && e[i] != ' '; i++) name[n++] = lb && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i];
                if (e[8] != ' ') { name[n++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) name[n++] = lx && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]; }
                if (name[0] == 0x05) name[0] = 0xE5;
                name[n] = 0;
            }
            lfn_n = 0;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            if (e[11] & 0x08) continue;                /* volume label */
            uint32_t start = le16(e + 26) | (uint32_t)le16(e + 20) << 16;
            int isdir = e[11] & 0x10;
            char *path = malloc(strlen(dpath) + strlen(name) + 2); if (!path) die("malloc");
            sprintf(path, "%s/%s", dpath, name);
            uint32_t t = start >= 2 ? chain_tail(start) : 0;
            if (t) printf("%c %u %s\n", isdir ? 'D' : 'F', t, path);
            if (isdir && start >= 2) push(start, path); else free(path);
        }
        c = fent(c);
    }
}
static void owners(void) {
    push(rootclus, strdup(""));
    for (size_t i = 0; i < qn; i++) { walk_dir(q[i].clus, q[i].path); if (i) free(q[i].path); }
}

static void report(void) {
    printf("device_sectors=%llu p1_start=%u p1_len=%u\n", (unsigned long long)dev_sectors, p1_start, p1_len);
    printf("fat32 bps=%u spc=%u rsv=%u nfats=%u fatsz=%u totsec=%u clusters=%u\n", bps, spc, rsv, nfats, fatsz, totsec, nclus);
    printf("cut_cluster=%u new_totsec=%u p2_start=%u p2_len=%u\n", cut_clus, new_totsec, p1_start + new_totsec, p1_len - new_totsec);
    printf("tail_clusters=%u tail_used=%u fats_agree=%d\n", nclus + 2 - cut_clus, tail_used(), fats_agree());
}

static void apply(void) {
    if (tail_used()) die("tail not empty; refusing");
    if (!fats_agree()) die("FAT copies disagree in the tail; refusing");
    uint8_t bs[512], mbr[512];
    rd(bs, p1_start, 512); rd(mbr, 0, 512);
    put32(bs + 32, new_totsec);
    put32(mbr + 446 + 12, new_totsec);
    uint8_t *e2 = mbr + 462;
    memset(e2, 0, 16);
    e2[1] = 0xFE; e2[2] = 0xFF; e2[3] = 0xFF; e2[4] = 0x83; e2[5] = 0xFE; e2[6] = 0xFF; e2[7] = 0xFF;
    put32(e2 + 8, p1_start + new_totsec); put32(e2 + 12, p1_len - new_totsec);
    wr(bs, p1_start, 512); wr(mbr, 0, 512);
    /* backup boot sector and FSInfo: not needed for booting, but fsck.fat
     * reports a mismatch and a wrong free count otherwise */
    uint32_t bk = le16(bs + 50), fsi = le16(bs + 48);
    if (bk && bk < rsv) {
        uint8_t b2[512]; rd(b2, (uint64_t)p1_start + bk, 512);
        if (b2[510] == 0x55 && b2[511] == 0xAA) { put32(b2 + 32, new_totsec); wr(b2, (uint64_t)p1_start + bk, 512); }
    }
    if (fsi && fsi < rsv) {
        uint8_t fi[512]; rd(fi, (uint64_t)p1_start + fsi, 512);
        if (le32(fi) == 0x41615252 && le32(fi + 484) == 0x61417272) {
            uint32_t freec = 0;
            for (uint32_t c = 2; c < cut_clus; c++) if (!fent(c)) freec++;
            put32(fi + 488, freec); put32(fi + 492, 0xFFFFFFFF);
            wr(fi, (uint64_t)p1_start + fsi, 512);
        }
    }
    if (fsync(fd)) die("fsync");
    uint8_t chk[512]; rd(chk, p1_start, 512); if (memcmp(chk, bs, 512)) die("boot sector readback differs");
    rd(chk, 0, 512); if (memcmp(chk, mbr, 512)) die("MBR readback differs");
    printf("applied: p1 %u sectors, p2 type 0x83 at %u len %u\nreboot\n", new_totsec, p1_start + new_totsec, p1_len - new_totsec);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: carve check|owners|apply DEV [GiB=1]\n"); return 2; }
    double gib = argc > 3 ? atof(argv[3]) : 1.0;
    if (gib <= 0) die("bad size");
    int rw = !strcmp(argv[1], "apply");
    open_dev(argv[2], rw);
    read_layout(gib);
    if (!strcmp(argv[1], "check")) { report(); return tail_used() ? 1 : 0; }
    if (!strcmp(argv[1], "owners")) { owners(); return 0; }
    if (rw) { apply(); return 0; }
    die("unknown command");
}
