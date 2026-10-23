/*
 * Writes chutney_drm's panel table (panel_k101.h) as the LOGO partition's
 * DISP entry holds it: the parameters, the DSI settings, then the init
 * commands. Built for the build machine with the struct pointers as u32
 * (sed, in default.nix), so the layouts are the unit's on any host.
 * usage: k101dump <out>
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define BUILD_BUG_ON(c) _Static_assert(!(c), #c)
#include "panel_k101.h"

int main(int argc, char **argv)
{
	FILE *f;

	panel_check_layouts();
	k101_dsi.u32CmdBufSize = sizeof(k101_dsi_cmds);
	f = fopen(argv[1], "wb");
	if (argc != 2 || !f)
		return 1;
	fwrite(&k101_param, sizeof(k101_param), 1, f);
	fwrite(&k101_dsi, sizeof(k101_dsi), 1, f);
	fwrite(k101_dsi_cmds, sizeof(k101_dsi_cmds), 1, f);
	return fclose(f) != 0;
}
