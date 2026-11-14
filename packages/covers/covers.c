/* covers: a Covers view game launcher on LVGL (lv_chutney_drm).
 *
 * Every row is a loop of the same length, L, longer than the screen is
 * wide, and there are more rows than the screen is tall, so the layout wraps
 * both ways and nothing shows twice on screen. Title tiles draw text, which
 * only LVGL's thread may do, so they are baked there as they first come on
 * screen. Menu is osd's: its actions end covers with SIGTERM.
 *
 * usage: covers [ROOT]   (default /mnt/SDCARD/Roms)
 *        covers --run NAME, covers --ended NAME CODE SIGNAL   (game.c) */
#include <lvgl/lvgl.h>
#include <cjson/cJSON.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <math.h>
#include <png.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "game.h"
#include "gamemenu.h"
#include "kb.h"
#include "library.h"
#include "plat.h"
#include "settings.h"

#define INPUT_DEV  "/dev/input/keys"
#define MAX_TOK    12
#define FAV_DIR    "/mnt/SDCARD/Covers"
#define FAV_PATH   FAV_DIR "/favourites"
#define STATE_PATH FAV_DIR "/state"
#define RECENT     "/mnt/SDCARD/Roms/recentlist.json"
#define MAX_RECENT 100
#define ZOOM       1.25f   /* the focused cover's scale */
#define FRAME_W    3
#define FRAME_GAP  2       /* between the zoomed cover and the frame */
#define MOVE_MS    140
#define FLY_MS     450
#define STAGGER_MS 55      /* per row's height out from the focus */
#define POOL       160     /* tile objects: more than the screen ever shows */
#define SCREEN_BG  0x0c0c10
#define WAITING_BG 0x1c1c24   /* a cover not decoded yet */
#define WAIT_PX    4          /* its tile's side, stretched to the cover's size */

typedef struct {
    char *title;
    char *path;
    char *cover;           /* NULL: none on the card */
    char *stem;            /* the file name less its extension */
    int platform;
    bool fav;
    bool dirty;            /* its cover may have changed on the card */
    char *tok[MAX_TOK];    /* the title's words, lower case, stopwords out */
    int ntok;
    lv_draw_buf_t *tile;   /* NULL until baked */
    int32_t w;
    int state;             /* BAKE_*, under bake_mu */
} game_t;

enum { BAKE_TODO, BAKE_TAKEN, BAKE_DONE };

typedef struct {
    int game;
    int32_t x;             /* the left edge along the row's loop, [0, L) */
} item_t;

typedef struct {
    item_t *it;            /* in order along the loop */
    int n;
} row_t;

typedef struct {
    lv_obj_t *obj;
    bool shown, used;      /* used: bound to an item on screen by this place_all() */
    int r, i, k;           /* the item: row (counted across laps), index in it, lap along it */
    int game;              /* -1: none yet */
    const lv_draw_buf_t *src;   /* the game's tile, or waiting */
    int scale;
    int32_t sx, sy;        /* its centre on screen, the flight aside */
    int32_t ox, oy;        /* a relayout's flight offset, in pixels */
    int32_t fx, fy;        /* the offset the flight starts from */
} tile_t;

static volatile sig_atomic_t quit;
static int ev_fd = -1;
static unsigned presses;       /* physical presses, to tell them from LVGL's repeats */

static game_t *games;
static int ngames;
static const char *lib_root;
static char **platforms;
static int nplatforms;

static int32_t W, H, tile_h, pitch, gap, maxw;   /* pitch: a row and the gap under it */
static row_t *rows;            /* R rows, each a loop of L pixels */
static int R;
static int32_t L;
static tile_t pool[POOL];
static lv_obj_t *plane;        /* the tiles and the frame, under the menus: raising one stays in here */
static lv_obj_t *frame;
static lv_obj_t *canvas;       /* title tiles draw on it */
static lv_draw_buf_t *waiting;

#define SEARCH_MAX 64

static bool *filter_on;        /* the platforms shown; none checked is all */
static bool filter_fav;
static char filter_text[SEARCH_MAX];   /* what a title must contain; empty is any */
static lv_obj_t *menu;         /* the filter list: Search, Favourites, All, then each platform */
static int menu_sel = -1;      /* its highlighted row while it is open, else -1 */
static bool *menu_on;          /* the list's choices, applied when it closes */
static bool menu_fav;
static char menu_text[SEARCH_MAX];

enum { MENU_SEARCH, MENU_FAV, MENU_ALL, MENU_PLAT };   /* its rows; platform p is MENU_PLAT + p */

static int32_t cam_x, cam_y;   /* plane pixels: row r is centred on y = r * pitch, lap k starts at x = k * L */
static int32_t from_x, from_y;
static int fr, fi, fk;         /* the focus, as a tile's r, i, k: the camera rests on it or heads for it */

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int mod(int a, int m)
{
    int r = a % m;
    return r < 0 ? r + m : r;
}

static int floor_div(int a, int b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

static void shuffle_ints(int *a, int n)
{
    for (int i = n - 1; i > 0; i--) {
        int j = rand() % (i + 1), t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
}

/* ---- the library ---- */

static char *clean_title(const char *stem)
{
    char *out = malloc(strlen(stem) + 1), *o = out;
    int depth = 0;
    for (const char *p = stem; *p; p++) {
        if (*p == '(' || *p == '[') depth++;
        else if ((*p == ')' || *p == ']') && depth) depth--;
        else if (!depth && !(*p == ' ' && (o == out || o[-1] == ' '))) *o++ = *p;
    }
    while (o > out && o[-1] == ' ') o--;
    *o = 0;
    return out;
}

static const char *stopwords[] = { "the", "of", "and", "a", "an", "to", "in", "version" };

static void tokenize(game_t *g)
{
    char word[64];
    size_t n = 0;
    for (const char *p = g->title;; p++) {
        if (*p == '\'') continue;   /* "Sorcerer's" is "sorcerers" */
        if (*p && isalnum((unsigned char)*p)) {
            if (n < sizeof word - 1) word[n++] = (char)tolower((unsigned char)*p);
            continue;
        }
        if (n) {
            word[n] = 0;
            bool stop = false;
            for (size_t i = 0; i < sizeof stopwords / sizeof *stopwords; i++)
                if (!strcmp(word, stopwords[i])) stop = true;
            if (!stop && g->ntok < MAX_TOK) g->tok[g->ntok++] = strdup(word);
            n = 0;
        }
        if (!*p) break;
    }
}

static void add_game(const char *root, const char *plat, int pi, const char *name, bool is_dir)
{
    char stem[NAME_MAX + 1], path[PATH_MAX];
    snprintf(stem, sizeof stem, "%s", name);
    if (!is_dir) {
        char *dot = strrchr(stem, '.');
        if (dot && dot != stem) *dot = 0;
    }

    games = realloc(games, (ngames + 1) * sizeof *games);
    game_t *g = &games[ngames++];
    memset(g, 0, sizeof *g);
    snprintf(path, sizeof path, "%s/%s/%s", root, plat, name);
    g->path = strdup(path);
    snprintf(path, sizeof path, "%s/%s/Imgs/%s.png", root, plat, stem);
    if (access(path, R_OK) == 0) g->cover = strdup(path);
    g->stem = strdup(stem);
    g->title = clean_title(stem);
    g->platform = pi;
    tokenize(g);
}

static int by_name(const struct dirent **a, const struct dirent **b)
{
    return strcasecmp((*a)->d_name, (*b)->d_name);
}

static void scan(const char *root)
{
    struct dirent **plats;
    int np = scandir(root, &plats, NULL, by_name);
    if (np < 0) {
        fprintf(stderr, "covers: %s: %s\n", root, strerror(errno));
        return;
    }
    for (int i = 0; i < np; i++) {
        char dir[PATH_MAX];
        struct stat st;
        const char *plat = plats[i]->d_name;
        snprintf(dir, sizeof dir, "%s/%s", root, plat);
        if (plat[0] == '.' || !strcasecmp(plat, PORTS_DIR) || stat(dir, &st) || !S_ISDIR(st.st_mode)) {
            free(plats[i]);
            continue;
        }

        struct dirent **ents;
        int ne = scandir(dir, &ents, NULL, by_name);
        int before = ngames;
        for (int j = 0; j < ne; j++) {
            const char *name = ents[j]->d_name;
            char p[PATH_MAX];
            snprintf(p, sizeof p, "%s/%s", dir, name);
            if (name[0] != '.' && strcmp(name, "Imgs") && !library_skipped(name) && !stat(p, &st))
                add_game(root, plat, nplatforms, name, S_ISDIR(st.st_mode));
            free(ents[j]);
        }
        if (ne >= 0) free(ents);
        if (ngames > before) {
            platforms = realloc(platforms, (nplatforms + 1) * sizeof *platforms);
            platforms[nplatforms++] = strdup(plat);
        }
        free(plats[i]);
    }
    free(plats);
    int nports;
    const plat_port_t *ports = plat_ports(&nports);
    for (int i = 0; i < nports; i++) add_game(root, PORTS_DIR, nplatforms, ports[i].name, true);
    if (nports) {
        platforms = realloc(platforms, (nplatforms + 1) * sizeof *platforms);
        platforms[nplatforms++] = strdup(PORTS_DIR);
    }
}

static void fav_save(void)
{
    FILE *f;
    mkdir(FAV_DIR, 0755);
    if (!(f = fopen(FAV_PATH ".new", "w"))) {
        fprintf(stderr, "covers: %s: %s\n", FAV_PATH ".new", strerror(errno));
        return;
    }
    for (int g = 0; g < ngames; g++)
        if (games[g].fav) fprintf(f, "%s\n", games[g].path);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(FAV_PATH ".new", FAV_PATH))
        fprintf(stderr, "covers: %s: %s\n", FAV_PATH, strerror(errno));
}

/* Onion's list, a JSON object a line: its "rompath"s name a platform folder
 * and a file whose extension may be stale (.zip for a .gba) */
static void fav_import(const char *root)
{
    char path[PATH_MAX], line[4096];
    FILE *f;
    snprintf(path, sizeof path, "%s/favourite.json", root);
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
        char *p = strstr(line, "\"rompath\":\""), *end, *file, *dir, *dot;
        if (!p) continue;
        p += strlen("\"rompath\":\"");
        if (!(end = strchr(p, '"'))) continue;
        *end = 0;
        if (!(file = strrchr(p, '/'))) continue;
        *file++ = 0;
        dir = strrchr(p, '/');
        dir = dir ? dir + 1 : p;
        if ((dot = strrchr(file, '.'))) *dot = 0;
        for (int g = 0; g < ngames; g++)
            if (!strcmp(games[g].stem, file) && !strcmp(platforms[games[g].platform], dir))
                games[g].fav = true;
    }
    fclose(f);
}

