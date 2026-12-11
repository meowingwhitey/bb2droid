# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# BlackBerry Classic (Q20, SQC100-1): product configuration
#
# The reference-tree tags ([flo][klte][jf][htc][blue]) are explained at the top of BoardConfig.mk.
#

LOCAL_PATH := device/blackberry/classic

# There is no generated vendor makefile (vendor/blackberry/classic). Blobs reach the build through
# install-device-tree.sh instead (see Q20_FIRMWARE_IN_IMAGE below and Q20_GFX_BLOBS in gfx-sw.mk).

# ---------------------------------------------------------------------------
# Basics
# ---------------------------------------------------------------------------
# A BB10 phone has no Android launch API level. Below 26 the build is non-Treble (BoardConfig.mk,
# "Treble"). 19 matches the generation of the blobs (KitKat). [flo][klte] use 18, [blue] 14.
PRODUCT_SHIPPING_API_LEVEL := 19

# The 3.4 kernel is in no FCM kernel requirement. Install the manifest without enforcing the VINTF
# compatibility check [flo][klte][jf][htc][blue].
PRODUCT_ENFORCE_VINTF_MANIFEST_OVERRIDE := true

PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := xhdpi
PRODUCT_AAPT_PREBUILT_DPI := xhdpi hdpi

# The microSD card is the internal storage. There is no separate removable card.
PRODUCT_CHARACTERISTICS := nosdcard

# Boot animation (vendor/lineage builds it for this size)
TARGET_SCREEN_HEIGHT := 720
TARGET_SCREEN_WIDTH := 720

# 2 GiB of RAM. Android Go (ro.config.low_ram=true) is not enabled; its effect on large apps is
# unknown. Only the Go build settings that help memory and storage are taken
# (build/make/target/product/go_defaults_common.mk, [flo] device-common.mk).
$(call inherit-product, frameworks/native/build/phone-xhdpi-2048-dalvik-heap.mk)
PRODUCT_SYSTEM_SERVER_COMPILER_FILTER := speed-profile
PRODUCT_ALWAYS_PREOPT_EXTRACTED_APK := true
PRODUCT_DEXPREOPT_SPEED_APPS += SystemUI
PRODUCT_MINIMIZE_JAVA_DEBUG_INFO := true
PRODUCT_ART_TARGET_INCLUDE_DEBUG_BUILD := false

# Overlays
DEVICE_PACKAGE_OVERLAYS += \
    $(LOCAL_PATH)/overlay \
    $(LOCAL_PATH)/overlay-lineage

# The device overlay of framework-res is built as a runtime resource overlay in vendor
# (/vendor/overlay/framework-res__auto_generated_rro_vendor.apk), so its values change with the
# vendor image alone, without rebuilding system.
# The lineage-sdk resources (org.lineageos.platform-res: config_deviceHardwareKeys and the others in
# overlay-lineage) are compiled as a static overlay into /system/framework/org.lineageos.platform-res.apk.
# As a vendor RRO that overlay never appeared in OverlayManager on the device and the LineageOS
# button settings stayed hidden (cause not established). A static overlay takes effect whether or
# not RROs are applied; the price is that changing these values means rewriting system.
PRODUCT_ENFORCE_RRO_TARGETS := framework-res

PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)

# ---------------------------------------------------------------------------
# Flavour: standard or dev
# ---------------------------------------------------------------------------
# devices/classic/android/flavours.json in the repository defines both. android/build/build.sh
# checks the switches and the signing keys against it and passes the name in BB2DROID_FLAVOUR.
# A build started without it (a plain `m` in the source tree) is dev.
#   - ro.vendor.q20.flavour in /vendor/build.prop (flavour/<name>.prop, added by BoardConfig.mk).
#     init.classic.rc and init.classic.usb.rc take their defaults from it (stay awake, setup
#     wizard, debugfs, and whether the USB root shell, the logcat copy into the kernel log and the
#     GL test may start at all), and tools/release/assemble.py reads it back from the image.
#   - overlay-dev/ (dev only): the lock screen is off by default.
#   - standard refuses Q20_FIRMWARE_IN_IMAGE=true (below) and a build without own signing keys.
ifeq ($(BB2DROID_FLAVOUR),)
BB2DROID_FLAVOUR := dev
$(warning Q20: BB2DROID_FLAVOUR is not set; building the dev flavour)
endif
ifeq ($(filter standard dev,$(BB2DROID_FLAVOUR)),)
$(error Q20: BB2DROID_FLAVOUR must be standard or dev, not '$(BB2DROID_FLAVOUR)')
endif
ifeq ($(BB2DROID_FLAVOUR),dev)
DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay-dev
endif

# Signing. BB2DROID_SIGNING_KEYS names a key folder relative to the source tree root, holding
# releasekey, platform, shared, media, networkstack and testkey (.x509.pem and .pk8 each, as
# development/tools/make_key writes them). Apps signed with the build's own key set take their key
# from there, and the SELinux policy (mac_permissions.xml) names its platform certificate. The
# folder must be inside the source tree: Soong refuses a path outside it. android/build/run.sh
# mounts a folder of the computer read-only at vendor/bb2droid-keys for this.
# Without it the build signs with the public AOSP test keys of build/make/target/product/security,
# which the standard flavour refuses. ro.build.tags reads dev-keys with a key folder (the build
# system's word for any keys other than the AOSP test keys), test-keys without.
ifneq ($(BB2DROID_SIGNING_KEYS),)
PRODUCT_DEFAULT_DEV_CERTIFICATE := $(BB2DROID_SIGNING_KEYS)/releasekey
else ifeq ($(BB2DROID_FLAVOUR),standard)
$(error Q20: the standard flavour is signed with your own keys; set BB2DROID_SIGNING_KEYS (android/README.md))
endif

