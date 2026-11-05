# chutney

A software distribution of [Onion OS](https://github.com/OnionUI/Onion) for
the Miyoo Mini Plus (SigmaStar SSD202D, dual Cortex-A7), built with Nix.
Everything Onion runs
lives in a Nix store on an f2fs partition carved from the end of the SD card;
the FAT side keeps only user data and a few boot helpers. Alongside it: a
stock-ABI 4.9.84 kernel the stock U-Boot flashes from the card, and a repacked
s6 rootfs (in progress, booted in QEMU) that mounts the store and starts Onion
from it.

## Build

```sh
nix-build -A all                      # kernel image, store tarball, device helpers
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
    onion["onion<br/>applets, runtime.sh, scripts, res"]
    libgamename["onion/libgamename"]
    retroarch["packages/retroarch"]
    cores["packages/retroarch<br/>libretro cores"]
    blobs["onion/miyoo-blobs<br/>MainUI, wpa, ..."]
    tools["storeTools<br/>dropbear, jq, sqlite3, iw, 7z"]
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
  fwimg["device/fwimg<br/>miyoo354_fw.img"]
  profile["profile<br/>buildEnv"]
  tarball["tarball<br/>outputs.tar.gz"]
  all(["all"])

  mi --> sdl
  onionSrc --> onion
  onionSrc --> blobs
  onionSrc --> libgamename
  sdl --> onion
  sdl --> retroarch
  libgamename --> blobs
  retroarch --> cores
  rootfs --> services
  blobs --> services

  retroarch --> deps
  cores --> deps
  blobs --> deps
  libgamename --> deps
  tools --> deps
  deps --> onion
  onion --> services
  deps --> services

  onion --> profile
  deps --> profile
  services --> profile
  profile --> tarball

  vendor --> kernel
  armgcc --> kernel
  kernel --> fwimg

  tarball --> all
  fwimg --> all
  device --> all
```

Not in `all`: `qemu.*` (below), `perf` (copied to `/tmp` when profiling),
and the on-unit probes `fbtest` and `disptest` under `tests/`.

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
    kpart["kernel<br/>from miyoo354_fw.img"]
    stockroot["stock rootfs<br/>/customer/main"]
    config["/config squashfs<br/>MI modules, libs"]
    appcfg["/appconfigs jffs2"]
  end

  subgraph sd[SD card]
    subgraph p1["p1 FAT32: /mnt/SDCARD"]
      userdata["Roms, Saves, BIOS, ..."]
      fwfile["miyoo354_fw.img"]
      seed["nix-seed/<br/>outputs.tar.gz, store-paths, profile"]
      tmpupd[".tmp_update/<br/>runtime.sh, startup/nix.sh,<br/>bin/nsrun, carve, mkfs.f2fs"]
    end
    subgraph p2["p2 f2fs: /nix"]
      store["store/"]
      prof["profile -> onion-profile"]
    end
  end

  fwfile -. "cold boot on USB power,<br/>new build: string" .-> kpart
  seed -. "unpacked by startup/nix.sh<br/>when newer" .-> store
```

### Boot today: card-side bootstrap

The stock rootfs runs `/customer/main`, which loops on the card's
`.tmp_update/runtime.sh`. `tools/seed.sh` makes that `bootstrap-runtime.sh`.

```mermaid
flowchart TB
  main["/customer/main loop"] --> boot[".tmp_update/runtime.sh<br/>(device/bootstrap/bootstrap-runtime.sh)"]
  boot --> hook["startup/nix.sh"]
  hook --> p2q{"/dev/mmcblk0p2?"}
  p2q -- "no, nix-seed/carve set" --> carve["bootstrap-carve.sh:<br/>shrink FAT, add p2, reboot"]
  p2q -- yes --> mount["mount f2fs on /mnt/SDCARD/nix<br/>(mkfs.f2fs if it will not mount)"]
  mount --> unpack["unpack seed if newer,<br/>repoint profile, drop unreachable paths"]
  unpack --> ok{"store usable?"}
  ok -- yes --> nsrun["nsrun: mount namespace<br/>with /mnt/SDCARD/nix on /nix"]
  nsrun --> onion["/nix/profile/share/chutney/runtime.sh<br/>Onion: MainUI, osd, RetroArch, ..."]
  ok -- no --> stock["stock MainUI"]
```

### Boot next: repacked s6 rootfs

Built by `device/rootfs`, booted in QEMU, not yet flashed (see `TODO.md`).
The rootfs carries just enough to mount the store; the store's own s6-rc
database (`onion/services`) does the rest of the stock boot and supervises
Onion.

```mermaid
flowchart TB
  init["s6-linux-init (PID 1)"] --> rdb["rootfs s6-rc db<br/>device/rootfs/services.nix"]
  rdb --> base["mount-proc, mount-sys, mount-tmp,<br/>mount-devpts, console-shell"]
  rdb --> mdevd["mdevd + coldplug"]
  mdevd -- "mmcblk0p2 appears<br/>(device/rootfs/mdev.conf)" --> mcard["mount-card:<br/>f2fs on /mnt/store"]
  mcard --> seed["store-seed:<br/>new seed from the FAT, if any"]
  seed --> mstore["mount-store: overlay on /nix/store<br/>(card upper, rootfs lower)"]
  mstore --> register["store-register:<br/>a new seed into the card's Nix database"]
  register --> switch["switch to /nix/profile/etc/s6-rc/compiled"]
  switch --> sdb["store s6-rc db<br/>onion/services"]
  sdb --> stockish["mount-config, mount-appconfigs,<br/>load-modules, mount-sdcard, stock-tweaks,<br/>axp-poweron, wifi-module, loopback"]
  stockish --> onion["onion (longrun):<br/>runtime.sh, restarted when it exits"]
```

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
  charging/            the charging screen: the chutney pot cooking, the SVG as a Lottie played by LVGL
  draining/            the shutdown screen: the pot draining, the same converter's drain mode
  achivmentsd/         the offline RetroAchievements proxy, from a sibling ../achivmentsd checkout
  s6/                  s6, s6-rc, execline as one env; nothing imports it
onion/                 Onion in the store
  default.nix          Onion's applets and shell side as one output, paths pinned (pin.py)
  applets/             the applets' path rewrite (c-paths.sed) and patch
  runtime/             runtime.sh, scripts, launchers, the shell path rewrite (shell-paths.sed)
  libgamename.nix      Onion's libgamename, apart so miyoo-blobs can link it
  miyoo-blobs/         MainUI, wpa, axp_test
  services/            the store's s6-rc database: stock boot + Onion supervised
  *.sh                 store-program wrappers
device/                what boots the unit
  toolchain/           Arm GCC 8.2-2018.08, Miyoo's compiler
  kernel/              vendor 4.9.84, patches, DTS, config fragment
  chutney-drm/         KMS driver for the panel: the display device, /dev/fb0, the boot logo
  chutney-snd/         ALSA driver for the line out, on mhal's audio calls
  logo/                U-Boot's LOGO partition (panel table, boot and upgrade screens), the kernel's logo
  fwimg/               U-Boot SD upgrade image (miyoo354_fw.img, with the rootfs, miservice and LOGO)
  rootfs/              s6 rootfs squashfs, its s6-rc database, mdev rules, the KMS modules
  miyoo-blobs/         /config (miservice): Miyoo's MI drivers and firmware, this kernel's GPL modules
  bootstrap/           static helpers and scripts on the FAT: nsrun, carve, startup hook
qemu/                  vexpress-a15 kernel, test card and runner for the rootfs
tests/                 on-unit probes (fbtest, disptest)
tools/                 seed.sh (install to a card), push.sh (cachix), carve-test.sh
```
