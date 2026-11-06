# Store services

The s6-rc services the store carries (`default.nix`, scripts in `scripts/`).
The rootfs boots its own database (`device/rootfs/services.nix`): mounts,
`mdevd`, the console shell, the display (`mount-config`, then `display`:
`mhal.ko` and the KMS modules, `chutney_drm` bringing up the panel) and the
card's store (`mount-card`, `store-seed`, `mount-store`). Once the store is up, `mdev.conf` switches to this database,
which holds those services too, and brings up its `default` bundle.

Services in `default` start at boot. The others are started on demand.
A profile switch (`chutney-switch`) restarts each of this database's own
services whose definition changed, and what depends on it, so a oneshot
without a down runs a second time in a boot: the mounts, the insmods and
the charging screen each leave what is already done.
Nothing kills a service's process from outside: callers bring services up
and down with `s6-rc -u|-d change`.

## Boot: Miyoo's stock startup

| Service | Type | After | Does |
|---|---|---|---|
| `mount-appconfigs` | oneshot | | `/appconfigs` (NOR, jffs2) |
| `load-nls` | oneshot | `mount-config` | `nls_utf8.ko`, which the FAT's `iocharset=utf8` wants |
| `mount-sdcard` | oneshot | `load-nls` | the FAT on `/mnt/SDCARD`, before the modules so `boot-log` watches them go in |
| `load-modules` | oneshot | `mount-config`, `mdevd-coldplug`, `display`, `mount-sdcard` | `demo.sh`'s insmods from `/config/modules`, `/dev/mi_*`, past what the rootfs's `display` loaded (no `mhal`, `mi_disp`, `mi_panel` or `fbdev.ko`) and without the unused video blocks (`mi_divp`, `mi_vdec`, `mi_ipu`, `mi_venc`); each one logged to `.tmp_update/logs/chutney/load-modules.log` as it goes in |
| `sound` | oneshot | `load-modules` | `chutney_snd` (device/chutney-snd), logged with them | `rmmod`, once what plays through it is down |
| `stock-tweaks` | oneshot | | printk level, GPIO 12 released |
| `axp-poweron` | oneshot | `load-modules` | `axp_test poweron` |
| `wifi-module` | oneshot | `mount-sdcard` | `8188fu.ko` from the card |
| `loopback` | oneshot | | `lo` up |
| `boot-log` | longrun | `mount-sdcard` | snapshots for a unit without a serial console: `.tmp_update/logs/chutney/` |

## Boot: what runtime.sh's main() did before its loop

| Service | Type | After | Does | Down |
|---|---|---|---|---|
| `device-info` | oneshot | `load-modules` | `/tmp/deviceModel`, `deviceSN` | |
| `screen-resolution` | oneshot | `load-modules` | `/tmp/screen_resolution`: `chutney_drm`'s timing | |
| `launcher-sync` | oneshot | `mount-sdcard` | card launchers as shims to the store's | |
| `clear-logs` | oneshot | `mount-sdcard` | Onion's per-boot logs | |
| `swap` | oneshot | `mount-sdcard` | `cachefile` (128 MiB, made once), `swapon` | `swapoff` |
| `settings` | oneshot | `device-info`, `mount-appconfigs` | `system.json`: this unit's copy, `/appconfigs` link, volume overrides | saves this unit's copy |
| `passwd` | oneshot | `mount-sdcard` | Onion's `passwd`/`group` bound onto `/etc` | unbinds |
| `backlight` | oneshot | `settings` | PWM at MainUI's brightness | |
| `lcdvolt` | oneshot | `device-info` | `lcdvolt.sh` when Tweaks has it on | |
| `clock` | oneshot | `mount-sdcard` | last saved time (no RTC), only ever forward; Tweaks' offset is not applied | saves the time, unless the clock is behind the saved one |
| `theme` | oneshot | `settings` | icons for MainUI's theme | |
| `boot-flags` | oneshot | `mount-sdcard` | no hotspot or VNC carried over; file browser first run | |
| `ra-config` | oneshot | `mount-sdcard`, `mount-tmp` | the store's core and `.info` paths, network commands and `achivmentsd` as `cheevos_custom_host` in the card's `retroarch.cfg` | |
| `charging` | oneshot | `device-info`, `settings`, `load-modules`, `lcdvolt`, `backlight` | the charging screen (packages/charging) when on charge; `/tmp/no_charging_ui`. Unplugged, it boots; its `shutdown` (display timeout) only flags: the service powers off and fails, since s6-rc's teardown waits on the boot transaction | |
| `osd` | longrun | `device-info`, `screen-resolution`, `settings`, `clear-logs`, `charging`, `sound` | keymon, batmon and the game switcher as one daemon on the overlay plane (osd.md), after the charging screen (which reads the power button itself) | |
| `suspend` | longrun, not at boot | `osd` | sleep: every process but osd and s6 stopped, screen off, power save, power off after the sleep timer; down resumes | osd, on the power button or idle |
| `blue-light-schedule` | longrun | `blue-light`, `settings` | `blue_light.sh check` every 15 s while Tweaks' schedule is on | |
| `low-battery` | longrun | `osd` | saves and quits RetroArch at `battery/exitAt`, on each write of `/tmp/percBat` | |
| `achivmentsd` | longrun | `mount-sdcard`, `loopback` | RetroAchievements proxy on `127.0.0.1:8080` (packages/achivmentsd): cache and award queue in `Saves/CurrentProfile/achivmentsd` | |
| `blue-light` | oneshot | `mount-sdcard`, `clock`, `load-modules` | `blue_light.sh check`: Tweaks' schedule, else the filter left on, through `chutney_drm`'s `colortemp` | |
| `ssh-keys` | oneshot | `mount-sdcard`, `mount-tmp` | root's `authorized_keys` from `.tmp_update/etc/dropbear/` on the card into `/var/lib/dropbear` | |
| `network-watch` | longrun | `settings` | `network-sync.sh` at boot, then on every `system.json` write (`inotifyd`) | |
| `games` | longrun | all of the above but `suspend`, `blue-light`, `blue-light-schedule`, `low-battery`, `achivmentsd`, `boot-log`, `network-watch` | supervises the game being played, an instance named for its ROM (`packages/covers/game.c`): `covers --run`, then `covers --ended` as its finish, which stops what is left of its process group and brings `covers` back up | |
| `covers` | longrun | as `games`, and `games` | the launcher: creates the game's instance, then exits and stays down (`s6-svc -O`) until the instance's finish brings it up | |
| `onion` | longrun, not at boot | as `games` | the UI session as Onion ran it: chutney's fork of `runtime.sh`, with covers as its launcher. Never up with `covers`: both hold the screen | `finish`: SIGTERM to the session's process group (covers, a game, an app), SIGKILL after 8 s; s6 itself signals only `runtime.sh` |