# ---------------------------------------------------------------------------
# Ramdisk and init
# ---------------------------------------------------------------------------
# The fstab is installed in several places [flo]:
#   - /fstab.classic in the ramdisk root: read by first-stage init (androidboot.hardware=classic,
#     the "/fstab." candidates of GetFstabPath in system/core/fs_mgr/fs_mgr_fstab.cpp).
#   - /vendor/etc/fstab.classic: read by the second-stage mount_all and by vold.
#   - /vendor/etc/fstab.classic.ram: for mount_all in the configuration that keeps userdata in
#     tmpfs (androidboot.q20.data=ram).
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/fstab.classic:$(TARGET_COPY_OUT_RAMDISK)/fstab.classic \
    $(LOCAL_PATH)/rootdir/etc/fstab.classic:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.classic \
    $(LOCAL_PATH)/rootdir/etc/fstab.classic.ram:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.classic.ram \
    $(LOCAL_PATH)/rootdir/etc/init.classic.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.classic.rc \
    $(LOCAL_PATH)/rootdir/etc/init.classic.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.classic.usb.rc \
    $(LOCAL_PATH)/rootdir/etc/ueventd.classic.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc

# Boot helper script (the q20-stayon, q20-suw-skip, q20-wdt-guard services and the firmware-import,
# data-prep, data-check and wifi-mac steps of init.classic.rc).
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/bin/q20-boot.sh:$(TARGET_COPY_OUT_VENDOR)/bin/q20-boot.sh

# ---------------------------------------------------------------------------
# cgroup profiles
# ---------------------------------------------------------------------------
# none  : override nothing. Same as [flo][jf][htc]. Default.
# api28 : like [klte], put system/core's cgroups_28.json and task_profiles_28.json in /vendor/etc.
#         Those files define only the schedtune controller (/dev/stune). 3.4 has no schedtune, so
#         the profiles would point at a controller that does not exist instead of the cpu cgroup.
#         The klte commit (Khalvat-M/device_samsung_msm8974-common@3b74798ddd) comes from the
#         OnePlus 5 with a 4.4 kernel. Use it only as a workaround if the cpu cgroup blocks
#         SCHED_FIFO because of RT_GROUP_SCHED (a guess, not tested).
Q20_CGROUPS_OVERRIDE ?= none
ifeq ($(Q20_CGROUPS_OVERRIDE),api28)
PRODUCT_COPY_FILES += \
    system/core/libprocessgroup/profiles/cgroups_28.json:$(TARGET_COPY_OUT_VENDOR)/etc/cgroups.json \
    system/core/libprocessgroup/profiles/task_profiles_28.json:$(TARGET_COPY_OUT_VENDOR)/etc/task_profiles.json
endif

# ---------------------------------------------------------------------------
# Input: keyboard (PM8922 6x8 matrix), side keys, power key, trackpad, touch
# ---------------------------------------------------------------------------
# The file names must equal the input device names the kernel reports (characters other than
# alphanumerics, '_' and '-' become '_'); the kernel board files use exactly these names.
# pmic8xxx_pwrkey.sleep.kl is bind-mounted over the default file by init.classic.rc when the command
# line has androidboot.q20.pwrkey=sleep.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/keylayout/PM8922_keypad.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/PM8922_keypad.kl \
    $(LOCAL_PATH)/keylayout/PM8922_keypad.kcm:$(TARGET_COPY_OUT_VENDOR)/usr/keychars/PM8922_keypad.kcm \
    $(LOCAL_PATH)/keylayout/q20-side-keys.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/q20-side-keys.kl \
    $(LOCAL_PATH)/keylayout/pmic8xxx_pwrkey.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/pmic8xxx_pwrkey.kl \
    $(LOCAL_PATH)/keylayout/pmic8xxx_pwrkey.sleep.kl:$(TARGET_COPY_OUT_VENDOR)/etc/q20/pmic8xxx_pwrkey.sleep.kl \
    $(LOCAL_PATH)/idc/PM8922_keypad.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/PM8922_keypad.idc \
    $(LOCAL_PATH)/idc/BlackBerry_Classic_Trackpad.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/BlackBerry_Classic_Trackpad.idc \
    $(LOCAL_PATH)/idc/q20-touchscreen.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/q20-touchscreen.idc

# Action assignment for the six special keys. Keys whose action is "hot" are reported by the kernel
# on a separate device, q20-hotkeys. Android is told not to open it (excluded-input-devices.xml);
# "/vendor/bin/q20-keys.sh daemon" reads it through q20-evread.
# Services and property triggers: init.classic.rc, "Special keys".
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/excluded-input-devices.xml:$(TARGET_COPY_OUT_VENDOR)/etc/excluded-input-devices.xml \
    $(LOCAL_PATH)/rootdir/bin/q20-keys.sh:$(TARGET_COPY_OUT_VENDOR)/bin/q20-keys.sh
PRODUCT_PACKAGES += \
    q20-evread \
    Q20Keys
# Q20Keys (keysapp/): the key-settings entry in the launcher. Signed with the platform key and
# running as android.uid.system so that it can write persist.q20.key.*.

