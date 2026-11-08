/* The game menu. The cores offered are those in the store whose .info
 * lists the ROM's extension; for a zip or a 7z, that of the file in it named
 * [!], else of its largest, and the archive's own when those leave out the
 * platform's core. */
 * A game that is not RetroArch's gets the menu only for its cover.
 * reads, and picking the launcher's own core removes it. The cores offered
 * archive's own when those leave out the launcher's core, as GLO does.
#define _GNU_SOURCE   /* memmem */
#include "gamemenu.h"
#include "game.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROW_W  460
#define CORE_N 64   /* a core's name, "<x>_libretro" */

extern char **environ;

typedef struct {
    char core[CORE_N];
    char *name;   /* the .info's corename */
    char *exts;   /* its supported_extensions, '|' between */
} core_t;

enum { PAGE_MAIN, PAGE_CORES };
enum { ROW_RESET, ROW_CORE, ROW_COVER };

static lv_obj_t *panel;
static int page = -1;         /* -1: closed */
static int sel;
static int rows[3], nrows;    /* PAGE_MAIN's rows, ROW_* */
static bool ra;               /* RetroArch's game: Reset game and Game core */
static bool has_cover;
static bool confirm;          /* Invalidate cover has had its first A */

static core_t *cores;
static int ncores = -1;       /* -1: not read yet */
static int *offer, noffer;    /* the cores for the ROM, indices into cores */

static char rom[PATH_MAX];
static char def[CORE_N];      /* the launcher's core, "" when it cannot be told */
static char cur[CORE_N];      /* the one the game runs on */
static char ext[16];          /* the extension the offer is for */

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *s;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    s = n >= 0 ? malloc(n + 1) : NULL;
    if (s && fread(s, 1, n, f) != (size_t)n) {
        free(s);
        s = NULL;
    }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

/* key = "value" */
static char *info_value(const char *text, const char *key)
{
    size_t k = strlen(key);
    for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        const char *p = line + strspn(line, " \t"), *q;
        if (strncmp(p, key, k)) continue;
        p += k;
        p += strspn(p, " \t");
        if (*p != '=') continue;
        if (!(p = strchr(p, '"')) || !(q = strchr(p + 1, '"'))) return NULL;
        return strndup(p + 1, q - p - 1);
    }
    return NULL;
}

static int by_corename(const void *a, const void *b)
{
    return strcasecmp(((const core_t *)a)->name, ((const core_t *)b)->name);
}

/* The cores in the store, with their .info */
static void cores_load(void)
{
    DIR *d = opendir(CORE_INFO_DIR);
    struct dirent *e;
    int cap = 0;

    ncores = 0;
    if (!d) {
        fprintf(stderr, "covers: %s: %s\n", CORE_INFO_DIR, strerror(errno));
        return;
    }
    while ((e = readdir(d))) {
        char path[PATH_MAX], *text, *dot = strrchr(e->d_name, '.');
        core_t c;
        if (!dot || strcmp(dot, ".info") || dot - e->d_name >= CORE_N) continue;
        snprintf(c.core, sizeof c.core, "%.*s", (int)(dot - e->d_name), e->d_name);
        snprintf(path, sizeof path, CORES_DIR "/%s.so", c.core);
        if (access(path, F_OK)) continue;
        snprintf(path, sizeof path, CORE_INFO_DIR "/%s", e->d_name);
        if (!(text = slurp(path))) continue;
        c.name = info_value(text, "corename");
        c.exts = info_value(text, "supported_extensions");
        free(text);
        if (!c.name) c.name = strdup(c.core);
        if (!c.exts) c.exts = strdup("");
        if (ncores == cap) {
            cap = cap ? 2 * cap : 64;
            cores = realloc(cores, cap * sizeof *cores);
            offer = realloc(offer, cap * sizeof *offer);
        }
        cores[ncores++] = c;
    }
    closedir(d);
    qsort(cores, ncores, sizeof *cores, by_corename);
}

static int core_find(const char *core)
{
    for (int i = 0; i < ncores; i++)
        if (!strcmp(cores[i].core, core)) return i;
    return -1;
}