static void fav_load(const char *root)
{
    char line[PATH_MAX + 2];
    FILE *f = fopen(FAV_PATH, "r");
    if (!f) {
        fav_import(root);
        fav_save();
        return;
    }
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        for (int g = 0; g < ngames; g++)
            if (!strcmp(games[g].path, line)) games[g].fav = true;
    }
    fclose(f);
}

/* ---- where it was left: the focused game and the filter ---- */

static void state_save(int focus)
{
    FILE *f;
    mkdir(FAV_DIR, 0755);
    if (!(f = fopen(STATE_PATH ".new", "w"))) {
        fprintf(stderr, "covers: %s: %s\n", STATE_PATH ".new", strerror(errno));
        return;
    }
    fprintf(f, "focus %s\nfavourites %d\nsearch %s\n", focus >= 0 ? games[focus].path : "", filter_fav,
            filter_text);
    for (int p = 0; p < nplatforms; p++)
        if (filter_on[p]) fprintf(f, "platform %s\n", platforms[p]);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(STATE_PATH ".new", STATE_PATH))
        fprintf(stderr, "covers: %s: %s\n", STATE_PATH, strerror(errno));
}

/* The focus set to a game, the filter kept: a game's finish sets it, since
 * osd's switcher starts games that never pass through covers */
static void state_focus(const char *path)
{
    char line[PATH_MAX + 16];
    FILE *in = fopen(STATE_PATH, "r"), *out;
    mkdir(FAV_DIR, 0755);
    if (!(out = fopen(STATE_PATH ".new", "w"))) {
        fprintf(stderr, "covers: %s: %s\n", STATE_PATH ".new", strerror(errno));
        if (in) fclose(in);
        return;
    }
    fprintf(out, "focus %s\n", path);
    while (in && fgets(line, sizeof line, in))
        if (strncmp(line, "focus ", 6)) fputs(line, out);
    if (in) fclose(in);
    fflush(out);
    fsync(fileno(out));
    fclose(out);
    if (rename(STATE_PATH ".new", STATE_PATH))
        fprintf(stderr, "covers: %s: %s\n", STATE_PATH, strerror(errno));
}

/* Sets the filter; returns the focused game, or -1 when it is gone */
static int state_load(void)
{
    char line[PATH_MAX + 16];
    int focus = -1;
    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "focus ", 6)) {
            for (int g = 0; g < ngames; g++)
                if (!strcmp(games[g].path, line + 6)) focus = g;
        } else if (!strncmp(line, "platform ", 9)) {
            for (int p = 0; p < nplatforms; p++)
                if (!strcmp(platforms[p], line + 9)) filter_on[p] = true;
        } else if (!strncmp(line, "favourites ", 11)) {
            filter_fav = atoi(line + 11) != 0;
        } else if (!strncmp(line, "search ", 7)) {
            snprintf(filter_text, sizeof filter_text, "%.*s", SEARCH_MAX - 1, line + 7);
        }
    }
    fclose(f);
    return focus;
}

static bool has_tok(const game_t *g, const char *w)
{
    for (int i = 0; i < g->ntok; i++)
        if (!strcmp(g->tok[i], w)) return true;
    return false;
}

/* Shared leading words weigh most: they are the series ("harry potter",
 * "legend zelda"); other shared words and the platform break ties. */
static int similarity(const game_t *a, const game_t *b)
{
    int lead = 0, shared = 0;
    while (lead < a->ntok && lead < b->ntok && lead < 3 && !strcmp(a->tok[lead], b->tok[lead])) lead++;
    for (int i = lead; i < a->ntok; i++)
        if (has_tok(b, a->tok[i])) shared++;
    return 4 * lead + shared + (a->platform == b->platform);
}

/* ---- tiles ---- */

static lv_color_t platform_color(int pi)
{
    static const lv_palette_t pal[] = {
        LV_PALETTE_INDIGO, LV_PALETTE_TEAL, LV_PALETTE_DEEP_ORANGE, LV_PALETTE_PURPLE,
        LV_PALETTE_GREEN, LV_PALETTE_RED, LV_PALETTE_BLUE, LV_PALETTE_AMBER,
    };
    return lv_palette_main(pal[pi % (int)(sizeof pal / sizeof *pal)]);
}

static void fill(uint32_t *px, int w, int h, int stride, lv_color_t c)
{
    uint32_t v = 0xff000000u | (uint32_t)c.red << 16 | (uint32_t)c.green << 8 | c.blue;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) px[y * stride + x] = v;
}

static void fill_buf(lv_draw_buf_t *buf, lv_color_t c)
{
    fill((uint32_t *)buf->data, buf->header.w, buf->header.h, buf->header.stride / 4, c);
}

/* px (BGRA, sw x sh) fitted into dst (tw x th, stride in pixels),
 * box-filtered, over bg. LVGL's own scaling is bilinear, which aliases at
 * the 0.4x a 250 px cover needs. */
