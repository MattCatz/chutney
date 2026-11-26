# chutney

A handheld operating system for the Miyoo Mini Plus (SigmaStar SSD202D,
dual Cortex-A7), built with Nix.

chutney began as [Onion OS](https://github.com/OnionUI/Onion) run out of a
Nix store, and has been rebuilt one plank at a time since: a ship of
Theseus of Onion more than a distribution of it. We never asked how to make
Onion better. We asked what Onion could teach us about building a better
handheld. Onion had already worked out how this device should feel: a game
one press away, a switcher between recent games, a save made for you when
the battery runs low, play time kept per game. We kept those lessons and
replaced the code that carried them wherever owning the piece let us do
better: a mainline kernel, drivers we can read, a supervised boot,
reproducible builds, and updates that are a `nix copy` away.

Everything the system runs lives in a Nix store on an f2fs partition carved
from the end of the SD card; the FAT side keeps only user data and a few
boot helpers. Alongside it, flashed to NOR by the stock U-Boot from the
card: a mainline 6.18 kernel and an s6 rootfs that mounts the store and
boots the rest from it.

## From Onion to chutney

| Onion and the stock firmware | chutney |
| --- | --- |
| MainUI | `covers`: an LVGL cover-grid launcher with a game menu, title search and a cover scraper |
| keymon, batmon and the game switcher | `osd`: one daemon on the display's overlay plane |
| `runtime.sh`'s launch loop | s6 and s6-rc: the UI supervised, each running game an s6 instance |
| Miyoo's 4.9 vendor kernel, `mhal.ko` and the MI modules | mainline Linux 6.18 with linux-chenxing's SSD202D drivers and open ports of mhal's display, 2D engine and audio code |
| `/dev/fb0` and SDL 1.2 on fbdev | KMS through `chutney_drm`: SDL3 with a chutney video driver, LVGL on the same device |
| audioserver | an ALSA card (`msc313-bach`) |
| the stock rootfs and the card's `.tmp_update` | an s6 rootfs on NOR; every program from the Nix store, none from the card |
| the charging screen | `pot`: the chutney pot for charging, shutdown and update screens |
| FTP, Samba and Telnet | WebDAV (the File Server page), and ssh and sftp from dropbear |
| updates by copying files to the card | `nix copy` and `chutney-switch` on a running unit; a seed on the card applied at boot |
| themes, SearchFilter, libgamename | dropped |

What is still Onion's: RetroArch with Onion's patch series and the
cores of Onion's set that nixpkgs packages (`packages/retroarch`); a handful of
applets (`axp`, `cpuclock`, `playActivity`, `prompt`, `read_uuid`) and the
power, shutdown and network scripts, every path in them pinned to the store
(`onion/`); and the card's layout.

What Onion never had: native ports beside the emulators, such as Animal
Crossing from the GameCube decomp on a two-core software renderer
(`packages/opencrossing`) and miyoo64's N64 ports, built from your own ROMs
(`packages/miyoo64`); an offline RetroAchievements proxy
(`packages/achivmentsd`); and a QEMU model of the SSD202D that boots the
same rootfs (`qemu/`).

## Build

```sh
nix-build -A allRootfs                # upgrade image (kernel, rootfs, /config, LOGO), store tarball, device helpers
nix-build -A all                      # the same with a kernel-only upgrade image
tools/seed.sh [--carve] result <card> # copy them to a mounted card or root@unit
tools/push.sh                         # push the closure of `all` to cachix
nix-build -A qemu.run && result/bin/chutney-qemu   # boot the s6 rootfs in QEMU
```

The kernel is an x86_64 Linux build. `nixpkgs` is pinned in
`default.nix` so builds match the `chutney` cachix cache; `--arg onionSrc
./path/to/Onion` builds against a local Onion checkout.

## On the unit

```mermaid
flowchart TB
  subgraph nor[NOR flash]
    uboot["stock U-Boot"]
    logo["LOGO<br/>device/logo"]
    kpart["kernel<br/>device/kernel"]
    rootpart["s6 rootfs<br/>device/rootfs"]
    config["/config squashfs<br/>the store services' kernel modules, firmware<br/>(device/kernel/modules.nix)"]
    appcfg["/appconfigs jffs2"]
  end

  subgraph sd[SD card]
    subgraph p1["p1 FAT32: /mnt/SDCARD"]
      userdata["Roms, Saves, BIOS, ..."]
      fwfile["miyoo354_fw.img"]
      seed["nix-seed/<br/>outputs.tar.gz, profile,<br/>store-paths, registration"]
      tmpupd[".tmp_update/<br/>logs/chutney/, card bootstrap helpers"]
    end
    subgraph p2["p2 f2fs: /mnt/store"]
      store["store/: upper layer of /nix/store"]
      var["var/nix: the card's Nix database, profiles"]
    end
  end

  fwfile -. "cold boot on USB power,<br/>new build: string" .-> kpart
  fwfile -.-> rootpart
  fwfile -.-> config
  fwfile -.-> logo
  seed -. "unpacked by store-seed<br/>when newer" .-> store
```

### Boot: the s6 rootfs

Built by `device/rootfs`, flashed by `allRootfs`'s upgrade image, also
booted in QEMU. The rootfs carries just enough to bring up the display and
mount the store; the store's own s6-rc database (`onion/services`, described
in `onion/services/services.md`) does the rest of the stock boot and
supervises the UI. Nothing runs off the card: every program comes from the
store.

