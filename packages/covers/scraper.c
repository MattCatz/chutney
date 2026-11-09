/* scraper: a cover for each game covers lists without one, found by hash.
 * A ROM in a .zip or .7z is hashed out of it, but for the arcade and DOS,
 * whose RetroAchievements hashes are of the archive.
 * RetroAchievements hash (rcheevos' rc_hash, for the console its platform
 * folder names). A ROM in a .zip or .7z is hashed out of it (7z), but for
 *     "retroachievements": { "apikey": "" } }
 *
 * stdout, a line each, for covers' Scrape covers page:
 *   skipped N             the games with a cover already
 *   total N               the games without one
 *   S PLATFORM/NAME       then one per game, S screenscraper,
 *                         retroachievements, noart (known, without box
 *                         art), none (found nowhere) or error
 *   fail MESSAGE          the run cannot go on
 *
 * --invalidate deletes every game's cover and its baked tile instead, and prints
 *   invalidated N
 *
 * usage: scraper [--invalidate] [ROOT]   (default /mnt/SDCARD/Roms) */
#include "library.h"

#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <lrc_hash.h>
#include <rc_consoles.h>
#include <rc_hash.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROMS       "/mnt/SDCARD/Roms"
#define USER_AGENT "chutney-scraper/1.0"
#define MAX_ROM    (64 << 20)   /* an archive's ROM, read whole into memory */
#define MAX_BODY   (16 << 20)
#define SS_API     "https://api.screenscraper.fr/api2/jeuInfos.php"
#define RA_HOST    "https://retroachievements.org"
#define RA_MEDIA   "https://media.retroachievements.org"
#define RA_NO_ART  "/Images/000002.png"   /* RetroAchievements' placeholder */
#define RETRIES    5

extern char **environ;

enum { FOUND, NONE, NOART, ERROR };   /* NOART: the game is known, its box art is not */

typedef struct {
    char *data;
    size_t len, cap;
} buf_t;

typedef struct {
    const char *path;
    uint8_t *data;   /* the ROM out of an archive; NULL: the file is the ROM */
    size_t size;
} rom_t;

typedef struct {
    char *plat, *name, *stem;
    char *rom;   /* the file it is hashed by, under the platform: name, or a folder's disc; NULL: none */
    bool covered;
} game_t;

static volatile sig_atomic_t stop;
static CURL *curl;
static char refusal[256];   /* why the last site was left out */

static struct {
    bool on;
    char *devid, *devpassword, *softname, *user, *password;
    char *regions[16];
    int nregions;
} ss;

static struct {
    bool on;
    char *apikey;
} ra;

