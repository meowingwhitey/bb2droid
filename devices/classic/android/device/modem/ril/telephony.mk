# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
# Product part of telephony (included by device.mk when Q20_WITH_TELEPHONY=true; lineage_classic.mk
# then also inherits common_mini_phone.mk and aosp_base_telephony.mk, which bring rild, libril,
# TeleService, Telecom and the carrier configuration). This adds the vendor RIL library and declares
# GSM/UMTS/LTE telephony. config_voice_capable and config_sms_capable: false (overlay/), true in the dev
# flavour (overlay-telephony-dev/, added by device.mk), which also switches the RIL's call control and SMS
# subsets on (ril-dev.prop, BoardConfigRil.mk) and has the voice audio path (audio/voice.prop). Dialer (with its in-call screen), Telecom and TeleService come with
# aosp_base_telephony.mk; android.software.connectionservice with handheld_core_hardware.xml.
# The APN list is LineageOS's own: common_mini_phone.mk inherits vendor/lineage/config/telephony.mk,
# whose apns-conf.xml module (vendor/lineage/prebuilt/common, Apache-2.0) installs it as
# /system/product/etc/apns-conf.xml, where TelephonyProvider reads it. Not added again here.
PRODUCT_PACKAGES += \
    libq20-ril

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml
