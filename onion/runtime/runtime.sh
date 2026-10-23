#!/bin/sh
# Chutney's fork of Onion's .tmp_update/runtime.sh (rev 3cdfc884): the UI
# session the onion s6 service runs. Auto-launch and the MainUI/game/switcher
# loop are Onion's; its boot screen (U-Boot's logo stays up until MainUI
# draws), card-side startup and checkoff script hooks are not carried. What
# its main() set up and started before the loop (device facts, swap,
# settings, backlight, clock, the charging screen, daemons, networking) is s6
# services (onion/services/services.md). Paths are pin.py's placeholders, as
# shell-paths.sed writes them into Onion's other scripts.
sysdir=/mnt/SDCARD/.tmp_update
miyoodir=/mnt/SDCARD/miyoo
unset LD_LIBRARY_PATH
export PATH="@path@:$PATH"

logfile=$(basename "$0" .sh)
. @onion@/share/chutney/script/log.sh

screen_resolution="640x480"

main() {
    DEVICE_ID=$(cat /tmp/deviceModel)
    export DEVICE_ID
    screen_resolution=$(cat /tmp/screen_resolution)

    touch /tmp/is_booting

    cd $sysdir

    rm /tmp/.offOrder 2> /dev/null
    HOME=/mnt/SDCARD/RetroArch/

    # Detect if MENU button is held
    detectKey 1
    menu_pressed=$?

    if [ $menu_pressed -eq 0 ]; then
        rm -f "$sysdir/cmd_to_run.sh" 2> /dev/null
    fi

    rm -rf /tmp/is_booting

    # Auto launch
    if [ ! -f $sysdir/config/.noAutoStart ]; then
        state_change check_game
    else
        rm -f "$sysdir/cmd_to_run.sh" 2> /dev/null
    fi

    # Only launch startup app if not quick switching
    if [ ! -f /tmp/quick_switch ]; then
        startup_app=$(cat $sysdir/config/startup/app)

        if [ $startup_app -eq 1 ]; then
            log "\n\n:: STARTUP APP: GameSwitcher\n\n"
            touch $sysdir/.runGameSwitcher
        elif [ $startup_app -eq 2 ]; then
            log "\n\n:: STARTUP APP: RetroArch\n\n"
            echo "retroarch -v" > $sysdir/cmd_to_run.sh
            touch /tmp/quick_switch
        elif [ $startup_app -eq 3 ]; then
            log "\n\n:: STARTUP APP: AdvanceMENU\n\n"
            touch /tmp/run_advmenu
        fi
    fi

    state_change check_switcher
    set_startup_tab
    # Main runtime loop
    while true; do
        state_change check_main_ui
        state_change check_game_menu
        state_change check_game
        state_change check_switcher
    done
}

state_change() {
    log "state change: $1"
    check_networking
    : > /tmp/state_changed
    sync
    eval "$1"
}

set_prev_state() {
    echo "$1" > /tmp/prev_state
}

# Builtins only: every fork on the way to a game costs 5-20 ms here.
# read_file VAR FILE: FILE's lines into VAR, as $(cat FILE) gives them.
read_file() {
    _rf=
    _rf_n=
    if [ -f "$2" ]; then
        while IFS= read -r _rf_l || [ -n "$_rf_l" ]; do
            _rf="$_rf$_rf_n$_rf_l"
            _rf_n='
'
        done < "$2"
    fi
    while :; do
        case $_rf in *'
') _rf=${_rf%?} ;; *) break ;; esac
    done
    eval "$1=\$_rf"
}

# file_has FILE STRING: whether a line of FILE contains STRING
file_has() {
    [ -f "$1" ] || return 1
    while IFS= read -r _fh_l || [ -n "$_fh_l" ]; do
        case $_fh_l in *"$2"*) return 0 ;; esac
    done < "$1"
    return 1
}

check_main_ui() {
    if [ ! -f $sysdir/cmd_to_run.sh ]; then
        if [ -f /tmp/run_advmenu ]; then
            rm /tmp/run_advmenu
            @bin@/adv/run_advmenu.sh
        else
            launch_main_ui
        fi

        check_off_order "End"
    fi
}