```mermaid
flowchart TB
  init["s6-linux-init (PID 1)"] --> rdb["rootfs s6-rc db<br/>device/rootfs/services.nix"]
  rdb --> base["mount-proc, mount-sys, mount-tmp,<br/>mount-devpts, console-shell"]
  init --> display["rc.init:<br/>drm, chutney_drm (shows the logo)"]
  rdb --> mdevd["mdevd + coldplug"]
  mdevd -- "mmcblk0p2 appears<br/>(device/rootfs/mdev.conf)" --> mcard["mount-card:<br/>f2fs on /mnt/store"]
  mcard --> seed["store-seed:<br/>new seed from the FAT, if any"]
  seed --> mstore["mount-store: overlay on /nix/store<br/>(card upper, rootfs lower)"]
  mstore --> register["store-register:<br/>a new seed into the card's Nix database"]
  register --> switch["switch to /nix/profile/etc/s6-rc/compiled"]
  switch --> sdb["store s6-rc db<br/>onion/services"]
  sdb --> stockish["mount-appconfigs, mount-sdcard,<br/>load-modules, sound, stock-tweaks,<br/>axp-poweron, wifi-module, loopback, ..."]
  stockish --> ui["covers (longrun): the launcher<br/>games: one s6 instance per running game<br/>osd, charging, network, sshd, httpd, ..."]
```

A later build reaches a running unit with `nix copy` over ssh and
`chutney-switch` (`onion/services/scripts`), which restarts the services
whose definition changed; a new seed on the FAT is applied at the next
boot.

### The card-side bootstrap

Before the rootfs, the stock rootfs's `/customer/main` ran the card's
`.tmp_update/runtime.sh`, which `tools/seed.sh` makes
`bootstrap-runtime.sh` (`device/bootstrap`): carve p2 off the FAT
(`bootstrap-carve.sh`), format it, unpack the seed and enter the store
through `nsrun`. The store no longer carries the `runtime.sh` it entered,
so the path is dead, but `device/bootstrap` is still built and copied and
its carve is still the only thing that makes p2; retiring it is in
`notes/TODO.md`.

## Layout

Each package is a directory with its `default.nix` and the files it builds
from. Prebuilt binaries sit next to the package that installs them
(inventory in `blob.md`).

```
default.nix            entry point: nixpkgs pin, cross set, profile, seed tarball
packages/              cross packages the rest builds on
  sdl/                 overlay: trimmed sdl3 + KMS driver (sdl3-chutney/)
  retroarch/           Onion's RetroArch-patch (Plus and Mini) and the libretro cores
  perf/                static perf, not in the profile
  strace/              static strace, not in the profile
  covers/              the LVGL cover-grid launcher, its game menu and cover scraper
  osd/                 keymon, batmon and the game switcher as one daemon on the overlay plane
  lvgl/                LVGL as a shared library with the KMS display drivers (lv-chutney-drm/)
  miyoo64/             miyoo64's native N64 ports, built from their ROMs
  opencrossing/        Animal Crossing from the GameCube decomp, on a two-core software renderer
  platforms/           the platform table: each ROM folder's core or port, extensions and scraper IDs
  nix/                 Nix on the unit, over a local-overlay store
  bootstrap-gui/       Wi-Fi setup on LVGL, run by hand
  pot/                 the chutney pot, the SVG as Lottie played by LVGL: charging, shutdown and update-waiting screens
  achivmentsd/         the offline RetroAchievements proxy, from a sibling ../achivmentsd checkout
  s6/                  s6, s6-rc, execline as one env; nothing imports it
onion/                 Onion in the store
  default.nix          Onion's applets and shell side as one output, paths pinned (pin.py)
  applets/             the applets' path rewrite (c-paths.sed) and patch
  runtime/             power, shutdown and network scripts, patches, the shell path rewrite (shell-paths.sed)
  miyoo-blobs/         axp_test, riu_r, tinymix
  services/            the store's s6-rc database: stock boot, the UI and games supervised (services.md)
  *.sh                 store-program wrappers
device/                what boots the unit
  kernel/              mainline 6.18, linux-chenxing's drivers (chenxing/), DTS, config, /config and rootfs module sets
  chutney-drm/         KMS driver for the panel and the 2D engine: the display device, the boot logo
  logo/                U-Boot's LOGO partition (panel table, boot and upgrade screens), the kernel's logo
  fwimg/               U-Boot SD upgrade image (miyoo354_fw.img, with the rootfs, miservice and LOGO)
  rootfs/              s6 rootfs squashfs, its s6-rc database, mdev rules, the display's and the card's modules
  bootstrap/           the card-side bootstrap's static helpers and scripts: nsrun, carve, startup hook
qemu/                  vexpress-a15 kernel, test card and runner for the rootfs
tests/                 on-unit probes (fbtest, lvgltest, overlaytest, ...)
tools/                 seed.sh (install to a card), push.sh (cachix), carve-test.sh
```