static void blit_box(uint32_t *dst, int tw, int th, int dstride, const uint8_t *px, int sw, int sh, int stride,
                     lv_color_t bg)
{
    int dw, dh;
    if (sw * th >= sh * tw) { dw = tw; dh = sh * tw / sw; }
    else { dh = th; dw = sw * th / sh; }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int ox = (tw - dw) / 2, oy = (th - dh) / 2;

    for (int y = 0; y < dh; y++) {
        int y0 = y * sh / dh, y1 = (y + 1) * sh / dh;
        if (y1 <= y0) y1 = y0 + 1;
        uint32_t *out = dst + (oy + y) * dstride + ox;
        for (int x = 0; x < dw; x++) {
            int x0 = x * sw / dw, x1 = (x + 1) * sw / dw;
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t sb = 0, sg = 0, sr = 0, sa = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t *p = px + yy * stride + x0 * 4;   /* B G R A */
                for (int xx = x0; xx < x1; xx++, p += 4, n++) {
                    sb += p[0] * p[3];
                    sg += p[1] * p[3];
                    sr += p[2] * p[3];
                    sa += p[3];
                }
            }
            uint32_t rest = 255 * n - sa, div = 255 * n;
            uint32_t b = (sb + bg.blue * rest) / div;
            uint32_t g = (sg + bg.green * rest) / div;
            uint32_t r = (sr + bg.red * rest) / div;
            out[x] = 0xff000000u | r << 16 | g << 8 | b;
        }
    }
}

/* A PNG's size from its IHDR, the first chunk: 8 bytes of signature, the
 * chunk's length and type, then width and height, big-endian */
static bool png_size(const char *path, uint32_t *w, uint32_t *h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    uint8_t b[24];
    FILE *f = fopen(path, "rb");
    bool ok = f && fread(b, 1, sizeof b, f) == sizeof b && !memcmp(b, sig, 8) && !memcmp(b + 12, "IHDR", 4);
    if (f) fclose(f);
    if (!ok) return false;
    *w = (uint32_t)b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19];
    *h = (uint32_t)b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23];
    return *w && *h;
}

/* The tile's width: tile_h high and as wide as the cover's shape, within
 * half to twice the height; square when there is no cover */
static void measure(game_t *g)
{
    uint32_t pw, ph;
    g->w = tile_h;
    if (g->cover && png_size(g->cover, &pw, &ph)) {
        g->w = (int32_t)lround((double)tile_h * pw / ph);
        if (g->w < tile_h / 2) g->w = tile_h / 2;
        if (g->w > 2 * tile_h) g->w = 2 * tile_h;
    } else if (g->cover) {
        free(g->cover);
        g->cover = NULL;
    }
}

/* A cover's baked tile, beside it (library_tile_path): this header, then
 * w x h XRGB8888 pixels. It stands for the cover while the tile's size and
 * the PNG's size and mtime match; anything else bakes it again. */
typedef struct {
    char magic[4];
    uint32_t w, h;
    int64_t png_size, png_mtime;
} tile_hdr_t;

#define TILE_MAGIC "CVT1"

static uint32_t *tile_load(const game_t *g, const struct stat *st)
{
    char path[PATH_MAX];
    tile_hdr_t h;
    size_t n = (size_t)g->w * tile_h * 4;
    uint32_t *px = NULL;
    FILE *f;
    library_tile_path(g->cover, path, sizeof path);
    if (!(f = fopen(path, "rb"))) return NULL;
    if (fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, TILE_MAGIC, 4) && h.w == (uint32_t)g->w &&
        h.h == (uint32_t)tile_h && h.png_size == st->st_size && h.png_mtime == st->st_mtime &&
        (px = malloc(n)) && fread(px, 1, n, f) != n) {
        free(px);
        px = NULL;
    }
    fclose(f);
    return px;
}

/* Written aside and renamed in, so a tile is whole or absent */
static void tile_save(const game_t *g, const struct stat *st, const uint32_t *px)
{
    char path[PATH_MAX], part[PATH_MAX + 8];
    tile_hdr_t h = { TILE_MAGIC, (uint32_t)g->w, (uint32_t)tile_h, st->st_size, st->st_mtime };
    size_t n = (size_t)g->w * tile_h * 4;
    FILE *f;
    library_tile_path(g->cover, path, sizeof path);
    snprintf(part, sizeof part, "%s.part", path);
    if (!(f = fopen(part, "wb"))) return;
    bool ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(px, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (!ok || rename(part, path)) unlink(part);
}

/* The cover, decoded and fitted over the screen's colour so its
 * transparency is the screen's: w x tile_h pixels, or NULL. Thread-safe:
 * stdio, libpng and malloc only. */
static uint32_t *decode(const game_t *g)
{
    png_image png;
    uint8_t *px = NULL;
    uint32_t *out = NULL;
    lv_color_t bg = lv_color_hex(SCREEN_BG);
    struct stat st;
    bool have = !stat(g->cover, &st);

    if (have && (out = tile_load(g, &st))) return out;
    memset(&png, 0, sizeof png);
    png.version = PNG_IMAGE_VERSION;
    if (png_image_begin_read_from_file(&png, g->cover) && png.width && png.height) {
        png.format = PNG_FORMAT_BGRA;
        if ((px = malloc(PNG_IMAGE_SIZE(png))) && png_image_finish_read(&png, NULL, px, 0, NULL) &&
            (out = malloc((size_t)g->w * tile_h * 4))) {
            fill(out, g->w, tile_h, g->w, bg);
            blit_box(out, g->w, tile_h, g->w, px, png.width, png.height, PNG_IMAGE_ROW_STRIDE(png), bg);
        }
    }
    png_image_free(&png);
    free(px);
    if (out && have) tile_save(g, &st, out);
    return out;
}

/* The title on the platform's colour, at the tile's width: LVGL's thread */
static lv_draw_buf_t *bake_title(game_t *g)
{
    lv_draw_buf_t *buf = lv_draw_buf_create(g->w, tile_h, LV_COLOR_FORMAT_XRGB8888, 0);
    lv_layer_t layer;
    lv_draw_label_dsc_t ld;
    lv_point_t sz;

    fill_buf(buf, lv_color_darken(platform_color(g->platform), LV_OPA_60));
    lv_canvas_set_draw_buf(canvas, buf);
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_label_dsc_init(&ld);
    ld.text = g->title;
    ld.font = &lv_font_montserrat_20;
    ld.color = lv_color_white();
    ld.align = LV_TEXT_ALIGN_CENTER;
    lv_text_get_size(&sz, ld.text, ld.font, 0, 0, g->w - 16, LV_TEXT_FLAG_NONE);
    int32_t top = (tile_h - sz.y) / 2;
    lv_area_t a = { 8, top < 4 ? 4 : top, g->w - 9, tile_h - 9 };
    lv_draw_label(&layer, &ld, &a);
    lv_canvas_finish_layer(canvas, &layer);
    return buf;
}

/* ---- the baking thread ---- */

static pthread_mutex_t bake_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bake_cv = PTHREAD_COND_INITIALIZER;
static int *bake_order, bake_n, bake_next;   /* the layout's games, nearest the focus first */
static int urgent[POOL], nurgent;            /* on screen and not baked */
typedef struct { int game; uint32_t *px; } baked_t;
static baked_t *baked;                       /* decoded, for LVGL's thread to take */
static int nbaked;

static void *baker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&bake_mu);
    for (;;) {
        int g = -1;
        while (g < 0 && nurgent) {
            int c = urgent[--nurgent];
            if (games[c].state == BAKE_TODO) g = c;
        }
        while (g < 0 && bake_next < bake_n) {
            int c = bake_order[bake_next++];
            if (games[c].state == BAKE_TODO && games[c].cover) g = c;
        }
        if (g < 0) {
            pthread_cond_wait(&bake_cv, &bake_mu);
            continue;
        }
        games[g].state = BAKE_TAKEN;
        pthread_mutex_unlock(&bake_mu);
        uint32_t *px = decode(&games[g]);
        pthread_mutex_lock(&bake_mu);
        baked[nbaked++] = (baked_t){ g, px };
        games[g].state = BAKE_DONE;
    }
    return NULL;
}

static void bake_queue(const int *order, int n)
{
    pthread_mutex_lock(&bake_mu);
    memcpy(bake_order, order, n * sizeof *order);
    bake_n = n;
    bake_next = 0;
    pthread_cond_signal(&bake_cv);
    pthread_mutex_unlock(&bake_mu);
}

static void place_all(void);