# Q20 Hardware Test (org.bb2droid.hwtest): test app for sensors, keyboard, trackpad, touch, display,
# battery, audio and radios, in every image of both flavours as /vendor/app/Q20HwTest. Its source is
# tools/hwtest-app in the repository; install-device-tree.sh copies it to hwtest-app/ of this
# tree and the build compiles it there. Signed with the build's default key
# (PRODUCT_DEFAULT_DEV_CERTIFICATE above), like every app that names no certificate. An ordinary
# app: no shared user id, not privileged; it asks for its one runtime permission (microphone) itself.
PRODUCT_PACKAGES += \
    Q20HwTest

# Q20 Camera Test (org.bb2droid.camtest): camera test app (preview of each camera with a rotation
# override, stills, the reported orientation) as /vendor/app/Q20CamTest. Its source is
# tools/camera-test-app; install-device-tree.sh copies it to camera-test-app/ of this tree and the
# build compiles it there, as for Q20HwTest. Same key and the same kind of app; its one runtime
# permission (camera) it asks for itself.
PRODUCT_PACKAGES += \
    Q20CamTest

# ---------------------------------------------------------------------------
# Feature declarations
# ---------------------------------------------------------------------------
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/handheld_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/handheld_core_hardware.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml
# Bluetooth (with Q20_WITH_BLUETOOTH) and the sensors (with Q20_WITH_SENSORS) add their own below.
# Add these only once the hardware works (declared early, apps try to use a feature that is absent):
#   android.hardware.wifi.direct.xml
#   android.hardware.usb.host.xml                                       (after OTG is confirmed)
#   android.hardware.telephony.gsm.xml, android.hardware.location.gps.xml, camera.*, nfc.* (not supported yet;
#   the torch-only camera HAL declares the flash alone, see "Camera")

# ---------------------------------------------------------------------------
# Graphics
# ---------------------------------------------------------------------------
# Q20_GFX (BoardConfig.mk has the same default; change it through the environment):
#   sw     : software rendering. gfx-sw.mk: SwiftShader + gralloc.classic (ashmem, copied to q20fb) +
#            the HWC2OnFbAdapter of composer 2.1. Needs only /dev/graphics/fb0 from the kernel. Default.
#   adreno : refused; graphics/BoardConfigGraphics.mk stops the build (install-device-tree.sh
#            copies the repository's devices/classic/android/graphics/ to
#            device/blackberry/classic/graphics/).
# The sw build also ships the Adreno blobs, gralloc.q20ion and q20-gltest; the path is chosen at
# boot with the kernel command line androidboot.q20.gfx=sw|sw-ion|adreno (end of gfx-sw.mk;
# init.classic.rc, "Graphics path switch").
# VINTF fragment: BoardConfig.mk adds manifest_graphics_sw.xml.
Q20_GFX ?= sw
$(call inherit-product, $(LOCAL_PATH)/gfx-sw.mk)

# WebView (both flavours)
#   Q20WebView (webview/Android.mk): the stock system WebView, com.android.webview, changed by
#     webview/patch-webview.py during the build: Chromium's GPU information context may fall back
#     to OpenGL ES 2.0 (without it every WebView on the Adreno 225 draws in software and shows no
#     video), and WebGL, WebGL 2 and WebGPU are off for web pages. Replaces the module webview of
#     external/chromium-webview.
#   Q20WebViewProviders (webview/providers/): overlay that makes com.android.webview the only
#     WebView provider, so that Google's WebView, which lacks the change, is never chosen.
PRODUCT_PACKAGES += \
    Q20WebView \
    Q20WebViewProviders

# ---------------------------------------------------------------------------
# Health: the AOSP default 2.1 implementation
# ---------------------------------------------------------------------------
PRODUCT_PACKAGES += \
    android.hardware.health@2.1-impl \
    android.hardware.health@2.1-service

# ---------------------------------------------------------------------------
# KeyMint and Gatekeeper: software implementations (no TEE)
# ---------------------------------------------------------------------------
# The QSEE keymaster blobs are not used: the TrustZone applications of BB10 are not the Android
# keymaster TA. This is AOSP's software KeyMint (hardware/interfaces/security/keymint/aidl/default);
# the module installs its own VINTF fragment.
# Security weakening: keys live outside the TEE.
PRODUCT_PACKAGES += \
    android.hardware.security.keymint-service \
    android.hardware.gatekeeper@1.0-service.software
# Alternatives: [flo] android.hardware.keymaster@4.0-impl + @4.0-service, [htc] @3.0-impl + @3.0-service.

# ---------------------------------------------------------------------------
# USB [flo][htc]
# ---------------------------------------------------------------------------
PRODUCT_PACKAGES += \
    android.hardware.usb@1.0-service.basic

# ---------------------------------------------------------------------------
# Wi-Fi: BCM4334 bcmdhd. The legacy HIDL service of [klte][jf][flo] (hardware/lineage/interfaces)
# ---------------------------------------------------------------------------
PRODUCT_PACKAGES += \
    android.hardware.wifi@1.0-service.legacy \
    hostapd \
    libwpa_client \
    wificond \
    wpa_supplicant \
    wpa_supplicant.conf

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/wpa_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant_overlay.conf \
    $(LOCAL_PATH)/wifi/p2p_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/p2p_supplicant_overlay.conf

