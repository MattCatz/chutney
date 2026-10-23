#include "theme.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <cjson/cJSON.h>

#define SYSTEM_CONFIG "/mnt/SDCARD/system.json"
#define FALLBACK_PATH "/mnt/SDCARD/miyoo/app/"
#define THEME_OVERRIDES "/mnt/SDCARD/Saves/CurrentProfile/theme"

gs_theme theme;

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc(n + 1);
    if (s && fread(s, 1, n, f) != (size_t)n) {
        free(s);
        s = NULL;
    }
    if (s)
        s[n] = '\0';
    fclose(f);
    return s;
}

static bool json_string(cJSON *o, const char *key, char *out, size_t size)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (!cJSON_IsString(v))
        return false;
    strncpy(out, v->valuestring, size - 1);
    out[size - 1] = '\0';
    return true;
}

static bool json_int(cJSON *o, const char *key, int *out)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (!cJSON_IsNumber(v))
        return false;
    *out = v->valueint;
    return true;
}

static bool json_bool(cJSON *o, const char *key, bool *out)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (!cJSON_IsBool(v))
        return false;
    *out = cJSON_IsTrue(v);
    return true;
}

static bool json_color(cJSON *o, const char *key, lv_color_t *out)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (!cJSON_IsString(v))
        return false;
    const char *s = v->valuestring;
    if (*s == '#')
        s++;
    *out = lv_color_hex(strtoul(s, NULL, 16));
    return true;
}

static void json_fontstyle(cJSON *o, gs_fontstyle *dest, const gs_fontstyle *fallback)
{
    if (!json_string(o, "font", dest->font, sizeof(dest->font)) && fallback)
        strcpy(dest->font, fallback->font);
    if (!json_int(o, "size", &dest->size) && fallback)
        dest->size = fallback->size;
    if (!json_color(o, "color", &dest->color) && fallback)
        dest->color = fallback->color;
}

/* config.json's values over what theme already holds; the fallbacks chain
 * hint to title and the rest to hint, as Onion's loader does for a theme's
 * own config and not for the overrides. */
static void apply_config(const char *path, bool fallbacks)
{
    char *text = read_file(path);
    if (!text)
        return;
    cJSON *root = cJSON_Parse(text);
    free(text);
    if (!root)
        return;

    cJSON *hide = cJSON_GetObjectItem(root, "hideLabels");
    if (hide)
        json_bool(hide, "hints", &theme.hide_hints);
    else
        json_bool(root, "hideIconTitle", &theme.hide_hints);

    json_fontstyle(cJSON_GetObjectItem(root, "title"), &theme.title, NULL);
    json_fontstyle(cJSON_GetObjectItem(root, "hint"), &theme.hint, fallbacks ? &theme.title : NULL);
    json_fontstyle(cJSON_GetObjectItem(root, "list"), &theme.list, fallbacks ? &theme.title : NULL);
    json_color(cJSON_GetObjectItem(root, "currentpage"), "color", &theme.currentpage_color);
    json_color(cJSON_GetObjectItem(root, "total"), "color", &theme.total_color);
    json_color(cJSON_GetObjectItem(root, "grid"), "color", &theme.grid_color);

    cJSON *bat = cJSON_GetObjectItem(root, "batteryPercentage");
    json_bool(bat, "visible", &theme.battery.visible);
    if (!json_string(bat, "font", theme.battery.font, sizeof(theme.battery.font)) && fallbacks)
        strcpy(theme.battery.font, theme.hint.font);
    json_int(bat, "size", &theme.battery.size);
    if (!json_color(bat, "color", &theme.battery.color) && fallbacks)
        theme.battery.color = theme.hint.color;
    json_int(bat, "offsetX", &theme.battery.offset_x);
    json_int(bat, "offsetY", &theme.battery.offset_y);
    char align[32];
    if (json_string(bat, "textAlign", align, sizeof(align)))
        theme.battery.align = strcmp(align, "center") == 0 ? 1 : strcmp(align, "right") == 0 ? 2 : 0;
    else {
        bool onleft = false;
        if (json_bool(bat, "onleft", &onleft))
            theme.battery.align = onleft ? 2 : 0;
    }
    json_bool(bat, "fixed", &theme.battery.fixed);

    cJSON *frame = cJSON_GetObjectItem(root, "frame");
    json_int(frame, "border-left", &theme.border_left);
    json_int(frame, "border-right", &theme.border_right);

    cJSON_Delete(root);
}

