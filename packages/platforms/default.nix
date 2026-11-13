# A folder game's ROM is its first file with one of ext. ss: ScreenScraper's
# systems; ra: RetroAchievements' console. alias: the folder shares its
# console with another one, which an import by that console goes to.
{ lib, formats, cores, opencrossing, mk64 }:

let
  so = c: "${c}${c.libretroCore}/${lib.replaceStrings [ "-" ] [ "_" ] c.core}_libretro.so";
  e = lib.splitString "|";

  # rcheevos' RC_CONSOLE_* (rc_consoles.h)
  rc = {
    MEGA_DRIVE = 1; SUPER_NINTENDO = 3; GAMEBOY = 4; GAMEBOY_ADVANCE = 5; GAMEBOY_COLOR = 6;
    NINTENDO = 7; PC_ENGINE = 8; SEGA_CD = 9; SEGA_32X = 10; MASTER_SYSTEM = 11; PLAYSTATION = 12;
    ATARI_LYNX = 13; NEOGEO_POCKET = 14; GAME_GEAR = 15; ATARI_JAGUAR = 17; MAGNAVOX_ODYSSEY2 = 23;
    ATARI_2600 = 25; MS_DOS = 26; ARCADE = 27; VIRTUAL_BOY = 28; MSX = 29; COMMODORE_64 = 30;
    ZX81 = 31; SG1000 = 33; VIC20 = 34; AMIGA = 35; ATARI_ST = 36; "3DO" = 43; COLECOVISION = 44;
    INTELLIVISION = 45; VECTREX = 46; PC9800 = 48; PCFX = 49; ATARI_5200 = 50; ATARI_7800 = 51;
    WONDERSWAN = 53; NEO_GEO_CD = 56; ZX_SPECTRUM = 59; GAME_AND_WATCH = 60; TIC80 = 65;
    PC_ENGINE_CD = 76; FAMICOM_DISK_SYSTEM = 81; NINTENDO_64 = 2; GAMECUBE = 16;
  };

  platforms = with cores; {
    AMIGA               = { core = puae;                ext = e "adf|adz|dms|fdi|ipf|hdf|hdz|lha|slave|info|cue|ccd|nrg|mds|iso|chd|uae|m3u|zip|7z|rp9"; ss = [ 64 ];  ra = rc.AMIGA; };
    ARCADE              = { core = mame2003_plus;       ext = e "zip";             ra = rc.ARCADE; };
    ATARI               = { core = stella2014;          ext = e "a26|bin|zip|7z";  ss = [ 26 ];  ra = rc.ATARI_2600; };
    ATARIST             = { core = hatari;              ext = e "st|msa|zip|stx|dim|ipf|vhd|gem|ide|m3u"; ss = [ 42 ]; ra = rc.ATARI_ST; };
    COLECO              = { core = bluemsx;             ext = e "rom|ri|mx1|mx2|col|dsk|cas|sg|sc|m3u|zip|7z"; ss = [ 48 ]; ra = rc.COLECOVISION; };
    COMMODORE           = { core = vice_x64;            ext = e "d64|zip|7z|t64|crt|prg|nib|tap"; ss = [ 66 ]; ra = rc.COMMODORE_64; };
    CPS1                = { core = fbneo;               ext = e "zip|7z|cue";      ra = rc.ARCADE; alias = true; };
    CPS2                = { core = fbneo;               ext = e "zip|7z|cue";      ra = rc.ARCADE; alias = true; };
    CPS3                = { core = fbneo;               ext = e "zip|7z|cue";      ra = rc.ARCADE; alias = true; };
    DOS                 = { core = dosbox_pure;         ext = e "zip|dosz|exe|com|bat|iso|ins|img|ima|vhd|jrc|tc|m3u|m3u8|conf"; ra = rc.MS_DOS; };
    FC                  = { core = fceumm;              ext = e "fds|nes|unif|unf|zip|7z"; ss = [ 3 ]; ra = rc.NINTENDO; };
    FDS                 = { core = fceumm;              ext = e "fds|nes|unif|unf|zip|7z"; ss = [ 106 ]; ra = rc.FAMICOM_DISK_SYSTEM; };
    FIFTYTWOHUNDRED     = { core = atari800;            ext = e "a52|zip|7z|bin";  ss = [ 40 ];  ra = rc.ATARI_5200; };
    GB                  = { core = gambatte;            ext = e "bin|dmg|gb|gbc|zip|7z"; ss = [ 9 ]; ra = rc.GAMEBOY; };
    GBA                 = { core = gpsp;                ext = e "bin|gba|zip|7z";  ss = [ 12 ];  ra = rc.GAMEBOY_ADVANCE; };
    GBC                 = { core = gambatte;            ext = e "bin|dmg|gb|gbc|zip|7z"; ss = [ 10 ]; ra = rc.GAMEBOY_COLOR; };
    GG                  = { core = picodrive;           ext = e "bin|gg|zip|7z";   ss = [ 21 ];  ra = rc.GAME_GEAR; };
    GW                  = { core = gw;                  ext = e "mgw|zip|7z";      ss = [ 52 ];  ra = rc.GAME_AND_WATCH; };
    INTELLIVISION       = { core = freeintv;            ext = e "bin|int|zip|7z";  ss = [ 115 ]; ra = rc.INTELLIVISION; };
    JAGUAR              = { core = virtualjaguar;       ext = e "j64|jag|rom|abs|cof|bin|prg|zip"; ss = [ 27 ]; ra = rc.ATARI_JAGUAR; };
    LYNX                = { core = handy;               ext = e "lnx|zip|7z";      ss = [ 28 ];  ra = rc.ATARI_LYNX; };
    MD                  = { core = picodrive;           ext = e "gen|smd|md|32x|bin|iso|sms|68k|chd|zip|7z"; ss = [ 1 ]; ra = rc.MEGA_DRIVE; };
    MS                  = { core = picodrive;           ext = e "gen|smd|md|32x|bin|iso|sms|68k|chd|zip|7z"; ss = [ 2 ]; ra = rc.MASTER_SYSTEM; };
    MSX                 = { core = bluemsx;             ext = e "rom|mx1|mx2|dsk|cas|zip|7z|m3u"; ss = [ 113 116 ]; ra = rc.MSX; };
    NEOCD               = { core = neocd;               ext = e "cue|chd|m3u";     ss = [ 70 ];  ra = rc.NEO_GEO_CD; };
    NEOGEO              = { core = fbneo;               ext = e "zip|7z";          ra = rc.ARCADE; alias = true; };
    NGP                 = { core = mednafen_ngp;        ext = e "ngp|ngc|zip|7z";  ss = [ 25 82 ]; ra = rc.NEOGEO_POCKET; };
    ODYSSEY             = { core = o2em;                ext = e "bin|zip|7z";      ss = [ 104 ]; ra = rc.MAGNAVOX_ODYSSEY2; };
    PANASONIC           = { core = opera;               ext = e "iso|bin|chd|cue"; ss = [ 29 ];  ra = rc."3DO"; };
    PCE                 = { core = mednafen_pce_fast;   ext = e "pce|ccd|iso|img|chd|cue|zip|7z"; ss = [ 31 ]; ra = rc.PC_ENGINE; };
    PCECD               = { core = mednafen_pce_fast;   ext = e "pce|ccd|iso|img|chd|cue|zip|7z"; ss = [ 114 ]; ra = rc.PC_ENGINE_CD; };
    PCFX                = { core = mednafen_pcfx;       ext = e "cue|ccd|toc|chd"; ss = [ 72 ];  ra = rc.PCFX; };
    PCNINETYEIGHT       = { core = np2kai;              ext = e "d98|zip|98d|fdi|fdd|2hd|tfd|d88|88d|hdm|xdf|dup|cmd|hdi|thd|nhd|hdd|hdn"; ss = [ 208 ]; ra = rc.PC9800; };
    PS                  = { core = pcsx_rearmed;        ext = e "iso|cue|img|mdf|pbp|toc|cbn|m3u|ccd|chd"; ss = [ 57 ]; ra = rc.PLAYSTATION; };
    SATELLAVIEW         = { core = snes9x;              ext = e "bs|sfc|smc|swc|fig|st|zip|7z"; ss = [ 107 ]; ra = rc.SUPER_NINTENDO; alias = true; };
    SEGACD              = { core = picodrive;           ext = e "gen|smd|md|32x|cue|iso|sms|68k|chd|m3u|zip|7z"; ss = [ 20 ]; ra = rc.SEGA_CD; };
    SEGASGONE           = { core = genesis_plus_gx;     ext = e "sms|gg|sg|mv|bin|rom|zip|7z"; ss = [ 109 ]; ra = rc.SG1000; };
    SEVENTYEIGHTHUNDRED = { core = prosystem;           ext = e "a78|zip";         ss = [ 41 ];  ra = rc.ATARI_7800; };
    SFC                 = { core = mednafen_supafaust;  ext = e "sfc|smc|fig|bs|st|zip|7z"; ss = [ 4 ]; ra = rc.SUPER_NINTENDO; };
    SGB                 = { core = mgba;                ext = e "bin|gb|gbc|gba|zip|7z"; ra = rc.GAMEBOY; alias = true; };
    SGFX                = { core = mednafen_supergrafx; ext = e "pce|sgx|cue|ccd|chd|zip|7z"; ss = [ 105 ]; ra = rc.PC_ENGINE; alias = true; };
    SUFAMI              = { core = snes9x;              ext = e "smc|zip|7z";      ss = [ 108 ]; ra = rc.SUPER_NINTENDO; alias = true; };
    THIRTYTWOX          = { core = picodrive;           ext = e "gen|smd|md|32x|bin|iso|sms|68k|chd|zip|7z"; ss = [ 19 ]; ra = rc.SEGA_32X; };
    TIC                 = { core = tic80;               ext = e "tic|fd|sap|k7|m7|rom|zip|7z"; ss = [ 222 ]; ra = rc.TIC80; };
    VB                  = { core = mednafen_vb;         ext = e "vb|vboy|zip|7z";  ss = [ 11 ];  ra = rc.VIRTUAL_BOY; };
    VECTREX             = { core = vecx;                ext = e "vec|zip|7z";      ss = [ 102 ]; ra = rc.VECTREX; };
    VIC20               = { core = vice_xvic;           ext = e "d64|d6z|d71|d7z|d80|d81|d82|d8z|g64|g6z|g41|g4z|x64|x6z|nib|nbz|d2m|d4m|t64|tap|tcrt|prg|p00|crt|bin|cmd|m3u|vfl|vsf|zip|7z|gz|20|40|60|a0|b0|rom"; ss = [ 73 ]; ra = rc.VIC20; };
    VIDEOPAC            = { core = o2em;                ext = e "bin|zip|7z";      ra = rc.MAGNAVOX_ODYSSEY2; alias = true; };
    WS                  = { core = mednafen_wswan;      ext = e "ws|wsc|pc2|zip|7z"; ss = [ 45 46 ]; ra = rc.WONDERSWAN; };
    ZXEIGHTYONE         = { core = cores."81";          ext = e "p|tzx|t81";       ss = [ 77 ];  ra = rc.ZX81; };
    ZXS                 = { core = fuse;                ext = e "tzx|tap|z80|rzx|scl|trd|zip|7z"; ss = [ 76 ]; ra = rc.ZX_SPECTRUM; };

    # ports that open a file: the game's data, in a folder of its own
    CAVESTORY           = { core = nxengine;            ext = e "exe"; };
    DOOM                = { core = prboom;              ext = e "wad|iwad|pwad"; };
    EASYRPG             = { core = easyrpg;             ext = e "ldb|easyrpg|zip"; };
    SCUMMVM             = { core = scummvm;             ext = e "scummvm"; };

    # native programs, not cores: exec is run with the game's file
    GC                  = { exec = "${opencrossing}/libexec/opencrossing/launch-disc"; ext = e "iso|gcm|ciso"; ss = [ 13 ]; ra = rc.GAMECUBE; };
    N64                 = { exec = "${mk64}/share/chutney/launch/App/MarioKart64/launch.sh"; ext = e "z64|n64|v64"; ss = [ 14 ]; ra = rc.NINTENDO_64; };
  };

  # ports with no file: covers lists them as the platform PORTS
  ports = with cores; {
    "2048"     = { core = cores."2048"; };
    "Mr. Boom" = { core = mrboom; };
  };

  entry = p: { ext = p.ext; ss = p.ss or [ ]; ra = p.ra or 0; alias = p.alias or false; }
    // (if p ? exec then { inherit (p) exec; } else { core = so p.core; });
in
(formats.json { }).generate "platforms.json" {
  platforms = lib.mapAttrs (_: entry) platforms;
  ports = lib.mapAttrs (_: p: { core = so p.core; }) ports;
}
