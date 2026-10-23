#include "states.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

#include "sys.h"

/* The slot a state file name holds, or -1 for anything else (auto states,
 * previews, other games sharing a prefix). */
static int slot_of(const gs_game *g, const char *name)
{
    size_t n = strlen(g->rom_name);
    if (strncmp(name, g->rom_name, n) != 0 || strncmp(name + n, ".state", 6) != 0)
        return -1;
    const char *rest = name + n + 6;
    size_t len = strlen(rest);
    if (strncmp(rest, ".auto", 5) == 0 || (len >= 4 && strcmp(rest + len - 4, ".png") == 0))
        return -1;
    if (!*rest)
        return 0;
    int slot = atoi(rest);
    return slot > 0 ? slot : -1;
}

static DIR *open_states(const gs_game *g)
{
    if (!g->core_name[0])
        return NULL;
    char dir[1200];
    snprintf(dir, sizeof(dir), STATES_DIR "/%s", g->core_name);
    return opendir(dir);
}

bool states_has(const gs_game *g)
{
    DIR *d = open_states(g);
    if (!d)
        return false;
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d)))
        found = e->d_type == DT_REG && slot_of(g, e->d_name) >= 0;
    closedir(d);
    return found;
}

int states_scan(const gs_game *g, int slots[STATES_MAX])
{
    DIR *d = open_states(g);
    if (!d)
        return 0;
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_type != DT_REG)
            continue;
        int slot = slot_of(g, e->d_name);
        if (slot < 0)
            continue;
        if (count < STATES_MAX)
            slots[count++] = slot;
        else {
            int min = 0;
            for (int i = 1; i < STATES_MAX; i++)
                if (slots[i] < slots[min])
                    min = i;
            if (slot > slots[min])
                slots[min] = slot;
        }
    }
    closedir(d);
    for (int i = 0; i < count - 1; i++)
        for (int j = i + 1; j < count; j++)
            if (slots[j] > slots[i]) {
                int t = slots[i];
                slots[i] = slots[j];
                slots[j] = t;
            }
    return count;
}

void states_path(const gs_game *g, int slot, char *out, size_t size)
{
    if (slot < 0)
        snprintf(out, size, STATES_DIR "/%s/%s.state.auto", g->core_name, g->rom_name);
    else if (slot == 0)
        snprintf(out, size, STATES_DIR "/%s/%s.state", g->core_name, g->rom_name);
    else
        snprintf(out, size, STATES_DIR "/%s/%s.state%d", g->core_name, g->rom_name, slot);
}
