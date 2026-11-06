{ lib
, buildPackages
, runCommand
, writeScript
, writeText
, cacert
, callPackage
, busybox
, execline
, s6
, miyooBlobs
, onion
, osd
, covers
, charging
, achivmentsd
, lighttpd
, deps
, deps    # what they call (onion-deps)
, chutneySnd   # the line out's ALSA module (device/chutney-snd)
}:

# The store's half of the boot, as services in the store's s6-rc database
# (etc/s6-rc/compiled, which the rootfs switches to once the store is up):
# what stock /etc/profile, /customer/demo.sh and /customer/main do before
# running the card's runtime.sh, then Onion's runtime itself. services.md
# lists them, who brings each up and down, and the ones still to do.
let
  # The rootfs's /bin holds only what the rootfs's own services call: store
  # services name their programs by store path.
  bb = "${busybox}/bin";
  el = "${lib.getBin execline}/bin";
  path = "${onion}/bin:${deps}/bin";
  # A path that does not exist fails the build.
  pin = name: text: runCommand name { inherit text; passAsFile = [ "text" ]; } ''
    cp $textPath $out
    ${buildPackages.python3}/bin/python3 ${../pin.py} ${onion} ${deps} "" $out
    chmod 755 $out
  '';

  # sshd is not stopped, so a stuck unit can still be reached.
  suspendRun = writeScript "suspend-run" ''
    #!${bb}/sh
    export PATH=${path}:${bb}
    for p in /proc/[0-9]*; do
      pid=''${p#/proc/}
      [ "$pid" -gt 2 ] || continue
      [ "$pid" != "$$" ] || continue
      comm=$(cat $p/comm 2>/dev/null) || continue
      case "$comm" in osd|s6-*|sshd|dropbear|sleep) continue ;; esac
      kill -STOP $pid 2>/dev/null
    done
    echo 4 > /sys/class/gpio/export 2>/dev/null
    echo out > /sys/devices/gpiochip0/gpio/gpio4/direction
    echo 0 > /sys/devices/gpiochip0/gpio/gpio4/value
    gov=/sys/devices/system/cpu/cpufreq/policy0/scaling_governor
    cat $gov > /run/suspend.governor
    echo powersave > $gov
    minutes=$(sed -n 's/.*"hibernate":[^0-9]*\([0-9]*\).*/\1/p' /mnt/SDCARD/system.json)
    [ -n "$minutes" ] || minutes=0
    if [ "$minutes" -gt 0 ]; then
      sleep $(( (minutes + 1) * 60 ))
      touch /tmp/.offOrder
      exec poweroff
    fi
    exec sleep infinity
  '';
  suspendFinish = writeScript "suspend-finish" ''
    #!${bb}/sh
    gov=/sys/devices/system/cpu/cpufreq/policy0/scaling_governor
    [ -f /run/suspend.governor ] && cat /run/suspend.governor > $gov
    echo 1 > /sys/devices/gpiochip0/gpio/gpio4/value
    echo 4 > /sys/class/gpio/unexport 2>/dev/null
    for p in /proc/[0-9]*; do
      pid=''${p#/proc/}
      [ "$pid" -gt 2 ] || continue
      kill -CONT $pid 2>/dev/null
    done
    exit 0
  '';
  # Low battery: on every write of /tmp/percBat (osd's), RetroArch is asked
  # to save and quit once the level is at or below battery/exitAt
  lowBattery = writeScript "low-battery" ''
    #!${bb}/sh
    export PATH=${path}:${bb}
    check() {
      level=$(cat /tmp/percBat 2>/dev/null) || return 0
      exit_at=$(cat /mnt/SDCARD/.tmp_update/config/battery/exitAt 2>/dev/null) || return 0
      [ "$level" -gt 0 ] && [ "$exit_at" -gt 0 ] && [ "$level" -le "$exit_at" ] || return 0
      pidof retroarch > /dev/null || return 0
      grep -q '^savestate_auto_save = "true"' /mnt/SDCARD/RetroArch/.retroarch/retroarch.cfg || return 0
      touch /tmp/.lowBat
      printf QUIT | nc -u -w1 127.0.0.1 55355
    }
    while :; do
      [ -f /tmp/percBat ] && check
      inotifyd - /tmp/percBat:cw 2>/dev/null | head -1 > /dev/null || sleep 30
    done
  '';

  # demo.sh's module loading. mmc_core, mmc_block, kdrv_sdmmc, fat and vfat
  # are built in (the rootfs reads the card before this runs); demo.sh's
  # insmods of modules /config does not carry are left out. /dev/mi_* get
  # minors in load order, as demo.sh does. The rootfs's display loaded mhal
  # and chutney_drm, which drives the display and the panel in place of
  # mi_disp, mi_panel, fbdev.ko and /dev/l. Sound is chutney_snd, on mhal
  # too, in place of mi_ao, mi_ai and mi_alsa: ALSA card 0, which RetroArch
  # (tinyalsa) and MainUI's SDL (alsa-lib) open directly.
  # mi_gfx must not load: its first open takes the 2D engine back from chutney_drm.
  # A profile switch reruns oneshots without a down, so each must tolerate
  # what is already loaded or mounted.
  # nothing opens them, and loaded they hold ~1.4 MB (mi_vdec's channel table
  # alone is 960 KB); mi_ipu's accelerator is not on this chip. Screen
  # recording will want mi_venc back, and playback mi_vdec, its vdec_fw/
  # and mi_divp, which it imports.
  # The card is mounted first (load-nls: its vfat wants nls_utf8), so
  # boot-log is already running and each module is logged to the card as
  # it goes in: a hang in an insmod leaves that module's name as the last
  # line of load-modules.log.
  loadNls = writeScript "load-nls" ''
    #!${bb}/sh
    ${bb}/grep -q '^nls_utf8 ' /proc/modules && exit 0
    exec ${bb}/insmod /config/modules/4.9.84/nls_utf8.ko
  '';
  loadModules = writeScript "load-modules" ''
    #!${bb}/sh
    PATH=${bb}
    M=/config/modules/4.9.84
    L=/mnt/SDCARD/.tmp_update/logs/chutney/load-modules.log
    rc=0
    mkdir -p ''${L%/*}
    grep -q '^mi_sys ' /proc/modules || : > $L   # a rerun keeps the boot's log
    log() { read -r up _ < /proc/uptime; echo "$up $*" >> $L; sync; }
    load() {
      m=$1; shift
      grep -q "^$(echo $m | tr - _) " /proc/modules && return 0
      log "$m"
      insmod $M/$m.ko "$@" || { log "$m failed"; echo "load-modules: $m failed" >&2; return 1; }
    }
    for m in msdos ntfs ehci-hcd usb-storage sd_mod mdrv_crypto; do load $m; done
    # no mi_gfx: chutney_drm drives the 2D engine, and mi_gfx's first open
    # would take it back
    load mi_common || rc=1
    if load mi_sys cmdQBufSize=128 logBufSize=0; then
      [ -e /dev/mi_sys ] || mknod /dev/mi_sys c $(awk '$2 == "mi" { print $1 }' /proc/devices) 0
    else
      rc=1
    fi
    [ -e /dev/mi_poll ] || mknod /dev/mi_poll c $(awk '$2 == "mi_poll" { print $1 }' /proc/devices) 0
    log "done, rc $rc"
    exit $rc
  '';

  # chutney_snd, apart from load-modules so that a new build of it is
  # unloaded and loaded again: down waits for nothing holding the card, so
  # what plays through it (onion, osd's mixer) depends on sound.
  loadSound = writeScript "load-sound" ''
    #!${bb}/sh
    L=/mnt/SDCARD/.tmp_update/logs/chutney/load-modules.log
    read -r up _ < /proc/uptime; echo "$up chutney_snd" >> $L
    ${bb}/insmod ${chutneySnd}/modules/4.9.84/chutney_snd.ko && exit 0
    echo "$up chutney_snd failed" >> $L
    exit 1
  '';

  stockTweaks = writeScript "stock-tweaks" ''
    #!${bb}/sh
    echo 3 > /proc/sys/kernel/printk
    echo 12 > /sys/class/gpio/unexport 2> /dev/null
    exit 0
  '';
  wifiModule = writeScript "wifi-module" ''
    #!${bb}/sh
    ${bb}/insmod /mnt/SDCARD/8188fu.ko
    for f in /mnt/SDCARD/boot/*.ko; do [ -e "$f" ] && ${bb}/insmod "$f"; done
    exit 0
  '';

  # Snapshots for a unit without a serial console, read off the FAT with a
  # card reader. The snapshot at shutdown goes to the store partition instead
  # (the FAT is unmounted first) and moves to the FAT at the next boot.
  bootLog = writeScript "boot-log" ''
    #!${bb}/sh
    PATH=${bb}:${path}:/bin
    L=/mnt/SDCARD/.tmp_update/logs/chutney
    S=/mnt/store/log
    snap() {
      d=$1/$2
      rm -rf $d
      mkdir -p $d
      dmesg > $d/dmesg
      cat /run/uncaught-logs/current > $d/s6.log 2>&1
      s6-rc -a list > $d/s6-rc-up 2>&1
      ps > $d/ps
      lsmod > $d/lsmod
      cat /proc/mounts /proc/swaps > $d/mounts
      ifconfig -a > $d/ifconfig 2>&1
      ls -la /tmp > $d/tmp 2>&1
      cat /tmp/percBat > $d/percBat 2>&1
      axp > $d/axp 2>&1
      sync
    }
    mkdir -p $L
    if [ -d $S/shutdown ]; then
      rm -rf $L/last-shutdown
      cp -r $S/shutdown $L/last-shutdown && rm -rf $S/shutdown && sync
    fi
    trap 'snap $S shutdown; exit 0' TERM
    sleep 30 & wait $!
    snap $L 30s
    sleep 90 & wait $!
    snap $L 2min
    sleep 180 & wait $!
    snap $L 5min
    while :; do sleep 2147483647 & wait $!; done
  '';

  # On display timeout charging runs `shutdown`, whose teardown (s6-rc -bD)
  # waits on the lock this boot transaction holds until the service returns:
  # the shutdown on its PATH only flags it, and the service powers off and
  # fails, which ends the transaction.
  chargingBin = runCommand "charging-bin" { } ''
    mkdir -p $out/bin
    printf '#!${bb}/sh\n${bb}/touch /run/charging-off\n' > $out/bin/shutdown
    chmod 755 $out/bin/shutdown
  '';
  chargingScreen = writeScript "charging" ''
    #!${bb}/sh
    PATH=${path}:${bb}:/bin
    [ -e /tmp/no_charging_ui ] && exit 0
    model=$(cat /tmp/deviceModel)
    if [ "$model" = 283 ]; then
      is_charging=$(cat /sys/devices/gpiochip0/gpio/gpio59/value)
    else
      axp_status="0x$(axp 0 | cut -d':' -f2)"
      is_charging=$([ $(($axp_status & 0x4)) -eq 4 ] && echo 1 || echo 0)
    fi
    if [ "$is_charging" = 1 ]; then
      PATH=${chargingBin}/bin:$PATH ${charging}/bin/charging
      if [ -f /run/charging-off ]; then
        [ "$model" = 283 ] && reboot || poweroff   # the Mini has no power-off
        exit 1
      fi
    fi
    touch /tmp/no_charging_ui
    exit 0
  '';

  # retroarch_cfg: the token for replays before RetroArch has logged in
  # through the proxy.
  achdConfig = writeText "achivmentsd.json" (builtins.toJSON {
    proxy_host = "127.0.0.1";
    proxy_port = 8080;
    state_dir = "/mnt/SDCARD/Saves/CurrentProfile/achivmentsd";
    ca_file = "${cacert}/etc/ssl/certs/ca-bundle.crt";
    retroarch_cfg = "/mnt/SDCARD/RetroArch/.retroarch/retroarch.cfg";
  });

  udhcpcScript = pin "udhcpc.script" (builtins.readFile ./udhcpc.script);

  script = name: pin name (''
    #!${bb}/sh
    PATH=${path}:${bb}:/bin
  '' + builtins.readFile (./scripts + "/${name}.sh"));
  oneshot = name: dependencies: { type = "oneshot"; up = "${script name}"; inherit dependencies; };
  mountOnce = dir: args: "${el}/if -t -n { ${bb}/mountpoint -q ${dir} } ${bb}/mount ${args} ${dir}";

  db = callPackage ../../device/rootfs/services.nix {
    display = true;   # the rootfs's display stays up in this database
    extra = {
      mount-appconfigs = { type = "oneshot"; up = mountOnce "/appconfigs" "-t jffs2 mtd:appconfigs"; };
      load-nls = { type = "oneshot"; up = "${loadNls}"; dependencies = [ "mount-proc" "mount-config" ]; };
      mount-sdcard = {
        type = "oneshot";
        up = mountOnce "/mnt/SDCARD" "-t vfat -o iocharset=utf8,dirsync /dev/mmcblk0p1";
        dependencies = [ "load-nls" ];
      };
      load-modules = {
        type = "oneshot";
        up = "${loadModules}";
        dependencies = [ "mount-proc" "mount-config" "mdevd-coldplug" "display" "mount-sdcard" ];
      };
      sound = {
        type = "oneshot";
        up = "${loadSound}";
        down = "${bb}/rmmod chutney_snd";
        dependencies = [ "load-modules" ];
      };
      stock-tweaks = { type = "oneshot"; up = "${stockTweaks}"; dependencies = [ "mount-proc" "mount-sys" ]; };
      axp-poweron = { type = "oneshot"; up = "${miyooBlobs}/bin/axp_test poweron"; dependencies = [ "load-modules" ]; };
      wifi-module = { type = "oneshot"; up = "${wifiModule}"; dependencies = [ "mount-sdcard" ]; };
      loopback = { type = "oneshot"; up = "${bb}/ifconfig lo up"; };
      boot-log = { type = "longrun"; run = "${bootLog}"; dependencies = [ "mount-sdcard" ]; };

      # What runtime.sh's main() set up before its loop (runtime-s6.sh is
      # what is left of it). Each exits 0 whatever happens: a failed step
      # must not keep the UI from starting.
      device-info = oneshot "device-info" [ "mount-tmp" "load-modules" ];
      screen-resolution = oneshot "screen-resolution" [ "mount-tmp" "load-modules" ];
      launcher-sync = {
        type = "oneshot";
        up = "${el}/foreground { ${el}/export PATH ${path}:/bin ${onion}/share/chutney/script/chutney-sync.sh } ${el}/exit 0";
        dependencies = [ "mount-sdcard" ];
      };
      clear-logs = oneshot "clear-logs" [ "mount-sdcard" ];
      swap = oneshot "swap-up" [ "mount-sdcard" ] // { down = "${bb}/swapoff /mnt/SDCARD/cachefile"; };
      settings = oneshot "settings-up" [ "mount-sdcard" "mount-appconfigs" "device-info" ]
        // { down = "${script "settings-down"}"; };
      backlight = oneshot "backlight" [ "settings" "mount-sys" ];
      lcdvolt = oneshot "lcdvolt" [ "device-info" "mount-sdcard" ];
      clock = oneshot "clock" [ "mount-sdcard" ] // { down = "${script "clock-down"}"; };
      theme = oneshot "theme" [ "settings" "clear-logs" ];
      boot-flags = oneshot "boot-flags" [ "mount-sdcard" ];
      ra-config = oneshot "ra-config" [ "mount-sdcard" "mount-tmp" ];
      # blue_light.sh has no #!, so sh runs it. Not in onion's dependencies,
      # so its fade does not hold up the UI.
      blue-light = {
        type = "oneshot";
        up = ''
          ${el}/export PATH ${path}:${bb}
          ${el}/foreground { ${bb}/sh ${onion}/share/chutney/script/blue_light.sh check }
          ${el}/exit 0'';
        dependencies = [ "mount-sdcard" "clock" "load-modules" ];
      };

      charging = {
        type = "oneshot";
        up = "${chargingScreen}";
        dependencies = [ "mount-sdcard" "device-info" "settings" "load-modules" "lcdvolt" "backlight" ];
      };
      # After the charging screen, which reads the power button itself.
      osd = {
        type = "longrun";
        run = ''
          ${el}/export PATH ${path}:${bb}
          ${el}/cd /mnt/SDCARD/.tmp_update
          ${osd}/bin/osd'';
        dependencies = [ "device-info" "screen-resolution" "settings" "clear-logs" "charging" "sound" ];
      };
      # Sleep, as osd asks for it on the power button or the idle timer.
      # Down (the power button again) resumes.
      suspend = {
        type = "longrun";
        boot = false;
        run = "${suspendRun}";
        finish = "${suspendFinish}";
        dependencies = [ "osd" ];
      };
      blue-light-schedule = {
        type = "longrun";
        run = ''
          ${el}/export PATH ${path}:${bb}
          ${el}/cd /mnt/SDCARD/.tmp_update
          ${el}/loopwhilex
          ${el}/foreground { ${el}/if -n { ${bb}/test -f /mnt/SDCARD/.tmp_update/config/.blf } ${bb}/sh ${onion}/share/chutney/script/blue_light.sh check }
          ${bb}/sleep 15'';
        dependencies = [ "blue-light" "settings" ];
      };
      low-battery = {
        type = "longrun";
        run = "${lowBattery}";
        dependencies = [ "osd" ];
      };
      # RetroArch's RetroAchievements traffic, through ra-config's
      # cheevos_custom_host
      achivmentsd = {
        type = "longrun";
        run = "${achivmentsd}/bin/achivmentsd -c ${achdConfig}";
        dependencies = [ "mount-sdcard" "loopback" ];
      };

      # Networking: MainUI's Wi-Fi switch brings these up and down itself
      # (net, patched into its binary); network-sync.sh brings them in line
      # with system.json and Tweaks' flags at boot, on every system.json
      # write (network-watch) and for Tweaks. None of it is in default.
      network-watch = {
        type = "longrun";
        run = "${script "network-watch"}";
        dependencies = [ "settings" "mount-appconfigs" "wifi-module" "boot-flags" "clear-logs" ];
      };
      wifi = oneshot "wifi-up" [ "wifi-module" ] // { boot = false; down = "${script "wifi-down"}"; };
      wpa_supplicant = {
        type = "longrun";
        boot = false;
        run = "${miyooBlobs}/bin/wpa_supplicant -D nl80211 -i wlan0 -c /appconfigs/wpa_supplicant.conf";
        dependencies = [ "wifi" "mount-appconfigs" ];
      };
      udhcpc = {
        type = "longrun";
        boot = false;
        run = "${bb}/udhcpc -f -i wlan0 -s ${udhcpcScript}";
        dependencies = [ "wifi" "mount-appconfigs" ];
      };
      ntp = oneshot "ntp" [ "udhcpc" ] // { boot = false; };
      # after ntp: TLS and the replay's backdate both want the real time; a
      # failed ntp stays down, and the next network-sync retries both
      achivmentsd-sync = oneshot "achivmentsd-sync" [ "ntp" "achivmentsd" ] // { boot = false; };
      ssh-keys = oneshot "ssh-keys" [ "mount-sdcard" "mount-tmp" ];
      sshd = { type = "longrun"; boot = false; run = "${script "sshd"}"; dependencies = [ "wifi" "ssh-keys" ]; };

      # The UI session: what is left of runtime.sh (runtime-s6.sh), restarted
      # by s6 when it returns. SDL's audio (MainUI, the SDL games) opens the
      # card through alsa-lib's plug: its "default" is dmix, which wants an
      # mmap-able card, and chutney_snd has copy ops only. /bin/sh (the rootfs's ash) runs it, the store's
      # busybox supplies the applets Onion's scripts call. Going down, s6
      # signals runtime.sh alone: finish stops what it started, by its
      # process group (run's pid, recorded since s6 does not pass it), before
      # the services it depends on go down.
      onion = {
        type = "longrun";
        run = ''
          ${el}/cd /
          ${el}/export PATH ${covers}/bin:${path}:/bin
          ${el}/export SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE plughw:0,0
          /bin/sh -c "echo $$ > /run/onion.pgid && exec /bin/sh ${onion}/share/chutney/runtime.sh"'';
        finish = "${script "onion-finish"}";
        timeout-finish = 15000;
        dependencies = uiDependencies;
        boot = false;   # covers' in its place; never both up, they hold the screen
      };

      # games supervises its instances (s6-instance-maker's run: an s6-svscan
      # on instance/); covers, the launcher, creates one and exits, staying
      # down (s6-svc -O) until the instance's finish brings it up. s6-rc's
      # live copy of the service directory leaves out the empty instance/ and
      # instances/, and keeps the store's read-only template, which every
      # instance copies and must write its supervise/ into.
      games = {
        type = "longrun";
        run = ''
          ${el}/foreground { ${bb}/mkdir -p instance instances }
          ${el}/foreground { ${bb}/chmod -R u+w template }
          ${el}/fdmove -c 2 1 ${s6}/bin/s6-svscan -d3 -c4 -- instance'';
        notification-fd = 3;
        template = gameTemplate;
        dependencies = uiDependencies;
      };
      covers = {
        type = "longrun";
        run = uiEnv + ''
          ${el}/export COVERS_SUPERVISED 1
          ${covers}/bin/covers'';
        dependencies = uiDependencies ++ [ "games" ];
      };
    };
  };

  # Arguments: the instance name to run, exit code, signal and name to
  # finish. SDL's audio opens the card through alsa-lib's plug, not its dmix
  # "default".
  # code, signal and name to finish.
  uiEnv = ''
    ${el}/export PATH ${covers}/bin:${path}:/bin
    ${el}/export SDL_AUDIO_ALSA_DEFAULT_PLAYBACK_DEVICE plughw:0,0
  '';
  gameTemplate = runCommand "game-template" { } ''
    mkdir $out
    cat > $out/run <<'EOF'
    #!${el}/execlineb -S1
    ${uiEnv}
    ${covers}/bin/covers --run $1
    EOF
    cat > $out/finish <<'EOF'
    #!${el}/execlineb -S3
    ${uiEnv}
    ${covers}/bin/covers --ended $3 $1 $2
    EOF
    sed -i 's/^    //' $out/run $out/finish
    chmod 755 $out/run $out/finish
    echo 15000 > $out/timeout-finish
  '';
  uiDependencies = [
    "mount-tmp" "mount-devpts" "mount-appconfigs" "mount-sdcard" "load-modules" "sound"
    "stock-tweaks" "axp-poweron" "wifi-module" "loopback"
    "device-info" "screen-resolution" "launcher-sync" "clear-logs" "swap" "settings" "backlight"
    "lcdvolt" "clock" "theme" "boot-flags" "ra-config" "osd" "charging"
  ];

  switch = script "chutney-switch";
in
runCommand "chutney-store-services" { } ''
  # Paths into onion and onion-deps written into the services themselves
  # are only strings to Nix: each has to exist.
  paths=$(grep -rhoa -E '(${onion}|${deps})/[A-Za-z0-9._/+-]*' ${db}/ | sort -u)
  [ -n "$paths" ]
  for p in $paths; do
    [ -e "$p" ] || { echo "$p does not exist" >&2; exit 1; }
  done
  mkdir -p $out/etc/s6-rc $out/bin
  ln -s ${db} $out/etc/s6-rc/compiled
  ln -s ${switch} $out/bin/chutney-switch
''