# Wi-Fi firmware, Wi-Fi calibration (NVRAM) file and Bluetooth patch file. They are BB10's own
# files, cannot be redistributed and are in no image by default: the installer copies them on the
# phone into the card's firmware area, and "q20-boot.sh firmware-import" puts them into
# /mnt/vendor/q20-firmware at boot after checking each against this list. A file that is missing or
# differs is not put there: Wi-Fi then stays off and Bluetooth runs the chip on its ROM firmware.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/q20-firmware.txt:$(TARGET_COPY_OUT_VENDOR)/etc/q20-firmware.txt
# Q20_FIRMWARE_IN_IMAGE=true (dev only; the standard flavour fixes it to false) also puts copies
# into the vendor image, for bring-up without the installer: install-device-tree.sh checks them
# against wifi/proprietary-files-wifi.txt and puts them under $(Q20_WIFI_BLOBS) in the source tree,
# and firmware-import takes them for a slot the card does not provide, after the same check.
#   $(Q20_WIFI_BLOBS)/vendor/etc/wifi/bcmdhd_sta.bin     firmware, station mode
#   $(Q20_WIFI_BLOBS)/vendor/etc/wifi/bcmdhd_apsta.bin   firmware, access-point mode
#   $(Q20_WIFI_BLOBS)/vendor/etc/wifi/nvram_net.txt      calibration (NVRAM) text
#   $(Q20_WIFI_BLOBS)/vendor/firmware/BCM4334B0.hcd      Bluetooth patch file (with Q20_WITH_BLUETOOTH)
# and, from the GPU driver files, the GPU microcode a225p5_pm4.fw (gfx-sw.mk).
Q20_FIRMWARE_IN_IMAGE ?= false
Q20_WIFI_BLOBS ?= vendor/blackberry/q20/proprietary-wifi
ifeq ($(Q20_FIRMWARE_IN_IMAGE),true)
ifeq ($(BB2DROID_FLAVOUR),standard)
$(error Q20: the standard flavour carries no BlackBerry Wi-Fi or Bluetooth file (Q20_FIRMWARE_IN_IMAGE=true))
endif
ifneq ($(wildcard $(Q20_WIFI_BLOBS)/vendor/etc/wifi/bcmdhd_sta.bin),)
PRODUCT_COPY_FILES += \
    $(Q20_WIFI_BLOBS)/vendor/etc/wifi/bcmdhd_sta.bin:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/bcmdhd_sta.bin \
    $(Q20_WIFI_BLOBS)/vendor/etc/wifi/bcmdhd_apsta.bin:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/bcmdhd_apsta.bin \
    $(Q20_WIFI_BLOBS)/vendor/etc/wifi/nvram_net.txt:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/nvram_net.txt
else
$(warning Q20: Q20_FIRMWARE_IN_IMAGE=true but no Wi-Fi firmware in $(Q20_WIFI_BLOBS). Run install-device-tree.sh with the same switch first)
endif
endif

# ---------------------------------------------------------------------------
# Bluetooth: BCM4334 HCI UART, hardware/broadcom/libbt. On by default; Q20_WITH_BLUETOOTH=false
# leaves it out.
# ---------------------------------------------------------------------------
# The radio is off after a fresh installation (def_bluetooth_on=false, overlay/ of SettingsProvider);
# the user turns it on. What has to hold for the stack not to restart in a loop:
#   - the kernel registers the UART and the rfkill switch: q20_bt=on on the command line (both boot
#     configurations have it; tools/release/assemble.py refuses a release whose images have this
#     HAL, ro.vendor.q20.bluetooth=1, and whose command line lacks it). Without it the HAL finds no
#     UART, the stack aborts and the framework gives up after six restarts per switch-on;
#   - only a checked patch file is offered: "q20-boot.sh firmware-import" places the phone's own
#     file only when its sha256 and size are those of wifi/q20-firmware.txt. Without a file libbt
#     logs "vendor lib preload failed to open", runs the chip on its ROM firmware and reports
#     success (hardware.c); it does not stop the stack.
# What the switch brings in:
#   HAL      android.hardware.bluetooth@1.0-service(-impl) dlopens libbt-vendor. libbt is configured
#            by bluetooth/vnd_classic.txt (build time) and bluetooth/bt_vendor.conf (run time).
#            UART /dev/ttyHSL1, 3 Mbaud, low-power mode off
#   Access   bluetooth/init.q20.bluetooth.rc (chown of the UART and rfkill, address file),
#            bluetooth/sepolicy/ (added by BoardConfig.mk)
#   Address  bluetooth/q20-bt-addr.sh: a locally administered address made once on this phone and
#            kept in /data (the default), or the value of androidboot.btmacaddr when the command
#            line has one (the HAL reads ro.boot.btmacaddr). Properties: bluetooth/bluetooth.prop
#            (added by BoardConfig.mk)
#   A2DP     Bluetooth audio HAL 2.1 + audio.bluetooth.default (software SBC). Policy file: see the
#            audio section below
#   VINTF    manifest_bluetooth.xml (IBluetoothHci 1.0, IBluetoothAudioProvidersFactory 2.1), added
#            by BoardConfig.mk
Q20_WITH_BLUETOOTH ?= true
ifeq ($(Q20_WITH_BLUETOOTH),true)
PRODUCT_PACKAGES += \
    android.hardware.bluetooth@1.0-impl \
    android.hardware.bluetooth@1.0-service \
    libbt-vendor
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml \
    $(LOCAL_PATH)/bluetooth/bt_vendor.conf:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth/bt_vendor.conf \
    $(LOCAL_PATH)/bluetooth/init.q20.bluetooth.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.q20.bluetooth.rc \
    $(LOCAL_PATH)/bluetooth/q20-bt-addr.sh:$(TARGET_COPY_OUT_VENDOR)/bin/q20-bt-addr.sh
