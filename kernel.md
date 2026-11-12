# Mainline kernel

The plan for replacing the vendor 4.9.84 kernel (`device/kernel`) with a
mainline LTS kernel that the stock IPL and U-Boot still boot. The last
vendor-kernel build is kept as `miyoo354_fw.img` in this directory: kernel,
rootfs, `/config` and LOGO, flashable from the card as any upgrade image is.

## Base

Mainline 6.18, with the SSD202D drivers mainline lacks forward-ported from
[linux-chenxing](https://github.com/linux-chenxing/linux) (Daniel Palmer's
tree, the source of mainline's SigmaStar support; its newest branch is
`mstar_v6_7_rebase`). The patch set stays limited to this SoC and the board.

Mainline 6.18 has the SoC core only: `ARCH_MSTARV7`, the interrupt
controller, timers, GPIO, the MPLL and CPU PLL, RTC, watchdog and the UART
(8250 DesignWare), and a `mstar-infinity2m-ssd202d-miyoo-mini.dts` for the
non-Plus Mini. It boots to a serial console from an initramfs and no
further: there are no clock gates, pin control or storage drivers.

linux-chenxing adds, of what the unit uses:

| Need | chenxing driver |
|---|---|
| clocks: clkgen, gates, LPLL, UPLL, MIU PLL | `clk/mstar/*` |
| pin control | `pinctrl/mstar/pinctrl-msc313*.c` |
| NOR (rootfs on `mtdblock4`, `/config`, `/appconfigs`) | `spi/spi-msc313-isp.c` |
| SD card | `mmc/host/mstar-fcie.c` |
| I2C (AXP223) | `i2c/busses/i2c-msc313e.c` |
| USB (the RTL8188FU) | `usb/host` EHCI, `phy/mstar/phy-msc313-usb.c` |
| DMA | `dma/mstar/*` (BDMA, URDMA, MOVEDMA) |
| audio | `sound/soc/mstar/msc313-bach.c` |
| backlight, ADC | `pwm/pwm-msc313e.c`, `iio/adc/msc313e_sar.c` |

Its DRM driver (`gpu/drm/mstar`) and its GE device are not taken (Display).

## Booting from stock U-Boot

- The kernel goes in the KERNEL partition (mtd1, 2 MiB including the
  64-byte uImage header) as `uImage.xz`, as now: drivers the unit can load
  later are modules, not built in.
- U-Boot passes no device tree: the DTB is appended to the image
  (`ARM_APPENDED_DTB`), and the bootargs come from its ATAGs
  (`ARM_ATAG_DTB_COMPAT`).