static void bake_take(lv_timer_t *t)
{
    baked_t got[64];
    int n;
    (void)t;
    pthread_mutex_lock(&bake_mu);
    n = nbaked < 64 ? nbaked : 64;
    memcpy(got, baked + nbaked - n, n * sizeof *got);
    nbaked -= n;
    pthread_mutex_unlock(&bake_mu);
    if (!n) return;
    for (int i = 0; i < n; i++) {
        game_t *g = &games[got[i].game];
        if (!g->cover) {   /* invalidated since it was decoded */
            free(got[i].px);
            continue;
        }
        if (got[i].px) {
            g->tile = calloc(1, sizeof *g->tile);
            lv_draw_buf_init(g->tile, g->w, tile_h, LV_COLOR_FORMAT_XRGB8888, g->w * 4, got[i].px,
                             (uint32_t)g->w * tile_h * 4);
        } else {
            g->tile = bake_title(g);   /* the cover would not decode */
        }
    }
    place_all();
}

static void bake_start(void)
{
    pthread_t th;
    bake_order = malloc(ngames * sizeof *bake_order);
    baked = malloc(ngames * sizeof *baked);
    pthread_create(&th, NULL, baker, NULL);
    pthread_detach(th);
}

/* ---- the rows ---- */

static row_t *row_at(int r)
{
    return &rows[mod(r, R)];
}

static int32_t item_left(int r, int i, int k)
{
    return k * L + row_at(r)->it[i].x;
}

static int focus_game(void)
{
    row_t *rw = row_at(fr);
    return rw->n ? rw->it[fi].game : -1;
}

static void focus_xy(int32_t *x, int32_t *y)
{
    row_t *rw = row_at(fr);
    *x = rw->n ? item_left(fr, fi, fk) + games[rw->it[fi].game].w / 2 : 0;
    *y = fr * pitch;
}

static void frame_update(void)
{
    int f = focus_game();
    int32_t m = 2 * (FRAME_W + FRAME_GAP);
    lv_obj_set_hidden(frame, f < 0);
    if (f < 0) return;
    lv_obj_set_size(frame, (int32_t)(games[f].w * ZOOM) + m, (int32_t)(tile_h * ZOOM) + m);
    lv_obj_center(frame);
    lv_obj_set_style_border_color(frame, games[f].fav ? lv_palette_main(LV_PALETTE_AMBER) : lv_color_white(), 0);
}

/* Centred on its place whatever its source's size: the waiting tile is
 * WAIT_PX square, stretched */
static void place_tile(tile_t *t)
{
    lv_obj_set_pos(t->obj, t->sx - (int32_t)t->src->header.w / 2 + t->ox, t->sy - (int32_t)t->src->header.h / 2 + t->oy);
}

static void set_scale(tile_t *t)
{
    if (t->src == waiting) {
        lv_image_set_scale_x(t->obj, (uint32_t)(t->scale * games[t->game].w / WAIT_PX));
        lv_image_set_scale_y(t->obj, (uint32_t)(t->scale * tile_h / WAIT_PX));
    } else {
        lv_image_set_scale(t->obj, t->scale);
    }
}

static void show(tile_t *t, int g)
{
    const lv_draw_buf_t *src = games[g].tile ? games[g].tile : waiting;
    if (g != t->game || src != t->src) {
        lv_image_set_src(t->obj, src);
        t->game = g;
        t->src = src;
        set_scale(t);
    }
    if (!t->shown) {
        lv_obj_set_hidden(t->obj, false);
        t->shown = true;
    }
}

typedef struct { int r, i, k; } slot_t;

/* A tile that was on an item stays on it; the others take the items new to
 * the screen. A tile's zoom falls off with its distance from the centre, so
 * the zoom passes from one cover to the next as the rows slide. */
static void place_all(void)
{
    static lv_obj_t *top_obj;
    slot_t vis[POOL];
    tile_t *bound[POOL], *top = NULL;
    int nv = 0;
    float zmax = 0;

    for (int r = floor_div(cam_y - H / 2 - tile_h, pitch); r <= floor_div(cam_y + H / 2 + tile_h, pitch) + 1; r++) {
        row_t *rw = row_at(r);
        for (int k = floor_div(cam_x - W / 2 - maxw, L); k <= floor_div(cam_x + W / 2, L); k++) {
            for (int i = 0; i < rw->n; i++) {
                int32_t left = item_left(r, i, k), w = games[rw->it[i].game].w, m = w / 8 + 4;
                if (left + w + m < cam_x - W / 2 || left - m > cam_x + W / 2) continue;
                if (nv < POOL) vis[nv++] = (slot_t){ r, i, k };
            }
        }
    }

    for (int s = 0; s < POOL; s++) pool[s].used = false;
    for (int v = 0; v < nv; v++) {
        bound[v] = NULL;
        for (int s = 0; s < POOL; s++) {
            tile_t *t = &pool[s];
            if (!t->used && t->game >= 0 && t->r == vis[v].r && t->i == vis[v].i && t->k == vis[v].k) {
                t->used = true;
                bound[v] = t;
                break;
            }
        }
    }
    for (int v = 0, s = 0; v < nv; v++) {
        if (bound[v]) continue;
        while (pool[s].used) s++;
        tile_t *t = bound[v] = &pool[s];
        t->used = true;
        t->r = vis[v].r;
        t->i = vis[v].i;
        t->k = vis[v].k;
        lv_anim_delete(t, NULL);
        t->ox = t->oy = 0;
    }

    int want[POOL], nwant = 0;
    for (int v = 0; v < nv; v++) {
        tile_t *t = bound[v];
        int g = row_at(t->r)->it[t->i].game;
        if (!games[g].tile && !games[g].cover) games[g].tile = bake_title(&games[g]);
        if (!games[g].tile) want[nwant++] = g;
        show(t, g);
        t->sx = W / 2 + item_left(t->r, t->i, t->k) + games[g].w / 2 - cam_x;
        t->sy = H / 2 + t->r * pitch - cam_y;
        float dx = (float)(t->sx - W / 2), dy = (float)(t->sy - H / 2);
        float d = sqrtf(dx * dx + dy * dy), z = d < pitch ? 1 - d / pitch : 0;
        int scale = 256 + (int)(256 * (ZOOM - 1) * z + 0.5f);
        if (scale != t->scale) {
            t->scale = scale;
            set_scale(t);
        }
        place_tile(t);
        if (z > zmax) {
            zmax = z;
            top = t;
        }
    }
    for (int s = 0; s < POOL; s++) {
        tile_t *t = &pool[s];
        if (!t->used && t->shown) {
            lv_obj_set_hidden(t->obj, true);
            t->shown = false;
        }
    }
    if (nwant) {
        pthread_mutex_lock(&bake_mu);
        memcpy(urgent, want, nwant * sizeof *want);
        nurgent = nwant;
        pthread_cond_signal(&bake_cv);
        pthread_mutex_unlock(&bake_mu);
    }
    if (top && top->obj != top_obj) {
        top_obj = top->obj;
        lv_obj_move_to_index(top_obj, -1);
        lv_obj_move_to_index(frame, -1);
    }
}

/* ---- laying out ---- */

static void free_rows(row_t *rw, int n)
{
    for (int j = 0; j < n; j++) free(rw[j].it);
    free(rw);
}

static int by_x(const void *a, const void *b)
{
    const item_t *x = a, *y = b;
    return (x->x > y->x) - (x->x < y->x);
}

/* The n games of order placed in turn, order[0] at the focus, each in the
 * free place nearest it, the distance stretched to the screen's shape. A
 * game that finds no room lengthens the loop and starts the placing again. */