/* Onion's platform folders */
static const struct { const char *dir; uint32_t console; } consoles[] = {
    { "AMIGA", RC_CONSOLE_AMIGA },
    { "ARCADE", RC_CONSOLE_ARCADE }, { "ADVMAME", RC_CONSOLE_ARCADE }, { "CPS1", RC_CONSOLE_ARCADE },
    { "CPS2", RC_CONSOLE_ARCADE }, { "CPS3", RC_CONSOLE_ARCADE }, { "FBA2012", RC_CONSOLE_ARCADE },
    { "FBALPHA", RC_CONSOLE_ARCADE }, { "FBNEO", RC_CONSOLE_ARCADE }, { "MAME2000", RC_CONSOLE_ARCADE },
    { "MAME2003", RC_CONSOLE_ARCADE }, { "MBA", RC_CONSOLE_ARCADE }, { "NEOGEO", RC_CONSOLE_ARCADE },
    { "ARDUBOY", RC_CONSOLE_ARDUBOY },
    { "ATARI", RC_CONSOLE_ATARI_2600 },
    { "ATARIST", RC_CONSOLE_ATARI_ST },
    { "COLECO", RC_CONSOLE_COLECOVISION },
    { "COMMODORE", RC_CONSOLE_COMMODORE_64 },
    { "CPC", RC_CONSOLE_AMSTRAD_PC },
    { "DOS", RC_CONSOLE_MS_DOS },
    { "FAIRCHILD", RC_CONSOLE_FAIRCHILD_CHANNEL_F },
    { "FC", RC_CONSOLE_NINTENDO },
    { "FDS", RC_CONSOLE_FAMICOM_DISK_SYSTEM },
    { "FIFTYTWOHUNDRED", RC_CONSOLE_ATARI_5200 },
    { "GB", RC_CONSOLE_GAMEBOY }, { "SGB", RC_CONSOLE_GAMEBOY },
    { "GBA", RC_CONSOLE_GAMEBOY_ADVANCE },
    { "GBC", RC_CONSOLE_GAMEBOY_COLOR },
    { "GG", RC_CONSOLE_GAME_GEAR },
    { "GW", RC_CONSOLE_GAME_AND_WATCH },
    { "INTELLIVISION", RC_CONSOLE_INTELLIVISION },
    { "JAGUAR", RC_CONSOLE_ATARI_JAGUAR },
    { "LYNX", RC_CONSOLE_ATARI_LYNX },
    { "MD", RC_CONSOLE_MEGA_DRIVE }, { "MDHACKS", RC_CONSOLE_MEGA_DRIVE },
    { "MEGADUCK", RC_CONSOLE_MEGADUCK },
    { "MS", RC_CONSOLE_MASTER_SYSTEM },
    { "MSX", RC_CONSOLE_MSX },
    { "NDS", RC_CONSOLE_NINTENDO_DS },
    { "NEOCD", RC_CONSOLE_NEO_GEO_CD },
    { "NGP", RC_CONSOLE_NEOGEO_POCKET },
    { "ODYSSEY", RC_CONSOLE_MAGNAVOX_ODYSSEY2 }, { "VIDEOPAC", RC_CONSOLE_MAGNAVOX_ODYSSEY2 },
    { "PANASONIC", RC_CONSOLE_3DO },
    { "PCE", RC_CONSOLE_PC_ENGINE }, { "SGFX", RC_CONSOLE_PC_ENGINE },
    { "PCECD", RC_CONSOLE_PC_ENGINE_CD },
    { "PCEIGHTYEIGHT", RC_CONSOLE_PC8800 },
    { "PCFX", RC_CONSOLE_PCFX },
    { "PCNINETYEIGHT", RC_CONSOLE_PC9800 },
    { "POKE", RC_CONSOLE_POKEMON_MINI },
    { "PS", RC_CONSOLE_PLAYSTATION },
    { "SATELLAVIEW", RC_CONSOLE_SUPER_NINTENDO }, { "SUFAMI", RC_CONSOLE_SUPER_NINTENDO },
    { "SEGACD", RC_CONSOLE_SEGA_CD },
    { "SEGASGONE", RC_CONSOLE_SG1000 },
    { "SEVENTYEIGHTHUNDRED", RC_CONSOLE_ATARI_7800 },
    { "SFC", RC_CONSOLE_SUPER_NINTENDO },
    { "SUPERVISION", RC_CONSOLE_SUPERVISION },
    { "THIRTYTWOX", RC_CONSOLE_SEGA_32X },
    { "THOMSON", RC_CONSOLE_THOMSONTO8 },
    { "TIC", RC_CONSOLE_TIC80 },
    { "UZEBOX", RC_CONSOLE_UZEBOX },
    { "VB", RC_CONSOLE_VIRTUAL_BOY },
    { "VECTREX", RC_CONSOLE_VECTREX },
    { "VIC20", RC_CONSOLE_VIC20 },
    { "WS", RC_CONSOLE_WONDERSWAN },
    { "X68000", RC_CONSOLE_X68K },
    { "XONE", RC_CONSOLE_SHARPX1 },
    { "ZXEIGHTYONE", RC_CONSOLE_ZX81 },
    { "ZXS", RC_CONSOLE_ZX_SPECTRUM },
};