# Bluetooth firmware patch file (.hcd) of the BCM4334: like the Wi-Fi files, the phone's own file,
# placed in /mnt/vendor/q20-firmware at boot (FW_PATCHFILE_LOCATION of bluetooth/vnd_classic.txt).
# Without it libbt brings the chip up on its ROM firmware, unpatched ("vendor lib preload failed to
# open", hardware.c). A copy in the image only with Q20_FIRMWARE_IN_IMAGE=true:
ifeq ($(Q20_FIRMWARE_IN_IMAGE),true)
ifneq ($(wildcard $(Q20_WIFI_BLOBS)/vendor/firmware/BCM4334B0.hcd),)
PRODUCT_COPY_FILES += \
    $(Q20_WIFI_BLOBS)/vendor/firmware/BCM4334B0.hcd:$(TARGET_COPY_OUT_VENDOR)/firmware/BCM4334B0.hcd
else
$(warning Q20: Q20_FIRMWARE_IN_IMAGE=true but no Bluetooth patch file at $(Q20_WIFI_BLOBS)/vendor/firmware/BCM4334B0.hcd)
endif
endif
# Time limit for HCI start-up (power, patch download, address write). Past the default 2900 ms the
# Bluetooth process aborts (system/bt hci/src/hci_layer.cc). 8 seconds also covers trials at a low
# baud rate (at 115200 the download alone takes about 5 seconds).
# The bluetooth_prop context cannot be written by vendor_init, so the value goes to /system/build.prop.
PRODUCT_SYSTEM_PROPERTIES += \
    bluetooth.enable_timeout_ms=8000
# A2DP: the AOSP default path. The audio HAL service also registers Bluetooth audio HAL 2.1
# (hardware/interfaces/audio/common/all-versions/default/service/service.cpp) and the stack looks
# that HAL up in the VINTF manifest (system/bt audio_hal_interface/hal_version_manager.h). No new
# SELinux allow rule is needed (the hwservice is labelled hal_audio_hwservice and bluetooth is a
# hal_audio client: system/sepolicy private/hwservice_contexts, private/bluetooth.te).
PRODUCT_PACKAGES += \
    android.hardware.bluetooth.audio@2.1-impl \
    audio.bluetooth.default
else
# Q20_WITH_BLUETOOTH=false: without the HAL, remove the feature declaration so that
# BluetoothService does not start (see the head of configs/q20-no-bluetooth.xml). handheld_core_hardware.xml declares
# android.hardware.bluetooth, so leaving the feature file out is not enough.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/q20-no-bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/q20-no-bluetooth.xml
endif

# ---------------------------------------------------------------------------
# Audio
# ---------------------------------------------------------------------------
# Q20_AUDIO_HAL picks the primary audio HAL:
# caf  : audio.primary.msm8960, the CAF HAL of hardware/qcom-caf/msm8960/audio (hal/ with the
#        msm8960 platform), for the kernel's sound card q20-classic-snd. Speaker, earpiece and
#        handset microphone (mono), 48 kHz, fixed codec gains, no calibration library. Voice of
#        circuit-switched calls only with ro.vendor.q20.audio.voice=true (audio/voice.prop,
#        dev flavour; BoardConfig.mk "Audio") and a kernel booted with q20_audio_voice=on.
#        Files in audio/:
#          mixer_paths.xml                      codec and DSP settings of the "speaker",
#                                               "handset" (earpiece), "handset-mic" and
#                                               use-case paths ("voice-call" among them)
#          audio_platform_info.xml              only the primary output and the primary input may
#                                               open the card
#          primary_audio_policy_configuration.xml  the policy's primary module (speaker and
#                                               built-in microphone)
#          primary_audio_policy_configuration_voice.xml  the same plus the earpiece; installed in
#                                               its place with the voice gate (below)
#          voice.prop                           ro.vendor.q20.audio.voice=true, the voice gate (dev
#                                               only; added by BoardConfig.mk)
#        Build switches in BoardConfig.mk ("Audio"); the voice-call switches come from patches of
#        android/patches/series.txt. Host test: audio/hosttest/.
#        Default of the dev flavour: its boot configuration (devices/classic/boot/development.json,
#        q20_audio= and q20_audio_amp=) and the test kernel configuration bring up the card; the
#        microphone needs kernel patches 0094/0095 as well.
# stub : AOSP's audio.primary.default (no sound). Enough for audioserver and the system UI to come
#        up. Default of the standard flavour: the release kernel and default.json have no sound
#        card, and without a card the CAF HAL does not open (it waits about 40 s for one, then the
#        audio policy has no primary output).
# audio.primary.default is in /vendor/lib/hw with either choice (build/make/target/product/
# handheld_vendor.mk adds it). libhardware takes audio.primary.msm8960 before it when that file
# exists: ro.hardware (classic) and ro.product.board (MSM8960) name no module, ro.board.platform
# (msm8960) does.
ifeq ($(BB2DROID_FLAVOUR),dev)
Q20_AUDIO_HAL ?= caf
else
Q20_AUDIO_HAL ?= stub
endif
ifeq ($(filter caf stub,$(Q20_AUDIO_HAL)),)
$(error Q20: Q20_AUDIO_HAL must be caf or stub, not '$(Q20_AUDIO_HAL)')
endif

PRODUCT_PACKAGES += \
    android.hardware.audio@6.0-impl \
    android.hardware.audio.effect@6.0-impl \
    android.hardware.audio.service \
    audio.r_submix.default \
    audio.usb.default \
    libaudio-resampler

ifeq ($(Q20_AUDIO_HAL),caf)
PRODUCT_PACKAGES += \
    audio.primary.msm8960
