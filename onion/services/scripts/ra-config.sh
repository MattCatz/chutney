# The store's cores and their .info files, network commands (osd talks to
# RetroArch over them), the achivmentsd service as RetroAchievements'
# host and the store RetroArch's drivers (Onion's config names sdl_dingux,
# which it does not have; sound is tinyalsa on card 0, chutney_snd), in
# the card's retroarch.cfg. The paths
# change only with the store, which changes only across a reboot. Anything
# that rewrites retroarch.cfg from Onion's defaults (Tweaks' reset) has the
# card's paths until the next boot.
cat > /tmp/ra-config.cfg << EOM
network_cmd_enable = "true"
libretro_directory = "@deps@/lib/retroarch/cores"
libretro_info_path = "@deps@/share/retroarch/cores"
cheevos_custom_host = "127.0.0.1:8080"
video_driver = "sdl_chutney"
input_driver = "sdl_chutney"
input_joypad_driver = "sdl_chutney"
audio_driver = "tinyalsa"
audio_device = "0,0"
EOM
@onion@/share/chutney/script/patch_ra_cfg.sh /tmp/ra-config.cfg
rm -f /tmp/ra-config.cfg
exit 0
