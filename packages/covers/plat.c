#include "plat.h"

#include <cjson/cJSON.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static plat_t *plats;
static plat_port_t *ports;
static int nplats, nports;
static bool loaded;

static char *str(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return strdup(cJSON_IsString(v) ? v->valuestring : "");
}

static void load(void)
{
    FILE *f;
    char *text = NULL;
    long n;
    cJSON *root, *e, *x;

    if (loaded) return;
    loaded = true;
    if ((f = fopen(PLATFORMS, "rb"))) {
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        rewind(f);
        if (n >= 0 && (text = malloc(n + 1)) && fread(text, 1, n, f) == (size_t)n) text[n] = 0;
        else free(text), text = NULL;
        fclose(f);
    }
    if (!(root = text ? cJSON_Parse(text) : NULL)) {
        fprintf(stderr, "%s: missing or not JSON\n", PLATFORMS);
        free(text);
        return;
    }
    free(text);
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(root, "platforms")) {
        plat_t *p;
        plats = realloc(plats, (nplats + 1) * sizeof *plats);
        p = &plats[nplats++];
        memset(p, 0, sizeof *p);
        p->dir = strdup(e->string);
        p->core = str(e, "core");
        p->exec = str(e, "exec");
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(e, "ext")) {
            if (!cJSON_IsString(x)) continue;
            p->ext = realloc(p->ext, (p->next + 1) * sizeof *p->ext);
            p->ext[p->next++] = strdup(x->valuestring);
        }
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(e, "ss"))
            if (cJSON_IsNumber(x) && p->nss < 4) p->ss[p->nss++] = x->valueint;
        x = cJSON_GetObjectItemCaseSensitive(e, "ra");
        p->ra = cJSON_IsNumber(x) ? (uint32_t)x->valueint : 0;
        p->alias = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(e, "alias"));
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(root, "ports")) {
        ports = realloc(ports, (nports + 1) * sizeof *ports);
        ports[nports++] = (plat_port_t){ strdup(e->string), str(e, "core") };
    }
    cJSON_Delete(root);
}

const plat_t *plat_find(const char *dir)
{
    load();
    for (int i = 0; i < nplats; i++)
        if (!strcasecmp(plats[i].dir, dir)) return &plats[i];
    return NULL;
}

const plat_t *plat_all(int *n)
{
    load();
    *n = nplats;
    return plats;
}

const plat_port_t *plat_port(const char *name)
{
    load();
    for (int i = 0; i < nports; i++)
        if (!strcmp(ports[i].name, name)) return &ports[i];
    return NULL;
}

const plat_port_t *plat_ports(int *n)
{
    load();
    *n = nports;
    return ports;
}

bool plat_takes(const plat_t *p, const char *ext)
{
    for (int i = 0; p && i < p->next; i++)
        if (!strcasecmp(p->ext[i], ext)) return true;
    return false;
}
