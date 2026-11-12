{ lib
, stdenv
, fetchurl
, cc
, bc
, bison
, flex
, perl
, openssl
, xz
, ubootTools
, kmod
}:

# Mainline 6.18 for the Miyoo Mini Plus (kernel.md), with the SSD202D drivers
# mainline lacks taken from linux-chenxing.
let
  version = "6.18.54";

  dtb = "mstar-infinity2m-ssd202d-miyoo-mini-plus";
  # stock U-Boot loads the uImage payload here and jumps to it
  loadAddr = "0x20008000";

  mk = "make ARCH=arm CROSS_COMPILE=${cc.targetPrefix}";
in
stdenv.mkDerivation {
  pname = "linux-mainline-miyoo-mini-plus";
  inherit version;

  src = fetchurl {
    url = "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${version}.tar.xz";
    sha256 = "1b5c7v7vxl27z3xrdnqxgyzdv2b8xy464majpv8bn0l1vl10pwwx";
  };

  # the EHCI core's hooks for the MStar controller's register layout
  # (linux-chenxing's, gated on the Faraday flags)
  patches = [ ./ehci-faraday.patch ];

  # chenxing/ is linux-chenxing (branch mstar_v6_7_rebase, a520c44b) kept on
  # 6.18's APIs. Its DTS include files and its clock, pin and GPIO drivers go
  # together, the DTS's bindings being those drivers'.
  postPatch = ''
    cp -r --no-preserve=mode ${./chenxing}/. .
    cp ${./. + "/${dtb}.dts"} arch/arm/boot/dts/sigmastar/${dtb}.dts
    echo 'dtb-$(CONFIG_ARCH_MSTARV7) += ${dtb}.dtb' >> arch/arm/boot/dts/sigmastar/Makefile

    echo 'obj-y += mstar/' >> drivers/pinctrl/Makefile
    echo 'source "drivers/pinctrl/mstar/Kconfig"' >> drivers/pinctrl/Kconfig
    echo 'obj-y += mstar/' >> drivers/dma/Makefile
    echo 'source "drivers/dma/mstar/Kconfig"' >> drivers/dma/Kconfig

    echo 'obj-$(CONFIG_GPIO_MSC313_PM) += gpio-msc313-pm.o' >> drivers/gpio/Makefile
    cat >> drivers/gpio/Kconfig <<'EOF'

    config GPIO_MSC313_PM
    	bool "MStar MSC313 PM GPIO support"
    	depends on GPIOLIB && ARCH_MSTARV7
    	select GPIOLIB_IRQCHIP
    EOF

    echo 'obj-$(CONFIG_SSD20XD_GPI) += irq-ssd20xd-gpi.o' >> drivers/irqchip/Makefile
    echo 'obj-$(CONFIG_MSC313_PM_INTC) += irq-msc313-pm-intc.o irq-msc313-pm-wakeup.o' >> drivers/irqchip/Makefile
    cat >> drivers/irqchip/Kconfig <<'EOF'

    config SSD20XD_GPI
    	bool "SigmaStar SSD20xD GPIO Interrupt Controller"
    	depends on ARCH_MSTARV7
    	select IRQ_DOMAIN_HIERARCHY
    	select REGMAP

    config MSC313_PM_INTC
    	bool "MStar MSC313 PM Interrupt Controller"
    	depends on ARCH_MSTARV7
    	select IRQ_DOMAIN_HIERARCHY
    EOF

    echo 'obj-$(CONFIG_MSTAR_MSC313_MIU) += mstar-msc313_miu.o' >> drivers/memory/Makefile
    cat >> drivers/memory/Kconfig <<'EOF'

    config MSTAR_MSC313_MIU
    	bool "MStar MSC313 MIU (DRAM controller)"
    	depends on MEMORY && ARCH_MSTARV7
    EOF

    echo 'obj-$(CONFIG_SPI_MSC313_ISP) += spi-msc313-isp.o' >> drivers/spi/Makefile
    cat >> drivers/spi/Kconfig <<'EOF'

    config SPI_MSC313_ISP
    	tristate "MStar MSC313 ISP SPI controller"
    	depends on SPI_MASTER && SPI_MEM && ARCH_MSTARV7
    	select REGMAP_MMIO
    EOF

    echo 'obj-$(CONFIG_I2C_MSC313E) += i2c-msc313e.o' >> drivers/i2c/busses/Makefile
    cat >> drivers/i2c/busses/Kconfig <<'EOF'

    config I2C_MSC313E
    	tristate "MStar MSC313E I2C driver"
    	depends on I2C && ARCH_MSTARV7
    	select REGMAP_MMIO
    EOF

    echo 'obj-$(CONFIG_MSC313E_SAR) += msc313e_sar.o' >> drivers/iio/adc/Makefile
    cat >> drivers/iio/adc/Kconfig <<'EOF'

    config MSC313E_SAR
    	tristate "MStar MSC313E SAR ADC and GPIO"
    	depends on IIO && GPIOLIB && ARCH_MSTARV7
    	select REGMAP_MMIO
    	select GENERIC_PINCTRL_GROUPS
    	select GENERIC_PINMUX_FUNCTIONS
    	select GENERIC_PINCONF
    EOF

    echo 'obj-$(CONFIG_PWM_MSC313E) += pwm-msc313e.o' >> drivers/pwm/Makefile
    cat >> drivers/pwm/Kconfig <<'EOF'

    config PWM_MSC313E
    	tristate "MStar MSC313E PWM"
    	depends on PWM && ARCH_MSTARV7
    EOF

    echo 'obj-y += mstar/' >> drivers/phy/Makefile
    echo 'source "drivers/phy/mstar/Kconfig"' >> drivers/phy/Kconfig

    echo 'obj-$(CONFIG_USB_EHCI_MSTAR) += ehci-fotg210.o' >> drivers/usb/host/Makefile
    cat >> drivers/usb/host/Kconfig <<'EOF'

    config HAVE_BROKEN_EHCI_HCD
    	bool

    config USB_EHCI_MSTAR
    	tristate "MStar EHCI (Faraday FUSBH200 behind the RIU)"
    	depends on USB_EHCI_HCD && ARCH_MSTARV7
    	select USB_EHCI_ROOT_HUB_TT
    	select HAVE_BROKEN_EHCI_HCD
    EOF

    echo 'obj-y += mstar/' >> sound/soc/Makefile
    echo 'source "sound/soc/mstar/Kconfig"' >> sound/soc/Kconfig

    mkdir -p drivers/gpu/drm/chutney
    cp ${../chutney-drm}/{*.c,*.h,Kconfig,Makefile} drivers/gpu/drm/chutney/
    echo 'source "drivers/gpu/drm/chutney/Kconfig"' >> drivers/gpu/drm/Kconfig
    echo 'obj-$(CONFIG_DRM_CHUTNEY) += chutney/' >> drivers/gpu/drm/Makefile

    cp ${./axp223-poweroff.c} drivers/misc/axp223-poweroff.c
    echo 'obj-$(CONFIG_I2C) += axp223-poweroff.o' >> drivers/misc/Makefile

    echo 'obj-$(CONFIG_MMC_MSTAR_FCIE) += mstar-fcie.o' >> drivers/mmc/host/Makefile
    cat >> drivers/mmc/host/Kconfig <<'EOF'

    config MMC_MSTAR_FCIE
    	tristate "MStar FCIE SD/MMC Host Controller support"
    	depends on MMC && ARCH_MSTARV7
    	select REGMAP_MMIO
    EOF

    patchShebangs scripts
  '';

  nativeBuildInputs = [ cc.cc cc.bintools.bintools bc bison flex perl openssl xz ubootTools kmod ];

  hardeningDisable = [ "all" ];
  dontStrip = true;
  enableParallelBuilding = true;

  KBUILD_BUILD_TIMESTAMP = "2026-09-25";
  KBUILD_BUILD_USER = "nix";
  KBUILD_BUILD_HOST = "chutney";

  # Everything off but what config lists. Each of its options must survive
  # into .config: a dependency it misses is an error here, not a silent n.
  configurePhase = ''
    runHook preConfigure
    ${mk} KCONFIG_ALLCONFIG=${./config} allnoconfig
    fail=0
    for line in $(grep '^CONFIG_' ${./config}); do
      grep -qxF "$line" .config || { echo "config: $line did not take" >&2; fail=1; }
    done
    [ $fail = 0 ]
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    ${mk} -j$NIX_BUILD_CORES zImage modules sigmastar/${dtb}.dtb
    # U-Boot passes no device tree: it rides on the zImage, which merges
    # U-Boot's ATAGs (command line, memory) into it. stock U-Boot's bootm
    # takes an xz payload under an lzma header.
    cat arch/arm/boot/zImage arch/arm/boot/dts/sigmastar/${dtb}.dtb > zImage-dtb
    xz -z -k -f zImage-dtb
    mkimage -A arm -O linux -T kernel -C lzma -a ${loadAddr} -e ${loadAddr} \
      -n "linux-${version}" -d zImage-dtb.xz uImage.xz
    # the KERNEL partition (mtd1) is 2 MiB, header included
    size=$(stat -c %s uImage.xz)
    echo "uImage.xz: $size bytes of $((0x200000))"
    [ "$size" -le $((0x200000)) ]
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out
    cp uImage.xz arch/arm/boot/zImage System.map vmlinux $out/
    cp arch/arm/boot/dts/sigmastar/${dtb}.dtb $out/
    cp .config $out/config
    ${mk} INSTALL_MOD_PATH=$out INSTALL_MOD_STRIP=1 modules_install
    rm -f $out/lib/modules/*/build
    runHook postInstall
  '';

  meta = {
    description = "Mainline ${version} for the Miyoo Mini Plus, with linux-chenxing's SSD202D drivers";
    platforms = [ "x86_64-linux" ];
  };
}