static bool takes(const core_t *c, const char *x)
{
    size_t n = strlen(x);
    for (const char *p = c->exts; *p; p += strcspn(p, "|"), p += *p == '|')
        if (strcspn(p, "|") == n && !strncasecmp(p, x, n)) return true;
    return false;
}

/* ---- archives ---- */

static void ext_of(const char *name, size_t n, char *out, size_t size)
{
    const char *dot = NULL;
    for (const char *p = name; p < name + n; p++) {
        if (*p == '.') dot = p;
        else if (*p == '/') dot = NULL;
    }
    *out = 0;
    if (!dot || (size_t)(name + n - dot - 1) >= size) return;
    for (size_t i = 0; dot + 1 + i < name + n; i++) out[i] = tolower((unsigned char)dot[1 + i]), out[i + 1] = 0;
}

static uint32_t le(const unsigned char *p, int n)
{
    uint32_t v = 0;
    while (n--) v = v << 8 | p[n];
    return v;
}

/* The zip's central directory, found by its end record */
static bool zip_inner(const char *path, char *out, size_t size)
{
    FILE *f = fopen(path, "rb");
    unsigned char *tail = NULL, *cd = NULL;
    long len, n;
    uint32_t cd_size, cd_off, best = 0;
    bool found = false, bang = false;

    if (!f || fseek(f, 0, SEEK_END) || (len = ftell(f)) < 22) goto out;
    n = len < 65557 ? len : 65557;
    if (!(tail = malloc(n)) || fseek(f, len - n, SEEK_SET) || fread(tail, 1, n, f) != (size_t)n) goto out;
    for (long i = n - 22; i >= 0; i--) {
        if (memcmp(tail + i, "PK\5\6", 4)) continue;
        cd_size = le(tail + i + 12, 4);
        cd_off = le(tail + i + 16, 4);
        if (cd_size > (4u << 20) || (long)cd_off + (long)cd_size > len) goto out;
        if (!(cd = malloc(cd_size)) || fseek(f, cd_off, SEEK_SET) || fread(cd, 1, cd_size, f) != cd_size) goto out;
        for (uint32_t p = 0; p + 46 <= cd_size && !memcmp(cd + p, "PK\1\2", 4);) {
            uint32_t usize = le(cd + p + 24, 4), nlen = le(cd + p + 28, 2);
            const char *name = (const char *)cd + p + 46;
            if (p + 46 + nlen > cd_size) break;
            if (nlen && name[nlen - 1] != '/' && !bang) {
                bool b = memmem(name, nlen, "[!]", 3) != NULL;
                if (b || !found || usize > best) {
                    ext_of(name, nlen, out, size);
                    best = usize;
                    found = true;
                    bang = b;
                }
            }
            p += 46 + nlen + le(cd + p + 30, 2) + le(cd + p + 32, 2);
        }
        break;
    }
out:
    if (f) fclose(f);
    free(tail);
    free(cd);
    return found && *out;
}

/* 7z l -ba: date, time, attributes, size, [compressed size,] name */
static bool sevenzip_inner(const char *path, char *out, size_t size)
{
    char *argv[] = { SEVENZIP, "l", "-ba", (char *)path, NULL };
    posix_spawn_file_actions_t fa;
    int fd[2];
    pid_t pid;
    FILE *f;
    char line[PATH_MAX + 128];
    unsigned long best = 0;
    bool found = false, bang = false;

    if (pipe(fd)) return false;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, fd[0]);
    if (posix_spawn(&pid, argv[0], &fa, NULL, argv, environ)) pid = -1;
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    if (pid < 0 || !(f = fdopen(fd[0], "r"))) {
        close(fd[0]);
        return false;
    }
    while (fgets(line, sizeof line, f)) {
        char date[16], hms[16], attr[16];
        unsigned long usize;
        size_t n = strcspn(line, "\r\n");
        if (bang || sscanf(line, "%15s %15s %15s %lu", date, hms, attr, &usize) != 4 || attr[0] == 'D') continue;
        bool b = strstr(line, "[!]") != NULL;
        if (b || !found || usize > best) {
            ext_of(line, n, out, size);
            best = usize;
            found = true;
            bang = b;
        }
    }
    fclose(f);
    waitpid(pid, NULL, 0);   /* ECHILD under covers' SIG_IGN, which reaps it */
    return found && *out;
}