static int build(const int *order, int n, row_t **out, int *nr, int32_t *len)
{
    int64_t natural = 0;
    for (int o = 0; o < n; o++) natural += games[order[o]].w + gap;
    int rn = (int)lround(sqrt((double)natural * H / ((double)W * pitch)));
    if (rn < (H + tile_h) / pitch + 1) rn = (H + tile_h) / pitch + 1;
    int32_t ln = (int32_t)(natural / rn) + maxw + gap;
    if (ln < W + maxw + gap) ln = W + maxw + gap;

    row_t *rw = calloc(rn, sizeof *rw);
    int32_t lx[rn], rx[rn];
    for (int j = 0; j < rn; j++) rw[j].it = malloc(n * sizeof *rw[j].it);

    for (;;) {
        bool fits = true;
        for (int j = 0; j < rn; j++) rw[j].n = 0;
        for (int o = 0; o < n && fits; o++) {
            int g = order[o], bj = -1;
            int32_t w = games[g].w, bx = 0;
            int64_t best = INT64_MAX;
            for (int j = 0; j < rn; j++) {
                int64_t dy = (int64_t)(j <= rn / 2 ? j : j - rn) * pitch;
                int32_t cand[2];
                int nc = 0;
                if (!rw[j].n) {
                    if (w + 2 * gap <= ln) cand[nc++] = -w / 2;
                } else if (rx[j] - lx[j] + 2 * gap + w <= ln) {   /* a gap each side: the new one and the seam */
                    cand[nc++] = rx[j] + gap;
                    cand[nc++] = lx[j] - gap - w;
                }
                for (int c = 0; c < nc; c++) {
                    int64_t cx = cand[c] + w / 2, score = cx * cx * H * H + dy * dy * W * W;
                    if (score < best) {
                        best = score;
                        bj = j;
                        bx = cand[c];
                    }
                }
            }
            if (bj < 0) {
                fits = false;
                break;
            }
            row_t *t = &rw[bj];
            t->it[t->n++] = (item_t){ g, bx };
            if (t->n == 1 || bx < lx[bj]) lx[bj] = bx;
            if (t->n == 1 || bx + w > rx[bj]) rx[bj] = bx + w;
        }
        if (fits) break;
        ln += maxw;
    }

    /* to the loop: the focus's centre half way along it */
    int f0 = 0;
    for (int j = 0; j < rn; j++) {
        for (int i = 0; i < rw[j].n; i++) rw[j].it[i].x = mod(rw[j].it[i].x + ln / 2, ln);
        qsort(rw[j].it, rw[j].n, sizeof *rw[j].it, by_x);
    }
    for (int i = 0; i < rw[0].n; i++)
        if (rw[0].it[i].game == order[0]) f0 = i;
    *out = rw;
    *nr = rn;
    *len = ln;
    return f0;
}

/* The camera is in plane coordinates, so replacing the rows starts it over
 * on the new focus: row 0, lap 0 */
static void install(row_t *next, int nr, int32_t len, int f0)
{
    if (rows) free_rows(rows, R);
    rows = next;
    R = nr;
    L = len;
    fr = 0;
    fi = f0;
    fk = 0;
    focus_xy(&cam_x, &cam_y);
}

/* ---- relayout: the covers fly to their new places ---- */

static void fly_exec(void *var, int32_t v)
{
    tile_t *t = var;
    t->ox = (int32_t)((int64_t)t->fx * v / 1024);
    t->oy = (int32_t)((int64_t)t->fy * v / 1024);
    place_tile(t);
}

static void snap(void)
{
    for (int s = 0; s < POOL; s++) {
        tile_t *t = &pool[s];
        if (lv_anim_delete(t, NULL) || t->ox || t->oy) {
            t->ox = t->oy = 0;
            if (t->shown) place_tile(t);
        }
    }
}

static void stop_camera(void)
{
    lv_anim_delete(&cam_x, NULL);
    focus_xy(&cam_x, &cam_y);
    place_all();
}

typedef struct { int game; int32_t sx, sy; } seen_t;

/* Each tile on screen after next goes in starts from where its game was on
 * screen before, or from off screen past its own place when it was not.
 * The camera is at rest. */
static void relayout(row_t *next, int nr, int32_t len, int f0)
{
    seen_t old[POOL];
    int no = 0;

    snap();
    for (int s = 0; s < POOL; s++)
        if (pool[s].shown) old[no++] = (seen_t){ pool[s].game, pool[s].sx, pool[s].sy };
    install(next, nr, len, f0);
    place_all();
    frame_update();

    for (int s = 0; s < POOL; s++) {
        tile_t *t = &pool[s];
        int best = -1;
        if (!t->shown) continue;
        for (int o = 0; o < no; o++)
            if (old[o].game == t->game) best = o;   /* each game is on screen once */
        if (best >= 0 && old[best].sx == t->sx && old[best].sy == t->sy) continue;

        float cx = (float)(t->sx - W / 2), cy = (float)(t->sy - H / 2), d = sqrtf(cx * cx + cy * cy);
        if (best >= 0) {
            t->fx = old[best].sx - t->sx;
            t->fy = old[best].sy - t->sy;
        } else {
            float ux = d ? cx / d : 0, uy = d ? cy / d : 1;
            t->fx = (int32_t)(ux * (W + pitch));
            t->fy = (int32_t)(uy * (W + pitch));
        }
        fly_exec(t, 1024);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, t);
        lv_anim_set_exec_cb(&a, fly_exec);
        lv_anim_set_values(&a, 1024, 0);
        lv_anim_set_duration(&a, FLY_MS);
        lv_anim_set_delay(&a, (uint32_t)(d / pitch) * STAGGER_MS + rand() % 60);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
}

typedef struct { int64_t key; int rnd, c; } near_t;

static int by_near(const void *a, const void *b)
{
    const near_t *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return (x->rnd > y->rnd) - (x->rnd < y->rnd);
}

static bool any_on(const bool *on)
{
    for (int p = 0; p < nplatforms; p++)
        if (on[p]) return true;
    return false;
}

static bool title_has(const char *title, const char *text)
{
    size_t n = strlen(text);
    if (!n) return true;
    for (; *title; title++)
        if (!strncasecmp(title, text, n)) return true;
    return false;
}

static int shown_games(int *order)
{
    int n = 0;
    bool all = !any_on(filter_on);
    for (int g = 0; g < ngames; g++)
        if ((all || filter_on[games[g].platform]) && (!filter_fav || games[g].fav)
            && title_has(games[g].title, filter_text))
            order[n++] = g;
    return n;
}

/* A game unfavourited under favourites only stays until the next filter */
static void toggle_fav(void)
{
    int f = focus_game();
    if (f < 0) return;
    games[f].fav = !games[f].fav;
    fav_save();
    frame_update();
}

static void arrange(const int *order, int n)
{
    row_t *next;
    int nr, f0;
    int32_t len;
    if (!n) return;
    stop_camera();
    bake_queue(order, n);
    f0 = build(order, n, &next, &nr, &len);
    relayout(next, nr, len, f0);
}

static void shuffle(void)
{
    int order[ngames], n = shown_games(order);
    shuffle_ints(order, n);
    arrange(order, n);
}

static void bring_similar(void)
{
    int order[ngames], n, f;
    if ((f = focus_game()) < 0) return;
    n = shown_games(order);
    near_t ranked[n];
    for (int i = 0; i < n; i++) {
        int g = order[i];
        ranked[i] = (near_t){ g == f ? INT64_MIN : -similarity(&games[f], &games[g]), rand(), g };
    }
    qsort(ranked, n, sizeof *ranked, by_near);
    for (int i = 0; i < n; i++) order[i] = ranked[i].c;
    arrange(order, n);
}

/* ---- the filter list ---- */

static void menu_highlight(int row, bool on)
{
    lv_obj_t *r = lv_obj_get_child(menu, row);
    lv_obj_set_style_bg_color(r, on ? lv_palette_main(LV_PALETTE_BLUE) : lv_color_hex(0x202028), 0);
}

static void menu_refresh(void)
{
    int favs = 0;
    for (int g = 0; g < ngames; g++) favs += games[g].fav;
    if (*menu_text) lv_label_set_text_fmt(lv_obj_get_child(menu, MENU_SEARCH), LV_SYMBOL_OK " Search: %s", menu_text);
    else lv_label_set_text(lv_obj_get_child(menu, MENU_SEARCH), "     Search");
    lv_label_set_text_fmt(lv_obj_get_child(menu, MENU_FAV), "%s Favourites (%d)", menu_fav ? LV_SYMBOL_OK : "    ", favs);
    for (int i = -1; i < nplatforms; i++) {
        lv_obj_t *r = lv_obj_get_child(menu, MENU_PLAT + i);
        bool on = i < 0 ? !any_on(menu_on) : menu_on[i];
        lv_label_set_text_fmt(r, "%s %s", on ? LV_SYMBOL_OK : "    ", (const char *)lv_obj_get_user_data(r));
    }
}

