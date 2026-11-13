/* PLATFORMS (packages/platforms): each platform folder's core and
 * extensions, and the ports. Loaded on first use; NULL and 0 when the file
 * cannot be read. */
#ifndef PLAT_H
#define PLAT_H

#include <stdbool.h>
#include <stdint.h>

#define PORTS_DIR "PORTS"   /* the ports' platform: no folder on the card is listed under it */

typedef struct {
    char *dir, *core;   /* the folder under ROMS; the core's .so */
    char *exec;         /* a program run with the game's file in place of RetroArch, "" for none */
    char **ext;         /* without dots */
    int next;
    int ss[4], nss;     /* ScreenScraper's systems */
    uint32_t ra;        /* RetroAchievements' console, 0: none */
    bool alias;
} plat_t;

typedef struct {
    char *name, *core;
} plat_port_t;

const plat_t *plat_find(const char *dir);
const plat_t *plat_all(int *n);
const plat_port_t *plat_port(const char *name);
const plat_port_t *plat_ports(int *n);
/* ext without its dot */
bool plat_takes(const plat_t *p, const char *ext);

#endif