static uint32_t console_of(const char *plat)
{
    for (size_t i = 0; i < sizeof consoles / sizeof *consoles; i++)
        if (!strcasecmp(plat, consoles[i].dir)) return consoles[i].console;
    return RC_CONSOLE_UNKNOWN;
}

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void refuse(bool *on, const char *site, const char *why)
{
    *on = false;
    snprintf(refusal, sizeof refusal, "%s: %s", site, why);
    fprintf(stderr, "scraper: %s, left out\n", refusal);
}

static char *slurp(const char *path, size_t max)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *s = malloc(max + 1);
    size_t n = s ? fread(s, 1, max, f) : 0;
    fclose(f);
    if (s) s[n] = 0;
    return s;
}

/* NULL for a missing or empty string */
static char *field(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && *v->valuestring ? strdup(v->valuestring) : NULL;
}

static void load_config(void)
{
    static const char *def_regions[] = { "us", "wor", "eu", "ss", "jp" };
    char *text = slurp(SCRAPER_CONFIG, 1 << 16);
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(root, "screenscraper"),
                *r = cJSON_GetObjectItemCaseSensitive(root, "retroachievements"),
                *regions = cJSON_GetObjectItemCaseSensitive(s, "regions"), *e;
    free(text);
    if (!root) fprintf(stderr, "scraper: %s: missing or not JSON\n", SCRAPER_CONFIG);

    ss.devid = field(s, "devid");
    ss.devpassword = field(s, "devpassword");
    ss.softname = field(s, "softname");
    if (!ss.softname) ss.softname = strdup("chutney");
    ss.user = field(s, "user");
    ss.password = field(s, "password");
    cJSON_ArrayForEach(e, regions)
        if (cJSON_IsString(e) && ss.nregions < 16) ss.regions[ss.nregions++] = strdup(e->valuestring);
    if (!ss.nregions)
        for (size_t i = 0; i < sizeof def_regions / sizeof *def_regions; i++)
            ss.regions[ss.nregions++] = strdup(def_regions[i]);
    ss.on = ss.devid && ss.devpassword;

    ra.apikey = field(r, "apikey");
    ra.on = ra.apikey != NULL;
    cJSON_Delete(root);
}

/* ---- HTTP ---- */

static size_t on_body(char *p, size_t size, size_t n, void *ud)
{
    buf_t *b = ud;
    size_t len = size * n;
    if (b->len + len + 1 > MAX_BODY) return 0;
    if (b->len + len + 1 > b->cap) {
        size_t cap = (b->len + len + 1) * 2;
        char *d = realloc(b->data, cap);
        if (!d) return 0;
        b->data = d;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, len);
    b->len += len;
    b->data[b->len] = 0;
    return len;
}

static int on_progress(void *ud, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)ud, (void)a, (void)b, (void)c, (void)d;
    return stop;
}

/* The response's status, or -1. The URL is logged to its '?': the query
 * carries the credentials. */
static long http(const char *url, const char *post, buf_t *out)
{
    long code = -1;
    CURLcode rc;
    out->len = 0;
    if (out->data) *out->data = 0;
    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CAINFO, CA_BUNDLE);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 90L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
    if (post) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post);
    if ((rc = curl_easy_perform(curl)) != CURLE_OK) {
        if (!stop)
            fprintf(stderr, "scraper: %.*s: %s\n", (int)strcspn(url, "?"), url, curl_easy_strerror(rc));
        return -1;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    return code;
}

static void sleep_unless_stopped(unsigned s)
{
    while (s-- && !stop) sleep(1);
}

static bool is_png(const buf_t *b)
{
    return b->len > 8 && !memcmp(b->data, "\x89PNG\r\n\x1a\n", 8);
}

/* ---- hashing ---- */

static bool archive(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".zip") || !strcasecmp(dot, ".7z"));
}