Every setup oneshot exits 0 whatever happens, so a failed step does not keep
`onion` from starting.

## On demand

| Service | Type | After | Does | Brought up / down by |
|---|---|---|---|---|
| `wifi` | oneshot | `wifi-module` | chip power (`axp_test wifion`), `wlan0` up, power saving off | `network-sync.sh`; MainUI (`net wifi`). Down: `wifioff`, and everything below with it |
| `wpa_supplicant` | longrun | `wifi`, `mount-appconfigs` | Miyoo's, on `/appconfigs/wpa_supplicant.conf` | `network-sync.sh`; MainUI (`net wpa`): down then up after a new network |
| `udhcpc` | longrun | `wifi` | DHCP with stock's script (`udhcpc.script`) | `network-sync.sh`; MainUI (`net dhcp`) |
| `ntp` | oneshot | `udhcpc` | busybox `ntpd -q` once there is a lease, `hwclock -w`; saves the time for `clock` | `network-sync.sh`, whenever Wi-Fi is up; Tweaks' NTP switch only re-syncs |
| `achivmentsd-sync` | oneshot | `ntp`, `achivmentsd` | SIGUSR1 to achivmentsd: replays its queued awards | `network-sync.sh`, whenever Wi-Fi is up |
| `sshd` | longrun | `wifi`, `ssh-keys` | dropbear; root, password chutney, or key only once `ssh-keys` installed one | `network-sync.sh`; down for a game unless Tweaks keeps services alive |

There is no `audioserver`: sound is the kernel's. `sound` loads
`chutney_snd` (device/chutney-snd) as ALSA card 0 in place of `mi_ao`,
`mi_ai` and `mi_alsa`; RetroArch plays through tinyalsa (`ra-config`),
MainUI and the SDL games through alsa-lib (SDL3's only audio backend, on
`plughw:0,0` from the session's environment), and keymon sets the volume
through its mixer control. `stop_audioserver.sh`, which launchers call, is
a no-op.

## Callers

- `network-sync.sh` reads MainUI's Wi-Fi switch and Tweaks' SSH flag and brings
  the network services in line. It is run by `network-watch`, by
  `runtime.sh` at state changes after a Wi-Fi switch, and by Tweaks through
  `update_networking.sh`.
- `net` (`onion/runtime/net.sh`) is what MainUI's Wi-Fi commands run:
  `onion/miyoo-blobs/mainui-net.py` patches them into its binary.

## TODO

| Service | Needs | Notes |
|---|---|---|
| `ftpd` | `bftpd` built in the store | Tweaks' FTP toggle and its auth variant; switched back off today |
| `httpd` | `filebrowser` built in the store | Tweaks' HTTP file browser; `boot-flags` already does its first-run branding |
| `smbd` | Samba built in the store | Tweaks' Samba toggle; `start_smbd.sh` sets the password from `.password.txt` |
| `hotspot` | `hostapd`, `dnsmasq` built in the store | Tweaks' hotspot: down `wpa_supplicant`/`udhcpc`, `wlan1` up with `dnsmasq.conf`'s address |
| MainUI's AP mode | | stock access point: signals `wpa_supplicant`/`udhcpc` by PID (`kill(2)`), which no string patch redirects |
| WPS | `imgpop` built in the store | `wpsclient.sh` starts and kills `udhcpc` itself |
| Screen recording | `mi_venc` on `/config` and loaded (`mi_divp`, `mi_vdec` and `vdec_fw/` for playback) | the hardware H.264/H.265/JPEG encoder; the video blocks are not on `/config` (stock's are in `../onion-peel/stock/`), and each needs its `/dev/mi_*` node at the minor it registers |
| Netplay | `hotspot` | the netplay scripts kill and start `wpa_supplicant`/`udhcpc` and run `hostapd` themselves |
