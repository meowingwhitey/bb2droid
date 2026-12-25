/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * device-profile.h — PER-DEVICE PROFILE of the BB10-side tools (C side). TEMPLATE: no values.
 *
 *   Device:    <model>
 *   Firmware:  <BB10 version>
 *
 * Define every name listed below with the value measured on the phone, note where each value
 * comes from, and delete the #error line. devices/classic/bb10/device-profile.h shows the form.
 * Its values belong to the Classic only.
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

#error "devices/_template is a skeleton: copy it to devices/<name> and fill in the values"

/* TrustZone RAM, inclusive: DEV_TZ_RAM_FIRST, DEV_TZ_RAM_LAST */
/* Timer and watchdog block: DEV_KPSS_BASE */
/* Optional, the GPU's core clock register and the bit that is set while it runs: DEV_GPU_CLOCK_REG, DEV_GPU_CLOCK_ON */
/* Preserved-memory region and its unused tail (inclusive): DEV_PMEM_BASE, DEV_PMEM_SIZE,
 * DEV_PMEM_TAIL_FIRST, DEV_PMEM_TAIL_LAST */
/* Lowest address of the handoff blob: DEV_BLOB_FLOOR */
/* Four inclusive ranges a blob never writes, as an initializer of eight words: DEV_HARD_DENY */
/* Three inclusive windows of the stock SCM buffer, as an initializer of three pairs:
 * DEV_SCM_WINDOWS */

#endif
