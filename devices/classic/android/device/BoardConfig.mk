# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# BlackBerry Classic (Q20, SQC100-1): BoardConfig
# MSM8960 (two Krait cores) / Adreno 225 / PM8922 / 2 GiB RAM / 720x720 / BCM4334
# Kernel: Linux 3.4.113 (based on Sony kernel_sony_msm8x60, plus the Q20 board files); no eBPF, no cgroup v2
#
# Reference trees (all on a 3.4.113 kernel):
#   [flo]   followmsi/android_device_asus_flo@309119c1 (los-19.1)            APQ8064, platform msm8960, ships 19.1
#   [klte]  Khalvat-M/device_samsung_msm8974-common@8c8985f3 (12.1)          MSM8974, bcmdhd, ships 19.1
#           (the repository was called android_device_samsung_klte-common)
#   [jf]    unlegacy-devices/android_device_samsung_jf-common@c602f8ff (lineage-19.1)  APQ8064
#   [htc]   htc-msm8960-dev/android_device_htc_msm8960-common@8cf25d26 (lineage-19.1)  platform msm8960
#   [blue]  LineageOS/android_device_sony_blue-common@5da31ee (lineage-18.1) MSM8960 + Adreno 225, same kernel repository
# A [name] in a comment means the same line was found in that tree. "A guess" means no reference tree backs it.
#

DEVICE_PATH := device/blackberry/classic

# ---------------------------------------------------------------------------
# Architecture
# ---------------------------------------------------------------------------
TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
# [blue] uses krait on the same MSM8960. [flo][klte][htc] use generic + TARGET_CPU_VARIANT_RUNTIME := krait.
# krait builds with -mcpu=krait (hardware divide, VFPv4); the MSM8960 Krait supports both.
# If SIGILL shows up on the phone, change the two lines below to the generic / krait combination.
TARGET_CPU_VARIANT := krait
TARGET_CPU_VARIANT_RUNTIME := krait

# ---------------------------------------------------------------------------
# Platform
# ---------------------------------------------------------------------------
TARGET_BOARD_PLATFORM := msm8960
TARGET_BOOTLOADER_BOARD_NAME := MSM8960
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true
BOARD_VENDOR := blackberry

# Turns on vendor/lineage/config/BoardConfigQcom.mk. For msm8960 that gives
#   TARGET_USES_QCOM_BSP_LEGACY := true, QCOM_HARDWARE_VARIANT := msm8960
#   → PRODUCT_SOONG_NAMESPACES += hardware/qcom-caf/msm8960
# (LineageOS-UL/android_vendor_lineage@41e277ea config/BoardConfigQcom.mk).
# hardware/qcom-caf/msm8960/{audio,display,media} are not in the default 19.1 manifest. The local
# manifest (android/manifests/q20.xml in the repository) adds them from followmsi's
# lineage-19.1-caf-msm8960 branch, as the [flo] manifest does.
BOARD_USES_QCOM_HARDWARE := true

# Common to [flo][klte][jf][htc]: relaxations needed to build and run old blobs and old HALs on 12L.
BUILD_BROKEN_DUP_RULES := true
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true
BUILD_BROKEN_USES_BUILD_COPY_HEADERS := true
# Allow TEXTREL in KitKat-generation blobs [flo][htc][blue]. Security weakening.
TARGET_NEEDS_PLATFORM_TEXT_RELOCATIONS := true