# The earpiece is in the policy only with the voice gate: calls and apps in communication mode then
# play to it. The condition is the one under which BoardConfig.mk ("Audio") adds audio/voice.prop
# (ro.vendor.q20.audio.voice=true); keep the two the same (audio/hosttest checks it). Without the
# gate the policy is the speaker and the built-in microphone only, as before voice existed.
ifeq ($(or $(BB2DROID_FLAVOUR),dev),dev)
Q20_AUDIO_POLICY := primary_audio_policy_configuration_voice.xml
else
Q20_AUDIO_POLICY := primary_audio_policy_configuration.xml
endif
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/audio/mixer_paths.xml:$(TARGET_COPY_OUT_VENDOR)/etc/mixer_paths.xml \
    $(LOCAL_PATH)/audio/audio_platform_info.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_platform_info.xml \
    $(LOCAL_PATH)/audio/$(Q20_AUDIO_POLICY):$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml
else
PRODUCT_PACKAGES += \
    audio.primary.default
PRODUCT_COPY_FILES += \
    frameworks/av/services/audiopolicy/config/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml
endif

# Top-level policy, the same for both HALs: it includes primary_audio_policy_configuration.xml
# (above) and the remote submix module.
ifeq ($(Q20_WITH_BLUETOOTH),true)
# With the Bluetooth audio module "bluetooth" (audio.bluetooth.default: A2DP) added. It differs
# from the generic file by one xi:include line.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bluetooth/audio_policy_configuration_bt.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration.xml
else
PRODUCT_COPY_FILES += \
    frameworks/av/services/audiopolicy/config/audio_policy_configuration_generic.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml
endif

# surround_sound_configuration_5_0.xml is xi:included by audio_policy_configuration_generic.xml.
# Without the file libxml's XInclude processing fails, the policy engine reads no volume curve at
# all (EngineConfig.cpp parseLegacyVolumeFile) and every stream gets the volume range 0…0
# (seen on the device as "Min 0 Max 0" in dumpsys audio).
PRODUCT_COPY_FILES += \
    frameworks/av/services/audiopolicy/config/surround_sound_configuration_5_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/surround_sound_configuration_5_0.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/usb_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/usb_audio_policy_configuration.xml \
    frameworks/av/media/libeffects/data/audio_effects.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects.xml

# ---------------------------------------------------------------------------
# Camera
# ---------------------------------------------------------------------------
# Q20_CAMERA_HAL:
# camera: camera.q20 (camera/), the camera HAL module. Rear (S5K3H7 or OV8835, lens) and front (A2030)
#         cameras through the test kernel's V4L2 capture nodes (q20_cam=v4l2), raw
#         Bayer turned into preview, YUV and JPEG on the CPU, a small 3A; the torch
#         (/sys/class/leds/torch, q20_torch=on) as the rear camera's flash unit and as the flashlight
#         tile's torch. Loaded by the AOSP camera provider 2.4 (legacy wrapper, instance legacy/0).
#         What it brings in:
#           HAL      camera.q20 (ro.hardware.camera=q20, camera/camera.prop, added by BoardConfig.mk)
#           Service  android.hardware.camera.provider@2.4-service (32-bit) and -impl, user cameraserver
#           Nodes    camera/init.q20.camera.rc (owner of the torch's brightness node); the capture
#                    nodes' owner is in rootdir/etc/ueventd.classic.rc; camera/sepolicy/ (types of their
#                    own, access for the camera HAL alone; added by BoardConfig.mk)
#           VINTF    manifest_camera.xml (ICameraProvider 2.4 legacy/0), added by BoardConfig.mk
#           Features camera/q20-camera.xml: camera, camera.any, camera.autofocus, camera.flash,
#                    camera.front
#           Media    camera/media_profiles_V1_0.xml: camcorder profiles for both cameras up to 720x480
#         Without capture nodes (another kernel) the HAL offers the torch-only camera of before (or
#         nothing without the torch). Default of the dev flavour; its boot configuration needs
#         q20_torch=on and, for capture, q20_cam=v4l2. Host test: camera/hosttest/.
# none  : no camera HAL, no provider, no camera feature (the camera service runs with no camera).
#         Default of the standard flavour, which fixes it: the release kernel has neither the torch nor
#         the capture driver.
# BoardConfig.mk computes the same default (product and board configuration must agree).
ifeq ($(BB2DROID_FLAVOUR),dev)
Q20_CAMERA_HAL ?= camera
else
Q20_CAMERA_HAL ?= none
endif
ifeq ($(filter camera none,$(Q20_CAMERA_HAL)),)
$(error Q20: Q20_CAMERA_HAL must be camera or none, not '$(Q20_CAMERA_HAL)')
endif
ifeq ($(Q20_CAMERA_HAL),camera)
PRODUCT_PACKAGES += \
    android.hardware.camera.provider@2.4-impl \
    android.hardware.camera.provider@2.4-service \
    camera.q20
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/camera/init.q20.camera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.q20.camera.rc \
    $(LOCAL_PATH)/camera/q20-camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/q20-camera.xml \
    $(LOCAL_PATH)/camera/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml
endif

# ---------------------------------------------------------------------------
# Mobile data (dev): Q20ModemData
# ---------------------------------------------------------------------------
# modem/agent/: a platform-signed privileged app (/system/system_ext/priv-app) that registers a
# NetworkAgent (cellular, INTERNET) for the data call the QMI test program of tools/modem-sim/
# brings up, from the settings that program writes to /data/local/modem/qmi-data.env; ConnectivityService
# then sets up the interface's network, DNS and validation. android.permission.NETWORK_FACTORY is a
# signature permission (granted by the platform key): no privapp-permissions entry is needed (LineageOS
# enforces that allow-list, ro.control_privapp_permissions=enforce, for signature|privileged permissions
# only). A persistent app with no timer and no foreground service: it watches the folder with inotify,
# does nothing while the folder is absent, and shows a notification only while its network is
# registered. dev only: the file and the program that writes it are test pieces.
ifeq ($(BB2DROID_FLAVOUR),dev)
PRODUCT_PACKAGES += \
    Q20ModemData
