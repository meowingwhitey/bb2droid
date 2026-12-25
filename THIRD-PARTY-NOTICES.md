<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Third-party notices

bb2droid's own code, scripts and documentation are under the Apache License 2.0, and its
kernel patch series is under the GNU General Public License, version 2 (see [`NOTICE`](NOTICE)
and [`LICENSES/`](LICENSES)). This file lists everything else: every third-party work that
bb2droid contains, changes, downloads, or places in an image it publishes.

Each entry gives the component, what it is used for here, where it comes from and at which
revision, its licence, the notice its authors ask to be reproduced (in their words), whether
bb2droid changes it, and where it ends up. **Every component listed here remains under its
original licence. Nothing in bb2droid's own licence changes the terms of a third-party
component.**

The entries are grouped by the furthest place a component reaches:

- [A. In this repository](#a-in-this-repository)
- [B. Patched by this repository](#b-patched-by-this-repository)
- [C. Fetched at build or install time](#c-fetched-at-build-or-install-time)
- [D. Placed in release images by bb2droid](#d-placed-in-release-images-by-bb2droid)
- [E. Build and test tools, not distributed](#e-build-and-test-tools-not-distributed)
- [F. Not distributed: taken from your own phone, or installed by you](#f-not-distributed-taken-from-your-own-phone-or-installed-by-you)

Three entries have **no licence that permits redistribution, or none that could be found**.
Their headings say **no redistribution licence**: the Adreno user-space driver
(D1), AutoRoot (F3), and the microcode file `a225p5_pm4.fw` (F5).

## The rest of a LineageOS image

An Android image built with this repository is LineageOS 19.1 (Android 12L). Apart from the
components listed below, everything in it comes from the LineageOS and Android Open Source
Project source trees, which consist of several hundred separately licensed projects
(predominantly Apache-2.0; also BSD, MIT, GPL-2.0 for a few executables, and others).

- LineageOS: <https://lineageos.org>, source at <https://github.com/LineageOS>.
- LineageOS-UL (the forks for old kernels this port builds on): <https://github.com/LineageOS-UL>.
- Android Open Source Project: <https://source.android.com>.

The Android build collects the licence and notice of every module it installs and writes
them into the image itself: `/system/etc/NOTICE.xml.gz`, and the files of the same name
under `/vendor/etc`, `/product/etc` and `/system_ext/etc`. On the phone they are shown under
**Settings → About phone → Legal information → Third-party licenses**. Those generated
notices are the authoritative list for the contents of an image; this file does not repeat
them.

---

## A. In this repository

Third-party text that is committed to this repository, as files adapted from other work or
as licence texts.

### A1. Android Open Source Project: gralloc module

- **Purpose here:** basis of the two graphics buffer modules of the BlackBerry Classic,
  `devices/classic/android/device/gralloc/` (all files) and
  `devices/classic/android/device/gralloc-ion/framebuffer.cpp`, `gralloc.cpp`,
  `gralloc_priv.h`.
- **Upstream:** `hardware/libhardware`, `modules/gralloc/`, as in LineageOS 19.1:
  <https://github.com/LineageOS/android_hardware_libhardware> (branch `lineage-19.1`,
  commit `d05ce0065b8147d05adf0d68c8a182ebbe668d27`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>
  ([`LICENSES/Apache-2.0.txt`](LICENSES/Apache-2.0.txt)).
- **Required notice** (file headers, kept in every file; and the upstream `NOTICE`):

  > Copyright (C) 2008 The Android Open Source Project
  >
  > Licensed under the Apache License, Version 2.0 (the "License"); you may not use this
  > file except in compliance with the License. You may obtain a copy of the License at
  > http://www.apache.org/licenses/LICENSE-2.0

  > Copyright (c) 2005-2008, The Android Open Source Project

- **Modified by bb2droid:** in part. `mapper.cpp` and `gralloc_priv.h` of `gralloc/` are
  unmodified copies, byte-identical to upstream at the commit above. `gr.h`, `gralloc.cpp` and
  `framebuffer.cpp` of `gralloc/` and the three files of `gralloc-ion/` are modified, and each
  modified file says so in its header.
- **Where it ends up:** in this repository; compiled into release images
  (`gralloc.classic`, `gralloc.q20ion`).

It remains under its original licence.

### A2. Qualcomm display HAL: libgralloc

- **Purpose here:** the buffer handle layout and parts of the buffer mapping code in
  `devices/classic/android/device/gralloc-ion/gralloc_priv.h` and `gralloc.cpp`, so that
  buffers have the form the MSM8960 display HAL and the Adreno driver expect.
- **Upstream:** `hardware/qcom/display`, `libgralloc/`:
  <https://github.com/followmsi/android_hardware_qcom_display> (commit
  `d585e60cc48d07aadddac0c8a4cac12a9df6b1bf`, branch `lineage-19.1-caf-msm8960`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (the files used;
  `libgralloc/NOTICE` and `libgralloc/MODULE_LICENSE_APACHE2` upstream). Other files of the
  same folder (`alloc_controller.*`, `ionalloc.*`, `memalloc.h`) are BSD-3-Clause; no text
  of those is in this repository.
- **Required notice** (file headers, kept; and the upstream `libgralloc/NOTICE`):

  > Copyright (C) 2008 The Android Open Source Project
  > Copyright (c) 2011-2013, 2019 The Linux Foundation. All rights reserved.

  > Copyright (C) 2008 The Android Open Source Project
  > Copyright (c) 2011-2013, The Linux Foundation. All rights reserved.

  > Copyright (c) 2008-2009, The Android Open Source Project

- **Modified by bb2droid:** yes (parts of the upstream files, combined with A1 and new code).
- **Where it ends up:** in this repository; compiled into release images (`gralloc.q20ion`).

It remains under its original licence.

### A3. Linux kernel: ION user-space interface

- **Purpose here:** `devices/classic/android/device/gralloc-ion/q20_ion.h` restates the
  structure layouts, ioctl numbers and heap ids of the kernel's ION interface that
  `gralloc.q20ion` uses.
- **Upstream:** `include/linux/ion.h` and `include/linux/msm_ion.h` of the kernel in B1
  (<https://github.com/LineageOS/android_kernel_sony_msm8x60>, commit
  `e52cfeafb72d86941552af50afeb21407fb96778`). Both headers are exported to user space.
- **Licence:** `GPL-2.0-only WITH Linux-syscall-note`,
  <https://spdx.org/licenses/GPL-2.0-only.html> and
  <https://spdx.org/licenses/Linux-syscall-note.html>
  ([`LICENSES/GPL-2.0-only.txt`](LICENSES/GPL-2.0-only.txt),
  [`LICENSES/Linux-syscall-note.txt`](LICENSES/Linux-syscall-note.txt)).
- **Required notice** (kept in the file):

  > Copyright (C) 2011 Google, Inc.
  > Copyright (c) 2011-2012, The Linux Foundation. All rights reserved.
  > Copyright (c) 2012-2013, The Linux Foundation. All rights reserved.

- **Modified by bb2droid:** yes (names changed, only the part in use is restated).
- **Where it ends up:** in this repository; compiled into release images (`gralloc.q20ion`).

It remains under its original licence.

### A4. Android Open Source Project: configuration files

- **Purpose here:** four files of the device tree are edited copies of AOSP files.

  | File in `devices/classic/android/device/` | Original | Change |
  |---|---|---|
  | `rootdir/etc/init.classic.usb.rc` | `rootdir/etc/init.flo.usb.rc` of <https://github.com/followmsi/android_device_asus_flo> (commit `309119c16b4a2355e2ce65218a956698182f61d6`), an AOSP file | the USB gadget sequences are kept; the rest is new |
  | `bluetooth/audio_policy_configuration_bt.xml` | `services/audiopolicy/config/audio_policy_configuration_generic.xml` of `frameworks/av` (<https://github.com/LineageOS-UL/android_frameworks_av>, branch `lineage-19.1`) | one line added |
  | `overlay/packages/apps/Trebuchet/res/xml/device_profiles.xml` | `res/xml/device_profiles.xml` of <https://github.com/LineageOS/android_packages_apps_Trebuchet> (commit `9b3b6b4040c9f007c11186c9b96efc729ac62df4`) | one grid option added |
  | `overlay/packages/apps/Trebuchet/res/xml/default_workspace_5x4.xml` | `res/xml/default_workspace_5x5.xml` of the same repository and commit | the Google folder and the Play Store are in row 3 instead of row 4 |

- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>.
- **Required notice** (file headers, kept; and the upstream `NOTICE` files):

  > Copyright 2012 The Android Open Source Project

  > Copyright (C) 2017 The Android Open Source Project

  > Copyright (C) 2016 The Android Open Source Project

  > Copyright (C) 2009 The Android Open Source Project

  > Android Code
  > Copyright 2005-2008 The Android Open Source Project
  >
  > This product includes software developed as part of
  > The Android Open Source Project (http://source.android.com).

  > Copyright (c) 2005-2008, The Android Open Source Project

- **Modified by bb2droid:** yes, as in the table; each file describes its change.
- **Where it ends up:** in this repository; installed in release images.

They remain under their original licence.

### A5. The Android robot

- **Purpose here:** the boot picture (`artwork/boot-picture/`, and the pixel data generated
  from it inside patch `0059` of the kernel series) and the icon of the boot chooser app
  (`bb10/boot-chooser-app/make-icon.py`) contain a drawing of the Android robot's head.
- **Upstream:** Google, Android brand guidelines:
  <https://developer.android.com/distribute/marketing-tools/brand-guidelines>.
- **Licence:** `CC-BY-3.0`, <https://creativecommons.org/licenses/by/3.0/>.
- **Required notice:**

  > The Android robot is reproduced or modified from work created and shared by Google and
  > used according to terms described in the Creative Commons 3.0 Attribution License.

  Android is a trademark of Google LLC.

- **Modified by bb2droid:** yes (redrawn as pixel art).
- **Where it ends up:** in this repository; inside the kernel image and the boot chooser
  app of a release.

It remains under its original licence.

### A6. Licence texts carried for other components

| File | What it is | Source |
|---|---|---|
| `LICENSES/LICENSE.qcom`, `LICENSES/NOTICE.qcom` | terms of the Adreno microcode in D2 | linux-firmware, `LICENSES/LICENSE.qcom` and `LICENSES/NOTICE.qcom` (<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git>, commit `f567178d07c4873df35be4c7ae6bf2f3d289e860`); byte-identical |
| `bb10/boot-chooser-app/FONT-LICENSE.txt` | licence of the DejaVu fonts in D4 | the `LICENSE` file of the DejaVu Fonts 2.33 release; identical to `dejavu-fonts/LICENSE` at tag `version_2_33` except for the expanded `$Id$` line |
| `LICENSES/GPL-2.0-only.txt`, `LICENSES/Linux-syscall-note.txt`, `LICENSES/Apache-2.0.txt` | licence texts | Free Software Foundation; the Linux kernel; the Apache Software Foundation |

These texts are reproduced unchanged.

### A7. Device trees used as models

Configuration files of the device tree name the file of another device tree they were
modelled on (a `Modelled on:` line in the file). They share only what the build system,
`init` and the hardware interface manifest dictate (variable names, standard HAL
declarations, single option lines); no upstream notice applies to that, and none of the
named upstream manifest files carries one. They are named here as acknowledgement.

| Tree | Revision | Licence statement upstream |
|---|---|---|
| <https://github.com/followmsi/android_device_asus_flo> | `309119c16b4a2355e2ce65218a956698182f61d6` | no licence file in the repository; files carry Apache-2.0 headers |
| <https://github.com/Khalvat-M/device_samsung_msm8974-common> | `8c8985f38b9b2ead891fc2eb357ceff0fa1b1a03` | no licence file; file headers Apache-2.0 or BSD-3-Clause |
| <https://github.com/unlegacy-devices/android_device_samsung_jf-common> | `c602f8ff` | no licence file; file headers Apache-2.0 |
| <https://github.com/LineageOS/android_device_sony_blue-common> | `5da31eed98577ec9feb8d5a42dfd04d09601cd1d` | no licence file; file headers Apache-2.0 |
| <https://github.com/htc-msm8960-dev/android_device_htc_msm8960-common> | `8cf25d26e3c65c23841d9eb94e379fa17d31bfb9` | no licence file; file headers Apache-2.0 |

`compatibility_matrix.xml` has the same body as the file of the second tree (the standard
list of framework HALs); that file carries no copyright or licence line.

`keylayout/PM8922_keypad.kcm` takes one idea (Space, T and B as scroll keys) from SableOS
for the Zinwa Q25, <https://github.com/aimindseye/zinwaq25-sableos> (`Apache-2.0`). No text
was taken; the mapping was written for this file.

Values taken from two trees for the Zinwa Q25, a phone with the same 720x720 panel and the
same keyboard and trackpad part. The files that hold them name the source beside the value.

| Source | Revision | What was taken | Where it is here |
|---|---|---|---|
| LineageOS device tree for the Zinwa Q25, <https://github.com/LineageOS/android_device_xelex_Q25> (`Apache-2.0`, as the overlay file here that holds the values states for that file) | `eacfa626bf49` | the screen density, 193 (`BoardConfig.mk`, `TARGET_SCREEN_DENSITY`), with the `hdpi` resource choice that goes with it; two lock screen values, `lock_icon_padding` and `keyguard_security_view_top_margin` (`resource-overlay/SystemUIOverlay/res/values/dimens.xml`) | `BoardConfig.mk`, `vendor.prop`, `device.mk`; `overlay/frameworks/base/packages/SystemUI/res/values/dimens.xml` |
| SableOS for the Zinwa Q25, <https://github.com/aimindseye/zinwaq25-sableos> (`Apache-2.0`) | `84fab36db8c6` | four values for the PIN pad of the lock screen (`product/common/overlay/SableSystemUIOverlay/res/values/dimens.xml`) | `overlay/frameworks/base/packages/SystemUI/res/values/dimens.xml` |

Only the numbers were taken; the files and their comments were written for this project.
What the patches of this repository take from the same two projects, ideas and no text, is
named with each patch: B1 (the trackpad's arrow keys), B3 (lock screen and notification
keys), B8 (Settings).

### A8. Android Open Source Project: RIL interface headers

- **Purpose here:** the host test of the QMI RIL library builds it on a computer against the
  interface rild and libril define:
  `devices/classic/android/device/modem/ril/hosttest/include/telephony/ril.h`, `ril_cdma_sms.h`,
  `ril_nv_items.h`, `ril_msim.h`. The Android build uses the tree's own headers (`ril_headers`), not
  these copies.
- **Upstream:** `include/telephony/` of `hardware/ril`,
  <https://github.com/LineageOS-UL/android_hardware_ril>, commit
  `f455917c22a10dfc4c79b1881bfc5b96560e5204` (the LineageOS 19.1 tree of C1/C2).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>.
- **Required notice** (file headers, kept):

  > Copyright (C) 2006 The Android Open Source Project

  > Copyright (C) 2014 The Android Open Source Project

- **Modified by bb2droid:** no; byte-identical to upstream.
- **Where it ends up:** in this repository only (host tests); not in images.

They remain under their original licence.

### A9. opencore-amr and vo-amrwbenc: AMR and AMR-WB speech codecs

- **Purpose here:** `ims-call` and `imsd` of `tools/ims-probe` encode and decode the speech of
  a call with them: the AMR encoder and decoder and the AMR-WB decoder of opencore-amr, the
  AMR-WB encoder of vo-amrwbenc. The sources are in `tools/ims-probe/third_party/opencore-amr/`
  and `tools/ims-probe/third_party/vo-amrwbenc/`; `tools/ims-probe/third_party/README.md` lists
  which files of each archive were taken (C sources and headers, the licence and notice files;
  no build scripts, no assembly, no test programs).
- **Upstream:** <https://sourceforge.net/projects/opencore-amr/>: `opencore-amr-0.1.6.tar.gz`
  (SHA-256 `483eb4061088e2b34b358e47540b5d495a96cd468e361050fae615b1809dc4a1`), PacketVideo's
  OpenCORE codecs from the Android Open Source Project with wrappers by Martin Storsjo; and
  `vo-amrwbenc-0.1.3.tar.gz` (SHA-256
  `5652b391e0f0e296417b841b02987d3fd33e6c0af342c69542cbb016a71d9d4e`), VisualOn's encoder from
  the Android Open Source Project with a wrapper by Martin Storsjo.
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>
  ([`LICENSES/Apache-2.0.txt`](LICENSES/Apache-2.0.txt); the archives' own copies are kept as
  `opencore-amr/LICENSE` and `vo-amrwbenc/COPYING`).
- **Required notice** (file headers, kept in every file; the upstream notice files are kept
  whole as `opencore-amr/opencore/NOTICE`, `vo-amrwbenc/NOTICE`, `vo-amrwbenc/amrwbenc/NOTICE`
  and `vo-amrwbenc/common/NOTICE`):

  > Copyright (C) 1998-2009 PacketVideo
  >
  > Licensed under the Apache License, Version 2.0 (the "License"); you may not use this
  > file except in compliance with the License. You may obtain a copy of the License at
  > http://www.apache.org/licenses/LICENSE-2.0

  > Copyright (C) 1998-2010 PacketVideo

  > Portions of this file are derived from the following 3GPP standard: 3GPP TS 26.073, ANSI-C
  > code for the Adaptive Multi-Rate (AMR) speech codec. Available from http://www.3gpp.org
  >
  > (C) 2004, 3GPP Organizational Partners (ARIB, ATIS, CCSA, ETSI, TTA, TTC)
  > Permission to distribute, modify and use this file under the standard license terms
  > listed above has been obtained from the copyright holder.

  > Portions of this file are derived from the following 3GPP standard: 3GPP TS 26.173, ANSI-C
  > code for the Adaptive Multi-Rate - Wideband (AMR-WB) speech codec. Available from
  > http://www.3gpp.org
  >
  > (C) 2007, 3GPP Organizational Partners (ARIB, ATIS, CCSA, ETSI, TTA, TTC)
  > Permission to distribute, modify and use this file under the standard license terms
  > listed above has been obtained from the copyright holder.

  > Copyright (C) 2009 Martin Storsjo

  > Copyright 2003-2010, VisualOn, Inc.

  > Copyright (C) 2010 Martin Storsjo

  > Additional Codecs
  > These files are Copyright 2003-2010 VisualOn, but released under the Apache2 License.

  Both archives also carry a `patent_disclaimer.txt`, kept beside the sources:

  > THIS IS NOT A GRANT OF PATENT RIGHTS.
  >
  > Google makes no representation or warranty that the codecs for which source code is made
  > available hereunder are unencumbered by third-party patents. Those intending to use this
  > source code in hardware or software products are advised that implementations of these
  > codecs, including in open source software or shareware, may require patent licenses from
  > the relevant patent holders.

- **Modified by bb2droid:** one file,
  `opencore-amr/opencore/codecs_v2/audio/gsm_amr/amr_wb/dec/src/dec_gain2_amr_wb.cpp`: the loop
  that moves the decoder's history of past gains down by one place moves all of its elements
  (upstream's copied one, so a lost frame was decoded as silence). The change is marked in the
  file as made by The bb2droid Authors. Every other file is byte-identical to the archive. The
  `.cpp` files are compiled as C, as upstream's `--enable-compile-c` does.
- **Where it ends up:** in this repository, and linked into the developer tools `ims-call` and
  `imsd` when somebody builds them (`tools/ims-probe/build.sh`); not in images.

They remain under their original licence.

---

## B. Patched by this repository

Projects for which this repository carries patches. A patch is under the licence of the
project it applies to. The projects themselves are not in this repository; the build
fetches them (group C) and applies the patches.

### B1. Linux kernel 3.4.113 (Sony MSM8x60 tree, LineageOS)

- **Purpose here:** the kernel that runs on the phone, and the source of the kernel headers
  for the Android build.
- **Upstream:** <https://github.com/LineageOS/android_kernel_sony_msm8x60>, commit
  `e52cfeafb72d86941552af50afeb21407fb96778` (branch `lineage-18.1`; `Makefile`: 3.4.113).
  Linux: <https://kernel.org>.
- **Licence:** `GPL-2.0-only`, <https://spdx.org/licenses/GPL-2.0-only.html>
  (`COPYING` at that commit; [`LICENSES/GPL-2.0-only.txt`](LICENSES/GPL-2.0-only.txt)).
- **Required notice** (from `COPYING`):

  > NOTE! This copyright does *not* cover user programs that use kernel services by normal
  > system calls - this is merely considered normal use of the kernel, and does *not* fall
  > under the heading of "derived work". Also note that the GPL below is copyrighted by the
  > Free Software Foundation, but the instance of code that it refers to (the Linux kernel)
  > is copyrighted by me and others who actually wrote it.
  >
  > Also note that the only valid version of the GPL as far as the kernel is concerned is
  > _this_ particular version of the license (ie v2, not v2.2 or v3.x or whatever), unless
  > explicitly otherwise stated.
  >
  > Linus Torvalds

  The kernel's files carry the copyright notices of their authors; the series does not
  remove any. A published kernel image must be accompanied by its complete corresponding
  source: the base repository and commit above, plus the patch series of this repository
  at the tag the image was built from.
- **Modified by bb2droid:** yes, by the 152 patches in `kernel/msm8960/patches/`, all
  written for this project. Three points inside the series:
  - `arch/arm/mach-msm/platsmp-q20.c` (patch `0030`) follows `arch/arm/mach-msm/platsmp.c`
    of the same tree and keeps its notice:

    > Copyright (C) 2002 ARM Ltd.
    > All Rights Reserved
    > Copyright (c) 2010-2012, The Linux Foundation. All rights reserved.

  - the three `q20*_defconfig` files are derived from `blue_mint_defconfig` of the same
    tree, which carries no notice;
  - `board-q20-display-logo.h` (patch `0059`) holds the boot picture (A5);
  - the trackpad's two modes (patch `0151`) follow the behaviour of `bbqX0kbd`, the keyboard
    driver of the Zinwa Q25 (`GPL-2.0`), which carries the same keyboard and trackpad part:
    the motion is added up and one arrow key is sent per 26 counts (that driver's number), a
    switch turns the trackpad into a mouse, and the click with Alt held is the secondary
    button. The page keys and the guard time of the same patch use numbers of the SableOS
    launcher for the Q25 (3 presses within 70 ms and a 350 ms pause; the bottom 15 % of the
    screen for 150 ms). The code was written for this project.
- **Where it ends up:** fetched at build time; the patched kernel is in release images.

It remains under its original licence.

### B2. Kernel build patch by Masahiro Yamada

- **Purpose here:** `android/patches/kernel_sony_msm8x60-413b7c456f89-kbuild-create-build-dir.patch`,
  "kbuild: create a build directory automatically for out-of-tree build". Lets the Android
  build install the kernel headers into a folder that does not exist yet. Applied to the
  kernel tree inside the Android source tree.
- **Upstream:** <https://github.com/followmsi/android_kernel_google_msm>, commit
  `413b7c456f89e02242ec6fd47b98aa219d045e2c` (Linux mainline commit `5fa94ceb793e`).
- **Licence:** `GPL-2.0-only`, <https://spdx.org/licenses/GPL-2.0-only.html> (`COPYING` at
  that commit).
- **Required notice:** the patch keeps its own header:

  > From: Masahiro Yamada <yamada.m@jp.panasonic.com>
  > Signed-off-by: Masahiro Yamada <yamada.m@jp.panasonic.com>
  > Signed-off-by: Michal Marek <mmarek@suse.cz>

- **Modified by bb2droid:** no. The file is the upstream commit as GitHub serves it.
- **Where it ends up:** the patch file is in this repository; it affects only the build of
  the kernel headers.

It remains under its original licence.

### B3. `frameworks/base` (LineageOS-UL fork)

- **Purpose here:** the Android framework. Ten changes are applied to the fork
  (`android/patches/series.txt`):

  | Change | Author | Taken from | Carried as |
  |---|---|---|---|
  | "Don't use stretch effect by default" | Roman Stratiienko | <https://github.com/LineageOS-UL/android_frameworks_base>, commit `c64137a25d5f4c95f11bcf9474a18ce63c3f6bbd` (branch `lineage-20.0`) | patch file, unmodified |
  | "Don't use PATTERNED style ripple effect by default" | Roman Stratiienko | same repository, commit `78a960148b7401816d15da4bc86931a386e4752a` | patch file, unmodified |
  | "Add support for app signature spoofing" | Danny Lin (the commit says it was forward-ported from the Android 10 patch by gudenau) | same repository, commit `31b4f34647f222235b99b6cfb74781c67484a736` | patch file, unmodified; **applied in reverse**, which removes the feature from the fork |
  | "Add bracket checking support to SQLiteTokenizer" | Duy Truong | <https://github.com/LineageOS/android_frameworks_base>, commit `0f3ec8472a097d18cb05d4a94996d64c2c8f594d` (branch `lineage-19.1`) | patch file, unmodified |
  | merge of the official LineageOS branch | LineageOS contributors | <https://github.com/LineageOS/android_frameworks_base>, commit `3676eb651a39b95dda31807c3af644fedc9fe7ce` | fetched and merged at build time |
  | "SystemUI: opaque scrim for the whole shade pull, by property" | bb2droid | written for this project | patch file `frameworks_base-q20-opaque-shade-scrim.patch` |
  | "WindowManager Jetpack: library paths as the build records them" | bb2droid | written for this project | patch file `frameworks_base-q20-window-library-paths.patch` |
  | "SettingsLib: collapse the header when focus moves by key" | bb2droid | written for this project | patch file `frameworks_base-q20-settingslib-key-focus-header.patch` |
  | "Keyguard: type on a hardware keyboard to open the bouncer" | bb2droid | written for this project, for Android 12L, after the SableOS change "keyboard hint line and type-ahead on the lock screen" for the Zinwa Q25 (<https://github.com/aimindseye/zinwaq25-sableos>, `Apache-2.0`); no text taken, its hint line left out | patch file `frameworks_base-q20-keyguard-type-to-unlock.patch` |
  | "SystemUI: Space, D and M on the notification that has focus" | bb2droid | written for this project, for Android 12L, after the SableOS change "keyboard notification commands in the shade" (same repository); no text taken, its reply, snooze, channel and Hub keys left out | patch file `frameworks_base-q20-notification-row-keys.patch` |

- **Upstream:** <https://github.com/LineageOS-UL/android_frameworks_base>, branch
  `lineage-19.1` (commit `f4467403550e61f7e6cc05698aff538d4f4150ec`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (`NOTICE` and
  `MODULE_LICENSE_APACHE2` in both repositories; parts of the project have other licences
  that its `NOTICE` lists).
- **Required notice** (the Android part of the upstream `NOTICE`; the full file is part of
  the notices generated into the image):

  > Android Code
  > Copyright 2005-2008 The Android Open Source Project
  >
  > This product includes software developed as part of
  > The Android Open Source Project (http://source.android.com).

  Each patch file keeps its author's `From:` and `Signed-off-by:` lines.
- **Modified by bb2droid:** only by applying the changes above.
- **Where it ends up:** patch files in this repository; the patched framework is in release
  images.

It remains under its original licence.

### B4. `art` (Android Runtime, LineageOS-UL fork)

- **Purpose here:** `android/patches/art-q20-low4g-allocator-on-x86_64-host.patch`, written
  for this project: uses ART's low-address allocator on x86_64 Linux build hosts. It
  affects the host tools of the build only.
- **Upstream:** <https://github.com/LineageOS-UL/android_art>, branch `lineage-19.1`
  (commit `e2c0e7664c1de5efdb659bdd9787c1ada6b434db`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (`NOTICE`,
  `MODULE_LICENSE_APACHE2`).
- **Required notice** (upstream `NOTICE`):

  > Copyright (c) 2005-2013, The Android Open Source Project

- **Modified by bb2droid:** yes, by that patch.
- **Where it ends up:** patch file in this repository; build tool only (the runtime in the
  image is built from the same project, without change to device code).

It remains under its original licence.

### B5. `build/soong` (Android build system)

- **Purpose here:** `android/patches/build_soong-q20-shard-own-header-jar-first.patch`,
  written for this project: classpath order when a Java module is compiled in shards.
- **Upstream:** <https://github.com/LineageOS/android_build_soong>, branch `lineage-19.1`
  (commit `59d5b37cce358e0d300392676d64191d3938608f`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (declared in the
  project's `Android.bp`).
- **Modified by bb2droid:** yes, by that patch.
- **Where it ends up:** patch file in this repository; build tool only, not distributed.

It remains under its original licence.

### B6. Trebuchet (LineageOS launcher)

- **Purpose here:** `android/patches/packages_apps_Trebuchet-q20-type-to-search.patch`,
  written for this project: typing on the home screen searches the installed apps; and
  `android/patches/packages_apps_Trebuchet-q20-opaque-surface-without-blur.patch`, written
  for this project: the launcher marks its surface opaque under a full scrim on devices
  without window blur too; and
  `android/patches/packages_apps_Trebuchet-q20-square-display-is-portrait.patch`, written
  for this project: a window with square bounds is not laid out as landscape.
- **Upstream:** <https://github.com/LineageOS/android_packages_apps_Trebuchet>, branch
  `lineage-19.1` (commit `9b3b6b4040c9f007c11186c9b96efc729ac62df4`).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (`NOTICE`).
- **Required notice** (upstream `NOTICE`):

  > Copyright (c) 2005-2008, The Android Open Source Project

- **Modified by bb2droid:** yes, by those patches, and by the two overlay files in A4.
- **Where it ends up:** patch file in this repository; the patched launcher is in release
  images.

It remains under its original licence.

### B7. Qualcomm MSM8960 audio HAL (followmsi fork of the CAF audio HAL)

- **Purpose here:** `android/patches/hardware_qcom-caf_msm8960_audio-q20-voice-call-switch.patch`,
  written for this project: a build switch, `AUDIO_FEATURE_DISABLED_VOICE_CALL`, under which the
  HAL starts no voice call, never loads the CSD client and writes no voice mixer control; and
  `android/patches/hardware_qcom-caf_msm8960_audio-q20-voice-call-property.patch`, also written for
  this project: the same refusals at run time unless the vendor property
  `ro.vendor.q20.audio.voice` is `true` (the device tree sets it for `dev` images only), and voice
  PCM periods the msm8960 kernel accepts. The device tree no longer sets the build switch.
  `android/patches/hardware_qcom-caf_msm8960_audio-q20-same-microphone-path.patch`, also written
  for this project, leaves a recording alone when only the name of its microphone changes. The
  patched HAL, `audio.primary.msm8960`, plays to the speaker in `dev` images.
- **Upstream:** <https://github.com/followmsi/android_hardware_qcom_audio>, branch
  `lineage-19.1-caf-msm8960` (commit `7d62e7d4ccbd600b09210c51bd2ab44853b484de`; C4).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>, per the headers of
  the source files the patches change (`hal/voice.c`, `hal/voice.h`, `hal/audio_hw.c`,
  `hal/msm8960/platform.c`);
  `hal/Android.mk` has no header. The project has no top-level licence file (C4).
- **Required notice** (the headers of the changed files):

  > Copyright (c) 2013-2015, The Linux Foundation. All rights reserved.
  > Not a Contribution.
  >
  > Copyright (C) 2013 The Android Open Source Project

  (`hal/voice.c` and `hal/voice.h` say 2013-2014 for The Linux Foundation, `hal/audio_hw.c`
  2013-2016.) The patches keep the headers unchanged.
- **Modified by bb2droid:** yes, by the patches of `android/patches/series.txt`.
- **Where it ends up:** patch file in this repository; the patched HAL
  (`/vendor/lib/hw/audio.primary.msm8960.so`) is in `dev` images only; `standard` images carry
  AOSP's stub HAL instead.

It remains under its original licence.

### B8. Settings (`packages/apps/Settings`)

- **Purpose here:** three patches written for this project, for a phone that is moved
  through with a trackpad and a hardware keyboard:
  `android/patches/packages_apps_Settings-q20-key-focus-header.patch` (the header gets out of
  the way when focus moves by key),
  `android/patches/packages_apps_Settings-q20-focus-ring.patch` (a ring around the row that
  has key focus) and
  `android/patches/packages_apps_Settings-q20-homepage-type-ahead.patch` (typing on the
  homepage moves focus to a row). The focus ring and the type-ahead follow two changes of
  SableOS for the Zinwa Q25, "Settings-wide Sable focus ring" and "keyboard type-ahead on the
  Settings homepage" (<https://github.com/aimindseye/zinwaq25-sableos>, `Apache-2.0`); they were written anew for
  Android 12L and no text was taken.
- **Upstream:** the project `packages/apps/Settings` of the LineageOS 19.1 source tree (C1).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>. The files the
  patches add carry that identifier.
- **Modified by bb2droid:** yes, by those patches, and by a device overlay of two dimensions
  (`overlay/packages/apps/Settings/res/values/dimens.xml`).
- **Where it ends up:** patch files in this repository; the patched app is in release images.

It remains under its original licence.

### B9. Camera2 (`packages/apps/Camera2`, the AOSP camera app)

- **Purpose here:** `android/patches/packages_apps_Camera2-q20-square-window-and-keys.patch`,
  written for this project: a layout for a square window, and hardware keys for the shutter,
  the zoom and the filmstrip. The layout is modelled on LineageOS change 518442 (Aperture,
  square displays); no code was taken.
- **Upstream:** the project `packages/apps/Camera2` of the LineageOS 19.1 source tree (C1).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>.
- **Modified by bb2droid:** yes, by that patch.
- **Where it ends up:** patch file in this repository; the patched app is in release images.

It remains under its original licence.

### B10. LatinIME (`packages/inputmethods/LatinIME`, the AOSP keyboard)

- **Purpose here:**
  `android/patches/packages_inputmethods_LatinIME-q20-show-keyboard-on-tap.patch`, "LatinIME:
  Show keyboard on tap with a hardware keyboard". It is in `android/patches/series.txt` as
  `held`: **not applied**, and so in no image.
- **Upstream:** LineageOS Gerrit change 512761 (open, not merged when it was taken), by Jis G
  Jacob, for `LineageOS/android_packages_inputmethods_LatinIME`; carried back to
  `lineage-19.1`.
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0> (the two files the
  change adds say so).
- **Required notice:** the patch keeps its author's `From:` line and `Change-Id:`, and the
  files it adds keep their header:

  > SPDX-FileCopyrightText: The LineageOS Project
  > SPDX-License-Identifier: Apache-2.0

- **Modified by bb2droid:** no. The code is unchanged; only the line numbers differ.
- **Where it ends up:** the patch file is in this repository.

It remains under its original licence.

### B11. vold (`system/vold`, Android's volume daemon)

- **Purpose here:** `android/patches/system_vold-q20-fde-password-check-holds.patch`, written
  for this project: the password check of full-disk encryption removes a leftover dm-crypt
  device, waits longer for the device node and tries the KeyMint signature twice
  (`docs/data-encryption.md`).
- **Upstream:** the project `system/vold` of the LineageOS 19.1 source tree (C1).
- **Licence:** `Apache-2.0`, <https://www.apache.org/licenses/LICENSE-2.0>.
- **Modified by bb2droid:** yes, by that patch.
- **Where it ends up:** patch file in this repository; the patched daemon is in release images.

It remains under its original licence.

---

## C. Fetched at build or install time

Not in this repository. A build or an installation downloads them from their own source.

### C1. LineageOS 19.1 source tree

- **Purpose here:** the Android system that is built.
- **Upstream:** base manifest <https://github.com/LineageOS-UL/android>, branch
  `lineage-19.1` (commit `1e6c143c5147ee71d082d381f3afd5331047bfb9`), which is the manifest
  of <https://github.com/LineageOS/android> (`lineage-19.1`, Android 12L,
  `android-12.1.0_r22`) with some projects replaced by LineageOS-UL forks. Fetched by
  `android/build/sync.sh` with the `repo` tool.
- **Licence:** per project; predominantly `Apache-2.0`. Neither manifest repository carries
  a licence file.
- **Required notice:** each project's own; see
  [The rest of a LineageOS image](#the-rest-of-a-lineageos-image).
- **Modified by bb2droid:** only the projects in group B. The local manifests in
  `android/manifests/` add the projects in C3 and C4 and leave out projects the build does
  not use.
- **Where it ends up:** fetched at build time; built into release images.

### C2. LineageOS-UL forks

- **Purpose here:** the changes that let Android 12L run on a Linux 3.4 kernel without
  eBPF, with the old FunctionFS interface and on an old GPU. They come with the base
  manifest and follow the head of their branch `lineage-19.1` (commit ids as that branch
  stood when this file was written).

  | Project | Repository | Commit | Licence files upstream |
  |---|---|---|---|
  | `system/bpf` | <https://github.com/LineageOS-UL/android_system_bpf> | `8a936bb877b9b2295ca71164db40fe493251197f` | `NOTICE` (Apache-2.0) |
  | `system/netd` | <https://github.com/LineageOS-UL/android_system_netd> | `ae1f1bfcfa0091e8783fb0457164be5bd76668de` | `NOTICE` (Apache-2.0) |
  | `art` | <https://github.com/LineageOS-UL/android_art> | `e2c0e7664c1de5efdb659bdd9787c1ada6b434db` | `NOTICE`, `MODULE_LICENSE_APACHE2` |
  | `external/perfetto` | <https://github.com/LineageOS-UL/android_external_perfetto> | `768816440b810a858600f0b0fa1efb5121ae93ef` | `LICENSE` (Apache-2.0), `MODULE_LICENSE_APACHE2` |
  | `packages/modules/adb` | <https://github.com/LineageOS-UL/android_packages_modules_adb> | `d37d905f6609b7522ba017a21c4d9b8e4491b6a2` | `NOTICE`, `MODULE_LICENSE_APACHE2` |
  | `frameworks/native` | <https://github.com/LineageOS-UL/android_frameworks_native> | `acc134abe724dfaebaafd309490f697785d5d2a6` | `NOTICE`, `MODULE_LICENSE_APACHE2` |
  | `frameworks/base` | <https://github.com/LineageOS-UL/android_frameworks_base> | `f4467403550e61f7e6cc05698aff538d4f4150ec` | `NOTICE`, `MODULE_LICENSE_APACHE2` (see B3) |
  | `frameworks/av` | <https://github.com/LineageOS-UL/android_frameworks_av> | `83fd5bcecf703ee7b105d58c442c89fae0a8d494` | `NOTICE` |
  | `bionic`, `system/core`, `system/sepolicy`, `vendor/lineage`, `external/jemalloc_new`, `frameworks/opt/telephony`, `hardware/lineage/interfaces`, `hardware/ril`, `hardware/qcom/{audio,display,media}` | <https://github.com/LineageOS-UL> | head of `lineage-19.1` | as the projects they fork |
  | `device/qcom/sepolicy-legacy` | <https://github.com/LineageOS-UL/android_device_qcom_sepolicy> (branch `lineage-19.1-legacy`) | `470e8d88f1490b24bfe76aa17bd2ea57bcaa4c27` | **no licence file found** in the repository |

- **Licence:** that of the project each one forks (`Apache-2.0` for those with a licence
  file above).
- **Modified by bb2droid:** `frameworks/base` and `art` only (B3, B4).
- **Where it ends up:** fetched at build time; built into release images.

### C3. Projects pinned by this repository's manifest

`android/manifests/q20.xml` replaces fourteen AOSP projects of the base manifest by the
forks the official LineageOS manifest uses, each pinned to a commit.

| Path | Repository (`https://github.com/LineageOS/…`) | Commit | Licence (files at that commit) |
|---|---|---|---|
| `external/avb` | `android_external_avb` | `377b2786a5f018a53c691d5f7e97386c464a28ea` | `Apache-2.0`, `MIT`, `BSD-3-Clause` per file (`LICENSE`) |
| `external/libhevc` | `android_external_libhevc` | `53ea2223daef1e9975e06a8fe87f316c54cb1f67` | `Apache-2.0` (`NOTICE`: "Copyright (C) 2012 Ittiam Systems Pvt Ltd, Bangalore") |
| `external/libjpeg-turbo` | `android_external_libjpeg-turbo` | `a8fbc788d585e8c979fbba7e9aced095632f1aa2` | `IJG`, `BSD-3-Clause`, `Zlib` (`LICENSE.md`) |
| `external/libpng` | `android_external_libpng` | `c3bf87a7f07b7e87eae1e0579ffc14e27838a792` | `libpng-2.0` (`LICENSE`) |
| `external/sqlite` | `android_external_sqlite` | `7c471fed74cd561f0eab7684301b16070d5a7801` | public domain ("The author disclaims copyright to this source code.") |
| `external/tremolo` | `android_external_tremolo` | `e71c80a8f44d8d875646c619452c9e482a9a3218` | `BSD-3-Clause` (`NOTICE`: "Copyright (C) 2002-2009, Xiph.org Foundation", "Copyright (C) 2010, Robin Watts for Pinknoise Productions Ltd") |
| `packages/apps/CertInstaller` | `android_packages_apps_CertInstaller` | `1e519c24612f21c58b564d2ff757db5ee184706e` | `Apache-2.0` (`NOTICE`) |
| `packages/apps/KeyChain` | `android_packages_apps_Keychain` | `c168d2f5d5df960d8f3b1db10fcde1a693b6fa28` | `Apache-2.0` (declared in `Android.bp`) |
| `packages/apps/TV` | `android_packages_apps_TV` | `a617b39c28e7eaf3485c59be193f16e710bfb1c4` | `Apache-2.0`, `BSD`, `MIT` (declared in `Android.bp`) |
| `packages/modules/CellBroadcastService` | `android_packages_modules_CellBroadcastService` | `d59cd94e1cd9378b7e135eb19874827d2d87f55c` | `Apache-2.0` (declared in `Android.bp`) |
| `packages/services/BuiltInPrintService` | `android_packages_services_BuiltInPrintService` | `bbc7a319560c64c14e10ae6db97887c8da0c5a35` | `Apache-2.0` (declared in `Android.bp`) |
| `packages/services/Iwlan` | `android_packages_services_Iwlan` | `5a2df326f2b55fbd8b16192bb296857580797143` | `Apache-2.0` (declared in `Android.bp`) |
| `system/incremental_delivery` | `android_system_incremental_delivery` | `87ab71d7ffc2e9e900f6bf251f70591ddd4863ba` | `Apache-2.0` (file headers); one kernel interface header under `GPL-2.0 WITH Linux-syscall-note` (`METADATA`) |
| `system/libufdt` | `android_system_libufdt` | `ae0bcf6870608dbfc6f10b4c9ef5c9a7d6b423a6` | `Apache-2.0` (`NOTICE`) |

- **Modified by bb2droid:** no.
- **Where it ends up:** fetched at build time; built into release images where the product
  uses them. Their notices are among those generated into the image.

They remain under their original licences.

### C4. Qualcomm MSM8960 hardware modules (followmsi forks)

- **Purpose here:** display, audio and media HAL source for the phone's chipset.
- **Upstream** (branch `lineage-19.1-caf-msm8960`):
  - <https://github.com/followmsi/android_hardware_qcom_display>, commit `d585e60cc48d07aadddac0c8a4cac12a9df6b1bf`
  - <https://github.com/followmsi/android_hardware_qcom_audio>, commit `7d62e7d4ccbd600b09210c51bd2ab44853b484de`
  - <https://github.com/followmsi/android_hardware_qcom_media>, commit `a6a90709117cc790e30935dcb0c681c3f49a53be`
- **Licence:** per file, `Apache-2.0` or `BSD-3-Clause`. `media` has a top-level `NOTICE`
  (BSD-3-Clause). `display` and `audio` have **no top-level licence file**; their files
  carry Apache-2.0 headers (Android Open Source Project and The Linux Foundation) or
  BSD-3-Clause headers (The Linux Foundation), and `display/libgralloc` has its own
  `NOTICE`.
- **Required notice** (`media/NOTICE`; the same terms are in the BSD-3-Clause file headers
  of `display`):

  > Copyright (c) 2009-2013, The Linux Foundation. All rights reserved.
  >
  > Redistribution and use in source and binary forms, with or without modification, are
  > permitted provided that the following conditions are met:
  >     * Redistributions of source code must retain the above copyright notice, this list
  >       of conditions and the following disclaimer.
  >     * Redistributions in binary form must reproduce the above copyright notice, this
  >       list of conditions and the following disclaimer in the documentation and/or other
  >       materials provided with the distribution.
  >     * Neither the name of The Linux Foundation nor the names of its contributors may be
  >       used to endorse or promote products derived from this software without specific
  >       prior written permission.
  >
  > THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT
  > NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
  > PURPOSE AND NON-INFRINGEMENT ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
  > CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
  > CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
  > SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
  > ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
  > NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
  > ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

  Example file headers: `display/liboverlay/overlay.h`, "Copyright (c) 2011-2013, 2015 The
  Linux Foundation. All rights reserved." (BSD-3-Clause); `audio/hal/audio_hw.c`,
  "Copyright (c) 2013-2016, The Linux Foundation. All rights reserved." and "Copyright (C)
  2013 The Android Open Source Project" (Apache-2.0).
- **Modified by bb2droid:** `audio` by the patch of B7; `display` and `media` no (A2 reuses
  part of `display/libgralloc` in the device tree).
- **Where it ends up:** fetched at build time; the modules the product selects are built
  into release images (from `audio`, `audio.primary.msm8960` in `dev` images only).

They remain under their original licences.

### C5. MindTheGapps (optional Google apps)

- **Purpose here:** optional. A user who wants Google apps downloads the package and adds
  it to their own installation. **Google apps are never in this repository and never in an
  image published by this project.**
- **Upstream:** <https://github.com/MindTheGapps> (release
  `MindTheGapps-12.1.0-arm-20231025_200802` of <https://github.com/MindTheGapps/12.1.0-arm>;
  packaging source <https://gitlab.com/MindTheGapps/vendor_gapps>, commit
  `f75a18fd21f0ceaa73b3c2c01bdb257aff976f2f`).
- **Licence:** the apps are proprietary software of Google; no licence for them comes with
  the package. The packaging is under GPL-2.0. The release repository itself has no licence
  file.
- **Required notice** (`LICENSE` of the packaging source):

  > For files in [arm/arm64/common/x86/x86_64]/proprietary:
  >     These are closed source/propietary/prebuilt files.
  >     I do not own them, these are just here to make
  >     your life easier when compiling the package.
  >     Contacts their authors for information about licensing.
  >
  > For any other file:
  >     GNU License v2, unless otherwise noted
  >     (https://www.gnu.org/licenses/gpl-2.0.html for more information)

- **Modified by bb2droid:** no. Files are taken from the package by name and checksum
  (`android/gapps/proprietary-files-gapps.txt`).
- **Where it ends up:** fetched at install time by the user, on the user's own decision;
  not distributed by bb2droid.

### C6. `iw`, `libnl` and `wpa_supplicant` (Wi-Fi diagnostic tools)

Built by `tools/wifi-diagnostics/build-iw.sh` and `build-wpa.sh` as static test programs
for a diagnostic ramdisk. Sources are pinned by URL and sha256 in `iw.source` and
`wpa.source`. Not modified; **developer tools, not distributed** by bb2droid. (The
`wpa_supplicant` in an Android image is the one of the LineageOS tree.)

**iw 4.9**

- **Upstream:** <https://git.kernel.org/pub/scm/linux/kernel/git/jberg/iw.git>, tag `v4.9`;
  archive <https://mirrors.edge.kernel.org/pub/software/network/iw/iw-4.9.tar.xz>.
- **Licence:** `ISC`, <https://spdx.org/licenses/ISC.html> (`COPYING`).
- **Required notice:**

  > Copyright (c) 2007, 2008	Johannes Berg
  > Copyright (c) 2007		Andy Lutomirski
  > Copyright (c) 2007		Mike Kershaw
  > Copyright (c) 2008-2009		Luis R. Rodriguez
  >
  > Permission to use, copy, modify, and/or distribute this software for any purpose with or
  > without fee is hereby granted, provided that the above copyright notice and this
  > permission notice appear in all copies.
  >
  > THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO
  > THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO
  > EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
  > DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN
  > AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
  > CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

**libnl 3.2.25**

- **Upstream:** <https://github.com/thom311/libnl>, tag `libnl3_2_25`; archive
  <https://github.com/thom311/libnl/releases/download/libnl3_2_25/libnl-3.2.25.tar.gz>.
- **Licence:** `LGPL-2.1-only`, <https://spdx.org/licenses/LGPL-2.1-only.html> (`COPYING`).
  It is linked statically into the two test programs; anyone who distributed such a binary
  would have to meet the LGPL's conditions for static linking.

**wpa_supplicant 2.10**

- **Upstream:** <https://w1.fi/wpa_supplicant/>, tag `hostap_2_10`; archive
  <https://w1.fi/releases/wpa_supplicant-2.10.tar.gz>.
- **Licence:** `BSD-3-Clause`, <https://spdx.org/licenses/BSD-3-Clause.html> (`COPYING`,
  `README`).
- **Required notice:**

  > Copyright (c) 2002-2022, Jouni Malinen <j@w1.fi> and contributors
  > All Rights Reserved.
  >
  > These programs are licensed under the BSD license (the one with advertisement clause
  > removed).
  >
  > Redistribution and use in source and binary forms, with or without modification, are
  > permitted provided that the following conditions are met:
  >
  > 1. Redistributions of source code must retain the above copyright notice, this list of
  >    conditions and the following disclaimer.
  >
  > 2. Redistributions in binary form must reproduce the above copyright notice, this list
  >    of conditions and the following disclaimer in the documentation and/or other
  >    materials provided with the distribution.
  >
  > 3. Neither the name(s) of the above-listed copyright holder(s) nor the names of its
  >    contributors may be used to endorse or promote products derived from this software
  >    without specific prior written permission.
  >
  > THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
  > EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
  > MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
  > THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  > SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
  > OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
  > HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
  > TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
  > SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

They remain under their original licences.

### C7. linux-firmware `brcmfmac4334-sdio.bin` (optional comparison firmware)

- **Purpose here:** `tools/wifi-diagnostics` can build its diagnostic ramdisk with this
  Wi-Fi firmware instead of the phone's own, for comparison. The user downloads it; the
  tool only checks its sha256.
- **Upstream:** <https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git>,
  `brcm/brcmfmac4334-sdio.bin`.
- **Licence:** `LicenseRef-LICENCE.broadcom_bcm43xx` (`WHENCE`: "Licence: Redistributable.
  See LICENCE.broadcom_bcm43xx for details."), text at `LICENSES/LICENCE.broadcom_bcm43xx`
  in that repository.
- **Modified by bb2droid:** no.
- **Where it ends up:** fetched by the user for a developer test; not distributed by
  bb2droid.

---

## D. Placed in release images by bb2droid

Third-party binaries and data that reach a published image because bb2droid puts them
there, not because the LineageOS build does. None of them is committed to this repository.
(The patched kernel, B1, and the files of group A are also in release images.)

### D1. Adreno 225 user-space driver (no redistribution licence)

- **Purpose here:** rendering on the phone's GPU. Ten libraries in the vendor image:
  `libEGL_adreno.so`, `libGLESv2_adreno.so`, `libGLESv1_CM_adreno.so`, `eglsubAndroid.so`,
  `libgsl.so`, `libadreno_utils.so`, `libsc-a2xx.so`, `libstlport.so`,
  `libq3dtools_adreno.so`, `libGLESv2S3D_adreno.so`
  (`devices/classic/android/graphics/proprietary-files-graphics.txt`).
- **Upstream:** Qualcomm's driver "V@45.0 (CL@3869936)", built for Android 4.4. Fetched by
  `devices/classic/android/graphics/fetch-blobs.sh` from
  <https://github.com/AdrianDC/proprietary_vendor_sony>, folder `blue-common/proprietary`,
  at commits `d982f4e25dee89e48dd6f3f1705a970b2c084107`,
  `98e1d35dcbf1cce8eacca19b857eb14d4f41232a` and
  `9f5a81ba2ec1a3f95e5869678ee7ea0fedbc794a`; every file is checked against
  `blobs-original.sha256`.
- **Licence:** **none stated.** The vendor repository has no licence file and declares no
  licence, at any of the three commits; the binaries contain no licence text. They are
  proprietary software of Qualcomm (and, for `libstlport.so`, a vendor build of STLport).
  No permission to redistribute or modify them has been found.
- **Required notice:** none is known.
- **Modified by bb2droid:** **yes, one file.** The build overwrites one 21-byte string in
  `eglsubAndroid.so` (`EGL_KHR_gl_colorspace` becomes `DIS_ABL_ED_colorspace`,
  `patch-blobs.sh`), so the file in an image is not the file its vendor shipped. The other
  nine are unmodified.
- **Where it ends up:** fetched at build time; inside the vendor image of a release.

These files remain the property of their vendors. bb2droid grants no right to them.

### D2. Adreno 225 GPU microcode

- **Purpose here:** loaded into the GPU by the kernel's graphics driver (kgsl) at the first
  open of `/dev/kgsl-3d0`. The Classic's chip id (2.2.0.6) selects these two files; both
  Android kernel configurations build them into the kernel image.
- **Upstream and licence, per file:**

  | File | sha256 | Source | Licence |
  |---|---|---|---|
  | `a225_pm4.fw` | `b35674bf10c0e4235b8642e4bf995aa05758b349872c174123dab6ad0635c4c7` | identical to `qcom/a225_pm4.fw` of linux-firmware (<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git>) | `LicenseRef-LICENSE.qcom` (`WHENCE`: "Licence: Redistributable. See LICENSE.qcom and NOTICE.qcom for details") |
  | `a225_pfp.fw` | `a3f169a7c873c8895d4bf0d4cc0ef3f3a83e33bd1b5a0e26eed67cde187f491c` | identical to `qcom/a225_pfp.fw` of linux-firmware | the same |

- **Required notice:** the complete texts of
  [`LICENSES/LICENSE.qcom`](LICENSES/LICENSE.qcom) and
  [`LICENSES/NOTICE.qcom`](LICENSES/NOTICE.qcom), which must accompany the binaries. From
  `LICENSE.qcom`, clause 1.2:

  > Redistributable Binary Code is subject to the following restrictions: (i) Redistributable
  > Binary Code may only be distributed in binary format and may not be distributed in source
  > code format:; (ii)  the Redistributable Binary Code may only operate in conjunction with
  > platforms incorporating Qualcomm Technologies, Inc. chipsets; (iii) redistribution of the
  > Redistributable Binary Code must include the .txt file setting forth the terms and
  > condition of this Agreement; (iv) you may not use Qualcomm Technologies' or its affiliates
  > or subsidiaries name, logo or trademarks; and (v) copyright, trademark, patent and any
  > other notices that appear on the Materials may not be removed or obscured.

- **Modified by bb2droid:** no.
- **Where it ends up:** supplied to the build from `local/gpu-firmware`; inside the kernel
  image of a release, which `tools/release/assemble.py` accompanies with both licence texts.
  A third microcode file, `a225p5_pm4.fw`, which has no licence that permits redistribution,
  is not built into any kernel and is in no release: see F5.

These files remain under their original terms.

### D3. BusyBox 1.22.0 (static, from Ubuntu 16.04)

- **Purpose here:** the shell of the small built-in initramfs of the kernel configuration
  `q20_android_test_defconfig`, the configuration for development. A kernel built from
  `q20_android_defconfig` (the kernel Android runs on) or `q20_defconfig` does not contain
  it.
- **Upstream:** <https://busybox.net>. The binary is `bin/busybox` of the Ubuntu package
  `busybox-static 1:1.22.0-15ubuntu1.4` for armhf
  (<http://ports.ubuntu.com/ubuntu-ports/pool/main/b/busybox/busybox-static_1.22.0-15ubuntu1.4_armhf.deb>),
  pinned by sha256 in `kernel/msm8960/initramfs/test/busybox.source`. Its source is the
  Ubuntu source package `busybox 1:1.22.0-15ubuntu1.4`.
- **Licence:** `GPL-2.0-only`, <https://spdx.org/licenses/GPL-2.0-only.html>. The binary is
  statically linked with the GNU C Library of Ubuntu 16.04 (`LGPL-2.1-or-later`).
- **Required notice** (`LICENSE` of BusyBox 1.22.0):

  > BusyBox is distributed under version 2 of the General Public License (included in its
  > entirety, below).  Version 2 is the only version of this license which this version of
  > BusyBox (or modified versions derived from this one) may be distributed under.

  A published image that contains the binary must be accompanied by its complete
  corresponding source (the source package named above) or a written offer for it.
- **Modified by bb2droid:** no.
- **Where it ends up:** fetched at build time; inside a kernel image built from that
  configuration, such as the kernel of a release of the `dev` flavour. A `standard` release,
  whose kernel is built from `q20_android_defconfig`, does not contain it.

It remains under its original licence.

### D4. DejaVu fonts (as glyph bitmaps)

- **Purpose here:** the text of the boot chooser app is drawn from glyph bitmaps that the
  build renders from DejaVu Sans and DejaVu Sans Bold. The font files themselves are not in
  this repository and not in the app; the bitmaps are.
- **Upstream:** DejaVu Fonts 2.33, <https://dejavu-fonts.github.io/>,
  <https://github.com/dejavu-fonts/dejavu-fonts> (tag `version_2_33`, commit
  `f9083b2ed0ff0b81cb03bea152a02caf125bd119`); release archive
  <https://sourceforge.net/projects/dejavu/files/dejavu/2.33/dejavu-fonts-ttf-2.33.tar.bz2>.
  The user places the two `.ttf` files in `local/dejavu`; the build checks their sha256.
- **Licence:** `Bitstream-Vera`, <https://spdx.org/licenses/Bitstream-Vera.html> (Bitstream
  Vera and Arev terms; DejaVu's own changes are in the public domain). Full text:
  [`bb10/boot-chooser-app/FONT-LICENSE.txt`](bb10/boot-chooser-app/FONT-LICENSE.txt), which
  is packed into the app.
- **Required notice:**

  > Fonts are (c) Bitstream (see below). DejaVu changes are in public domain.
  > Glyphs imported from Arev fonts are (c) Tavmjong Bah (see below)
  >
  > Copyright (c) 2003 by Bitstream, Inc. All Rights Reserved. Bitstream Vera is a trademark
  > of Bitstream, Inc.
  >
  > Copyright (c) 2006 by Tavmjong Bah. All Rights Reserved.
  >
  > The above copyright and trademark notices and this permission notice shall be included
  > in all copies of one or more of the Font Software typefaces.

- **Modified by bb2droid:** converted to bitmaps; not renamed to, or presented
  as, Bitstream Vera or Arev.
- **Where it ends up:** font files supplied to the build; bitmaps inside the boot chooser
  app of a release, together with the licence text.

It remains under its original licence.

---

## E. Build and test tools, not distributed

Used to build or test; nothing of them is in this repository or in a release, except
where an entry in group D says so.

| Tool | Used for | Upstream | Licence |
|---|---|---|---|
| Android NDK r23c (23.2.8568313): `clang`, `llvm-readelf`, `llvm-objdump` | compiling the BB10 programs | <https://developer.android.com/ndk/downloads> | the download is offered under the Android Software Development Kit License Agreement; the tools used are LLVM, `Apache-2.0 WITH LLVM-exception` (`NOTICE`, `NOTICE.toolchain` in the NDK) |
| BlackBerry 10 Native SDK 10.3.1.995: target headers and the shared library `libc.so.3` | compiling the BB10 programs against the headers; resolving their references to the phone's C library when linking. Nothing of the SDK is copied into an executable: the start-up code is the project's own (`bb10/common/start.S`, `start-libc.c`), every build checks its link map for SDK input (`bb10/common/check-no-sdk-code.py`), and the C library is loaded from the phone at run time. | BlackBerry Limited (no longer offered) | proprietary; no licence file accompanies the SDK copy used. Headers carry QNX Software Systems and BlackBerry Limited notices |
| GNU Binutils (`binutils-arm-linux-gnueabi`, Debian 12) | linking the BB10 programs; listings for the build checks | <https://www.gnu.org/software/binutils/> | `GPL-3.0-or-later` |
| GCC 4.9.3 cross compiler (`gcc-4.9-arm-linux-gnueabi`, Ubuntu 16.04) | building the kernel | <https://gcc.gnu.org> | `GPL-3.0-or-later WITH GCC-exception-3.1` |
| GCC cross compiler for armhf (`gcc-arm-linux-gnueabihf`, `libc6-dev-armhf-cross`, Ubuntu 16.04) | building the Wi-Fi and Bluetooth diagnostic tools | <https://gcc.gnu.org>, <https://www.gnu.org/software/libc/> | `GPL-3.0-or-later WITH GCC-exception-3.1`; `LGPL-2.1-or-later` |
| Container base images `debian:bookworm-slim`, `ubuntu:16.04`, `ubuntu:20.04`, `alpine:latest`, and the distribution packages the Dockerfiles install | build and test environments (`bb10/common/Dockerfile`, `kernel/msm8960/Dockerfile`, `android/build/Dockerfile`, `bb10/boot-chooser/host-test.sh`) | <https://hub.docker.com/_/debian>, <https://hub.docker.com/_/ubuntu>, <https://hub.docker.com/_/alpine> | distribution collections; each package has its own licence, recorded in the image under `/usr/share/doc/*/copyright` |
| `repo` | fetching the Android source tree | <https://gerrit.googlesource.com/git-repo> | `Apache-2.0` |
| Prebuilt Android build tools of the LineageOS source tree (`aapt2`, `d8`, `apksigner`, `zipalign`, `android.jar`) | building the hardware test app outside the Android build | part of C1 | `Apache-2.0`; R8/D8 also `BSD-3-Clause` |
| Pillow | rendering the font bitmaps, the app icon and the boot picture | <https://github.com/python-pillow/Pillow> | `MIT-CMU` |
| Unicorn | running the loader's and the payload's machine code in host tests | <https://github.com/unicorn-engine/unicorn> | `GPL-2.0` (`COPYING`) |
| `loksh`, `mksh`, `procps` (Alpine packages) | shells for the boot chooser's host test | <https://pkgs.alpinelinux.org> | per package |
| Docker | running the build containers | <https://www.docker.com> | Docker's own terms |
| ruff | lint of the Python scripts (`tools/ci/lint.py`, rules in `ruff.toml`) | <https://github.com/astral-sh/ruff> | `MIT` |
| PyYAML | reading the workflow and the issue forms (`tools/ci/check-yaml.py`) | <https://github.com/yaml/pyyaml> | `MIT` |
| ShellCheck | lint of the shell scripts (`tools/ci/lint.py`) | <https://www.shellcheck.net> | `GPL-3.0-or-later` |
| KornShell 93 (`ksh`) | syntax checks and host tests of the scripts that run under the BB10 shell | <https://github.com/ksh93/ksh> | `EPL-2.0`; `EPL-1.0` for the older release macOS ships |
| GitHub Actions `actions/checkout`, `actions/cache` | fetching the code and keeping downloads between runs of `.github/workflows/ci.yml` | <https://github.com/actions/checkout>, <https://github.com/actions/cache> | `MIT` |

---

## F. Not distributed: taken from your own phone, or installed by you

bb2droid does not contain these and does not publish them. An installation uses the copies
that are already on the user's own phone.

### F1. Wi-Fi and Bluetooth firmware and Wi-Fi calibration data

| File on the phone (BlackBerry 10 OS 10.3.3) | Used as | What it is |
|---|---|---|
| `firmware_bcm4334.bin` | `vendor/etc/wifi/bcmdhd_sta.bin`, `bcmdhd_apsta.bin` | firmware of the BCM4334 Wi-Fi chip |
| `bcm_cfg_bcm4334_classicrow_7.ini` | `vendor/etc/wifi/nvram_net.txt` | Wi-Fi calibration data of the board |
| `BCM_BCM4334_R044_Nevada.hcd` | `vendor/firmware/BCM4334B0.hcd` | firmware patch of the Bluetooth part of the same chip |

- **Rights holders:** BlackBerry Limited and Broadcom.
- **Licence:** proprietary; no licence that permits redistribution is known.
- **Modified by bb2droid:** no. (On the phone, a working copy of the calibration file gets
  its address line replaced at run time.)
- **Where it ends up:** not distributed; taken from the user's device. The repository
  holds only file names and sha256 values
  (`devices/classic/android/device/wifi/proprietary-files-wifi.txt`).

### F2. BlackBerry 10 C library (optional build check)

- **Purpose here:** when a copy of the phone's `libc.so.3` is present in `local/stock/`, the
  loader build checks that every function it imports exists in it. The check is skipped
  when the file is absent.
- **Rights holder:** BlackBerry Limited / QNX Software Systems. Proprietary.
- **Where it ends up:** not distributed; taken from the user's device; read only.

### F3. AutoRoot and `bb10mt` (prerequisite; AutoRoot has no licence)

- **Purpose here:** bb2droid can only be installed on a phone that its owner has already
  rooted with AutoRoot. bb2droid contains no part of AutoRoot or `bb10mt` and links to
  them only.
- **Upstream:** <https://bb10.root.sx> (AutoRoot); <https://github.com/bb10root/bb10mt>
  (`bb10mt`).
- **Licence:** AutoRoot: **no licence stated.** Its site says:

  > This content is intended strictly for educational and research purposes only.

  > Commercial use without authorization is strictly prohibited!

  `bb10mt`: `GPL-3.0` (`LICENSE` in its repository).
- **Where it ends up:** not distributed; obtained and installed by the user.

### F4. Google apps

See C5. Never distributed by bb2droid.

### F5. Adreno 225 GPU microcode for patch level 5 (no redistribution licence)

| File on the phone (BlackBerry 10 OS 10.3.3) | Used as | What it is |
|---|---|---|
| `/usr/lib/graphics/msm8960/pm4_microcode_a225_v2.fw` | `a225p5_pm4.fw`, in `/mnt/vendor/q20-firmware` | PM4 microcode of the Adreno 225 for chips of patch level 5 (MSM8960 v2) |

- **Purpose here:** the kernel's GPU driver asks for `a225p5_pm4.fw` instead of
  `a225_pm4.fw` (D2) when the chip id it is given says patch level 5. The Classic's kernel
  gives it 2.2.0.6, so a normal boot does not use this file; it is there for a chip id set
  to patch level 5 (`board_q20_gpu.chipid`, a test aid).
- **Upstream:** the same bytes (sha256
  `096a8abaf484e74a4f084d3cdd396cc2809d7f89cee3f25645a629a845ea37cf`, 9220 bytes) as the
  `etc/firmware/a225p5_pm4.fw` of vendor Adreno 2xx driver packages, among them the one of
  D1; not in linux-firmware.
- **Rights holder:** Qualcomm. **Licence:** none found; no licence that permits
  redistribution is known.
- **Modified by bb2droid:** no.
- **Where it ends up:** not distributed; taken from the user's device. The installer copies
  BB10's own file, on the phone, into the card's firmware area; Android checks it against
  `/vendor/etc/q20-firmware.txt` at boot and puts it into a read-only tmpfs that ueventd
  serves to the kernel. The repository holds only its name, size and sha256
  (`devices/classic/android/device/wifi/q20-firmware.txt`). A `dev` image built with
  `Q20_FIRMWARE_IN_IMAGE=true` carries the copy from D1's package in `/vendor/firmware`; such
  an image must not be published, and the `standard` flavour refuses it.