static void menu_open(void)
{
    stop_camera();
    snap();
    memcpy(menu_on, filter_on, nplatforms * sizeof *menu_on);
    menu_fav = filter_fav;
    snprintf(menu_text, sizeof menu_text, "%s", filter_text);
    menu_refresh();
    menu_sel = MENU_ALL;
    for (int p = nplatforms - 1; p >= 0; p--)
        if (menu_on[p]) menu_sel = MENU_PLAT + p;
    menu_highlight(menu_sel, true);
    lv_obj_move_to_index(menu, -1);
    lv_obj_set_hidden(menu, false);
}

static void menu_close(void)
{
    menu_highlight(menu_sel, false);
    menu_sel = -1;
    lv_obj_set_hidden(menu, true);
    if (memcmp(menu_on, filter_on, nplatforms * sizeof *menu_on) || menu_fav != filter_fav
        || strcmp(menu_text, filter_text)) {
        int order[ngames], n, keep = focus_game();
        bool was[nplatforms + 1], was_fav = filter_fav;
        char was_text[SEARCH_MAX];
        memcpy(was, filter_on, nplatforms * sizeof *was);
        memcpy(was_text, filter_text, sizeof was_text);
        memcpy(filter_on, menu_on, nplatforms * sizeof *filter_on);
        filter_fav = menu_fav;
        memcpy(filter_text, menu_text, sizeof filter_text);
        if (!(n = shown_games(order))) {
            memcpy(filter_on, was, nplatforms * sizeof *filter_on);
            filter_fav = was_fav;
            memcpy(filter_text, was_text, sizeof filter_text);
            return;
        }
        shuffle_ints(order, n);
        for (int i = 0; i < n; i++)
            if (order[i] == keep) {
                order[i] = order[0];
                order[0] = keep;
                break;
            }
        arrange(order, n);
    }
}

static void menu_move(int d)
{
    int rows = MENU_PLAT + nplatforms;
    menu_highlight(menu_sel, false);
    menu_sel = mod(menu_sel + d, rows);
    menu_highlight(menu_sel, true);
}

static bool search_done(const char *text)
{
    snprintf(menu_text, sizeof menu_text, "%s", text);
    menu_refresh();
    return true;
}

static void menu_choose(void)
{
    int p = menu_sel - MENU_PLAT;
    if (menu_sel == MENU_SEARCH) {
        kb_show("Search titles", menu_text, search_done, NULL);
        return;
    } else if (menu_sel == MENU_FAV) {
        menu_fav = !menu_fav;
    } else if (p < 0) {
        memset(menu_on, 0, nplatforms * sizeof *menu_on);
    } else {
        bool every = true;
        menu_on[p] = !menu_on[p];
        for (int q = 0; q < nplatforms; q++) every &= menu_on[q];
        if (every) memset(menu_on, 0, nplatforms * sizeof *menu_on);   /* every platform is All */
    }
    menu_refresh();
}

