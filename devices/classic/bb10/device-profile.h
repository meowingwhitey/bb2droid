/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * device-profile.h — PER-DEVICE PROFILE of the BB10-side tools (C side).
 *
 *   Device:    BlackBerry Classic (Q20), SQC100-1, MSM8960
 *   Firmware:  BB10 10.3.3.3216
 *
 * Physical addresses that are true for this phone and this firmware only. The tools under bb10/
 * include this file through -I devices/$DEVICE/bb10 (DEVICE defaults to classic). The same
 * values for the Python tools are in payload-policy.py next to this file; make-payload.py's
 * self-test compares the two. Another phone or firmware needs its own copy of both files with
 * its own values (devices/_template/bb10 has empty skeletons). Do not copy these values to a
 * different device: every one of them decides where a tool reads or where the handoff writes.
 *
 * Where the values come from: the RAM map in devices/classic/hardware/memory-map.csv and the
 * stock startup arguments of this firmware ("-p 0xBF1F7000,0xE00000,preservedmem").
 */
#ifndef BB2DROID_DEVICE_PROFILE_H
#define BB2DROID_DEVICE_PROFILE_H

/* TrustZone RAM (asinfo "tz"). A non-secure read of it may raise an external abort. */
#define DEV_TZ_RAM_FIRST 0x8F700000u
#define DEV_TZ_RAM_LAST 0x8F7FFFFFu

/* KPSS timer and watchdog block, CPU0 view (msm-3.4: MSM8960_TMR0_PHYS). */
#define DEV_KPSS_BASE 0x0208A000u

/* The GPU's core clock (GFX3D_CC of the MMSS clock controller) and its branch bit, set while the clock runs. Only read:
 * the loader waits with the jump until BB10 has nothing to draw. A profile without these two does not wait. */
#define DEV_GPU_CLOCK_REG 0x04000080u
#define DEV_GPU_CLOCK_ON 0x00000001u

/* The preserved-memory region the stock startup reserves, and the tail of it that the stock
 * software leaves unused (where the trace object and the park page are reserved). */
#define DEV_PMEM_BASE 0xBF1F7000u
#define DEV_PMEM_SIZE 0x00E00000u
#define DEV_PMEM_TAIL_FIRST 0xBFEFB000u
#define DEV_PMEM_TAIL_LAST 0xBFFF6FFFu

/* Lowest physical address the handoff blob may be placed at (end of the second deny range + 1). */
#define DEV_BLOB_FLOOR 0x8FE00000u

/* The four address ranges (inclusive first, last) a handoff blob must never write: not RAM
 * (MMIO, IMEM); SMEM, boot data, the QNX image, modem, LPASS, TrustZone and EFS RAM; the
 * reset_info page and the preserved-memory table of contents; the ramdump descriptor page. */
#define DEV_HARD_DENY                                                                              \
    { 0x00000000u, 0x7FFFFFFFu, 0x80000000u, 0x8FDFFFFFu, 0xBF1F6000u, 0xBF1F7FFFu, 0xBFFFF000u,  \
      0xBFFFFFFFu }

/* QNX system RAM below the Linux memory banks: where the SCM buffer of the stock TrustZone
 * manager can be (its address differs from boot to boot). */
#define DEV_SCM_WINDOWS                                                                            \
    { { 0x81CC5000u, 0x86432FFFu }, { 0x8EC00000u, 0x8F6FFFFFu }, { 0x8F800000u, 0x8FAFFFFFu } }

#endif