endif

# ---------------------------------------------------------------------------
# Telephony (Q20_WITH_TELEPHONY=true, from the environment; see lineage_classic.mk and
# BoardConfig.mk): rild with modem/ril/'s libq20-ril on the kernel's /dev/smdcntl0 (needs the boot word
# q20_modem=data for mobile data). The RIL configures rmnet0 itself and answers data calls; SMS and
# call control are on in the dev flavour only (modem/ril/ril-dev.prop). Q20ModemData above is then the
# fallback: it registers nothing unless the QMI test program writes its settings file.
# ---------------------------------------------------------------------------
ifeq ($(Q20_WITH_TELEPHONY),true)
$(call inherit-product, $(LOCAL_PATH)/modem/ril/telephony.mk)
endif
# The dev flavour with telephony: config_voice_capable and config_sms_capable true
# (overlay-telephony-dev/), put first so that it wins over overlay/ (false). Here, not in telephony.mk:
# inherit-product puts an inherited file's DEVICE_PACKAGE_OVERLAYS after this file's, where overlay/
# would win.
ifeq ($(Q20_WITH_TELEPHONY),true)
ifeq ($(BB2DROID_FLAVOUR),dev)
DEVICE_PACKAGE_OVERLAYS := $(LOCAL_PATH)/overlay-telephony-dev $(DEVICE_PACKAGE_OVERLAYS)
endif
endif

# ---------------------------------------------------------------------------
# Media: software codecs only (Codec2 swcodec APEX + the Google OMX lists). VIDC hardware codecs
# are left for later.
# ---------------------------------------------------------------------------
PRODUCT_COPY_FILES += \
    frameworks/av/media/libstagefright/data/media_codecs_google_audio.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_audio.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_video_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_video_le.xml \
    $(LOCAL_PATH)/configs/media_codecs.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml
# To enable hardware codecs ([flo][htc]): libOmxVdec libOmxVenc libOmxCore libstagefrighthw
#   libc2dcolorconvert, the android.hardware.media.omx manifest entry, debug.stagefright.ccodec=0
#   and the VIDC firmware in /vendor/firmware.
# Reference trees needed extra seccomp policy on 3.4: [flo] seccomp_policy/mediaextractor.policy,
#   [klte] seccomp/mediacodec.policy. Take them if a media process dies with SIGSYS.

# ---------------------------------------------------------------------------
# DRM: clearkey only (software). No Widevine.
# ---------------------------------------------------------------------------
PRODUCT_PACKAGES += \
    android.hardware.drm@1.4-service.clearkey

# ---------------------------------------------------------------------------
# Google Play services: MindTheGapps 12.1.0 arm
# ---------------------------------------------------------------------------
# Off by default: Google apps are not in the repository and not in a default image. To add them,
# run install-device-tree.sh with BB2DROID_GAPPS_ZIP naming a package you supply (it checks the zip
# against its sha256, unpacks it to vendor/q20-gapps/ in the source tree and puts gapps/q20-gapps.mk
# and Android.mk next to it), then build with Q20_WITH_GMS=true. With the switch on and the
# fragment missing the build goes on without GMS (a warning only).
# The set is chosen with Q20_GMS_SET=core (default) | full.
Q20_WITH_GMS ?= false
ifeq ($(Q20_WITH_GMS),true)
ifneq ($(wildcard vendor/q20-gapps/q20-gapps.mk),)
$(call inherit-product, vendor/q20-gapps/q20-gapps.mk)
else
$(warning Q20: vendor/q20-gapps/q20-gapps.mk is missing. Run install-device-tree.sh first (building without GMS))
endif
endif

# ---------------------------------------------------------------------------
# Dialer. The phone is Wi-Fi only for now: no telephony (no RIL, config_voice_capable=false).
# One app, the LineageOS Dialer, is added so that the default action of the call key, dial
# (q20-keys.sh), has a screen to open. TeleService and Telecom are already in aosp_base. The product
# as a whole is not switched to a telephony product (Q20_WITH_TELEPHONY=true, lineage_classic.mk).
# ---------------------------------------------------------------------------
Q20_WITH_DIALER ?= true
ifeq ($(Q20_WITH_DIALER),true)
ifneq ($(Q20_WITH_TELEPHONY),true)
PRODUCT_PACKAGES += \
    Dialer
endif
endif

# ---------------------------------------------------------------------------
# HALs that depend on kernel drivers
# ---------------------------------------------------------------------------
# Lights (LM3585 backlight + PM8922 RGB). Shipped by default: with q20_bl=on on its command line
#   the kernel provides /sys/class/leds/lcd-backlight/brightness (0–255). Without that node the HAL
#   does not die; only its writes fail.
#   [flo]: android.hardware.light@2.0-impl android.hardware.light@2.0-service lights.msm8960
#   lights.msm8960 (hardware/qcom-caf/msm8960/display/liblight) writes
#   /sys/class/leds/lcd-backlight, red, green and blue. With the kernel LEDs named that way no new
#   HAL is needed.
#   Composer 2.1 has no brightness control, so 12L sets the backlight through the lights HAL.
#   Without the HAL the brightness is fixed.
Q20_WITH_LIGHTS ?= true
ifeq ($(Q20_WITH_LIGHTS),true)
PRODUCT_PACKAGES += \
    android.hardware.light@2.0-impl \
    android.hardware.light@2.0-service \
    lights.msm8960