/* The archive's content through 7z, whole: an archive holds one ROM */
static bool extract(rom_t *rom)
{
    char *argv[] = { SEVENZIP, "e", "-so", "--", (char *)rom->path, NULL };
    posix_spawn_file_actions_t fa;
    size_t cap = 1 << 20, n = 0;
    uint8_t *d = malloc(cap);
    int fd[2], st;
    pid_t pid;
    ssize_t r;
    bool ok;

    if (!d || pipe(fd)) {
        free(d);
        return false;
    }
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, fd[0]);
    posix_spawn_file_actions_addclose(&fa, fd[1]);
    ok = !posix_spawn(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    if (!ok) {
        fprintf(stderr, "scraper: %s: %s\n", SEVENZIP, strerror(errno));
        close(fd[0]);
        free(d);
        return false;
    }
    while (ok && (r = read(fd[0], d + n, cap - n)) != 0) {
        if (r < 0) {
            ok = errno == EINTR;
            continue;
        }
        n += r;
        if (n == cap) {
            uint8_t *bigger = cap < MAX_ROM ? realloc(d, cap * 2) : NULL;
            if (!bigger) {
                fprintf(stderr, "scraper: %s: over %d MB\n", rom->path, MAX_ROM >> 20);
                ok = false;
                break;
            }
            d = bigger;
            cap *= 2;
        }
    }
    close(fd[0]);
    if (!ok) kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (ok && (!WIFEXITED(st) || WEXITSTATUS(st) || !n)) {
        fprintf(stderr, "scraper: %s: 7z could not extract it\n", rom->path);
        ok = false;
    }
    if (!ok) {
        free(d);
        return false;
    }
    rom->data = d;
    rom->size = n;
    return true;
}

static void hex(const unsigned char *d, int n, char *out)
{
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static bool md5_of(const rom_t *rom, char out[33])
{
    unsigned char digest[16], chunk[1 << 16];
    MD5_CTX ctx;
    MD5_Init(&ctx);
    if (rom->data) {
        MD5_Update(&ctx, rom->data, rom->size);
    } else {
        FILE *f = fopen(rom->path, "rb");
        size_t n;
        if (!f) {
            fprintf(stderr, "scraper: %s: %s\n", rom->path, strerror(errno));
            return false;
        }
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0 && !stop) MD5_Update(&ctx, chunk, n);
        bool bad = ferror(f);
        fclose(f);
        if (bad || stop) return false;
    }
    MD5_Final(digest, &ctx);
    hex(digest, 16, out);
    return true;
}

static void on_hash_error(const char *msg)
{
    fprintf(stderr, "scraper: rc_hash: %s\n", msg);
}

/* ---- ScreenScraper, by MD5 ---- */

static int ss_rank(const cJSON *m)
{
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(m, "region");
    for (int i = 0; cJSON_IsString(r) && i < ss.nregions; i++)
        if (!strcmp(r->valuestring, ss.regions[i])) return i;
    return ss.nregions;
}

