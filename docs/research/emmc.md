<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

> Imported from [giannoccarol/blackberry-classic-android](https://github.com/giannoccarol/blackberry-classic-android/blob/3854e107a90749ecff132adb32614dd60ff33756/docs/hardware/emmc.md), research done on a
> Classic SQC100-1 with BB10 10.3.3.3216 before this fork existed (commit 3854e10). Links to
> tools and raw results point to that repository at that commit. Where bb2droid's own
> documentation says otherwise, bb2droid's is the newer finding.

# eMMC

Phone: BlackBerry Classic SQC100-1, OS 10.3.3.3216, platform `MSM8960_V3.2.1.1_F_CLASSICROW`.
Date: 2026-12-06. Tool: `tools/emmcprobe/emmcprobe.py -g` (read-only).
Raw output: [results/emmcprobe-sqc100-1-10.3.3.3216.txt](https://github.com/giannoccarol/blackberry-classic-android/blob/3854e107a90749ecff132adb32614dd60ff33756/results/emmcprobe-sqc100-1-10.3.3.3216.txt).

## Chip (verified)

Toshiba (MID 0x11), product `016G93`, made 04/2013. eMMC 4.5 (EXT_CSD_REV 6), 8-bit bus,
running at 52 MHz high speed (HS_TIMING 1), HS200-capable (DEVICE_TYPE 0x17).
30777344 sectors of 512 bytes (15028 MiB). Two boot areas of 4 MiB, RPMB of 512 KiB. Write-protect group: 16 MiB (32768 sectors). Erase group: 4 MiB.

## Write protection (verified)

| What | Register | State |
|---|---|---|
| Boot areas boot0 and boot1 | BOOT_WP = 0x04, BOOT_WP_STATUS | permanently protected, both |
| Boot configuration | BOOT_CONFIG_PROT = 0x10 | permanently locked; boot from area 1 |
| User area, permanent WP | USER_WP = 0xd0 | permanent WP disabled forever (US_PERM_WP_DIS) |
| User area, power-on WP | USER_WP | not set |
| User area groups | CMD31 on all 940 groups | 938 unprotected, groups 3-4 temporary |

Groups 3-4 are LBA 98304-163839 (48-80 MiB from the start), inside a region that has no
`/dev/emmc` node. Temporary protection can be cleared with CMD29, so it guards against
accidents, not against a kernel.

What it means:

- The bootloader and its configuration cannot be changed. BB10 always boots first.
- Everything else, BB10 itself and the per-phone data included, is writable by anything
  that drives the controller. A Linux kernel must carry its own write fence (phase 2).

## Layout (verified)

`uda0` is the whole user area. The BB10 driver exposes named windows on it; the partition
table is RIM's own format at LBA 40 (magic `0x92be564a`), not MBR or GPT.

| Node | Start LBA | Sectors | Size | Writes since boot | Notes |
|---|---|---|---|---|---|
| (uda0) | 0 | 128 | 64 KiB | | RIM partition table at LBA 40 |
| nvram0 | 128 | 8064 | 3.9 MiB | 1336 | per-phone data |
| cal_work0 | 8192 | 73728 | 36 MiB | 99513 | calibration, written often |
| (uda0) | 81920 | 114688 | 56 MiB | | no node; WP groups 3-4 inside |
| dmi0 | 196608 | 65536 | 32 MiB | 0 | |
| os0 | 262144 | 1048576 | 512 MiB | 0 | BB10 OS, active slot |
| os1 | 1310720 | 1048576 | 512 MiB | 0 | BB10 OS, other slot (same version) |
| radio0 | 2359296 | 524288 | 256 MiB | 0 | modem firmware |
| user0 | 2883584 | 27893760 | 13620 MiB | 720249 | BB10 data, 10.7 GiB free |
| boot0 | (boot area 1) | 8192 | 4 MiB | 0 | bootloader, permanent WP |
| boot1 | (boot area 2) | 8192 | 4 MiB | 0 | permanent WP |

What the phase 0 backup shows inside the regions (verified, 2026-12-06):

- The unnamed region holds data only at LBA 81920 (1 MiB) and LBA 98304 (4 MiB, the start of
  the temporarily protected groups). Both blocks begin with the same header `45 3f 33 23`;
  the other 51 MiB are zero. Inferred: a working copy and a protected backup of the same
  per-phone record.
- cal_work0 starts with a QNX boot record: it is a QNX file system.
- dmi0 uses its first 2 MiB, the rest is zero.

Inside os0/os1 and radio0 the driver shows sub-partitions by type (`os0t179`, `radio0t178`,
`radio0t179`): type 179 is a 500 MiB window at offset 24576 sectors in each OS slot, type
178/179 are two 127 MiB windows in radio0 (inferred: two radio images, A/B).

`fsencrypt` puts `/`, `/accounts/1000/shared` and `/var` on user0 in crypto domain 0. We took
domain 0 as unencrypted; **verified on 2026-12-08** in the fork (`bb10/emmc-map`): a file in `/var`
read through the file system and its sectors read from uda0 at the absolute offset are byte for
byte equal, so a Linux kernel can read image files stored there as plain sectors.

## How the probe stays read-only (verified in the driver)

From the disassembly of `devb-sdmmc-rim-msmsdcc` (OS 10.3.3.3216):

- `DCMD_SDMMC_CARD_REGISTER` accepts only action 0 (read).
- `DCMD_SDMMC_PART_INFO`: action 0 reads, action 1 reads and clears the counters.
- `DCMD_SDMMC_WRITE_PROTECT` maps actions through the table [29, 28, 30, 31]: action 0 is
  CMD29 (clear WP), 1 is CMD28 (set WP), 2 is CMD30 and 3 is CMD31 (both reads). The probe
  only sends action 3. In the CMD31 answer, the two lowest bits are the first group asked.