launch_main_ui() {
    log "\n:: Launch MainUI"

    cd $sysdir

    # Generate battery percentage image
    mainUiBatPerc

    # Hide any new recents if applicable
    check_hide_recents

    # Ensure we've mounted the correct MainUI binary
    mount_main_ui

    start_audioserver

    mute_theme_bgm

    # MainUI launch
    cd $miyoodir/app
    PATH="$PATH" \
        \
        \
        $mainui_bin 2>&1 > /dev/null

    # Merge the last game launched into the recent list
    check_hide_recents

    @bin@/freemma
    mv -f /tmp/cmd_to_run.sh $sysdir/cmd_to_run.sh
    if file_has $sysdir/cmd_to_run.sh libpadsp.so; then
        sed -i 's#LD_PRELOAD[=][^ ]*libpadsp[.]so ##' $sysdir/cmd_to_run.sh 2> /dev/null
    fi

    set_prev_state "mainui"
}

check_game_menu() {
    if [ ! -f /tmp/launch_alt ]; then
        return
    fi

    rm -f /tmp/launch_alt

    if [ ! -f $sysdir/cmd_to_run.sh ]; then
        return
    fi

    launch_game_menu
}

launch_game_menu() {
    log "\n\n:: GLO\n\n"

    cd $sysdir
    @onion@/share/chutney/script/game_list_options.sh

    if [ $? -ne 0 ]; then
        log "\n\n< Back to MainUI\n\n"
        rm -f $sysdir/cmd_to_run.sh 2> /dev/null
        check_off_order "End"
    fi
}

check_game() {
    # Game launch
    if [ -f $sysdir/cmd_to_run.sh ]; then
        launch_game
    fi
}