void theme_load(void)
{
    memset(&theme, 0, sizeof(theme));
    strcpy(theme.title.font, FALLBACK_FONT_PATH);
    theme.title.size = 36;
    theme.title.color = lv_color_white();
    strcpy(theme.hint.font, FALLBACK_FONT_PATH);
    theme.hint.size = 40;
    theme.hint.color = lv_color_white();
    strcpy(theme.list.font, FALLBACK_FONT_PATH);
    theme.list.size = 24;
    theme.list.color = lv_color_white();
    theme.currentpage_color = theme.total_color = lv_color_white();
    theme.grid_color = lv_color_hex(0x686868);
    strcpy(theme.battery.font, FALLBACK_FONT_PATH);
    theme.battery.size = 24;
    theme.battery.color = lv_color_white();

    strcpy(theme.path, FALLBACK_PATH);
    char *text = read_file(SYSTEM_CONFIG);
    if (text) {
        cJSON *root = cJSON_Parse(text);
        free(text);
        char p[256];
        if (root && json_string(root, "theme", p, sizeof(p)) && strcmp(p, "./") != 0 && is_dir(p)) {
            strcpy(theme.path, p);
            size_t n = strlen(theme.path);
            if (theme.path[n - 1] != '/')
                strcat(theme.path, "/");
        }
        cJSON_Delete(root);
    }

    char config[600];
    snprintf(config, sizeof(config), "%sconfig.json", theme.path);
    if (!is_file(config))
        snprintf(config, sizeof(config), "%sconfig.json", FALLBACK_PATH);
    apply_config(config, true);
    apply_config(THEME_OVERRIDES "/config.json", false);
    dbg("theme %s", theme.path);
}

bool theme_image(const char *name, char *out)
{
    char rel[300], path[600];
    snprintf(rel, sizeof(rel), "skin/%s.png", name);

    snprintf(path, sizeof(path), THEME_OVERRIDES "/%s", rel);
    if (!is_file(path)) {
        snprintf(path, sizeof(path), "%s%s", theme.path, rel);
        if (!is_file(path))
            snprintf(path, sizeof(path), FALLBACK_PATH "%s", rel);
    }
    sprintf(out, "A:%s", path);
    return is_file(path);
}

bool theme_image_size(const char *src, int32_t *w, int32_t *h)
{
    lv_image_header_t header;
    if (lv_image_decoder_get_info(src, &header) != LV_RESULT_OK)
        return false;
    *w = header.w;
    *h = header.h;
    return true;
}

typedef struct {
    char path[600];
    int size;
    lv_font_t *font;
} font_entry;

static font_entry fonts[16];
static int font_count;

const lv_font_t *theme_font_named(const char *font, int size)
{
    char path[600];
    if (font[0] == '/')
        snprintf(path, sizeof(path), "%s", font);
    else
        snprintf(path, sizeof(path), "%s%s", theme.path, font);
    if (!is_file(path))
        snprintf(path, sizeof(path), "%s", FALLBACK_FONT_PATH);
    size = S(size);

    for (int i = 0; i < font_count; i++)
        if (fonts[i].size == size && strcmp(fonts[i].path, path) == 0)
            return fonts[i].font;

    char src[620];
    snprintf(src, sizeof(src), "A:%s", path);   /* tiny_ttf reads through lv_fs */
    lv_font_t *f = lv_tiny_ttf_create_file(src, size);
    if (!f) {
        dbg("font %s: cannot load", path);
        return LV_FONT_DEFAULT;
    }
    if (font_count < (int)(sizeof(fonts) / sizeof(fonts[0]))) {
        strcpy(fonts[font_count].path, path);
        fonts[font_count].size = size;
        fonts[font_count].font = f;
        font_count++;
    }
    return f;
}

const lv_font_t *theme_font(const gs_fontstyle *style)
{
    return theme_font_named(style->font, style->size);
}

static char background_src[620];
static bool background_tried, background_ok;

const char *theme_background(void)
{
    if (!background_tried) {
        background_tried = true;
        background_ok = theme_image("background", background_src);
    }
    return background_ok ? background_src : NULL;
}