/* GLO's choice of extension and cores; none offered when the launcher's
 * core is known and is not among them */
static void offer_cores(void)
{
    char arch[16] = "";
    bool valid = false;

    ext_of(rom, strlen(rom), ext, sizeof ext);
    if (!strcmp(ext, "zip") || !strcmp(ext, "7z")) {
        char inner[sizeof ext];
        snprintf(arch, sizeof arch, "%s", ext);
        if (!strcmp(ext, "zip") ? zip_inner(rom, inner, sizeof inner) : sevenzip_inner(rom, inner, sizeof inner))
            snprintf(ext, sizeof ext, "%s", inner);
    }
    for (;;) {
        noffer = 0;
        valid = !*def;
        for (int i = 0; i < ncores; i++) {
            if (!takes(&cores[i], ext)) continue;
            offer[noffer++] = i;
            valid |= !strcmp(cores[i].core, def);
        }
        if (valid || !*arch || !strcmp(ext, arch)) break;
        snprintf(ext, sizeof ext, "%s", arch);
    }
    if (!valid) noffer = 0;
}

/* ---- drawing ---- */

static void row_style(lv_obj_t *r, bool on)
{
    lv_obj_set_style_bg_color(r, on ? lv_palette_main(LV_PALETTE_BLUE) : lv_color_hex(0x202028), 0);
}

static lv_obj_t *row_create(const char *name)
{
    lv_obj_t *r = lv_obj_create(panel), *l;
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, ROW_W, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x202028), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_pad_ver(r, 6, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(r, false);
    for (int i = 0; i < 2; i++) {
        l = lv_label_create(r);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, i ? lv_color_hex(0xb0b0b8) : lv_color_white(), 0);
        lv_label_set_text(l, i ? "" : name);
    }
    return r;
}

static const char *core_label(const char *core)
{
    int i = core_find(core);
    return i >= 0 ? cores[i].name : *core ? core : "Unknown";
}

/* The heading row, then PAGE_MAIN's rows or the offer */
static void refresh(void)
{
    for (int i = 0; i < (page == PAGE_MAIN ? nrows : noffer); i++) {
        lv_obj_t *r = lv_obj_get_child(panel, i + 1);
        row_style(r, i == sel);
        if (page == PAGE_MAIN && rows[i] == ROW_COVER)
            lv_label_set_text(lv_obj_get_child(r, 1), confirm ? "Press A again" : "");
    }
    lv_obj_scroll_to_view(lv_obj_get_child(panel, sel + 1), LV_ANIM_OFF);
}

static void show_page(int p, const char *heading)
{
    char s[128];
    lv_obj_t *h;

    page = p;
    sel = 0;
    lv_obj_clean(panel);
    lv_obj_scroll_to_y(panel, 0, LV_ANIM_OFF);
    h = lv_label_create(panel);
    lv_obj_set_width(h, ROW_W);
    lv_label_set_long_mode(h, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(h, lv_color_hex(0xb0b0b8), 0);
    lv_obj_set_style_pad_hor(h, 12, 0);
    lv_obj_set_style_pad_ver(h, 6, 0);
    lv_label_set_text(h, heading);

    if (p == PAGE_MAIN) {
        for (int i = 0; i < nrows; i++) {
            if (rows[i] == ROW_RESET) {
                row_create("Reset game");
                continue;
            }
            if (rows[i] == ROW_COVER) {
                row_create("Invalidate cover");
                continue;
            }
            if (!noffer) snprintf(s, sizeof s, "None for .%s", ext);
            else snprintf(s, sizeof s, "%s%s  " LV_SYMBOL_RIGHT, core_label(cur), strcmp(cur, def) ? "" : " (Default)");
            lv_label_set_text(lv_obj_get_child(row_create("Game core"), 1), s);
        }
    } else {
        for (int i = 0; i < noffer; i++) {
            const core_t *c = &cores[offer[i]];
            lv_obj_t *r = row_create(c->name);
            if (!strcmp(c->core, def)) lv_label_set_text(lv_obj_get_child(r, 1), "Default");
            if (!strcmp(c->core, cur)) {
                snprintf(s, sizeof s, LV_SYMBOL_OK " %s", c->name);
                lv_label_set_text(lv_obj_get_child(r, 0), s);
                sel = i;
            }
        }
    }
    refresh();
}

static char heading[256];

static void show_main(int at)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, CORES_DIR "/%s.so", cur);
    nrows = 0;
    if (ra && *cur && !access(path, F_OK)) rows[nrows++] = ROW_RESET;
    if (ra) rows[nrows++] = ROW_CORE;
    if (has_cover) rows[nrows++] = ROW_COVER;
    confirm = false;
    show_page(PAGE_MAIN, heading);
    for (int i = 0; i < nrows; i++)
        if (rows[i] == at) sel = i;
    refresh();
}

