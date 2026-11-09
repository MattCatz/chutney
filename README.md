# chutney

A software distribution of [Onion OS](https://github.com/OnionUI/Onion) for
the Miyoo Mini Plus (SigmaStar SSD202D, dual Cortex-A7), built with Nix.
Everything Onion runs
lives in a Nix store on an f2fs partition carved from the end of the SD card;
the FAT side keeps only user data and a few boot helpers. Alongside it,
flashed to NOR by the stock U-Boot from the card: a stock-ABI 4.9.84 kernel
and a repacked s6 rootfs that mounts the store and starts Onion from it.

## Build

```sh
nix-build -A allRootfs                # upgrade image (kernel, rootfs, /config, LOGO), store tarball, device helpers
nix-build -A all                      # the same with a kernel-only upgrade image
tools/seed.sh [--carve] result <card> # copy them to a mounted card or root@unit
tools/push.sh                         # push the closure of `all` to cachix
nix-build -A qemu.run && result/bin/chutney-qemu   # boot the s6 rootfs in QEMU
```

The kernel and its toolchain are x86_64 Linux builds. `nixpkgs` is pinned in
`default.nix` so builds match the `chutney` cachix cache; `--arg onionSrc
./path/to/Onion` builds against a local Onion checkout.

## Build graph

What `default.nix` wires together. Every box is a derivation (or overlay)
named by its path; the cross-compiled set targets `armv7l` Cortex-A7/NEON
through `crossSystem`, so nothing carries per-package tuning flags.

```mermaid
flowchart LR
  subgraph src[Sources]
    onionSrc["Onion fork<br/>MattCatz/Onion"]
    vendor["linux-chenxing<br/>vendor-slop 4.9.84"]
    armgcc["device/toolchain<br/>Arm GCC 8.2-2018.08"]
  end

  subgraph cross[crossPkgs: armv7l glibc]
    mi["packages/libmi"]
    sdl["packages/sdl<br/>overlay: sdl3 + chutney KMS driver"]
    onion["onion<br/>applets, scripts, res"]
    retroarch["packages/retroarch"]
    cores["packages/retroarch<br/>libretro cores"]
    blobs["onion/miyoo-blobs<br/>wpa, axp_test, ..."]
    tools["storeTools<br/>dropbear, jq, sqlite3, iw, 7z"]
    ui["packages/covers, packages/osd<br/>LVGL on chutney_drm"]
    services["onion/services<br/>store s6-rc db"]
  end

  subgraph musl[crossPkgs.pkgsMusl: musl]
    rootfs["device/rootfs<br/>s6 squashfs, lower store"]
  end

  subgraph static[crossPkgs.pkgsStatic: musl]
    device["device/bootstrap<br/>nsrun, carve, mkfs.f2fs, scripts"]
    perf["packages/perf"]
  end

  deps["onion-deps<br/>buildEnv"]
  kernel["device/kernel<br/>uImage + GPL modules"]
  fwimg["device/fwimg<br/>miyoo354_fw.img: kernel;<br/>+ rootfs, /config, LOGO in allRootfs"]
  profile["profile<br/>buildEnv"]
  tarball["tarball<br/>outputs.tar.gz"]
  all(["all / allRootfs"])

  mi --> sdl
  onionSrc --> onion
  onionSrc --> blobs
  sdl --> onion
  sdl --> retroarch
  retroarch --> cores
  rootfs --> services
  blobs --> services

  retroarch --> deps
  cores --> deps
  blobs --> deps
  tools --> deps
  deps --> onion
  onion --> services
  deps --> services
  ui --> services

  onion --> profile
  deps --> profile
  services --> profile
  profile --> tarball

  vendor --> kernel
  armgcc --> kernel
  kernel --> fwimg
  rootfs --> fwimg

  tarball --> all
  fwimg --> all
  device --> all
```

Not in `all`: `qemu.*` (below), `perf` (copied to `/tmp` when profiling),
and the on-unit probes under `tests/`.

### QEMU

```mermaid
flowchart LR
  armgcc["device/toolchain"] --> qkernel["qemu/kernel.nix<br/>vanilla 4.9.84, vexpress-a15"]
  rootfs["device/rootfs<br/>console = ttyAMA0"] --> card
  qstore["qemu/store.nix<br/>stand-in profile"] --> card["qemu/card.nix<br/>256 MiB: FAT + f2fs store"]
  qkernel --> run["qemu/run.nix<br/>chutney-qemu"]
  rootfs --> run
  card --> run
```

## On the unit

```mermaid
flowchart TB
  subgraph nor[NOR flash]
    uboot["stock U-Boot"]
    logo["LOGO<br/>device/logo"]
    kpart["kernel<br/>device/kernel"]
    rootpart["s6 rootfs<br/>device/rootfs"]
    config["/config squashfs<br/>MI modules, libs (device/miyoo-blobs)"]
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
  rdb --> display["mount-config, display:<br/>mhal.ko, drm, chutney_drm (shows the logo)"]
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
  sdl/                 overlay: trimmed sdl3 + KMS/MI GFX driver (sdl3-chutney/), libmi
  libmi/               Miyoo's MI libraries and audio plugins, 0628 firmware
  retroarch/           Onion's RetroArch-patch (Plus and Mini) and the libretro cores
  perf/                static perf, not in the profile
  strace/              static strace, not in the profile
  covers/              the LVGL cover-grid launcher, its game menu and cover scraper
  osd/                 keymon, batmon and the game switcher as one daemon on the overlay plane
  lvgl/                LVGL as a shared library with the KMS display drivers (lv-chutney-drm/)
  miyoo64/             miyoo64's native N64 ports, built from their ROMs
  nix/                 Nix on the unit, over a local-overlay store
  bootstrap-gui/       Wi-Fi setup on LVGL, run by hand
  charging/            the charging screen: the chutney pot cooking, the SVG as a Lottie played by LVGL
  draining/            the shutdown screen: the pot draining, the same converter's drain mode
  achivmentsd/         the offline RetroAchievements proxy, from a sibling ../achivmentsd checkout
  s6/                  s6, s6-rc, execline as one env; nothing imports it
onion/                 Onion in the store
  default.nix          Onion's applets and shell side as one output, paths pinned (pin.py)
  applets/             the applets' path rewrite (c-paths.sed) and patch
  runtime/             power, shutdown and network scripts, patches, the shell path rewrite (shell-paths.sed)
  miyoo-blobs/         wpa_supplicant, axp_test, riu_r, tinymix, freemma
  services/            the store's s6-rc database: stock boot, the UI and games supervised (services.md)
  *.sh                 store-program wrappers
device/                what boots the unit
  toolchain/           Arm GCC 8.2-2018.08, Miyoo's compiler
  kernel/              vendor 4.9.84, patches, DTS, config fragment
  chutney-drm/         KMS driver for the panel and the 2D engine: the display device, the boot logo
  chutney-snd/         ALSA driver for the line out, on mhal's audio calls
  logo/                U-Boot's LOGO partition (panel table, boot and upgrade screens), the kernel's logo
  fwimg/               U-Boot SD upgrade image (miyoo354_fw.img, with the rootfs, miservice and LOGO)
  rootfs/              s6 rootfs squashfs, its s6-rc database, mdev rules, the KMS modules
  miyoo-blobs/         /config (miservice): Miyoo's MI drivers and firmware, this kernel's GPL modules
  bootstrap/           the card-side bootstrap's static helpers and scripts: nsrun, carve, startup hook
qemu/                  vexpress-a15 kernel, test card and runner for the rootfs
tests/                 on-unit probes (disptest, lvgltest, overlaytest, ...)
tools/                 seed.sh (install to a card), push.sh (cachix), carve-test.sh
```