# BoardConfig.mk adds the VINTF fragment manifest_lights.xml under the same switch.
endif

# Vibrator (PM8922 VIB_DRV; timed_output "vibrator" from the kernel's board-q20-vib.c).
#   The node exists only with q20_vib=on on the kernel command line. Without it the HAL service
#   starts but on() fails (no vibration, nothing else).
#   Q20_VIBRATOR_HAL := lineage (default) hardware/lineage/interfaces/vibrator/1.0-lineage:
#       /sys/devices/virtual/timed_output/vibrator/{enable,vtg_level,vtg_min,vtg_max}. Has strength
#       control (setAmplitude) and the CLICK effect. The kernel reports vtg_min 25 and vtg_max 30
#       (units of 100 mV: 2.5–3.0 V). The executable label (hal_vibrator_default_exec) and the
#       sysfs label (sysfs_vibrator) are in device/lineage/sepolicy/common.
#   Q20_VIBRATOR_HAL := aosp  [htc]: android.hardware.vibrator@1.0-impl + -service +
#       vibrator.default (libhardware): uses only /sys/class/timed_output/vibrator/enable (or
#       /sys/class/leds/vibrator when that is missing). No strength control. Without the node the
#       HAL cannot open and the service is not registered (Android sees no vibrator).
#   The AIDL default implementation of 12L AOSP (android.hardware.vibrator-service.example) is an
#   example that drives no hardware, so it is not used.
Q20_WITH_VIBRATOR ?= true
Q20_VIBRATOR_HAL ?= lineage
ifeq ($(Q20_WITH_VIBRATOR),true)
ifeq ($(Q20_VIBRATOR_HAL),aosp)
PRODUCT_PACKAGES += \
    android.hardware.vibrator@1.0-impl \
    android.hardware.vibrator@1.0-service \
    vibrator.default
else
PRODUCT_PACKAGES += \
    android.hardware.vibrator@1.0-service.lineage
endif
# BoardConfig.mk adds the VINTF fragment manifest_vibrator.xml (HIDL 1.0 IVibrator/default, the
# same for both implementations) under the same switch.
endif

# Sensors (GSBI12 I2C: LIS3DSH accelerometer, MPU-3050 gyroscope, AMI306 magnetometer, RPR-0400
# light and proximity).
#   The input devices (q20-accel, q20-gyro, q20-mag, q20-light, q20-prox) exist only with
#   q20_sensors=on on the kernel command line. Without it the HAL opens with an empty list and the
#   service runs (there are just no sensors). The holster switch q20-hall is not a sensor: it is the
#   SW_LID of InputReader.
#   sensors.q20 (sensors/): our own libhardware HAL (device API 1_3) reading evdev. Why DASH was not
#     imported is explained at the top of sensors.c.
#   android.hardware.sensors@1.0-impl/-service: AOSP's HIDL 1.0 passthrough wrapper. The 12L
#     SensorService accepts 1.0.
#   init.q20-sensors.rc: overrides the service to add the input group (/dev/input/event* is
#     root:input 0660) and creates /data/vendor/sensors (magnetometer calibration). It pairs with
#     the sensor lines of ueventd.classic.rc (enable, poll_delay → system).
#     Security weakening: the sensor service (uid system) can also read the keyboard and touch
#     evdev nodes (see the head of that file).
#   overlay-sensors/: rotation, automatic brightness, sleep in the holster. It must come before
#     overlay/ to win (earlier entries of the list take priority; see the head of its config.xml).
#   Feature declarations: one per sensor the kernel provides, the gyroscope included (the chip at
#     0x69 is an MPU-3050 that BB10 leaves asleep; the kernel wakes it before identifying it). Apps
#     that require a feature are hidden from or refused on a phone that does not declare it.
#   sensors/hosttest/: host test of sensors.q20 against a fake sysfs and event pipes.
#   BoardConfig.mk adds the VINTF fragment manifest_sensors.xml and the property file sensors.prop
#   (ro.hardware.sensors=q20) under the same switch.
Q20_WITH_SENSORS ?= true
ifeq ($(Q20_WITH_SENSORS),true)
PRODUCT_PACKAGES += \
    android.hardware.sensors@1.0-impl \
    android.hardware.sensors@1.0-service \
    sensors.q20
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/init.q20-sensors.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.q20-sensors.rc \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml
DEVICE_PACKAGE_OVERLAYS := $(LOCAL_PATH)/overlay-sensors $(DEVICE_PACKAGE_OVERLAYS)
endif

# Lineage Health (charging control): there is no vendor.lineage.health HAL, so the feature
#   declaration org.lineageos.health is removed. With the declaration but no service, LineageParts
#   crashes with "Unable to get HealthInterfaceService". Details at the head of that file.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/q20-no-lineage-health.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/q20-no-lineage-health.xml

# Power HAL: [flo][htc][klte] use android.hardware.power-service-qti +
#   android.hardware.power.stats@1.0-service.mock. Not included. The cpufreq governor and the input
#   boost are left at fixed values in init.classic.rc.
# Thermal: the kernel's msm_thermal and tsens do the protecting. No Thermal HAL.
# Memtrack: memtrack.msm8960, with the Adreno graphics fragment (graphics/).

# ---------------------------------------------------------------------------
# ZRAM (together with zramsize in the fstab)
# ---------------------------------------------------------------------------
# The size is provisional until measured. [flo] has no zram in its fstab, [blue] uses 768 MiB (with
# 1 GiB of RAM), [klte] uses swapon_all.
