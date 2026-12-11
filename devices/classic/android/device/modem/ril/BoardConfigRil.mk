# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
# Board part of telephony (included by BoardConfig.mk when Q20_WITH_TELEPHONY=true, which the build
# must take from the environment so that board and product agree): the radio HAL in the VINTF
# manifest, the rild properties, the label of /dev/smdcntlN.
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/modem/ril/manifest_radio.xml
TARGET_VENDOR_PROP += $(DEVICE_PATH)/modem/ril/ril.prop
# The dev flavour switches the RIL's SMS and call control subsets on (ril-dev.prop); unset elsewhere.
ifeq ($(or $(BB2DROID_FLAVOUR),dev),dev)
TARGET_VENDOR_PROP += $(DEVICE_PATH)/modem/ril/ril-dev.prop
endif
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/modem/ril/sepolicy