# ---------------------------------------------------------------------------
# Kernel (no boot.img is built)
# ---------------------------------------------------------------------------
# This phone has no Android bootloader. The loader on the BB10 side places the zImage and the
# initramfs in RAM and jumps to the kernel. Therefore
#   - BOARD_BOOTIMAGE_PARTITION_SIZE and BOARD_RECOVERYIMAGE_PARTITION_SIZE are not defined
#     → in build/make/core/board_config.mk (android-12.1.0_r27) BUILDING_BOOT_IMAGE stays empty and
#       no boot.img or recovery.img rule is made.
#   - BUILDING_RAMDISK_IMAGE defaults to true (same file) → `m ramdisk` makes
#     out/target/product/classic/ramdisk.img (gzip cpio, with first-stage init). The boot bundle
#     uses that file as the initramfs.
#   - The mkbootimg variables (BOARD_KERNEL_BASE, PAGESIZE, MKBOOTIMG_ARGS) would not be used and
#     are left out.
#
# The kernel source is in the tree, not for the zImage but for the **kernel headers**. The display,
# audio and media HALs of hardware/qcom-caf/msm8960 depend on generated_kernel_headers (msm_mdp.h,
# msm_ion.h and so on), which vendor/lineage/build/tasks/kernel.mk makes with headers_install from
# TARGET_KERNEL_SOURCE. The zImage itself comes from the repository's kernel/msm8960/build.sh, or
# from an inline `m kernel`. Both must be the same commit and defconfig for headers and ABI to agree.
#
# TODO: once there is a Q20 board fork of the kernel, change the two values below to it and its
#       defconfig, together with the kernel entry of the local manifest. Until then the headers are
#       taken from the unmodified Sony tree with blue_mint_defconfig.
TARGET_KERNEL_SOURCE := kernel/sony/msm8x60
TARGET_KERNEL_CONFIG := blue_mint_defconfig
BOARD_KERNEL_IMAGE_NAME := zImage
# 3.4 does not build with clang [flo][klte][htc]. Use arm-linux-androideabi-4.9 from prebuilts.
TARGET_KERNEL_CLANG_COMPILE := false

# For the record only. The real command line is passed by the loader as an ATAG, from the boot
# parameters of the boot bundle (devices/classic/boot/*.json in the repository). There is no
# boot.img, so the build uses this value nowhere.
# androidboot.boot_devices is absent: the card has an MBR, so by-name links are not used
# (rootdir/etc/fstab.classic).
BOARD_KERNEL_CMDLINE := \
    androidboot.hardware=classic \
    androidboot.selinux=permissive \
    androidboot.verifiedbootstate=orange \
    androidboot.serialno=Q20LINEAGE

# ---------------------------------------------------------------------------
# Flags needed to run 12L on a 3.4 kernel
# ---------------------------------------------------------------------------
# 64-bit binder protocol (the kernel has the android-4.19-q binder backport) [flo][klte][jf][htc][blue]
TARGET_USES_64_BIT_BINDER := true
# There is a memfd_create backport, so drop the "kernel 3.17 or later" check of art and perfetto
# [flo][klte][jf][htc][blue] (LineageOS-UL/android_art@e2c0e7664c, android_external_perfetto@768816440b)
TARGET_HAS_MEMFD_BACKPORT := true
# Makes netd force-add directly-connected routes [klte][htc]
# (LineageOS-UL/android_system_netd@ae1f1bfcfa "netd: Allow devices to force-add directly-connected routes").
# [flo] does not use it. Turn it on if the local subnet is unreachable over Wi-Fi (not established).
#TARGET_NEEDS_NETD_DIRECT_CONNECT_RULE := true

# ---------------------------------------------------------------------------
# Treble / VNDK / APEX
# ---------------------------------------------------------------------------
# The build is non-Treble. Reasons:
#   1) With PRODUCT_SHIPPING_API_LEVEL (device.mk, 19) below 26, build/make/core/config.mk
#      (android-12.1.0_r27) sets PRODUCT_FULL_TREBLE=false and PRODUCT_USE_VNDK=false and does not
#      force BOARD_VNDK_VERSION.
#   2) None of [flo][klte][jf][htc], which ship 19.1 on 3.4, sets BOARD_VNDK_VERSION.
#      (Exception: Khalvat-M/android_device_samsung_msm8974-common@04fc6521 lineage-19.1 uses
#       current. Noted only as evidence that VNDK could be turned on later.)
#   3) The KitKat-generation blobs and the CAF msm8960 HALs link directly against system libraries
#      (libui, libgui, libbinder and so on). With VNDK the namespace separation would need many
#      more shims.
# So BOARD_VNDK_VERSION is **not defined.** PRODUCT_ENFORCE_VINTF_MANIFEST_OVERRIDE (device.mk)
# installs the VINTF manifest only. The SELinux policy is built as a single, unsplit /sepolicy.
#
# APEX is flattened: without inheriting updatable_apex.mk, TARGET_FLATTEN_APEX becomes true
# (board_config.mk). The reference trees do not inherit updatable_apex.mk either. Whether the 3.4
# kernel could cope with non-flattened APEX (loop + ext4 image mounts) has not been checked.

