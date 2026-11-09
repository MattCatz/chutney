/* What is a game in ROOT/<platform>/: covers and the scraper list the same */
#ifndef LIBRARY_H
#define LIBRARY_H

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define SCRAPER_DIR    "/mnt/SDCARD/Covers"
#define SCRAPER_CONFIG SCRAPER_DIR "/scraper.json"
#define SCRAPER_LOG    SCRAPER_DIR "/scraper.log"

static const char *const library_skip_ext[] = {
    "db", "srm", "sav", "xml", "txt", "cfg", "png", "jpg", "state", "json", "log", "bak", "auto",
};

/* A save or metadata file, by its extension */
static inline bool library_skipped(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    for (size_t i = 0; i < sizeof library_skip_ext / sizeof *library_skip_ext; i++)
        if (!strcasecmp(dot + 1, library_skip_ext[i])) return true;
    return false;
}

static inline void library_tile_path(const char *png, char *out, size_t size)
{
    size_t n = strlen(png);
    if (n >= 4 && !strcasecmp(png + n - 4, ".png")) n -= 4;
    snprintf(out, size, "%.*s.tile", (int)n, png);
}

#endif
