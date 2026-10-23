{ lib, qemu }:

# alpu.c, when present, adds the ALPU chip model; it is gitignored and never
# published (it carries Miyoo's copy-protection protocol).
(qemu.override { hostCpuTargets = [ "arm-softmmu" ]; minimal = true; }).overrideAttrs (o: {
  pname = "qemu-ssd202d";
  postPatch = (o.postPatch or "") + ''
    cp ${./ssd202d.c} hw/arm/ssd202d.c
    cat >> hw/arm/Kconfig <<'EOF'

    config SSD202D
        bool
        default y
        depends on TCG && ARM
        select A15MPCORE
        select SERIAL_MM
        select SSI_M25P80
        select SD
        select I2C
    EOF
    # The unit's flash, a W25Q128 (JEDEC ef4018).
    sed -i '/INFO("w25q64", *0xef4017/a\    { INFO("w25q128",     0xef4018,      0,  64 << 10, 256, ER_4K) },' hw/block/m25p80.c
    grep -q '"w25q128"' hw/block/m25p80.c
    cp ${./axp223.c} hw/arm/ssd202d-axp223.c
    echo "system_ss.add(when: 'CONFIG_SSD202D', if_true: files('ssd202d.c', 'ssd202d-axp223.c'))" >> hw/arm/meson.build
  '' + lib.optionalString (builtins.pathExists ./alpu.c) ''
    cp ${./alpu.c} hw/arm/ssd202d-alpu.c
    echo "system_ss.add(when: 'CONFIG_SSD202D', if_true: files('ssd202d-alpu.c'))" >> hw/arm/meson.build
  '';
})