static int ss_lookup(const char *md5, buf_t *art)
{
    char url[1024], *p[5];
    const char *v[5] = { ss.devid, ss.devpassword, ss.softname, ss.user, ss.password };
    buf_t body = { 0 };
    long code = -1;
    int result = ERROR;

    for (int i = 0; i < 5; i++) p[i] = v[i] ? curl_easy_escape(curl, v[i], 0) : NULL;
    snprintf(url, sizeof url, SS_API "?devid=%s&devpassword=%s&softname=%s&output=json&romtype=rom&md5=%s%s%s%s%s",
             p[0], p[1], p[2], md5, p[3] && p[4] ? "&ssid=" : "", p[3] && p[4] ? p[3] : "",
             p[3] && p[4] ? "&sspassword=" : "", p[3] && p[4] ? p[4] : "");
    for (int i = 0; i < 5; i++) curl_free(p[i]);

    for (int tries = 0; !stop; tries++) {
        code = http(url, NULL, &body);
        bool busy = code == 429 || (body.data && !strncmp(body.data, "The maximum threads", 19));
        if (!busy || tries == RETRIES) break;
        fprintf(stderr, "scraper: ScreenScraper busy, waiting\n");
        sleep_unless_stopped(5 + tries);
    }
    if (code == 404 || (code == 200 && body.data && !strncmp(body.data, "Erreur", 6))) {
        result = NONE;
    } else if (code == 401 || code == 403 || code == 423 || code == 426 || code == 429 || code == 430 || code == 431) {
        char why[160];
        snprintf(why, sizeof why, "HTTP %ld %.*s", code, body.data ? (int)strcspn(body.data, "\r\n") : 0,
                 body.data ? body.data : "");
        refuse(&ss.on, "ScreenScraper", why);
    } else if (code == 200) {
        cJSON *root = cJSON_Parse(body.data);
        const cJSON *medias = cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "response"), "jeu"), "medias");
        const cJSON *m, *best = NULL;
        int best_rank = INT_MAX;
        cJSON_ArrayForEach(m, medias) {
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(m, "type");
            if (!cJSON_IsString(t) || strcmp(t->valuestring, "box-2D")) continue;
            if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(m, "url"))) continue;
            if (ss_rank(m) < best_rank) {
                best = m;
                best_rank = ss_rank(m);
            }
        }
        if (!root) {
            fprintf(stderr, "scraper: ScreenScraper: not JSON\n");
        } else if (!best) {
            result = NOART;
        } else {
            snprintf(url, sizeof url, "%s&maxheight=360&outputformat=png",
                     cJSON_GetObjectItemCaseSensitive(best, "url")->valuestring);
            code = http(url, NULL, art);
            if (code == 200 && is_png(art)) result = FOUND;
            else fprintf(stderr, "scraper: ScreenScraper's box art: HTTP %ld%s\n", code,
                         code == 200 ? ", not a PNG" : "");
        }
        cJSON_Delete(root);
    }
    free(body.data);
    return result;
}

/* ---- RetroAchievements, by its hash ---- */

static long ra_get(const char *url, const char *post, buf_t *body)
{
    long code = -1;
    for (int tries = 0; !stop; tries++) {
        code = http(url, post, body);
        if (code != 429 || tries == RETRIES) break;
        fprintf(stderr, "scraper: RetroAchievements busy, waiting\n");
        sleep_unless_stopped(5 + tries);
    }
    return code;
}

static int ra_lookup(const char *hash, buf_t *art)
{
    char url[512], post[64], *key;
    buf_t body = { 0 };
    cJSON *root = NULL;
    const cJSON *v;
    int result = ERROR, id;
    long code;

    snprintf(post, sizeof post, "r=gameid&m=%s", hash);
    if ((code = ra_get(RA_HOST "/dorequest.php", post, &body)) != 200) {
        fprintf(stderr, "scraper: RetroAchievements gameid: HTTP %ld\n", code);
        goto out;
    }
    root = cJSON_Parse(body.data);
    v = cJSON_GetObjectItemCaseSensitive(root, "GameID");
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "Success")) || !cJSON_IsNumber(v)) {
        fprintf(stderr, "scraper: RetroAchievements gameid: %.200s\n", body.data ? body.data : "");
        goto out;
    }
    if (!(id = v->valueint)) {
        result = NONE;
        goto out;
    }
    cJSON_Delete(root);

    key = curl_easy_escape(curl, ra.apikey, 0);
    snprintf(url, sizeof url, RA_HOST "/API/API_GetGame.php?i=%d&y=%s", id, key);
    curl_free(key);
    code = ra_get(url, NULL, &body);
    if (code == 401 || code == 403) {
        refuse(&ra.on, "RetroAchievements", "the API key was refused");
        root = NULL;
        goto out;
    }
    root = code == 200 ? cJSON_Parse(body.data) : NULL;
    v = cJSON_GetObjectItemCaseSensitive(root, "ImageBoxArt");
    if (!root) {
        fprintf(stderr, "scraper: RetroAchievements game %d: HTTP %ld\n", id, code);
        goto out;
    }
    if (!cJSON_IsString(v) || *v->valuestring != '/' || !strcmp(v->valuestring, RA_NO_ART)) {
        result = NOART;
        goto out;
    }
    snprintf(url, sizeof url, RA_MEDIA "%s", v->valuestring);
    code = http(url, NULL, art);
    if (code == 200 && is_png(art)) result = FOUND;
    else fprintf(stderr, "scraper: RetroAchievements' box art %s: HTTP %ld%s\n", v->valuestring, code,
                 code == 200 ? ", not a PNG" : "");
