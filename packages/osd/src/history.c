#include "history.h"

#include <dirent.h>
#include <inttypes.h>
#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <cjson/cJSON.h>

#include "sys.h"

#define HISTORY_PATH "/mnt/SDCARD/Saves/CurrentProfile/lists/content_history.lpl"
#define EMU_DIR "/mnt/SDCARD/Emu"

gs_game games[MAX_HISTORY];
int game_count;

static void copy_string(cJSON *o, const char *key, char *out, size_t size)
{
    cJSON *v = cJSON_GetObjectItem(o, key);
    if (cJSON_IsString(v) && v->valuestring) {
        strncpy(out, v->valuestring, size - 1);
        out[size - 1] = '\0';
    }
}

/* One line of the recent list; only games (type 5 and 17). A rompath of the
 * form launcher:rom is split. */
static bool parse_entry(const char *line, gs_game *g, int line_no)
{
    cJSON *o = cJSON_Parse(line);
    if (!o)
        return false;
    cJSON *type = cJSON_GetObjectItem(o, "type");
    if (!cJSON_IsNumber(type) || (type->valueint != 5 && type->valueint != 17)) {
        cJSON_Delete(o);
        return false;
    }
    g->label[0] = g->rompath[0] = g->imgpath[0] = g->launch[0] = '\0';
    copy_string(o, "label", g->label, sizeof(g->label));
    copy_string(o, "rompath", g->rompath, sizeof(g->rompath));
    copy_string(o, "imgpath", g->imgpath, sizeof(g->imgpath));
    copy_string(o, "launch", g->launch, sizeof(g->launch));
    g->type = type->valueint;
    g->line_no = line_no;
    cJSON_Delete(o);

    char *colon = strchr(g->rompath, ':');
    if (colon) {
        *colon = '\0';
        strcpy(g->launch, g->rompath);
        memmove(g->rompath, colon + 1, strlen(colon + 1) + 1);
    }
    return true;
}

static void reset_entry(gs_game *g, int index)
{
    g->content[0] = g->rom_name[0] = g->name[0] = g->shortname[0] = g->core_name[0] = g->core_path[0] = '\0';
    g->total_time[0] = '\0';
    g->index = index;
    g->processed = false;
    g->core_looked = false;
    g->is_running = false;
}

void history_read_first(void)
{
    FILE *f = fopen(sys_recent_list(), "r");
    if (!f)
        return;
    char line[512 * 6];
    int line_no = 0;
    while (fgets(line, sizeof(line), f)) {
        line_no++;
        if (parse_entry(line, &games[0], line_no)) {
            reset_entry(&games[0], 0);
            history_process(&games[0]);
            game_count = 1;
            break;
        }
    }
    fclose(f);
}

/* Duplicates, the same real path (MainUI wrote Emu/<X>/../../Roms/...), are
 * dropped from the file. Game 0 keeps what history_read_first gave it if it
 * is still the same game; every other slot starts over, since games[]
 * outlives a visit and the list's order changes between visits. */
 * whose rom or launcher is gone skipped. A duplicate is the same real path:
void history_read(void)
{
    const char *path = sys_recent_list();
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    static gs_game first;
    bool have_first = game_count > 0 && games[0].processed;
    if (have_first)
        first = games[0];
    static char reals[MAX_HISTORY][PATH_MAX];
    char line[512 * 6];
    int n = 0, line_no = 0;
    while (fgets(line, sizeof(line), f) && n < MAX_HISTORY) {
        line_no++;
        gs_game *g = &games[n];
        if (!parse_entry(line, g, line_no))
            continue;
        if (!realpath(g->rompath, reals[n]))
            snprintf(reals[n], sizeof(reals[n]), "%s", g->rompath);
        bool dup = false;
        for (int i = 0; i < n; i++)
            if (strcmp(reals[i], reals[n]) == 0) {
                dup = true;
                break;
            }
        if (dup) {
            file_delete_line(path, line_no);
            line_no--;
            continue;
        }
        if (!file_exists(g->rompath) || !file_exists(g->launch))
            continue;
        if (n == 0 && have_first && strcmp(first.rompath, g->rompath) == 0) {
            *g = first;
            g->line_no = line_no;
        }
        else
            reset_entry(g, n);
        n++;
    }
    fclose(f);
    game_count = n;
}

static cJSON *ra_history;

static bool ra_find(gs_game *g)
{
    if (!ra_history) {
        FILE *f = fopen(HISTORY_PATH, "rb");
        if (!f)
            return false;
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *text = malloc(size + 1);
        if (!text || fread(text, 1, size, f) != (size_t)size) {
            free(text);
            fclose(f);
            return false;
        }
        text[size] = '\0';
        fclose(f);
        ra_history = cJSON_Parse(text);
        free(text);
        if (!ra_history)
            return false;
    }
    cJSON *items = cJSON_GetObjectItem(ra_history, "items");
    if (!cJSON_IsArray(items))
        return false;
    char *clean = realpath(g->content, NULL);
    if (!clean) {
        dbg("history: %s does not resolve", g->content);
        return false;
    }
    bool found = false;
    cJSON *item;
    cJSON_ArrayForEach(item, items) {
        cJSON *p = cJSON_GetObjectItem(item, "path");
        if (cJSON_IsString(p) && p->valuestring && strcmp(p->valuestring, clean) == 0) {
            copy_string(item, "core_path", g->core_path, sizeof(g->core_path));
            found = true;
            break;
        }
    }
    if (!found)
        dbg("history: %s not in RetroArch's history", clean);
    free(clean);
    return found;
}