# ---------------------------------------------------------------------------
# Partitions (microSD with an MBR, non-A/B, no dynamic partitions, no AVB)
# ---------------------------------------------------------------------------
# Layout (must match the SD card tool, installer/sdcard/q20-sd.py in the repository, and
# rootdir/etc/fstab.classic). The table is an MBR rather than a GPT because, for BB10 to keep the
# card's supply rail on by reading the card at the moment of the handoff, the first partition must
# be a FAT32 that BB10 reads:
#   p1 FAT32 (0x0C) 256 MiB        for BB10. Not used by Android
#   p2 system       3 GiB    ext4  (leaves room to put GApps in /system)
#   p3 vendor       256 MiB  ext4
#   p4 userdata     the rest ext4  (formatted on first boot)
# No cache, misc, metadata, boot or recovery partitions. /cache becomes a symlink to /data/cache.
#
# system-as-root: BOARD_BUILD_SYSTEM_ROOT_IMAGE is **not** turned on, as in [flo][jf].
# Since Android 10 system.img has the root layout anyway, and the first-stage init of the ramdisk
# mounts the first_stage_mount entries of the fstab (/system, /vendor) and then does SwitchRoot to
# /system (system/core/init/first_stage_mount.cpp).
#
# A separate vendor partition is a choice that **differs** from the reference trees
# ([flo][klte][jf][htc] use /system/vendor). The reason: when a HAL, blob or firmware file changes,
# the 3 GiB system image need not be rewritten to the card (4 minutes on a 12 MB/s card).
# If it causes trouble, delete the three lines TARGET_COPY_OUT_VENDOR and BOARD_VENDORIMAGE_* below
# and the vendor line of the fstab to get the layout of the reference trees.
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 3221225472
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_COPY_OUT_VENDOR := vendor
BOARD_VENDORIMAGE_PARTITION_SIZE := 268435456
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
# Size for `m userdataimage`. The real partition is all the rest of the card and is formatted on first boot.
BOARD_USERDATAIMAGE_PARTITION_SIZE := 4294967296
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_FLASH_BLOCK_SIZE := 131072
# Raw ext4 images, not sparse: they can be written to the card directly with dd, and the SD card
# tool checks for the ext4 superblock magic.
TARGET_USERIMAGES_SPARSE_EXT_DISABLED := true
TARGET_USERIMAGES_SPARSE_F2FS_DISABLED := true
#Reduce space taken by the journal [flo]
BOARD_SYSTEMIMAGE_JOURNAL_SIZE := 0

# No AVB or dm-verity: BOARD_AVB_ENABLE is not defined and the fstab has no avb/verify flags.
# No recovery.
TARGET_NO_RECOVERY := true