out:
    cJSON_Delete(root);
    free(body.data);
    return result;
}

/* ---- a game ---- */

static int by_name(const struct dirent **a, const struct dirent **b);

static const char *ext_of(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot ? dot : "";
}

/* A folder's game, under the folder: its .m3u, else its .cue, else its
 * .chd, .pbp or .iso, else its only file; NULL when there is none */
static char *disc_in(const char *dir, const char *folder)
{
    static const char *exts[] = { ".m3u", ".cue", ".chd", ".pbp", ".iso" };
    struct dirent **ents;
    char p[PATH_MAX * 2], *best = NULL, *only = NULL;
    int rank = sizeof exts / sizeof *exts, files = 0, ne;
    snprintf(p, sizeof p, "%s/%s", dir, folder);
    if ((ne = scandir(p, &ents, NULL, by_name)) < 0) return NULL;
    for (int i = 0; i < ne; i++) {
        const char *name = ents[i]->d_name;
        struct stat st;
        snprintf(p, sizeof p, "%s/%s/%s", dir, folder, name);
        if (name[0] != '.' && !stat(p, &st) && S_ISREG(st.st_mode)) {
            files++;
            if (!only) only = strdup(name);
            for (int e = 0; e < rank; e++) {
                if (strcasecmp(ext_of(name), exts[e])) continue;
                free(best);
                best = strdup(name);
                rank = e;
            }
        }
        free(ents[i]);
    }
    free(ents);
    if (!best && files == 1) best = only, only = NULL;
    free(only);
    if (!best) return NULL;
    snprintf(p, sizeof p, "%s/%s", folder, best);
    free(best);
    return strdup(p);
}

/* The first entry of an .m3u (a disc) or the first FILE of a .cue (its
 * first track), beside it; false when there is none */
static bool first_file(const char *path, char *out, size_t size)
{
    char line[PATH_MAX], *name = NULL;
    bool cue = !strcasecmp(ext_of(path), ".cue");
    FILE *f = fopen(path, "r");
    if (!f) return false;
    while (!name && fgets(line, sizeof line, f)) {
        char *p = line + strspn(line, " \t"), *end;
        p[strcspn(p, "\r\n")] = 0;
        if (!cue) {
            if (*p && *p != '#') name = p;
        } else if (!strncasecmp(p, "FILE", 4) && (p[4] == ' ' || p[4] == '\t')) {
            p += 5 + strspn(p + 5, " \t");
            if (*p == '"' && (end = strchr(p + 1, '"'))) {
                *end = 0;
                name = p + 1;
            } else if ((end = strpbrk(p, " \t"))) {
                *end = 0;
                name = p;
            }
        }
    }
    fclose(f);
    if (!name) return false;
    const char *slash = strrchr(path, '/');
    snprintf(out, size, "%.*s%s", slash ? (int)(slash - path + 1) : 0, path, name);
    return true;
}

/* What ScreenScraper's MD5 is of: a disc's first track, through its .m3u
 * and .cue; else the file itself */
static void md5_target(const char *path, char *out, size_t size)
{
    char next[PATH_MAX];
    snprintf(out, size, "%s", path);
    for (int hop = 0; hop < 2; hop++) {
        const char *e = ext_of(out);
        if ((strcasecmp(e, ".m3u") && strcasecmp(e, ".cue")) || !first_file(out, next, sizeof next)) return;
        snprintf(out, size, "%s", next);
    }
}