check_is_game() {
    case $1 in *retroarch/cores* | */../../Roms/* | */mnt/SDCARD/Roms/*) return 0 ;; esac
    return 1
}

change_resolution() {
    res_x=""
    res_y=""

    if [ -n "$1" ]; then
        res_x=$(echo "$1" | cut -d 'x' -f 1)
        res_y=$(echo "$1" | cut -d 'x' -f 2)
    else
        res_x=$(echo "$screen_resolution" | cut -d 'x' -f 1)
        res_y=$(echo "$screen_resolution" | cut -d 'x' -f 2)
    fi
    log "Changing resolution to $res_x x $res_y"

    bootScreen clear

    fbset -g "$res_x" "$res_y" "$res_x" "$((res_y * 2))" 32
    # inform osd of the resolution change
    s6-svc -1 /run/service/osd
}

launch_game() {
    log "\n:: Launch game"
    read_file cmd $sysdir/cmd_to_run.sh
    read_file TZ_VALUE "$sysdir/config/.tz"

    is_game=0
    rompath=""
    romext=""
    romcfgpath=""
    retroarch_core=""
    full_resolution_path=""
    launch_script=""

    start_audioserver
    save_settings

    if check_is_game "$cmd"; then
        # Extract rom path: what follows the first '" "', less the closing quote
        case $cmd in
            *'" "'*) rompath=${cmd#*'" "'} ;;
            *) rompath=${cmd#??} ;;
        esac
        rompath=${rompath%?}

        # Check for custom launch script
        case $rompath in
            *:*)
                launch_script=${rompath%%:*}
                rompath=${rompath#*:}
                rompath=${rompath%%:*}
                echo "\"$launch_script\" \"$rompath\"" > $sysdir/cmd_to_run.sh
                ;;
        esac

        orig_path="$rompath"
        romext=${rompath##*/}
        romext=${romext##*.}
        case $romext in *[A-Z]*) romext=$(echo "$romext" | tr A-Z a-z) ;; esac

        if [ "$romext" != "miyoocmd" ]; then
            # Resolve real path
            if [ -f "$rompath" ]; then
                rompath=$(realpath "$rompath")
            fi

            # Update cmd_to_run with resolved path: its last quoted word
            if [ "$rompath" != "$orig_path" ]; then
                read_file temp $sysdir/cmd_to_run.sh
                case $temp in *\") temp=${temp%\"*\"} ;; esac
                echo "$temp\"$rompath\"" > $sysdir/cmd_to_run.sh
            fi

            # Game config path
            romcfgpath=${rompath##*/}
            romcfgpath="${rompath%/*}/.game_config/${romcfgpath%."$romext"}.cfg"
            log "rompath: $rompath (ext: $romext)"
            log "romcfgpath: $romcfgpath"
            is_game=1
        fi
    fi

    full_resolution_path=""
    if [ -f /tmp/new_res_available ]; then
        full_resolution_path="$(get_full_resolution_path)"
    fi

    if [ -z "$launch_script" ]; then
        # the first quoted word
        case $cmd in
            *\"*)
                launch_script=${cmd#*\"}
                launch_script=${launch_script%%\"*}
                ;;
        esac
    fi

    if [ $is_game -eq 1 ]; then
        if is_retroarch_launcher "$launch_script"; then
            # Override core if needed
            override_game_core "$romcfgpath" "$launch_script"
        fi

        # Handle dollar sign
        case $rompath in
            *'$'*)
                read_file temp $sysdir/cmd_to_run.sh
                echo "$temp" | sed 's/\$/\\\$/g' > $sysdir/cmd_to_run.sh
                ;;
        esac

        # Network servers down for maximum performance (back after the game
        # through network_changed)
        if [ ! -f $sysdir/config/.keepServicesAlive ]; then
            s6-rc -b -d change sshd
        fi

        # nothing waits on it; its SQLite write on the card takes ~50 ms
        playActivity start "$rompath" &
    fi

    # Prevent quick switch loop
    [ -f /tmp/quick_switch ] && rm -f /tmp/quick_switch
    [ -f /tmp/force_auto_load_state ] && rm -f /tmp/force_auto_load_state

    if [ -f $sysdir/config/.logging ]; then
        log "----- COMMAND:"
        read_file temp $sysdir/cmd_to_run.sh
        log "$temp"
    fi

    if [ $is_game -eq 0 ] || [ -f "$rompath" ]; then
        if [ "$romext" == "miyoocmd" ]; then
            @onion@/share/chutney/script/remove_last_recent_entry.sh
            emupath=$(dirname $(echo "$cmd" | awk '{ gsub(/"/, "", $2); st = index($2,".."); if (st) { print substr($2,0,st) } else { print $2 } }'))
            cd "$emupath"
            chmod a+x "$rompath"
            "$rompath" "$rompath" "$emupath"
            retval=$?
        else
            # Change resolution if needed
            if [ -f /tmp/new_res_available ] && [ -f "$full_resolution_path" ]; then
                log "Found full_resolution file, changing resolution to 560p"
                change_resolution
            fi

            if [ $is_game -eq 1 ] && [ ! -f /tmp/new_res_available ]; then
                sync
            fi

            # GAME LAUNCH (retroarch.cfg's store paths: the ra-config service)
            cd /mnt/SDCARD/RetroArch

            # make the cmd_to_run shell env aware of the new timezone
            TZ="$TZ_VALUE" $sysdir/cmd_to_run.sh
            retval=$?

            if [ -f /tmp/new_res_available ]; then
                # Restore resolution
                change_resolution "640x480"
            fi

            if [ $is_game -eq 1 ] && [ ! -f /tmp/.offOrder ] && [ -f /tmp/.displaySavingMessage ]; then
                rm /tmp/.displaySavingMessage
                sync
            fi
        fi
    else
        retval=404
    fi

    log "cmd retval: $retval"

    launch_game_postprocess $is_game "$launch_script" "$rompath"
}

# is_retroarch_launcher SCRIPT: whether SCRIPT, or a script it execs (the
# card's launchers are shims to the store's), names a RetroArch core
is_retroarch_launcher() {
    [ -f "$1" ] || return 1
    file_has "$1" retroarch/cores && return 0
    while IFS= read -r _irl || [ -n "$_irl" ]; do
        case $_irl in
            'exec '*)
                _irl=${_irl#exec }
                _irl=${_irl#"${_irl%%[! 	]*}"}
                file_has "${_irl%%[ 	]*}" retroarch/cores && return 0
                ;;
        esac
    done < "$1"
    return 1
}

override_game_core() {
    romcfgpath="$1"
    launch_path="$2"

    retroarch_core=""

    # Determine the appropriate appendconfig
    if [ -f /tmp/reset_game ]; then
        echo -e "savestate_auto_load = \"false\"\nconfig_save_on_exit = \"false\"\n" > /tmp/reset.cfg
        appendconfig="/tmp/reset.cfg"
        rm /tmp/reset_game
    elif [ -f /tmp/force_auto_load_state ]; then
        echo -e "savestate_auto_load = \"true\"\nconfig_save_on_exit = \"false\"\n" > /tmp/auto_load_state.cfg
        appendconfig="/tmp/auto_load_state.cfg"
        rm /tmp/force_auto_load_state
    else
        appendconfig=""
    fi

    # Extract the core name from the ROM's config file
    if [ -f "$romcfgpath" ]; then
        romcfg=$(cat "$romcfgpath")
        retroarch_core=$(get_info_value "$romcfg" core)
    fi

    # Check if core override is specified in the ROM's config
    if [ ! -z "$retroarch_core" ]; then
        corepath="@deps@/lib/retroarch/cores/$retroarch_core.so"
        log "Overriding core to: $retroarch_core"

        if [ -f "$corepath" ]; then
            if [ -z "$appendconfig" ]; then
                # No appendconfig needed
                echo "retroarch -v -L \"$corepath\" \"$rompath\"" > $sysdir/cmd_to_run.sh
            else
                # Inject appendconfig directly into the final runtime command
                echo "retroarch -v --appendconfig \"$appendconfig\" -L \"$corepath\" \"$rompath\"" > $sysdir/cmd_to_run.sh
            fi
            return 0 # Success
        else
            log "Specified core not found: $corepath"
        fi
    fi

    [ -n "$appendconfig" ] && export RA_APPENDCONFIG="$appendconfig"
}

cleanup_appendconfig() {
    unset RA_APPENDCONFIG
    launch_path="$1"

    if [ ! -f /tmp/quick_switch ]; then
        # Cleanup `cmd_to_run.sh` by removing any existing appendconfig
        if [ -f "$sysdir/cmd_to_run.sh" ]; then
            cmd=$(cat $sysdir/cmd_to_run.sh)
            if echo "$cmd" | grep -q "/tmp/reset.cfg"; then
                echo "$cmd" | sed 's/ --appendconfig \"\/tmp\/reset.cfg\"//g' > $sysdir/cmd_to_run.sh
            elif echo "$cmd" | grep -q "/tmp/auto_load_state.cfg"; then
                echo "$cmd" | sed 's/ --appendconfig \"\/tmp\/auto_load_state.cfg\"//g' > $sysdir/cmd_to_run.sh
            fi
        fi
    fi

    # Clean up launch_path: Remove explicit appendconfig paths
    if [ -w "$launch_path" ]; then
        if grep -q '/tmp/reset.cfg' "$launch_path"; then
            sed -i 's| --appendconfig "/tmp/reset.cfg"||g' "$launch_path"
            log "Removed /tmp/reset.cfg from $launch_path"
        elif grep -q '/tmp/auto_load_state.cfg' "$launch_path"; then
            sed -i 's| --appendconfig "/tmp/auto_load_state.cfg"||g' "$launch_path"
            log "Removed /tmp/auto_load_state.cfg from $launch_path"
        fi
    fi
}

launch_game_postprocess() {
    is_game=$1
    launch_path="$2"
    rompath="$3"

    # Reset CPU frequency
    echo ondemand > /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor

    # Reset flags
    rm /tmp/stay_awake 2> /dev/null

    # TIMER END + SHUTDOWN CHECK
    if [ $is_game -eq 1 ]; then
        cd $sysdir
        playActivity stop "$rompath"

        # Remove appended configs
        cleanup_appendconfig "$launch_path"

        if [ -f /tmp/.lowBat ]; then
            bootScreen lowBat
            sleep 3
            touch /tmp/.offOrder
        fi

        # Reset networking if needed
        if [ ! -f "$sysdir/config/.keepServicesAlive" ]; then
            for service in ssh; do
                if [ -f "$sysdir/config/.${service}State" ]; then
                    touch /tmp/network_changed
                    break
                fi
            done
        fi

        set_prev_state "game"
        check_off_order "End_Save"
    else
        set_prev_state "app"
        check_off_order "End"
    fi
}

get_full_resolution_path() {
    if [ -f /tmp/new_res_available ]; then
        # Check if the program to be launched supports 560p
        # Different programs need different checks (Apps vs Ports vs the rest)
        if grep -qF "/mnt/SDCARD/App/" $sysdir/cmd_to_run.sh; then
            # ----- App launch ----- #

            echo "$(cat $sysdir/cmd_to_run.sh | cut -d' ' -f 2 | sed 's/;/\/full_resolution/')"

        elif grep -qF "/mnt/SDCARD/Roms/PORTS/" $sysdir/cmd_to_run.sh; then
            # ----- Port launch ----- #

            dot_port_path=$(grep -o '\/mnt\/SDCARD\/Roms\/PORTS.*\.port' $sysdir/cmd_to_run.sh)

            if grep -qF "FullResolution=1" "$dot_port_path"; then
                # Look for FullResolution=1 in the .port file
                # set full_resolution_path to a file that will always exist
                echo "/tmp/new_res_available"
            fi

        else
            # ----- Everything else ----- #
            echo "$(grep -o '".*launch\.sh"' $sysdir/cmd_to_run.sh | sed 's/"//g; s/launch\.sh/full_resolution/')"
        fi
    fi
}

get_info_value() {
    echo "$1" | grep "$2\b" | awk '{split($0,a,"="); print a[2]}' | awk -F'"' '{print $2}' | tr -d '\n'
}

check_switcher() {
    if [ -f $sysdir/.runGameSwitcher ]; then
        launch_switcher
    elif [ -f /tmp/quick_switch ]; then
        # Quick switch
        rm -f /tmp/quick_switch
    else
        # Return to MainUI
        rm $sysdir/cmd_to_run.sh 2> /dev/null
        sync
    fi

    check_off_order "End"
}

# osd shows the switcher once MainUI has gone and drops the flag when the
# user has chosen (a launch command for a resume, none for the menu)
launch_switcher() {
    log "\n:: Launch switcher"
    cd $sysdir
    start_audioserver
    while [ -f $sysdir/.runGameSwitcher ]; do sleep 0.2; done
    set_prev_state "switcher"
    sync
}

check_off_order() {
    if [ -f /tmp/.offOrder ]; then
        touch /tmp/shutting_down

        # the pot draining (packages/draining) where Onion showed
        # bootScreen's End screens; it stays up to s6's final kill
        @bin@/draining &
        sleep 1 # Allow the screen to come up
        shutdown
    fi
}

recentlist=/mnt/SDCARD/Roms/recentlist.json
recentlist_hidden=/mnt/SDCARD/Roms/recentlist-hidden.json
recentlist_temp=/tmp/recentlist-temp.json

check_hide_recents() {
    # Hide recents on
    if [ ! -f $sysdir/config/.showRecents ]; then
        # Hide recents by removing the json file
        if [ -f $recentlist ]; then
            cat $recentlist $recentlist_hidden > $recentlist_temp
            mv -f $recentlist_temp $recentlist_hidden
            rm -f $recentlist
        fi
    else
        # Restore recentlist
        if [ -f $recentlist_hidden ]; then
            cat $recentlist $recentlist_hidden > $recentlist_temp
            mv -f $recentlist_temp $recentlist
            rm -f $recentlist_hidden
        fi
    fi
    sync
}

mount_main_ui() {
    mainui_mode=$([ -f $sysdir/config/.showExpert ] && echo "expert" || echo "clean")
    mainui_bin=@deps@/libexec/mainui/$DEVICE_ID-$mainui_mode/MainUI
}

mute_theme_bgm() {
    system_theme="$(@bin@/jsonval theme)"
    bgm_file="${system_theme}sound/bgm.mp3"
    muted_bgm_file="${system_theme}sound/bgm_muted.mp3"

    if [ -f "$sysdir/config/.bgmMute" ]; then
        if [[ -f "$bgm_file" ]]; then
            mv -f "$bgm_file" "$muted_bgm_file"
        fi
    else
        if [[ -f "$muted_bgm_file" ]]; then
            mv -f "$muted_bgm_file" "$bgm_file"
        fi
    fi
}

device_uuid=$(cat /tmp/deviceSN)
device_settings="/mnt/SDCARD/.tmp_update/config/system/$device_uuid.json"

save_settings() {
    if [ -f /mnt/SDCARD/system.json ]; then
        cp -f /mnt/SDCARD/system.json "$device_settings"
    fi
}

set_startup_tab() {
    startup_tab=0
    if [ -f $sysdir/config/startup/tab ]; then
        startup_tab=$(cat $sysdir/config/startup/tab)
    fi

    cd $sysdir
    setState "$startup_tab"
}

start_audioserver() {
    s6-svc -u -wu /run/service/audioserver
}

check_networking() {
    [ -f /tmp/network_changed ] || return 0
    rm /tmp/network_changed
    @onion@/share/chutney/script/network/network-sync.sh
}

if [ -f $sysdir/config/.logging ]; then
    main
else
    main 2>&1 > /dev/null
fi