static void menu_create(lv_obj_t *scr)
{
    int count[nplatforms];
    memset(count, 0, sizeof count);
    for (int g = 0; g < ngames; g++) count[games[g].platform]++;

    menu = lv_obj_create(scr);
    lv_obj_remove_style_all(menu);
    lv_obj_set_style_bg_color(menu, lv_color_hex(0x202028), 0);
    lv_obj_set_style_bg_opa(menu, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(menu, 2, 0);
    lv_obj_set_style_border_color(menu, lv_color_white(), 0);
    lv_obj_set_style_pad_all(menu, 8, 0);
    lv_obj_set_style_pad_row(menu, 2, 0);
    lv_obj_set_size(menu, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(menu, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(menu, false);
    lv_obj_center(menu);
    lv_obj_set_hidden(menu, true);

    for (int i = -MENU_PLAT; i < nplatforms; i++) {
        lv_obj_t *r = lv_label_create(menu);
        char name[NAME_MAX + 16];
        /* a platform row's name; menu_refresh() writes the text */
        if (i == -1) snprintf(name, sizeof name, "All (%d)", ngames);
        else if (i >= 0) snprintf(name, sizeof name, "%s (%d)", platforms[i], count[i]);
        if (i >= -1) lv_obj_set_user_data(r, strdup(name));
        lv_obj_set_style_text_font(r, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(r, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(r, 12, 0);
        lv_obj_set_style_pad_ver(r, 6, 0);
        lv_obj_set_style_min_width(r, 220, 0);
        menu_highlight(MENU_PLAT + i, false);
    }
}

/* ---- moving ---- */

static void cam_exec(void *var, int32_t v)
{
    int32_t x, y;
    (void)var;
    focus_xy(&x, &y);
    cam_x = from_x + (int32_t)((int64_t)(x - from_x) * v / 1024);
    cam_y = from_y + (int32_t)((int64_t)(y - from_y) * v / 1024);
    place_all();
}

/* Up and down go to the cover of the next row with any that overlaps the
 * focus most, the nearest of those that do not overlap it when none does. A
 * press during a move or a relayout retargets from wherever things are. */
static void move(int dx, int dy)
{
    row_t *rw = row_at(fr);
    if (!rw->n) return;
    snap();
    lv_anim_delete(&cam_x, NULL);

    if (dx) {
        fi += dx;
        if (fi >= rw->n) { fi = 0; fk++; }
        else if (fi < 0) { fi = rw->n - 1; fk--; }
    } else {
        int32_t a0 = item_left(fr, fi, fk), a1 = a0 + games[rw->it[fi].game].w, ac = (a0 + a1) / 2;
        for (int step = 1; step <= R; step++) {
            int r = fr + dy * step, bi = -1, bk = 0;
            row_t *nx = row_at(r);
            int64_t best = INT64_MIN;
            for (int k = fk - 1; k <= fk + 1; k++) {
                for (int i = 0; i < nx->n; i++) {
                    int32_t b0 = item_left(r, i, k), b1 = b0 + games[nx->it[i].game].w;
                    int32_t ov = (a1 < b1 ? a1 : b1) - (a0 > b0 ? a0 : b0);
                    int64_t key = (int64_t)ov * 1000 - llabs((int64_t)(b0 + b1) / 2 - ac);
                    if (key > best) {
                        best = key;
                        bi = i;
                        bk = k;
                    }
                }
            }
            if (bi >= 0) {
                fr = r;
                fi = bi;
                fk = bk;
                break;
            }
        }
    }
    frame_update();
    from_x = cam_x;
    from_y = cam_y;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &cam_x);
    lv_anim_set_exec_cb(&a, cam_exec);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, MOVE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *text;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    text = n >= 0 ? malloc(n + 1) : NULL;
    if (text && fread(text, 1, n, f) != (size_t)n) {
        free(text);
        text = NULL;
    }
    if (text) text[n] = 0;
    fclose(f);
    return text;
}

/* A platform PLATFORMS has a core for, or the ports' */
static bool platform_known(int pi)
{
    return plat_find(platforms[pi]) || !strcmp(platforms[pi], PORTS_DIR);
}

/* MainUI names a ROM by way of Emu/<X>/../../Roms, so an older entry for
 * the same game is only found by its real path */
static void recent_add(const game_t *g)
{
    char real[PATH_MAX], other[PATH_MAX], *text = slurp(RECENT), *line, *next, *entry;
    cJSON *o = cJSON_CreateObject();
    FILE *f;
    int n = 1;

    cJSON_AddStringToObject(o, "label", g->title);
    cJSON_AddNumberToObject(o, "type", 5);
    cJSON_AddStringToObject(o, "imgpath", g->cover ? g->cover : "");
    cJSON_AddStringToObject(o, "rompath", g->path);
    entry = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!realpath(g->path, real)) snprintf(real, sizeof real, "%s", g->path);

    if (!(f = fopen(RECENT ".new", "w"))) {
        fprintf(stderr, "covers: %s: %s\n", RECENT ".new", strerror(errno));
        free(entry);
        free(text);
        return;
    }
    fprintf(f, "%s\n", entry);
    for (line = text; line && *line && n < MAX_RECENT; line = next) {
        const cJSON *rom;
        bool same;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!*line) continue;
        o = cJSON_Parse(line);
        rom = cJSON_GetObjectItemCaseSensitive(o, "rompath");
        same = cJSON_IsString(rom) && realpath(rom->valuestring, other) && !strcmp(other, real);
        cJSON_Delete(o);
        if (same) continue;
        fprintf(f, "%s\n", line);
        n++;
    }
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(RECENT ".new", RECENT)) fprintf(stderr, "covers: %s: %s\n", RECENT, strerror(errno));
    free(entry);
    free(text);
}

/* The instance to create once the screen is released (game.c) */
static char pending[NAME_MAX + 1];

static void reset_flag(bool on)
{
    FILE *f;
    if (!on) unlink(GAME_RESET);
    else if ((f = fopen(GAME_RESET, "w"))) fclose(f);
}

/* reset: without the game's auto save state */
static void launch(bool reset)
{
    int gi = focus_game();
    if (gi < 0) return;
    const game_t *g = &games[gi];

    if (!platform_known(g->platform)) {
        fprintf(stderr, "covers: no platform in " PLATFORMS " for %s\n", platforms[g->platform]);
        return;
    }
    if (!game_name(g->path, pending, sizeof pending)) {
        fprintf(stderr, "covers: %s: no instance name for it\n", g->path);
        return;
    }
    recent_add(g);
    reset_flag(reset);
    quit = 1;
}

static void game_menu(void)
{
    int gi = focus_game();
    if (gi < 0) return;
    const game_t *g = &games[gi];

    stop_camera();
    snap();
    if (!gamemenu_open(g->title, g->path, g->cover != NULL))
        fprintf(stderr, "covers: %s: not RetroArch's and no cover, no game menu\n", g->path);
}

/* ---- covers changed on the card: the scraper's, or invalidated ---- */

static bool recheck_due;

/* A tile no game has any more; tiles off screen may still be on it */
static void tile_free(lv_draw_buf_t *old)
{
    for (int s = 0; s < POOL; s++) {
        if (pool[s].src != old) continue;
        pool[s].game = -1;
        pool[s].src = NULL;
    }
    if (lv_draw_buf_has_flag(old, LV_IMAGE_FLAGS_ALLOCATED)) {
        lv_draw_buf_destroy(old);   /* a title tile */
    } else {
        free(old->data);
        free(old);
    }
}

/* g's cover as the card has it now, taken up or dropped, and its width
 * measured again. Returns the tile it had, for tile_free once the screen
 * is off it, or NULL when nothing changed. */
static lv_draw_buf_t *recheck(game_t *g, bool *resized)
{
    char path[PATH_MAX];
    lv_draw_buf_t *old;
    int32_t w = g->w;
    snprintf(path, sizeof path, "%s/%s/Imgs/%s.png", lib_root, platforms[g->platform], g->stem);
    bool there = access(path, R_OK) == 0;
    if (there == (g->cover != NULL)) return NULL;
    for (;;) {   /* the baker reads g->cover and g->w while it decodes */
        pthread_mutex_lock(&bake_mu);
        if (g->state != BAKE_TAKEN) break;
        pthread_mutex_unlock(&bake_mu);
        usleep(2000);
    }
    free(g->cover);
    g->cover = there ? strdup(path) : NULL;
    measure(g);   /* drops a cover whose header does not read */
    g->state = g->cover ? BAKE_TODO : BAKE_DONE;
    old = g->tile;
    g->tile = NULL;
    pthread_mutex_unlock(&bake_mu);
    *resized |= g->w != w;
    return old;
}

/* The layout again with the games in the order they stand, nearest the
 * focus first, as build() measures nearness, so they move the least */
static void arrange_kept(void)
{
    int f = focus_game(), n = 0, fj = mod(fr, R);
    if (f < 0) return;
    int32_t fc = row_at(fr)->it[fi].x + games[f].w / 2;
    near_t ranked[ngames];
    int order[ngames];
    for (int j = 0; j < R; j++) {
        int dj = mod(j - fj, R);
        if (dj > R / 2) dj -= R;
        for (int i = 0; i < rows[j].n; i++) {
            int g = rows[j].it[i].game;
            int64_t dx = mod(rows[j].it[i].x + games[g].w / 2 - fc, L), dy = (int64_t)dj * pitch;
            if (dx > L / 2) dx -= L;
            ranked[n++] = (near_t){ g == f ? INT64_MIN : dx * dx * H * H + dy * dy * W * W, 0, g };
        }
    }
    qsort(ranked, n, sizeof *ranked, by_near);
    for (int i = 0; i < n; i++) order[i] = ranked[i].c;
    arrange(order, n);
}

/* The games marked dirty brought in line with the card: laid out again
 * when a width changed, else only their tiles */
static void recheck_apply(void)
{
    lv_draw_buf_t **old = malloc(ngames * sizeof *old);
    int nold = 0;
    bool resized = false;
    recheck_due = false;
    for (int g = 0; g < ngames; g++) {
        lv_draw_buf_t *t;
        if (!games[g].dirty) continue;
        games[g].dirty = false;
        if ((t = recheck(&games[g], &resized))) old[nold++] = t;
    }
    if (resized) arrange_kept();
    else place_all();
    for (int i = 0; i < nold; i++) tile_free(old[i]);
    free(old);
    frame_update();
}

/* A second's covers at once: a scrape finds them one by one */
static void recheck_tick(lv_timer_t *t)
{
    (void)t;
    if (recheck_due) recheck_apply();
}

static void cover_changed(const char *rel)
{
    char path[PATH_MAX];
    if (rel) snprintf(path, sizeof path, "%s/%s", lib_root, rel);
    for (int g = 0; g < ngames; g++)
        if (!rel || !strcmp(games[g].path, path)) games[g].dirty = recheck_due = true;
}

/* The focused game's cover and its baked tile deleted, its tile its title */
static void invalidate_cover(void)
{
    char tile[PATH_MAX];
    int f = focus_game();
    if (f < 0 || !games[f].cover) return;
    if (unlink(games[f].cover) && errno != ENOENT) {
        fprintf(stderr, "covers: %s: %s\n", games[f].cover, strerror(errno));
        return;
    }
    library_tile_path(games[f].cover, tile, sizeof tile);
    unlink(tile);
    games[f].dirty = true;
    recheck_apply();
}

static void launch_app(const char *script)
{
    if (game_name(script, pending, sizeof pending)) quit = 1;
    else fprintf(stderr, "covers: %s: no instance name for it\n", script);
}

static void on_key(lv_event_t *e)
{
    static unsigned seen;
    uint32_t k = lv_event_get_key(e);
    bool fresh = presses != seen;
    seen = presses;

    if (settings_shown()) {
        const char *app = settings_key(k, fresh);
        if (app) launch_app(app);
        return;
    }
    if (gamemenu_shown()) {
        switch (gamemenu_key(k, fresh)) {
        case GAMEMENU_RESET: launch(true); break;
        case GAMEMENU_INVALIDATE: invalidate_cover(); break;
        default: break;
        }
        return;
    }
    if (kb_shown()) {
        kb_key(k, fresh);
        return;
    }
    if (menu_sel >= 0) {
        switch (k) {
        case LV_KEY_UP: menu_move(-1); break;
        case LV_KEY_DOWN: menu_move(1); break;
        case 'a': menu_choose(); break;
        case 'b':
        case 's': menu_close(); break;
        default: break;
        }
        return;
    }

    switch (k) {
    case LV_KEY_UP: move(0, -1); break;
    case LV_KEY_DOWN: move(0, 1); break;
    case LV_KEY_LEFT: move(-1, 0); break;
    case LV_KEY_RIGHT: move(1, 0); break;
    case 'a': launch(false); break;
    case 'r': bring_similar(); break;
    case 'l': shuffle(); break;
    case 'y': toggle_fav(); break;
    case 'x': game_menu(); break;
    case 's': menu_open(); break;
    case 'e':
        stop_camera();
        snap();
        settings_open();
        break;
    default: break;
    }
}

/* ---- input ---- */

/* A, B, X, Y, L1, R1, Start and Select as plain characters: the keypad driver gives LV_KEY_ENTER and
 * LV_KEY_ESC meanings of its own and resends other keys while held. */
static uint32_t map_key(uint16_t code)
{
    switch (code) {
    case KEY_UP: return LV_KEY_UP;
    case KEY_DOWN: return LV_KEY_DOWN;
    case KEY_LEFT: return LV_KEY_LEFT;
    case KEY_RIGHT: return LV_KEY_RIGHT;
    case KEY_SPACE: return 'a';      /* A */
    case KEY_LEFTCTRL: return 'b';   /* B */
    case KEY_LEFTSHIFT: return 'x';  /* X */
    case KEY_LEFTALT: return 'y';    /* Y */
    case KEY_E: return 'l';          /* L1 */
    case KEY_T: return 'r';          /* R1 */
    case KEY_ENTER: return 's';      /* Start */
    case KEY_RIGHTCTRL: return 'e';  /* Select */
    default:
        return 0;
    }
}

/* One key transition per call, so a quick press and release both arrive */
static void read_keys(lv_indev_t *indev, lv_indev_data_t *data)
{
    static uint16_t held_code;
    static uint32_t held_key;
    static lv_indev_state_t state = LV_INDEV_STATE_RELEASED;
    struct input_event ev;
    (void)indev;

    while (read(ev_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type != EV_KEY || ev.value == 2) continue;   /* LVGL repeats held keys itself */
        if (ev.value) {
            uint32_t k = map_key(ev.code);
            if (!k) continue;
            held_code = ev.code;
            held_key = k;
            state = LV_INDEV_STATE_PRESSED;
            presses++;
        } else {
            if (ev.code != held_code || state == LV_INDEV_STATE_RELEASED) continue;
            state = LV_INDEV_STATE_RELEASED;
        }
        data->continue_reading = true;
        break;
    }
    data->key = held_key;
    data->state = state;
}

/* ---- frame stats ---- */

static uint32_t frames;
static uint64_t render_t0, render_sum, render_max;

/* RENDER_START to RENDER_READY: the frame's drawing and its flush, which
 * waits for the flip, so a frame that keeps up reads about 16.7 ms */
static void on_render(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_RENDER_START) {
        render_t0 = now_us();
    } else {
        uint64_t d = now_us() - render_t0;
        frames++;
        render_sum += d;
        if (d > render_max) render_max = d;
    }
}