static void cover_path(const char *root, const game_t *g, char *out, size_t size)
{
    snprintf(out, size, "%s/%s/Imgs/%s.png", root, g->plat, g->stem);
}

static bool save(const char *root, const game_t *g, const buf_t *art)
{
    char dir[PATH_MAX], path[PATH_MAX], part[PATH_MAX + 8];
    FILE *f;
    snprintf(dir, sizeof dir, "%s/%s/Imgs", root, g->plat);
    cover_path(root, g, path, sizeof path);
    snprintf(part, sizeof part, "%s.part", path);
    mkdir(dir, 0755);
    if (!(f = fopen(part, "wb"))) {
        fprintf(stderr, "scraper: %s: %s\n", part, strerror(errno));
        return false;
    }
    bool ok = fwrite(art->data, 1, art->len, f) == art->len;
    ok &= fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok &= fclose(f) == 0;
    if (ok && rename(part, path)) ok = false;
    if (!ok) {
        fprintf(stderr, "scraper: %s: %s\n", path, strerror(errno));
        unlink(part);
    }
    return ok;
}

/* used: the hash of the last lookup, "" when none was made */
static const char *scrape(const char *root, const game_t *g, char used[33])
{
    char path[PATH_MAX], md5[33], hash[33];
    uint32_t console = console_of(g->plat);
    rom_t rom = { .path = path };
    buf_t art = { 0 };
    const char *got = NULL;
    bool err = false, noart = false;

    *used = 0;
    if (!g->rom) {
        fprintf(stderr, "scraper: %s/%s: no disc in the folder\n", g->plat, g->name);
        return "error";
    }
    snprintf(path, sizeof path, "%s/%s/%s", root, g->plat, g->rom);
    if (archive(g->rom) && console != RC_CONSOLE_ARCADE && console != RC_CONSOLE_MS_DOS && !extract(&rom))
        return "error";

    if (ss.on && !stop) {
        char target[PATH_MAX];
        rom_t track = { .path = target };
        md5_target(path, target, sizeof target);
        bool hashed = md5_of(rom.data || !strcmp(target, path) ? &rom : &track, md5);
        if (hashed) memcpy(used, md5, 33);
        int r = hashed ? ss_lookup(md5, &art) : ERROR;
        if (r == FOUND) got = "screenscraper";
        noart |= r == NOART;
        err |= r == ERROR;
    }
    if (!got && ra.on && console != RC_CONSOLE_UNKNOWN && !stop) {
        rc_hash_iterator_t it;
        rc_hash_initialize_iterator(&it, path, rom.data, rom.size);
        bool hashed = rc_hash_generate(hash, console, &it);
        if (hashed) memcpy(used, hash, 33);
        int r = hashed ? ra_lookup(hash, &art) : ERROR;
        rc_hash_destroy_iterator(&it);
        if (r == FOUND) got = "retroachievements";
        noart |= r == NOART;
        err |= r == ERROR;
    }
    if (got && !save(root, g, &art)) {
        got = NULL;
        err = true;
    }
    free(rom.data);
    free(art.data);
    return got ? got : noart ? "noart" : err ? "error" : "none";
}

static int by_name(const struct dirent **a, const struct dirent **b)
{
    return strcasecmp((*a)->d_name, (*b)->d_name);
}