static void strip_extension(char *s)
{
    char *dot = strrchr(s, '.');
    if (dot && dot != s && !strchr(dot, '/'))
        *dot = '\0';
}

/* The extlist of the Emu config the entry's launch script belongs to
 * (Emu/<platform>/launch.sh under the store's launch dir), "" if none */
static void emu_extlist(const gs_game *g, char *out, size_t size)
{
    out[0] = '\0';
    const char *emu = strstr(g->launch, "/Emu/");
    if (!emu)
        return;
    const char *end = strchr(emu + 5, '/');
    char path[600];
    snprintf(path, sizeof(path), EMU_DIR "/%.*s/config.json", (int)(end ? end - (emu + 5) : (long)strlen(emu + 5)), emu + 5);
    char *text = file_read(path);
    if (!text)
        return;
    cJSON *o = cJSON_Parse(text);
    free(text);
    if (o)
        copy_string(o, "extlist", out, size);
    cJSON_Delete(o);
}

static bool in_list(const char *list, const char *x)
{
    size_t n = strlen(x);
    for (const char *p = list; *p; p += strcspn(p, "|"), p += *p == '|')
        if (strcspn(p, "|") == n && !strncasecmp(p, x, n))
            return true;
    return false;
}

/* covers' game_rom: a folder's .m3u, else its .cue, else the first file
 * the platform's extlist takes; a file is itself */
static void resolve_content(gs_game *g)
{
    struct stat st;
    snprintf(g->content, sizeof(g->content), "%s", g->rompath);
    if (stat(g->rompath, &st) || !S_ISDIR(st.st_mode))
        return;
    char list[512], best[NAME_MAX + 1] = "";
    emu_extlist(g, list, sizeof(list));
    struct dirent **ents;
    int n = scandir(g->rompath, &ents, NULL, alphasort), rank = 3;
    if (n < 0)
        return;
    for (int i = 0; i < n; i++) {
        const char *name = ents[i]->d_name, *dot = strrchr(name, '.');
        int r = !dot || name[0] == '.' || !in_list(list, dot + 1) ? 3
              : !strcasecmp(dot, ".m3u") ? 0 : !strcasecmp(dot, ".cue") ? 1 : 2;
        if (r < rank) {
            rank = r;
            snprintf(best, sizeof(best), "%s", name);
        }
        free(ents[i]);
    }
    free(ents);
    if (rank < 3)
        snprintf(g->content, sizeof(g->content), "%s/%s", g->rompath, best);
}

void history_process(gs_game *g)
{
    if (g->processed)
        return;
    g->processed = true;

    resolve_content(g);
    const char *base = strrchr(g->content, '/');
    snprintf(g->rom_name, sizeof(g->rom_name), "%s", base ? base + 1 : g->content);
    strip_extension(g->rom_name);

    if (!sys_cached_name(g->rompath, g->name, sizeof(g->name)))
        strcpy(g->name, g->rom_name);
    sys_clean_name(g->shortname, sizeof(g->shortname), g->name);
    dbg("game %d: %s (%s)", g->index, g->shortname, g->rom_name);
}

void history_process_core(gs_game *g)
{
    if (g->core_looked)
        return;
    g->core_looked = true;
    if (ra_find(g) && g->core_path[0]) {
        /* the core's .info: in the store's info directory (the card's
         * retroarch.cfg holds a stale path), else beside the core */
        char base[512], info[1200];
        const char *slash = strrchr(g->core_path, '/');
        snprintf(base, sizeof(base), "%s", slash ? slash + 1 : g->core_path);
        strip_extension(base);
        snprintf(info, sizeof(info), LIBRETRO_INFO_DIR "/%s.info", base);
        if (!file_exists(info)) {
            snprintf(info, sizeof(info), "%s", g->core_path);
            strip_extension(info);
            strcat(info, ".info");
        }
        file_key_value(info, "corename", g->core_name, sizeof(g->core_name), '=');
    }
    dbg("game %d: core %s", g->index, g->core_name);
}

int history_screen(const gs_game *g, char *out, size_t size)
{
    if (g->core_name[0]) {
        snprintf(out, size, STATES_DIR "/%s/%s.state.auto.png", g->core_name, g->rom_name);
        if (file_exists(out))
            return 1;
    }
    snprintf(out, size, "%s", g->imgpath);
    if (out[0] && file_exists(out))
        return 3;
    out[0] = '\0';
    return 0;
}

void history_remove(int index)
{
    gs_game *g = &games[index];
    file_delete_line(sys_recent_list(), g->line_no);
    if (strncmp(g->imgpath, ROM_SCREENS_DIR, strlen(ROM_SCREENS_DIR)) == 0 && file_is_regular(g->imgpath))
        remove(g->imgpath);
    for (int i = index; i < game_count - 1; i++) {
        games[i] = games[i + 1];
        games[i].line_no--;
        games[i].index--;
    }
    game_count--;
}

void history_free(void)
{
    if (ra_history)
        cJSON_Delete(ra_history);
    ra_history = NULL;
}