- Stock's command line carries vendor options mainline ignores or lacks:
  `LX_MEM` (becomes `mem=` or the DTS's memory node), `mma_heap` and
  `mma_memblock_remove` (MMA, unused), `mmap_reserved=fb,...` (the boot logo's
  memory, which becomes a `reserved-memory` node). The rootfs's own
  `root=/dev/mtdblock4 rootfstype=squashfs` stays.
- The board's DTS is new: `mstar-infinity2m-ssd202d-miyoo-mini-plus.dts`, from
  the Mini's and `device/kernel/infinity2m-miyoo-mini-plus.dts` (the AXP223,
  the panel, keys, the amp GPIO, the card's supplies).

## Stages

Each stage is booted on the `ssd202d` QEMU machine (`qemu/ssd202d`) as far as
the machine models, then on the unit.

1. **Serial shell.** Mainline as it is, the new DTS, an initramfs: the
   console on `ttyS0` from stock U-Boot's uImage boot.
2. **Clocks and pins.** clkgen, the gates and pin control, which everything
   after needs.
3. **NOR.** The ISP SPI-NOR controller and the partitions: the rootfs
   (squashfs, zstd as mainline has it), `/config`, `/appconfigs` (jffs2).
4. **Card.** FCIE: `mount-card`, `store-seed` and `mount-store` come up, as
   the vendor kernel's QEMU boot does now.
5. **Power and input.** I2C and the AXP223 (`axp223-poweroff.c`'s power off,
   charging state), gpio-keys, the PWM backlight.
6. **USB and Wi-Fi.** EHCI and the PHY, then the RTL8188FU on mainline's
   `rtl8xxxu`, replacing `8188fu.ko`. Stock's driver binds `0bda:f179`
   only; `rtl8xxxu` binds the same ID as an RTL8188FU (`8188f.c`, on its
   tested list) and loads `rtlwifi/rtl8188fufw.bin` from linux-firmware,
   which the rootfs carries. `wpa_supplicant` already runs on nl80211 and
   `wifi-up` on `iw`, which mac80211 serves. The chip is powered through the
   AXP223 (`axp_test wifion`), so this needs stage 5. Wi-Fi is the unit's
   only live link after the UART (`ttyS0`): stages 5 and 6 come before
   anything that is not needed to reach it. QEMU models no USB; the first
   test is on the unit.
7. **Display.** `chutney_drm` on mainline DRM (below).
8. **Audio.** BACH (below), replacing `chutney_snd`.

## Display

`chutney_drm` is kept: its userspace API (`DRM_IOCTL_CHUTNEY_GE_*`, the
cached GEM buffers, the overlay ioctl, the `timing` and `colortemp` files)
is what the SDL and SDL3 video drivers, osd, covers and the LVGL tools use
(`chutneyDrmHeaders`). chenxing's DRM is a DT-described component driver
with a different GE interface (a misc device taking dma-buf fds), unfinished
on the Mini, and has no driver for this unit's K101_IM2BVL panel.

Porting it means the current DRM API in place of 4.9's, and the vendor
calls it still makes replaced:

| Vendor | Mainline |
|---|---|
| `mdrv_padmux_active` | pinctrl |
| `mmap_reserved` table (freeing the logo's memory) | a `reserved-memory` node |
| clocks and IRQs from the vendor `sstar,disp`, `sstar,pnl`, `sstar,ge` nodes | chenxing's clkgen bindings, the new DTS's nodes |

The panel's timing and init commands (`panel_k101.h`) and the GOP and
window choices can move into the DTS at the same time. The register writes
(`chutney_disp.c`, `chutney_pnl.c`, `chutney_gop.c`, `chutney_ge.c`) stay as
they are.

## Audio

Both drivers are plain ALSA to userspace (RetroArch through tinyalsa, SDL
through alsa-lib), so the kernel side alone decides. chenxing's
`msc313-bach` is the ASoC shape mainline wants (CPU DAI and codec, regmap
fields, DAPM), with the same playback (S16, mono or stereo, 8 to 48 kHz) and
the same threshold-interrupt DMA scheme as `chutney_snd`. Its capture path
is a stub (the DAPM routes, ADC mux and capture volume are commented out).

The board's card is a `simple-audio-card` node with the amp as a
`simple-audio-amplifier` on its GPIO. Before it replaces `chutney_snd`:

- its init writes checked against `chutney_snd`'s `bach_init_*` tables,
  which are mhal's exact writes for this board;
- the amp and analog power sequence checked for pops (`chutney_snd` powers
  the DAC and amp once at probe and leaves them on);
- its volume control mapped to what the mixer clients set (`chutney_snd`'s
  "Master Playback Volume").

## Open on the unit

- **The switcher from covers is black.** The menu button in a game shows
  the switcher over the paused game. In covers it shows only black: osd
  takes the `covers` service down first (`sys_covers(false)`,
  `packages/osd/src/keys.c`), so the overlay plane is then the only thing on
  screen. osd itself stays up. `chutney_drm`'s handling of a client exiting
  (`chutney_disable`, master set and drop) is unchanged from the 4.9
  version, which leaves the DRM core's behaviour when the primary plane's
  only framebuffer is destroyed (6.18 against 4.9), or drm_log. Not
  confirmed: the next step is to read osd's log and the GOP registers
  (`riu_r`) while the screen is black.
- **Power off does not work.** Reported on the unit; not yet looked at.
- **`lcdvolt` freezes the unit.** The tweak's three AXP writes (`axp 21 a`,
  `axp 10 +02`, `axp 12 +80`) stop it within a second; 4.9 made the same
  writes at every boot. Off on the test card
  (`.tmp_update/config/.lcdvolt.off`).
- **No swap**: `CONFIG_SWAP` is not set.

## The board device tree against stock's

The board file was written by hand from stock's pads and key codes, not
derived from stock's tree. What stock's tree has that ours does not, from a
comparison of every device stock enables (`../onion-peel/stock/devicetree-dts/live.dts`)
with the tree running on the unit. Any of these is a place to look when
something that worked on 4.9 does not.

Dropped from devices in use:

| Device | Stock | Ours | Effect |
|---|---|---|---|
| Keys | `autorepeat` | was missing; restored | Held buttons stepped once; the power hold did nothing |
| Keys | `poll-interval = 100` ms | 10 ms | Changed, not checked |
| I2C1 | `i2c-speed = 3`; the ALPU at 0x3d | no speed carried, no ALPU node | Unknown |
| Sound | playback, capture and mic gain levels | the amp GPIO only | Unknown |

Enabled in stock, no working driver in our kernel (the option is not set):

| Device | Stock | Ours | Effect |
|---|---|---|---|
| CPU frequency | `cpufreq`, voltage-select GPIOs on FUART_CTS and FUART_RTS | `CONFIG_CPU_FREQ` off | Speed and core voltage stay as U-Boot left them |
| RTC | `rtcpwc` registers `rtc0`, sets the system clock at boot | `CONFIG_RTC_CLASS` off | No `/dev/rtc`; `hwclock` fails |
| Watchdog | enabled | `CONFIG_WATCHDOG` off | A hung kernel does not reset |
| Hardware RNG, AES engine | enabled | nodes present, drivers not built | The random pool takes 7 to 10 s to initialise |

Stock's `padmux` table sets every pin's function at boot (33 entries).
Ours sets pins per device, for I2C1, PWM0, the panel's MIPI pins and the SD
card only. In stock's table and not ours, so left as U-Boot set them: the
two CPU voltage-select pins, both ports' USB data pins, the power button's
SAR pin, UART0, the infrared pin, software I2C on GPIO11, JTAG on GPIO6 and
GPIO7, the digital-mic pins.

Enabled in stock and not carried: UART1, UART2 and the fast UART, I2C0, SPI
and `spidev`, both Ethernet MACs, infrared, HDMI, SATA, and the JPEG,
decoder and image-processing blocks (`jpe`, `dec`, `vip`, `dip`). None of
these was checked against what the Miyoo uses; the JPEG, decoder and
image-processing blocks in particular are believed to be in use.

Memory: stock reserves 2 MiB of CMA and a 21 MiB vendor heap; ours 16 MiB
of CMA and no vendor heap, on purpose.

## Left for later

- `mdrv_crypto` (the vendor AES driver) becomes chenxing's
  `msc313-aesdma` or nothing.
- `device/mhal` and the vendor kernel package, once nothing builds them.
- Suspend and the PM51 co-processor (`remoteproc/mstar_pm51.c` in chenxing).