/* The games, in covers' order */
static int library(const char *root, game_t **out)
{
    struct dirent **plats, **ents;
    game_t *list = NULL;
    int n = 0, np = scandir(root, &plats, NULL, by_name);
    if (np < 0) {
        fprintf(stderr, "scraper: %s: %s\n", root, strerror(errno));
        return -1;
    }
    for (int i = 0; i < np; i++) {
        char dir[PATH_MAX], p[PATH_MAX * 2];
        struct stat st;
        const char *plat = plats[i]->d_name;
        snprintf(dir, sizeof dir, "%s/%s", root, plat);
        int ne = plat[0] == '.' || stat(dir, &st) || !S_ISDIR(st.st_mode) ? -1 : scandir(dir, &ents, NULL, by_name);
        for (int j = 0; j < ne; j++) {
            const char *name = ents[j]->d_name;
            snprintf(p, sizeof p, "%s/%s", dir, name);
            if (name[0] != '.' && strcmp(name, "Imgs") && !library_skipped(name) && !stat(p, &st) &&
                (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
                bool folder = S_ISDIR(st.st_mode);
                char *stem = strdup(name), *dot = strrchr(stem, '.');
                if (!folder && dot && dot != stem) *dot = 0;   /* covers' stem: a folder's is its name */
                snprintf(p, sizeof p, "%s/Imgs/%s.png", dir, stem);
                list = realloc(list, (n + 1) * sizeof *list);
                list[n++] = (game_t){ strdup(plat), strdup(name), stem, folder ? disc_in(dir, name) : strdup(name),
                                      !access(p, F_OK) };
            }
            free(ents[j]);
        }
        if (ne >= 0) free(ents);
        free(plats[i]);
    }
    free(plats);
    *out = list;
    return n;
}

static int invalidate(const char *root)
{
    char path[PATH_MAX];
    game_t *games;
    int n = library(root, &games), gone = 0;
    if (n < 0) {
        printf("fail Cannot read %s\n", root);
        return 1;
    }
    for (int i = 0; i < n; i++) {
        if (!games[i].covered) continue;
        char tile[PATH_MAX];
        cover_path(root, &games[i], path, sizeof path);
        if (!unlink(path)) gone++;
        else fprintf(stderr, "scraper: %s: %s\n", path, strerror(errno));
        library_tile_path(path, tile, sizeof tile);
        unlink(tile);
    }
    printf("invalidated %d\n", gone);
    return 0;
}

int main(int argc, char **argv)
{
    bool inval = argc > 1 && !strcmp(argv[1], "--invalidate");
    const char *root = argc > 1 + inval ? argv[1 + inval] : ROMS;
    struct sigaction sa = { .sa_handler = on_signal };
    game_t *games;
    int n, skipped = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGCHLD, SIG_DFL);   /* covers ignores it, and 7z is waited for */

    if (inval) return invalidate(root);
    mkdir(SCRAPER_DIR, 0755);
    int log = open(SCRAPER_LOG, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (log >= 0) {
        dup2(log, 2);
        close(log);
    }
    load_config();
    if (!ss.on && !ra.on) {
        printf("fail No credentials: set them under Credentials\n");
        fprintf(stderr, "Failed: no credentials\n");
        return 2;
    }
    if ((n = library(root, &games)) < 0) {
        printf("fail Cannot read %s\n", root);
        fprintf(stderr, "Failed: cannot read %s\n", root);
        return 1;
    }
    for (int i = 0; i < n; i++) skipped += games[i].covered;
    printf("skipped %d\ntotal %d\n", skipped, n - skipped);
    fprintf(stderr, "%d games to scrape, %d skipped with covers\n", n - skipped, skipped);

    curl_global_init(CURL_GLOBAL_DEFAULT);
    curl = curl_easy_init();
    rc_hash_init_error_message_callback(on_hash_error);

    for (int i = 0; i < n && !stop; i++) {
        if (games[i].covered) continue;
        char used[33];
        const char *s = scrape(root, &games[i], used);
        if (stop) break;
        printf("%s %s/%s\n", s, games[i].plat, games[i].name);
        fprintf(stderr, "%s  %s/%s\n", !strcmp(s, "none") ? "Not found" : !strcmp(s, "noart") ? "No box art"
                : !strcmp(s, "error") ? "Error" : "Found",
                games[i].plat, games[i].name);
        if (*used) fprintf(stderr, "  %s\n", used);
        if (!ss.on && !ra.on) {
            printf("fail %s\n", refusal);
            fprintf(stderr, "Failed: %s\n", refusal);
            break;
        }
    }
    if (stop) fprintf(stderr, "Stopped\n");

    curl_easy_cleanup(curl);
    curl_global_cleanup();
    return 0;
}