static void close_panel(void)
{
    page = -1;
    lv_obj_clean(panel);
    lv_obj_set_hidden(panel, true);
}

/* ---- the interface ---- */

void gamemenu_create(lv_obj_t *scr)
{
    panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x202028), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, lv_color_white(), 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_set_style_pad_row(panel, 2, 0);
    lv_obj_set_size(panel, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_max_height(panel, lv_display_get_vertical_resolution(lv_display_get_default()) - 24, 0);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_OFF);
    lv_obj_center(panel);
    lv_obj_set_hidden(panel, true);
}

bool gamemenu_open(const char *title, const char *path, const char *launch, bool cover)
{
    ra = launch && game_rom(path, rom, sizeof rom) && game_default_core(launch, def, sizeof def);
    has_cover = cover;
    if (!ra && !has_cover) return false;
    snprintf(heading, sizeof heading, "%s", title);
    if (ra) {
        if (ncores < 0) cores_load();
        game_core(rom, cur, sizeof cur);
        if (!*cur) snprintf(cur, sizeof cur, "%s", def);
        offer_cores();
    }
    show_main(ra ? ROW_RESET : ROW_COVER);
    lv_obj_move_to_index(panel, -1);
    lv_obj_set_hidden(panel, false);
    return true;
}

bool gamemenu_shown(void)
{
    return page >= 0;
}

int gamemenu_key(uint32_t k, bool fresh)
{
    int n = page == PAGE_MAIN ? nrows : noffer;
    switch (k) {
    case LV_KEY_UP:
    case LV_KEY_DOWN:
        if (n) sel = (sel + (k == LV_KEY_UP ? n - 1 : 1)) % n;
        confirm = false;
        refresh();
        return GAMEMENU_NONE;
    case 'a':
        if (!fresh) return GAMEMENU_NONE;
        if (page == PAGE_CORES) {
            const char *c = cores[offer[sel]].core;
            if (game_set_core(rom, strcmp(c, def) ? c : NULL)) snprintf(cur, sizeof cur, "%s", c);
            show_main(ROW_CORE);
        } else if (rows[sel] == ROW_RESET) {
            close_panel();
            return GAMEMENU_RESET;
        } else if (rows[sel] == ROW_COVER) {
            if (confirm) {
                close_panel();
                return GAMEMENU_INVALIDATE;
            }
            confirm = true;
            refresh();
        } else if (noffer) {
            char h[64];
            snprintf(h, sizeof h, "Game core (.%s)", ext);
            show_page(PAGE_CORES, h);
        }
        return GAMEMENU_NONE;
    case 'b':
        if (!fresh) return GAMEMENU_NONE;
        if (page == PAGE_CORES) show_main(ROW_CORE);
        else close_panel();
        return GAMEMENU_NONE;
    case 'x':
        if (fresh) close_panel();
        return GAMEMENU_NONE;
    default:
        return GAMEMENU_NONE;
    }
}