# ---------------------------------------------------------------------------
# VINTF
# ---------------------------------------------------------------------------
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/manifest.xml
DEVICE_MATRIX_FILE := $(DEVICE_PATH)/compatibility_matrix.xml
# Per-HAL fragments follow the switches of device.mk (Q20_WITH_*). Their defaults are in device.mk
# (the product configuration is evaluated before the board configuration, so the values are already
# set here).
# Bluetooth is shipped by default (the same default as device.mk).
Q20_WITH_BLUETOOTH ?= true
ifeq ($(Q20_WITH_BLUETOOTH),true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_bluetooth.xml
endif
# Lights are shipped by default (the same default as device.mk, repeated here so that this file
# stays consistent when it is read on its own).
Q20_WITH_LIGHTS ?= true
ifeq ($(Q20_WITH_LIGHTS),true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_lights.xml
endif
# The vibrator is shipped by default too (same default as device.mk).
Q20_WITH_VIBRATOR ?= true
ifeq ($(Q20_WITH_VIBRATOR),true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_vibrator.xml
endif
# So are the sensors (same default as device.mk): the HIDL 1.0 ISensors/default fragment, and
# ro.hardware.sensors=q20, which makes hw_get_module pick sensors.q20 (sensors.prop →
# /vendor/build.prop; it is appended to the TARGET_VENDOR_PROP of "Properties" below).
Q20_WITH_SENSORS ?= true
ifeq ($(Q20_WITH_SENSORS),true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_sensors.xml
TARGET_VENDOR_PROP += $(DEVICE_PATH)/sensors.prop
endif
# The camera HAL (Q20_CAMERA_HAL in device.mk, "Camera"; the same default, computed from the flavour):
# the camera provider's fragment (ICameraProvider 2.4 legacy/0), ro.hardware.camera=q20
# (camera/camera.prop → /vendor/build.prop) and the policy of camera/sepolicy/ (the "SELinux" section
# below adds it). A build with none changes neither.
ifeq ($(BB2DROID_FLAVOUR),dev)
Q20_CAMERA_HAL ?= camera
else
Q20_CAMERA_HAL ?= none
endif
ifeq ($(Q20_CAMERA_HAL),camera)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_camera.xml
TARGET_VENDOR_PROP += $(DEVICE_PATH)/camera/camera.prop
endif

# ---------------------------------------------------------------------------
# Properties
# ---------------------------------------------------------------------------
TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop
# The flavour (device.mk, "Flavour"): ro.vendor.q20.flavour in /vendor/build.prop. A property file
# rather than PRODUCT_VENDOR_PROPERTIES, which this non-Treble build (no property split) writes to
# /system/build.prop instead.
TARGET_VENDOR_PROP += $(DEVICE_PATH)/flavour/$(or $(BB2DROID_FLAVOUR),dev).prop
# Performance (perf/product.prop, issue #48): ART's read-ahead of compiled code capped at 16 MiB and a
# pool of two pre-forked app processes. /product/etc/build.prop is read last, so these override the
# system defaults without a duplicate-property error.
TARGET_PRODUCT_PROP += $(DEVICE_PATH)/perf/product.prop

# ---------------------------------------------------------------------------
# Display
# ---------------------------------------------------------------------------
# 720x720 at 3.5 inches is about 291 ppi. At xhdpi (320) that is 360x360 dp.
TARGET_SCREEN_DENSITY := 320

# ---------------------------------------------------------------------------
# Graphics: the board flags live in the graphics fragment
# ---------------------------------------------------------------------------
# install-device-tree.sh copies the repository's devices/classic/android/graphics/BoardConfigGraphics.mk
# to device/blackberry/classic/graphics/, and it is read here (TARGET_USES_ION,
# TARGET_USES_C2D_COMPOSITION, TARGET_ADDITIONAL_GRALLOC_10_USAGE_BITS,
# TARGET_DISABLE_POSTRENDER_CLEANUP and so on).
# It must come after the VINTF section above (DEVICE_MANIFEST_FILE :=).
#
# The file is read with Q20_GFX=sw (the default, software rendering) as well. Some of its board
# flags (NUM_FRAMEBUFFER_SURFACE_BUFFERS, TARGET_ADDITIONAL_GRALLOC_10_USAGE_BITS,
# TARGET_DISABLE_POSTRENDER_CLEANUP) end up in system-side libraries (libui, SurfaceFlinger), so
# they are set there. The VINTF fragment manifest_graphics_sw.xml is added below. Q20_GFX=adreno
# is not supported: BoardConfigGraphics.mk stops the build when it is requested.
Q20_GFX ?= sw
-include $(DEVICE_PATH)/graphics/BoardConfigGraphics.mk
ifneq ($(Q20_GFX),adreno)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_graphics_sw.xml
# Boot animation: build the LineageOS default animation (vendor/lineage/bootanimation,
# /system/product/media/bootanimation.zip) with half-resolution frames, 360x120. desc.txt still says
# "720 240 60", so GL stretches the frames 2x and draws them in the same place (a band across the
# middle of the 720x720 screen).
# Why: the 12L BootAnimation makes a new texture for every frame and frees none until the animation
# ends (frameworks/base/cmds/bootanimation/BootAnimation.cpp, glGenTextures). 480 frames of 720x240
# RGBA are 316 MiB (480 MiB as 1024x256 without NPOT textures), more than the per-process GPU
# address space of kgsl (CONFIG_MSM_KGSL_PAGE_TABLE_SIZE 0xFFF0000 = 256 MiB). At half resolution it
# is 79–120 MiB.
# The animation is switched on by the kernel command line androidboot.q20.bootanim=1
# (gfx-sw.prop, init.classic.rc).
TARGET_BOOTANIMATION_HALF_RES := true

# Graphics properties (→ /vendor/build.prop), appended to the TARGET_VENDOR_PROP of "Properties" above.
TARGET_VENDOR_PROP += $(DEVICE_PATH)/gfx-sw.prop
# 60 Hz configuration: a client target queue of three buffers.
TARGET_VENDOR_PROP += $(DEVICE_PATH)/gfx-60hz.prop
endif

# ---------------------------------------------------------------------------
# Audio (Q20_AUDIO_HAL in device.mk: the CAF HAL for the dev flavour, the stub for standard)
# ---------------------------------------------------------------------------
BOARD_USES_ALSA_AUDIO := true
USE_XML_AUDIO_POLICY_CONF := 1
# CAF HAL (hardware/qcom-caf/msm8960/audio/hal, platform msm8960). Its primary output is the
# deep-buffer use case on PCM device 0, the card's only front end (MultiMedia1), at 48 kHz.
# - AUDIO_USE_LL_AS_PRIMARY_OUTPUT, which [flo] sets, stays off: the low-latency use case is PCM
#   device 15, which this card does not have. USE_CUSTOM_AUDIO_POLICY ([flo][blue]) is the old
#   policy library; the XML policy above replaces it.
# - No AUDIO_FEATURE_ENABLED_* switch is set, so the HAL is built without compress or PCM offload,
#   compress VoIP, FM, HFP, multiple voice calls, in-call music, USB, SSR, speaker protection,
#   listen, ANC, fluence, AFE proxy, codec calibration (HWDEP_CAL) and compress capture; DOLBY_*,
#   BOARD_HAVE_*_CSDCLIENT and BOARD_USES_LEGACY_ALSA_AUDIO (the legacy HAL with LPA and tunnel
#   playback) are not set either.
# - The HAL links no proprietary library. It loads libacdbloader.so and, for an external modem,
#   libcsd-client.so with dlopen; neither is shipped, and it starts without them.
# - Voice calls: the base HAL has no switch for them. Two patches of android/patches/series.txt
#   add one: AUDIO_FEATURE_DISABLED_VOICE_CALL (...-voice-call-switch.patch) would build them out
#   entirely and is not set; at run time (...-voice-call-property.patch) no voice call is
#   started, the CSD client is not loaded and no voice mixer control is written unless
#   ro.vendor.q20.audio.voice is true. audio/voice.prop sets it, for the dev flavour only: its
#   boot configuration has q20_audio_voice=on, which gives the card its CS-Voice front end
#   (PCM device 3, kernel patches 0125-0128). device.mk ("Audio") installs the policy with the
#   earpiece under the same condition; keep the two the same.
ifeq ($(or $(BB2DROID_FLAVOUR),dev),dev)
TARGET_VENDOR_PROP += $(DEVICE_PATH)/audio/voice.prop
endif

# ---------------------------------------------------------------------------
# Wi-Fi: BCM4334, bcmdhd (SDIO, SDCC4). Settings follow [klte] (BCM4354 bcmdhd) and [d2] (BCM4334 bcmdhd, cm-14.1)
# ---------------------------------------------------------------------------
BOARD_WLAN_DEVICE := bcmdhd
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_$(BOARD_WLAN_DEVICE)
BOARD_HOSTAPD_DRIVER := NL80211
BOARD_HOSTAPD_PRIVATE_LIB := lib_driver_cmd_$(BOARD_WLAN_DEVICE)
WPA_SUPPLICANT_VERSION := VER_0_8_X
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
# The driver is built into the kernel (CONFIG_BCMDHD=y). Without WIFI_DRIVER_MODULE_PATH and
# WIFI_DRIVER_STATE_CTRL_PARAM, wifi_load_driver() of libwifi-hal only sets wlan.driver.status=ok
# and returns (frameworks/opt/net/wifi/libwifi_hal/wifi_hal_common.cpp). Chip power and firmware
# loading are done by bcmdhd when the HAL brings wlan0 up (ENABLE_INSMOD_NO_FW_LOAD).
# drivers/net/wireless/bcmdhd/Makefile of the 3.4.113 tree builds bcmdhd.o, so the sysfs name of
# the built-in module is "bcmdhd" (not "dhd" as in the Samsung tree). If this path is wrong,
# wifi_change_fw_path() of the HAL fails and Wi-Fi does not turn on (same file).
WIFI_DRIVER_FW_PATH_PARAM := "/sys/module/bcmdhd/parameters/firmware_path"
WIFI_DRIVER_FW_PATH_STA := "/mnt/vendor/q20-firmware/bcmdhd_sta.bin"
WIFI_DRIVER_FW_PATH_AP := "/mnt/vendor/q20-firmware/bcmdhd_apsta.bin"
# The firmware is the phone's own BB10 file, which no image carries: "q20-boot.sh firmware-import"
# puts it into that tmpfs at boot after checking it (wifi/q20-firmware.txt). The phone has a single
# Wi-Fi firmware image and no access-point-only image, so the same file is placed under both names.
# bcmdhd initialises in host AP mode when the path contains "_apsta" (dhd_linux.c). Tethering is out
# of scope and untested.
# The NVRAM path: firmware-import points nvram_path at the checked calibration file in the same
# tmpfs (the kernel default of the release configuration names it too), and "q20-boot.sh wifi-mac"
# then redirects it to a per-phone copy.
# This driver restores the firmware's address at the next "up" even if the address of the downed
# interface was changed (dhd_open). Turn AP address randomisation off.
WIFI_HIDL_FEATURE_DISABLE_AP_MAC_RANDOMIZATION := true

# ---------------------------------------------------------------------------
# Bluetooth: BCM4334, HCI UART (GSBI6). Settings follow [klte][d2]
# ---------------------------------------------------------------------------
BOARD_HAVE_BLUETOOTH := true
BOARD_HAVE_BLUETOOTH_BCM := true
BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR := $(DEVICE_PATH)/bluetooth
BOARD_CUSTOM_BT_CONFIG := $(DEVICE_PATH)/bluetooth/vnd_classic.txt
# Added only when Bluetooth is on (the same switch as Q20_WITH_BLUETOOTH in device.mk; with it off
# the policy and properties of the build do not change):
#   bluetooth/sepolicy/       labels for the UART and rfkill, patch-file read access for the HAL,
#                             the domain q20_bt_addr of the address script
#   bluetooth/bluetooth.prop  ro.bt.bdaddr_path, persist.bluetooth.bluetooth_audio_hal.disabled=false,
#                             ro.vendor.q20.bluetooth=1 (/vendor/build.prop)
ifeq ($(Q20_WITH_BLUETOOTH),true)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/bluetooth/sepolicy
TARGET_VENDOR_PROP += $(DEVICE_PATH)/bluetooth/bluetooth.prop
endif

# ---------------------------------------------------------------------------
# SELinux
# ---------------------------------------------------------------------------
# [flo][klte][jf] all include the legacy qcom policy. The 19.1 UL manifest has
# LineageOS-UL/android_device_qcom_sepolicy@lineage-19.1-legacy at this path.
include device/qcom/sepolicy-legacy/sepolicy.mk
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor
# The torch node's type and the camera HAL's access to it, only with the torch-only camera HAL.
ifeq ($(Q20_CAMERA_HAL),camera)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/camera/sepolicy
endif
# Telephony (modem/ril/): the radio HAL manifest entry, the rild properties, the /dev/smdcntlN label.
# Q20_WITH_TELEPHONY must come from the environment so that this file and lineage_classic.mk agree.
ifeq ($(Q20_WITH_TELEPHONY),true)
include $(DEVICE_PATH)/modem/ril/BoardConfigRil.mk
endif
# The phone boots permissive for now (androidboot.selinux=permissive, honoured only by userdebug
# builds). Turning the neverallow checks off is the same as [flo]. Both are security weakenings, to
# be undone when the policy is made enforcing.
SELINUX_IGNORE_NEVERALLOWS := true

# ---------------------------------------------------------------------------
# Memory
# ---------------------------------------------------------------------------
# Small configuration of jemalloc/scudo for the 32-bit libc [klte][blue]
MALLOC_SVELTE := true
MALLOC_SVELTE_FOR_LIBC32 := true

# ---------------------------------------------------------------------------
# Charger mode: not used. Charging while powered off is BB10's job (Linux only runs after QNX has booted).
# ---------------------------------------------------------------------------