static void stats_cb(lv_timer_t *t)
{
    (void)t;
    if (!frames) return;
    fprintf(stderr, "covers: %u frames/s, render+flip avg %.1f ms, max %.1f ms\n", frames,
            render_sum / 1000.0 / frames, render_max / 1000.0);
    frames = 0;
    render_sum = render_max = 0;
}

static void on_signal(int sig)
{
    (void)sig;
    quit = 1;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--run")) return game_run(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "--ended")) {
        char path[PATH_MAX];
        if (strncmp(argv[2], "%2F", 3) && game_path(argv[2], path, sizeof path)) state_focus(path);
        return game_ended(argv[2], argc > 3 ? argv[3] : NULL, argc > 4 ? argv[4] : NULL);
    }

    const char *root = lib_root = argc > 1 ? argv[1] : "/mnt/SDCARD/Roms";
    lv_display_t *disp;
    lv_indev_t *keys;
    lv_obj_t *scr;
    lv_group_t *grp;
    uint32_t t0;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGCHLD, SIG_IGN);   /* shutdown and s6-svc, never waited for */
    srand((unsigned)now_us());
    reset_flag(false);   /* a reset whose launch never ran */
    game_clear();
    if (game_resume()) return 0;

    scan(root);
    filter_on = calloc(nplatforms + 1, sizeof *filter_on);
    menu_on = calloc(nplatforms + 1, sizeof *menu_on);
    if (!ngames) {
        fprintf(stderr, "covers: no games under %s\n", root);
        return 1;
    }
    fav_load(root);

    ev_fd = open(INPUT_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (ev_fd < 0) {
        fprintf(stderr, "covers: %s: %s\n", INPUT_DEV, strerror(errno));
        return 1;
    }

    lv_init();
    lv_tick_set_cb(now_ms);
    disp = lv_chutney_drm_create();
    if (!disp) return 1;
    lv_timer_set_period(lv_display_get_refr_timer(disp), 16);   /* the flip paces it; 33 ms is LVGL's default */

    W = lv_display_get_horizontal_resolution(disp);
    H = lv_display_get_vertical_resolution(disp);
    pitch = H / 3;
    tile_h = pitch * 9 / 10;
    gap = pitch - tile_h;
    maxw = 2 * tile_h;

    scr = lv_screen_active();
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, lv_color_hex(SCREEN_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    t0 = now_ms();
    int with_cover = 0;
    for (int g = 0; g < ngames; g++) {
        measure(&games[g]);
        with_cover += games[g].cover != NULL;
    }
    canvas = lv_canvas_create(scr);
    lv_obj_set_hidden(canvas, true);
    waiting = lv_draw_buf_create(WAIT_PX, WAIT_PX, LV_COLOR_FORMAT_XRGB8888, 0);
    fill_buf(waiting, lv_color_hex(WAITING_BG));
    bake_start();

    plane = lv_obj_create(scr);
    lv_obj_remove_style_all(plane);
    lv_obj_set_size(plane, W, H);
    lv_obj_set_scrollable(plane, false);
    for (int s = 0; s < POOL; s++) {
        pool[s].obj = lv_image_create(plane);
        lv_obj_set_hidden(pool[s].obj, true);
        pool[s].game = -1;
        pool[s].scale = 256;
    }

    frame = lv_obj_create(plane);
    lv_obj_remove_style_all(frame);
    lv_obj_set_scroll_on_focus(frame, false);
    lv_obj_set_style_border_width(frame, FRAME_W, 0);
    lv_obj_set_style_border_opa(frame, LV_OPA_COVER, 0);

    {
        row_t *first;
        int nr, f0, order[ngames], n, keep = state_load();
        int32_t len;
        if (!(n = shown_games(order))) {   /* the filter's games are gone */
            memset(filter_on, 0, nplatforms * sizeof *filter_on);
            filter_fav = false;
            *filter_text = 0;
            n = shown_games(order);
        }
        shuffle_ints(order, n);
        for (int i = 0; i < n; i++) {
            if (order[i] == keep) {
                order[i] = order[0];
                order[0] = keep;
            }
        }
        bake_queue(order, n);
        f0 = build(order, n, &first, &nr, &len);
        install(first, nr, len, f0);
    }
    fprintf(stderr, "covers: %d games (%d with covers) on %d platforms, measured in %u ms; "
            "screen %dx%d, rows %d px high, %d rows looping every %d px\n", ngames, with_cover,
            nplatforms, now_ms() - t0, (int)W, (int)H, (int)tile_h, R, (int)L);

    place_all();
    frame_update();
    menu_create(scr);
    settings_create(scr, cover_changed);
    gamemenu_create(scr);
    kb_create(scr);

    grp = lv_group_create();
    lv_group_add_obj(grp, frame);
    lv_obj_add_event_cb(frame, on_key, LV_EVENT_KEY, NULL);
    keys = lv_indev_create();
    lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keys, read_keys);
    lv_indev_set_group(keys, grp);
    lv_indev_set_long_press_time(keys, 260);
    lv_indev_set_long_press_repeat_time(keys, 90);
    lv_timer_set_period(lv_indev_get_read_timer(keys), 10);

    lv_timer_create(stats_cb, 1000, NULL);
    lv_timer_create(bake_take, 20, NULL);
    lv_timer_create(recheck_tick, 1000, NULL);
    lv_display_add_event_cb(disp, on_render, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, on_render, LV_EVENT_RENDER_READY, NULL);

    while (!quit) {
        uint32_t idle = lv_timer_handler();
        usleep((idle ? (idle < 5 ? idle : 5) : 1) * 1000);   /* keys are polled, not woken on */
    }

    state_save(focus_game());
    lv_display_delete(disp);
    close(ev_fd);
    if (game_power_off()) return 0;
    if (*pending) return game_start(pending) ? 0 : 1;
    return 0;
}
