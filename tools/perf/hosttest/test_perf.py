#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of tools/perf: the parsers with synthetic input, and the phone-side scripts run by
the host's shell against a fake /proc and /sys with stand-in commands. Contacts no phone.

    python3 -I tools/perf/hosttest/test_perf.py [-v]

Environment: PERF_TEST_SHELLS (default "sh ksh dash mksh", those found; mksh is the phone's shell) = shells that run the phone scripts.
Everything it writes goes to tools/perf/out/work/hosttest/.
"""

import os
import shutil
import subprocess
import sys
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PERF = os.path.dirname(HERE)
sys.path.insert(0, PERF)
import perf  # noqa: E402

WORK = os.path.join(PERF, 'out', 'work', 'hosttest')


def recs(text):
    return [r for r in (perf.parse_line(line) for line in text.splitlines()) if r]


class LineTest(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(perf.parse_line('PERF launch app=home total_ms=12 x=a=b'),
                         ('launch', {'app': 'home', 'total_ms': '12', 'x': 'a=b'}))
        self.assertIsNone(perf.parse_line('q20:/ # PERF launch'))
        self.assertIsNone(perf.parse_line('PERF'))

    def test_delay(self):
        self.assertEqual(perf.delay_ms('2s345ms'), 2345)
        self.assertEqual(perf.delay_ms('987ms'), 987)
        self.assertEqual(perf.delay_ms('3s'), 3000)
        self.assertIsNone(perf.delay_ms('x'))

    def test_temp(self):
        self.assertEqual(perf.temp_c(45), 45)
        self.assertEqual(perf.temp_c(312), 31.2)
        self.assertEqual(perf.temp_c(41000), 41)


BOOT = """
PERF env key=kind value=boot
PERF boottime name=init value=1500000000
PERF boottime name=init.first_stage value=900
PERF boottime name=init.selinux value=400
PERF boottime name=init.mount_all.late value=2300
PERF boottime name=zygote value=14200000000
PERF boottime name=surfaceflinger value=13000000000
PERF boottime name=q20-keys value=61000000000
PERF dmesg first_t=0.000000
PERF mark t=0.000000 ev=kernel_start
PERF mark t=1.200000 ev=kernel_done
PERF mark t=1.500000 ev=init_first_stage
PERF mark t=3.100000 ev=init_second_stage
PERF mark t=9.000000 ev=late_fs
PERF execwait t=9.5 s=1.250000 cmd=/system/bin/sh_/vendor/bin/q20-boot.sh_data-check
PERF slowcmd t=9.4 ms=2300 action=late-fs cmd=mount_all_/vendor/etc/fstab.classic_--late
PERF event t=17.100 tag=boot_progress_start value=17050
PERF event t=17.300 tag=boot_progress_preload_start value=17290
PERF event t=27.300 tag=boot_progress_preload_end value=27310
PERF event t=29.000 tag=boot_progress_system_run value=28990
PERF event t=33.000 tag=boot_progress_pms_start value=33000
PERF event t=40.000 tag=boot_progress_pms_ready value=40000
PERF event t=48.000 tag=boot_progress_ams_ready value=48000
PERF event t=55.500 tag=boot_progress_enable_screen value=55500
PERF event t=56.000 tag=sf_stop_bootanim value=56000
PERF timing t=20.1 tag=Zygote32Timing ms=9800 name=ZygotePreload
PERF timing t=44.0 tag=SystemServerTiming ms=4100 name=UpdatePackagesIfNeeded
PERF displayed t=57.2 component=com.android.launcher3/.uioverrides.QuickstepLauncher delay=+2s100ms
PERF home component=com.android.launcher3/.uioverrides.QuickstepLauncher
"""


class BootTest(unittest.TestCase):
    def test_metrics(self):
        rows, m = perf.boot_file(recs(BOOT))
        self.assertAlmostEqual(m['boot.init_start_s'], 1.5)
        self.assertEqual(m['boot.kernel_done_s'], 1.2)
        self.assertEqual(m['boot.first_stage_ms'], 900)
        self.assertEqual(m['boot.mount_all_late_ms'], 2300)
        self.assertAlmostEqual(m['boot.zygote_start_s'], 14.2)
        self.assertAlmostEqual(m['boot.preload_s'], 10.02)
        self.assertAlmostEqual(m['boot.enable_screen_s'], 55.5)
        self.assertEqual(m['boot.bootanim_done_s'], 56.0)
        # no "processing action (sys.boot_completed=1" line: the q20-keys service start stands in
        self.assertAlmostEqual(m['boot.completed_s'], 61.0)
        self.assertEqual(m['boot.launcher_shown_s'], 57.2)
        self.assertEqual(m['boot.timing.ZygotePreload_ms'], 9800)
        self.assertEqual(m['boot.data_check_s'], 1.25)
        self.assertIn(('displayed', 'com.android.launcher3/.uioverrides.QuickstepLauncher', 57.2, 2100), rows)

    def test_boot_completed_mark_wins(self):
        _, m = perf.boot_file(recs(BOOT + 'PERF mark t=59.000 ev=boot_completed\n'))
        self.assertEqual(m['boot.completed_s'], 59.0)


class LaunchTest(unittest.TestCase):
    def test_metrics(self):
        text = ''.join('PERF launch app=com.android.settings mode=cold run=%d state=COLD total_ms=%d wait_ms=1 '
                       'status=ok\n' % (i, t) for i, t in enumerate((2500, 2600, 2400), 1))
        text += 'PERF launch app=com.android.settings mode=warm run=1 state=HOT total_ms=400 wait_ms=1 status=ok\n'
        text += 'PERF launch app=com.android.settings mode=warm run=2 state=COLD total_ms=2000 wait_ms=1 status=ok\n'
        text += 'PERF launch app=other status=missing\n'
        m, n = perf.launch_metrics(perf.launch_rows(recs(text)))
        self.assertEqual(m['launch.com.android.settings.cold_median_ms'], 2500)
        self.assertEqual(n['launch.com.android.settings.cold_median_ms'], 3)
        self.assertEqual(m['launch.com.android.settings.cold_not_cold'], 0)
        self.assertEqual(m['launch.com.android.settings.warm_median_ms'], 1200)
        self.assertEqual(m['launch.com.android.settings.warm_cold'], 1)
        self.assertNotIn('launch.other.cold_median_ms', m)


MEM = """
PERF env key=kind value=memory
PERF memory start=100.00 mode=switch
PERF meminfo phase=start key=MemTotal kb=1834000
PERF meminfo phase=start key=MemFree kb=400000
PERF meminfo phase=end key=MemTotal kb=1834000
PERF meminfo phase=end key=MemFree kb=50000
PERF meminfo phase=end key=Cached kb=900000
PERF meminfo phase=end key=AnonPages kb=700000
PERF meminfo phase=end key=SwapTotal kb=524284
PERF meminfo phase=end key=SwapFree kb=400000
PERF zram phase=end key=orig_data_size value=314572800
PERF zram phase=end key=compr_data_size value=104857600
PERF vmstat phase=start key=pswpout value=100
PERF vmstat phase=end key=pswpout value=5100
PERF vmstat phase=start key=pgscan_kswapd_normal value=10
PERF vmstat phase=end key=pgscan_kswapd_normal value=110
PERF vmstat phase=start key=pgscan_kswapd_high value=0
PERF vmstat phase=end key=pgscan_kswapd_high value=50
PERF proccount phase=end category=cached n=14
PERF switch round=1 t=101 app=com.android.settings state=COLD total_ms=2000 status=ok
PERF switch round=1 t=105 app=org.lineageos.jelly state=COLD total_ms=3000 status=ok
PERF switch round=2 t=110 app=com.android.settings state=HOT total_ms=300 status=ok
PERF switch round=2 t=115 app=org.lineageos.jelly state=COLD total_ms=2800 status=ok
PERF kill t=112.5 src=kernel name=other adj=900 kb=80000
PERF kill t=113.0 src=am name=org.lineageos.jelly adj=900 reason=empty
"""


class MemoryTest(unittest.TestCase):
    def test_metrics(self):
        rows, kills, m = perf.mem_file(recs(MEM))
        self.assertEqual(m['mem.free_end_kb'], 50000)
        self.assertEqual(m['mem.swap_used_end_kb'], 124284)
        self.assertEqual(m['zram.orig_end_kb'], 307200)
        self.assertEqual(m['zram.ratio_end'], 3.0)
        self.assertEqual(m['vm.pswpout_delta'], 5000)
        self.assertEqual(m['vm.pgscan_kswapd_delta'], 150)
        self.assertEqual(m['kills.kernel'], 1)
        self.assertEqual(m['kills.am'], 1)
        self.assertEqual(m['kills.lmkd'], 0)
        self.assertEqual(m['switch.reloads'], 1)
        self.assertEqual(m['switch.round1_median_ms'], 2500)
        self.assertEqual(m['mem.cached_processes_end'], 14)
        self.assertEqual(len(kills), 2)


CPU = """
PERF env key=kind value=cpu
PERF cpustat phase=start t=10.00 cpu=cpu user=100 nice=0 system=100 idle=1000 iowait=0 irq=0 softirq=0
PERF cpustat phase=start t=10.00 cpu=cpu0 user=50 nice=0 system=50 idle=500 iowait=0 irq=0 softirq=0
PERF freq phase=start cpu=1 khz=384000 ticks=100
PERF freq phase=start cpu=1 khz=1512000 ticks=100
PERF cpuidle phase=start cpu=0 state=C0 usage=1 time_us=1000
PERF thermal phase=end zone=tsens_tz_sensor0 temp=44
PERF thermal phase=end zone=tsens_tz_sensor1 temp=47
PERF thermal phase=end zone=q20_battery temp=312
PERF cpustat phase=end t=70.00 cpu=cpu user=150 nice=0 system=150 idle=1900 iowait=0 irq=0 softirq=0
PERF cpustat phase=end t=70.00 cpu=cpu0 user=100 nice=0 system=50 idle=850 iowait=0 irq=0 softirq=0
PERF freq phase=end cpu=1 khz=384000 ticks=400
PERF freq phase=end cpu=1 khz=1512000 ticks=200
PERF cpuidle phase=end cpu=0 state=C0 usage=9 time_us=30001000
PERF load phase=end t=70.00 avg1=1.50 avg5=1.2 avg15=1.0 running=2/400
PERF proc name=system_server ticks=30
PERF proc name=surfaceflinger ticks=10
PERF q20clk core=krait0 reg_khz=1512000 measured=ok hz=1491500000
"""


class CpuTest(unittest.TestCase):
    def test_metrics(self):
        cpu_rows, freq_rows, idle_rows, proc_rows, m = perf.cpu_file(recs(CPU))
        self.assertEqual(m['cpu.all_busy_pct'], 10.0)
        self.assertEqual(m['cpu.cpu0_busy_pct'], 12.5)
        self.assertEqual(m['cpu.window_s'], 60.0)
        self.assertIn(('1', 384000, 75.0), freq_rows)
        self.assertEqual(m['cpu.cpu1_mean_mhz'], 666)
        self.assertIn(('0', 'C0', 30000000, 50.0), idle_rows)
        self.assertEqual(m['cpu.soc_temp_max_end_c'], 47)
        self.assertEqual(m['cpu.battery_temp_end_c'], 31.2)
        self.assertEqual(m['cpu.krait0_measured_mhz'], 1491.5)
        self.assertEqual(proc_rows[0], ('system_server', 30, 75.0))


def batt(t, cap, ua, uah, usb='0'):
    return ('PERF batt t=%s cap=%d uv=4000000 ua=%d ua_avg=%d uah=%d full_uah=2400000 status=Discharging '
            'temp=300 usb=%s\n' % (t, cap, ua, ua, uah, usb))


class BatteryTest(unittest.TestCase):
    def test_drain(self):
        text = 'PERF batt_state state=waiting t=0\nPERF batt_state state=running t=10\n'
        text += batt('10.00', 80, -300000, 2000000) + batt('310.00', 80, -300000, 1975000)
        text += batt('610.00', 79, -300000, 1950000) + 'PERF batt_state state=done t=611\n'
        _, m = perf.battery_file(recs(text))
        self.assertEqual(m['battery.duration_s'], 600)
        self.assertEqual(m['battery.charge_used_mah'], 50.0)
        self.assertEqual(m['battery.drain_from_charge_ma'], 300.0)
        self.assertEqual(m['battery.drain_avg_ma'], 300.0)
        self.assertEqual(m['battery.projected_hours'], 8.0)
        self.assertEqual(m['battery.pct_per_hour'], 6.0)
        self.assertEqual(m['battery.usb_online_samples'], 0)

    def test_single_sample_gives_no_drain(self):
        rows, m = perf.battery_file(recs(batt('5.0', 80, 500000, 2000000, '1')))
        self.assertEqual(len(rows), 1)
        self.assertEqual(m, {})


class UiTest(unittest.TestCase):
    def test_metrics(self):
        text = ('PERF fliphist g0=1 g1=300 g2=253 g3=40 g4=20 g5=10 g6=5 g7=3 g8=7\n'
                'PERF flipsum moving=632 late=78 max_us=212000 idle_gaps=7\n'
                'PERF gfx key=Total_frames_rendered value=0\nPERF gfx key=90th_percentile value=24ms\n')
        rows, m = perf.ui_file(recs(text))
        self.assertEqual(m['ui.late_pct'], 12.3)
        self.assertEqual(m['ui.max_gap_ms'], 212.0)
        self.assertEqual(m['ui.gfx_p90_ms'], 24)
        self.assertIn(('flip_gap_ms', '18-21', '40'), rows)


CHOOSER_LOG = """\
2026-12-07 01:20:05 ==== boot-chooser boot begin pid=1234 boot=Dec_07_01:17:02_2026
2026-12-07 01:20:05 config: default=android auto=1 boot_dialog=1 countdown=10 skip_key=bid_minus armed=1
2026-12-07 01:20:05 settle 25 s (meanwhile 'sh .../boot-chooser.sh disable' turns it off)
2026-12-07 01:20:30 fails=0 quick=0 prev=none
2026-12-07 01:20:31 lock state: notLocked
2026-12-07 01:20:33 preflight: ok=1
2026-12-07 01:20:33 chooser: auto=1 default=android countdown=10 shape=full
2026-12-07 01:20:43 choice: android (how=countdown save=0)
2026-12-07 01:20:43 Android path begin: fails 0 -> 1, armed=1
2026-12-07 01:20:43 step info begin try=1: handoff-loader -l /x info
    LOADER some tool output 2026-12-07 01:20:44 is not a log line
2026-12-07 01:20:45 step info end rc=0 LOADER RESULT rc=0
2026-12-07 01:20:45 step mmucycle1 begin try=1: handoff-loader mmucycle --stage 1
2026-12-07 01:20:48 step mmucycle1 end rc=0 ok
2026-12-07 01:20:48 step dry-mmucycle.2 begin try=1: handoff-loader --dry mmucycle --stage 2
2026-12-07 01:20:51 step dry-mmucycle.2 end rc=0 ok
2026-12-07 01:20:51 reserve bb2droid_trace rc=0 pa=0xbfefb000 (expected 0xbfefb000)
2026-12-07 01:20:52 reserve bb2droid_park rc=0 pa=0xbff7b000 (expected 0xbff7b000)
2026-12-07 01:20:52 step check begin try=1: handoff-loader --check handoff
2026-12-07 01:20:57 step check end rc=0 ok
2026-12-07 01:20:58 bide status left_s=231 token=UNVERIFIED pets_waited=0
2026-12-07 01:20:58 waiting 231 s + 2 s for the next stock watchdog pet
2026-12-07 01:21:30 progress window hidden (button)
2026-12-07 01:24:51 bide status left_s=479 token=MATCH pets_waited=1
2026-12-07 01:24:52 export rc=0 left_s=478 TZWDT RESULT rc=0 EXPORTED token=MATCH
2026-12-07 01:24:52 step dry begin try=1: handoff-loader --dry handoff
2026-12-07 01:24:58 step dry end rc=0 ok
2026-12-07 01:24:59 wake 1: brightness=100 panel reset line=0x00000003
2026-12-07 01:25:00 watchdog -d 4 rc=0, SSBI 0x2b1=0x46 (expected 0x46)
2026-12-07 01:25:03 LAUNCH handoff-loader handoff --blob /x --pmem-base bfefb000
2026-12-07 02:00:00 serve: Start Android confirmed in the app -> starting detached go app
2026-12-07 02:00:01 ==== boot-chooser go(app) pid=99 boot=Dec_07_01:50:00_2026
2026-12-07 02:00:01 Android path begin: fails 0 -> 1, armed=0
2026-12-07 02:00:02 self-tests: this handoff-loader (1:2) has passed mmucycle1 and mmucycle5 before, skipping (selftest=once)
2026-12-07 02:00:04 bide status left_s=470 token=MATCH pets_waited=0
2026-12-07 02:00:04 export rc=0 left_s=470 TZWDT RESULT rc=0 EXPORTED token=MATCH
2026-12-07 02:00:05 step dry begin try=1: x
2026-12-07 02:00:10 step dry end rc=0 ok
2026-12-07 02:00:11 wake 1: brightness=100 panel reset line=0x00000003
2026-12-07 02:00:15 armed=0: rehearsal finished. handoff-loader handoff would have been called here
2026-12-07 03:00:00 ==== boot-chooser go(ssh) pid=7 boot=Dec_07_01:50:00_2026
2026-12-07 03:00:01 Android path begin: fails 0 -> 1, armed=1
2026-12-07 03:00:02 bide status left_s=100 token=MATCH pets_waited=0
2026-12-07 03:00:02 waiting 100 s + 2 s for the next stock watchdog pet
2026-12-07 03:00:20 ANDROID-ABORT: cancelled (key)
"""


class ChooserTest(unittest.TestCase):
    def test_flows(self):
        flows = perf.chooser_parse(CHOOSER_LOG.splitlines(True))
        self.assertEqual([f.outcome for f in flows], ['launch', 'rehearsal', 'abort-cancelled'])
        rows, m = perf.chooser_report(flows)
        self.assertEqual(m['chooser.flows'], (3, 1))
        self.assertEqual(m['chooser.flows_reaching_launch'], (2, 1))
        self.assertEqual(m['chooser.rehearsals'], (1, 1))
        steps = {(r[0], r[2]): r[4] for r in rows if r[2] != 'outcome'}
        self.assertEqual(steps[(1, 'settle')], 25)
        self.assertEqual(steps[(1, 'chooser')], 10)
        self.assertEqual(steps[(1, 'watchdog-pet-wait')], 233)
        self.assertEqual(steps[(1, 'loader-check')], 5)
        self.assertEqual(steps[(1, 'prelaunch')], 4)
        self.assertEqual(steps[(3, 'watchdog-pet-wait')], 18)
        # medians over the launch and the rehearsal
        self.assertEqual(m['chooser.watchdog_pet_wait_s'], (116.5, 2))
        self.assertEqual(m['chooser.flow_to_launch_s'], (156.0, 2))
        self.assertEqual(m['chooser.request_to_launch_s'], (15.0, 1))
        self.assertEqual(m['chooser.self_tests_s'], (3.0, 2))
        self.assertEqual(m['chooser.bb10_boot_to_launch_s'], (548.0, 2))

    def test_export_at_the_pet(self):
        # The chooser exports at the pet itself: the wait ends with the first export, not a status.
        log = (
            '2026-12-08 10:00:00 ==== boot-chooser go(ssh) pid=7 boot=Dec_08_09:50:00_2026\n'
            '2026-12-08 10:00:01 Android path begin: fails 0 -> 1, armed=0\n'
            '2026-12-08 10:00:02 bide status left_s=30 token=MATCH pets_waited=0\n'
            '2026-12-08 10:00:03 export rc=1 left_s=29 TZWDT RESULT rc=1 EXPORTED token=UNVERIFIED\n'
            '2026-12-08 10:00:03 waiting 29 s for the next stock watchdog pet, then exporting at once\n'
            '2026-12-08 10:00:32 export rc=0 left_s=478 TZWDT RESULT rc=0 EXPORTED token=MATCH\n'
            '2026-12-08 10:00:38 wake 1: brightness=100 panel reset line=0x00000003\n'
            '2026-12-08 10:00:42 armed=0: rehearsal finished. handoff-loader handoff would have been called here\n')
        flows = perf.chooser_parse(log.splitlines(True))
        self.assertEqual([f.outcome for f in flows], ['rehearsal'])
        rows, m = perf.chooser_report(flows)
        steps = [(r[2], r[4]) for r in rows if r[2] != 'outcome']
        self.assertIn(('watchdog-pet-wait', 29), steps)
        self.assertEqual([s for s in steps if s[0] == 'export'], [('export', 0), ('export', 0)])
        self.assertEqual(m['chooser.watchdog_pet_wait_s'], (29.0, 1))

    def test_boot_time(self):
        self.assertEqual(str(perf.qnx_boot_time('Mon_Dec__7_01:17:02_2026')), '2026-12-07 01:17:02')
        self.assertIsNone(perf.qnx_boot_time(''))

    def test_no_raw_text_in_output(self):
        os.makedirs(WORK, exist_ok=True)
        log = os.path.join(WORK, 'boot.log')
        with open(log, 'w') as handle:
            handle.write(CHOOSER_LOG)
        out = os.path.join(WORK, 'chooser')
        shutil.rmtree(out, ignore_errors=True)
        with open(os.devnull, 'w') as null:
            old, sys.stdout = sys.stdout, null
            try:
                perf.chooser(log, out)
            finally:
                sys.stdout = old
        text = open(os.path.join(out, 'chooser-steps.csv')).read() + open(os.path.join(out, 'chooser-metrics.csv')).read()
        for raw in ('bfefb000', 'handoff-loader', 'Dec_07', 'pid='):
            self.assertNotIn(raw, text)


class CompareTest(unittest.TestCase):
    def test_compare(self):
        a, b = os.path.join(WORK, 'cmp-a'), os.path.join(WORK, 'cmp-b')
        for folder, value, sched in ((a, 2500, 'noop'), (b, 2000, 'deadline')):
            shutil.rmtree(folder, ignore_errors=True)
            os.makedirs(folder)
            with open(os.path.join(folder, 'launch-1.txt'), 'w') as handle:
                handle.write('PERF env key=kind value=launch\nPERF env key=io.scheduler value=%s\n' % sched)
                handle.write('PERF launch app=home mode=cold run=1 state=COLD total_ms=%d wait_ms=1 status=ok\n' % value)
            perf.summarize(folder, quiet=True)
        with open(os.devnull, 'w') as null:
            old, sys.stdout = sys.stdout, null
            try:
                rows, differ = perf.compare(a, b)
            finally:
                sys.stdout = old
        row = [r for r in rows if r[0] == 'launch.home.cold_median_ms'][0]
        self.assertEqual(row[5], -500)
        self.assertAlmostEqual(row[6], -20.0)
        self.assertIn(('io.scheduler', 'noop', 'deadline'), differ)


# ------------------------------------------------------------------------------------------------
# The phone-side scripts against a fake phone

SECRET = ('builder@buildhost', 'planted-mac-0211', 'HomeNetworkName', 'com.example.privateapp')

STUBS = {
    'getprop': r'''
if [ $# -eq 0 ]; then
	printf '%s\n' '[ro.boottime.init]: [1500000000]' '[ro.boottime.init.first_stage]: [900]' \
		'[ro.boottime.zygote]: [14200000000]' '[ro.boottime.q20-keys]: [61000000000]' \
		'[ro.serialno]: [Q-2-0-X]' '[wifi.ssid]: [HomeNetworkName]'
	exit 0
fi
case $1 in
ro.build.version.release) echo 12 ;;
vendor.q20.gfx) echo adreno ;;
dalvik.vm.dex2oat-threads) echo 1 ;;
sys.boot_completed) echo 1 ;;
esac
''',
    'dmesg': r'''
cat <<'EOF'
[    0.000000] Linux version 3.4.113 (builder@buildhost) (gcc version 4.9) #1 SMP PREEMPT
[    0.500000] bcmdhd: MAC address planted-mac-0211
[    1.200000] Freeing init memory: 284K
[    1.500000] init: init first stage started!
[    3.100000] init: init second stage started!
[    9.000000] init: processing action (late-fs && property:vendor.q20.data=sd) from (/vendor/etc/init/hw/init.classic.rc:238)
[    9.400000] init: Command 'mount_all /vendor/etc/fstab.classic --late' action=late-fs && property:vendor.q20.data=sd (/vendor/etc/init/hw/init.classic.rc:239) took 2300ms and succeeded
[    9.500000] init: Service 'exec 4 (/system/bin/sh /vendor/bin/q20-boot.sh data-check)' (pid 300) exited with status 0 waiting took 1.250000 seconds
[   59.000000] init: processing action (sys.boot_completed=1) from (/system/etc/init/hw/init.rc:1100)
[  130.500000] lowmemorykiller: Killing 'm.example.privateapp' (4321), adj 900,
[  130.600000] lowmemorykiller: Killing 'droid.launcher3' (4322), adj 600,
[  131.000000] lowmemorykiller: send sigkill to 4400 (ndroid.contacts), adj 906, size 5000
EOF
''',
    'logcat': r'''
case "$*" in
*events*)
	cat <<'EOF'
    17.100   500   500 I boot_progress_start: 17050
    17.300   500   500 I boot_progress_preload_start: 17290
    27.300   500   500 I boot_progress_preload_end: 27310
    55.500   900   920 I boot_progress_enable_screen: 55500
    56.000   400   400 I sf_stop_bootanim: 56000
   131.000   900   950 I am_kill: [0,4500,com.example.privateapp,900,stop com.example.privateapp due to x]
   131.200   900   950 I am_kill: [0,4501,org.lineageos.jelly,905,empty #17]
   100.000   900   950 I am_kill: [0,4502,org.lineageos.etar,905,empty #18]
EOF
	;;
*main*)
	cat <<'EOF'
    20.100   500   500 D Zygote32Timing: ZygotePreload took to complete: 9800ms
    44.000   900   900 I SystemServerTiming: UpdatePackagesIfNeeded took to complete: 4100ms
    44.100   900   900 I SystemServerTiming: TinyStep took to complete: 3ms
    57.200   900   950 I ActivityTaskManager: Displayed com.android.launcher3/.uioverrides.QuickstepLauncher: +2s100ms
    58.000   900   950 I ActivityTaskManager: Displayed com.example.privateapp/.Main: +1s1ms
    58.500   900   950 I wpa_supplicant: wlan0: Associated with planted-mac-0211 ssid HomeNetworkName
EOF
	;;
esac
''',
    'am': r'''
d=$FAKE_STATE
case $1 in
force-stop) rm -f "$d/running.$2" ;;
start)
	comp=
	while [ $# -gt 0 ]; do [ "$1" = -n ] && comp=$2; shift; done
	pkg=${comp%%/*}
	if [ -e "$d/running.$pkg" ]; then state=HOT; t=400; else state=COLD; t=2500; : > "$d/running.$pkg"; fi
	printf 'Starting: Intent { cmp=%s }\nStatus: ok\nLaunchState: %s\nActivity: %s\nTotalTime: %s\nWaitTime: %s\nComplete\n' "$comp" "$state" "$comp" "$t" "$((t + 20))"
	;;
esac
''',
    'cmd': r'''
case "$1 $2" in
"package resolve-activity")
	for a in "$@"; do last=$a; done
	case "$*" in
	*category.HOME*) printf 'priority=0\ncom.android.launcher3/.uioverrides.QuickstepLauncher\n' ;;
	*) case $last in
	   com.android.settings) printf 'priority=0\ncom.android.settings/.Settings\n' ;;
	   com.android.calculator2) printf 'priority=0\ncom.android.calculator2/.Calculator\n' ;;
	   com.example.privateapp) printf 'priority=0\ncom.example.privateapp/.Main\n' ;;
	   *) echo 'No activity found' ;;
	   esac ;;
	esac ;;
"settings get") echo 0 ;;
esac
''',
    'dumpsys': r'''
case $1 in
power) echo '  mWakefulness=Awake' ;;
meminfo) printf '%s\n' 'time,100,200' 'proc,native,surfaceflinger,300,20000,N/A,e' 'proc,cached,com.example.privateapp,4500,90000,N/A,e' 'proc,cached,org.lineageos.jelly,4501,50000,N/A,e' 'ram,1834000,600000,1200000' 'lostram,30000' 'oom,cached,140000' ;;
gfxinfo) printf '%s\n' 'Total frames rendered: 0' 'Janky frames: 0 (0.00%)' '90th percentile: 24ms' ;;
package) [ "$2" = dexopt ] && printf '  [%s]\n    path: /x/base.apk\n      arm: [status=speed-profile] [reason=install]\n' "$3" ;;
esac
''',
    'input': 'echo "$*" >> "$FAKE_STATE/input.log"\n',
    'wm': ':\n',
    # Sleeps take no time; a measurement may leave a hook that changes the fake phone instead.
    'sleep': '[ -x "$FAKE_STATE/on_sleep" ] && "$FAKE_STATE/on_sleep"\nexit 0\n',
    'pidof': 'echo 321\n',
}


def write(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as handle:
        handle.write(text)
    os.chmod(path, mode)


def fake_phone(root):
    files = {
        'proc/uptime': '120.50 200.00\n',
        'proc/loadavg': '1.50 1.20 1.00 2/400 5000\n',
        'proc/stat': 'cpu  100 0 100 1000 0 0 0 0 0 0\ncpu0 50 0 50 500 0 0 0 0 0 0\n'
                     'cpu1 50 0 50 500 0 0 0 0 0 0\nintr 1 2 3\n',
        'proc/meminfo': 'MemTotal:        1834000 kB\nMemFree:          400000 kB\nCached:           600000 kB\n'
                        'Active(anon):     300000 kB\nAnonPages:        500000 kB\nSwapTotal:        524284 kB\n'
                        'SwapFree:         500000 kB\n',
        'proc/vmstat': 'nr_free_pages 100000\npswpin 10\npswpout 20\npgmajfault 300\npgscan_kswapd_normal 5\n'
                       'unrelated_counter 7\n',
        'proc/swaps': 'Filename\t\t\t\tType\t\tSize\tUsed\tPriority\n/dev/block/zram0  partition\t524284\t24284\t-1\n',
        'proc/cmdline': 'q20_smp=boot q20_gpu_mhz=192 androidboot.serialno=Q-2-0-X '
                        'androidboot.wifimacaddr=planted-mac-0211 androidboot.q20.gfx=adreno nohlt\n',
        'proc/mounts': '/dev/block/mmcblk0p4 /data ext4 rw,nosuid,nodev,noatime,barrier=1,data=ordered 0 0\n',
        'proc/300/stat': '300 (surfaceflinger) S 1 300 0 0 -1 0 0 0 0 0 120 30 0 0 20 0 1 0 50 0 0\n',
        'proc/4500/stat': '4500 (m.example.privateapp) S 1 300 0 0 -1 0 0 0 0 0 70 10 0 0 20 0 1 0 50 0 0\n',
        'proc/sys/vm/swappiness': '100\n',
        'proc/sys/vm/page-cluster': '0\n',
        'proc/sys/vm/drop_caches': '',
        'sys/block/mmcblk0/queue/scheduler': 'noop [deadline] cfq\n',
        'sys/block/mmcblk0/queue/nr_requests': '128\n',
        'sys/block/mmcblk0/bdi/read_ahead_kb': '128\n',
        'sys/block/zram0/disksize': '536870912\n',
        'sys/block/zram0/comp_algorithm': 'lzo [lz4]\n',
        'sys/block/zram0/orig_data_size': '25000000\n',
        'sys/block/zram0/compr_data_size': '9000000\n',
        'sys/module/lowmemorykiller/parameters/minfree': '18432,23040,27648,32256,36864,46080\n',
        'sys/module/lowmemorykiller/parameters/adj': '0,100,200,250,900,950\n',
        'sys/devices/system/cpu/cpu0/cpuidle/state0/name': 'WFI\n',
        'sys/devices/system/cpu/cpu0/cpuidle/state0/usage': '10\n',
        'sys/devices/system/cpu/cpu0/cpuidle/state0/time': '5000\n',
        'sys/devices/system/cpu/cpu1/online': '1\n',
        'sys/class/power_supply/battery/type': 'Battery\n',
        'sys/class/power_supply/battery/capacity': '80\n',
        'sys/class/power_supply/battery/voltage_now': '4000000\n',
        'sys/class/power_supply/battery/current_now': '-300000\n',
        'sys/class/power_supply/battery/current_avg': '-310000\n',
        'sys/class/power_supply/battery/charge_counter': '2000000\n',
        'sys/class/power_supply/battery/charge_full': '2400000\n',
        'sys/class/power_supply/battery/status': 'Discharging\n',
        'sys/class/power_supply/battery/temp': '300\n',
        'sys/class/power_supply/usb/type': 'USB\n',
        'sys/class/power_supply/usb/online': '0\n',
        'sys/class/thermal/thermal_zone0/type': 'tsens_tz_sensor0\n',
        'sys/class/thermal/thermal_zone0/temp': '44\n',
        'sys/power/wake_lock': 'q20_android_no_suspend\n',
        'sys/devices/platform/q20-fb/flip_hist':
            'gap_ms    <13 13-15.5 15.5-18   18-21   21-29   29-37   37-54  54-104   >=104\n'
            'count       1     300     253      40      20      10       5       3       7\n'
            'moving=632 late=78 (18 ms and more, 12.3%) max_us=212000 idle_gaps=7\n',
    }
    for name, text in files.items():
        write(os.path.join(root, name), text)
    # read-only, so that the ui script does not clear it (on the phone root may)
    os.chmod(os.path.join(root, 'sys/devices/platform/q20-fb/flip_hist'), 0o444)
    os.makedirs(os.path.join(root, 'data', 'local', 'tmp'), exist_ok=True)


def shells():
    wanted = os.environ.get('PERF_TEST_SHELLS', 'sh ksh dash mksh').split()
    return [s for s in wanted if shutil.which(s)]


class PhoneScriptTest(unittest.TestCase):
    """Runs every measurement as run.sh --print composes it, under each host shell."""

    def setUp(self):
        self.base = os.path.join(WORK, 'phone')
        shutil.rmtree(self.base, ignore_errors=True)
        self.bin = os.path.join(self.base, 'bin')
        for name, body in STUBS.items():
            write(os.path.join(self.bin, name), '#!/bin/sh\n' + body, 0o755)

    def run_measurement(self, shell, measurement, settings=(), wait_for=None):
        root = os.path.join(self.base, shell, measurement)
        state = os.path.join(root, 'state')
        fake_phone(root)
        os.makedirs(state, exist_ok=True)
        if measurement == 'cpu':
            # during the window: surfaceflinger and the app use CPU time, so does cpu0
            write(os.path.join(state, 'on_sleep'), '#!/bin/sh\n'
                  'r=$PERF_ROOT\n'
                  'echo "300 (surfaceflinger) S 1 300 0 0 -1 0 0 0 0 0 220 50 0 0 20 0 1 0 50 0 0" > $r/proc/300/stat\n'
                  'echo "4500 (m.example.privateapp) S 1 3 0 0 -1 0 0 0 0 0 75 10 0 0 20 0 1 0 50 0 0" > $r/proc/4500/stat\n'
                  'printf "cpu  200 0 150 1650 0 0 0 0 0 0\\ncpu0 100 0 100 800 0 0 0 0 0 0\\n" > $r/proc/stat\n', 0o755)
        script = os.path.join(root, 'composed.sh')
        composed = subprocess.run(['sh', os.path.join(PERF, 'run.sh'), '--print', measurement] + list(settings),
                                  capture_output=True, text=True, check=True).stdout
        with open(script, 'w') as handle:
            handle.write(composed)
        env = dict(os.environ, PERF_ROOT=root, FAKE_STATE=state, PERF_SLEEP=os.path.join(self.bin, 'sleep'),
                   PATH=self.bin + os.pathsep + os.environ['PATH'])
        done = subprocess.run([shell, script], capture_output=True, text=True, env=env, timeout=120)
        self.assertEqual(done.returncode, 0, done.stderr)
        output = done.stdout
        if wait_for:
            # the battery sampler runs detached; then collect what it wrote
            deadline = time.time() + 60
            path = os.path.join(root, 'data', 'local', 'tmp', 'bb2droid-perf', 'battery.txt')
            while time.time() < deadline:
                if os.path.exists(path) and wait_for in open(path).read():
                    break
                time.sleep(0.2)
            collect = composed.replace(': "${PERF_BATT_MODE:=start}"', ': "${PERF_BATT_MODE:=collect}"')
            with open(script, 'w') as handle:
                handle.write(collect)
            output += subprocess.run([shell, script], capture_output=True, text=True, env=env, timeout=60).stdout
        for secret in SECRET + ('Q-2-0-X',):
            self.assertNotIn(secret, output, '%s %s' % (shell, measurement))
        lines = output.splitlines()
        self.assertTrue(lines)
        for line in lines:
            self.assertTrue(line.startswith('PERF '), line)
            for word in line.split()[2:]:
                self.assertIn('=', word, line)
        folder = os.path.join(root, 'result')
        os.makedirs(folder, exist_ok=True)
        with open(os.path.join(folder, '%s-1.txt' % measurement), 'w') as handle:
            handle.write(output)
        return output, perf.summarize(folder, quiet=True)

    def test_all(self):
        found = shells()
        self.assertTrue(found, 'no shell to run the phone scripts')
        for shell in found:
            with self.subTest(shell=shell, measurement='boot'):
                out, m = self.run_measurement(shell, 'boot')
                self.assertEqual(m['boot.kernel_done_s'], 1.2)
                self.assertEqual(m['boot.completed_s'], 59.0)
                self.assertEqual(m['boot.launcher_shown_s'], 57.2)
                self.assertEqual(m['boot.data_check_s'], 1.25)
                self.assertIn('component=other', out)
                self.assertNotIn('TinyStep', out)
                self.assertIn('PERF env key=cmdline.nohlt value=1', out)
                self.assertIn('PERF env key=io.scheduler value=deadline', out)
                self.assertIn('PERF env key=zram.algorithm value=lz4', out)
            with self.subTest(shell=shell, measurement='launch'):
                out, m = self.run_measurement(shell, 'launch', ['PERF_RUNS=2',
                                                                'PERF_APPS=com.android.settings home com.missing.app'])
                self.assertEqual(m['launch.com.android.settings.cold_median_ms'], 2500)
                self.assertEqual(m['launch.com.android.settings.warm_median_ms'], 400)
                self.assertEqual(m['launch.home.cold_median_ms'], 2500)
                self.assertIn('status=missing', out)
                self.assertIn('PERF env key=dexopt.com.android.settings value=speed-profile', out)
            with self.subTest(shell=shell, measurement='memory'):
                out, m = self.run_measurement(shell, 'memory', ['PERF_ROUNDS=2',
                                                                'PERF_APPS=com.android.settings com.example.privateapp'])
                self.assertEqual(m['switch.launches'], 4)
                self.assertEqual(m['kills.kernel'], 3)
                self.assertEqual(m['kills.am'], 2)
                self.assertEqual(m['mem.cached_processes_end'], 2)
                self.assertIn('name=droid.launcher3', out)
                self.assertIn('name=ndroid.contacts', out)
                self.assertIn('kb=20000', out)
                self.assertIn('reason=empty', out)
            with self.subTest(shell=shell, measurement='cpu'):
                out, m = self.run_measurement(shell, 'cpu', ['PERF_WINDOW=1'])
                self.assertIn('PERF cpu phase=start cpu=0 online=1 governor=none', out)
                self.assertIn('PERF cpuidle phase=end cpu=0 state=WFI', out)
                self.assertIn('PERF proc name=surfaceflinger ticks=120', out)
                self.assertIn('PERF proc name=other ticks=5', out)
                self.assertEqual(m['cpu.all_busy_pct'], 18.8)
            with self.subTest(shell=shell, measurement='ui'):
                out, m = self.run_measurement(shell, 'ui', ['PERF_UI_SWIPES=2'])
                self.assertEqual(m['ui.late_pct'], 12.3)
                self.assertEqual(m['ui.gfx_frames'], 0)
            with self.subTest(shell=shell, measurement='battery'):
                out, m = self.run_measurement(shell, 'battery', ['PERF_BATT_MODE=start', 'PERF_BATT_SECONDS=3',
                                                                 'PERF_BATT_INTERVAL=1'], wait_for='state=done')
                self.assertIn('state=started', out)
                self.assertEqual(m['battery.samples'], 4)
                self.assertEqual(m['battery.drain_avg_ma'], 310.0)
                self.assertEqual(m['battery.usb_online_samples'], 0)


class RunShTest(unittest.TestCase):
    def run_sh(self, *args):
        return subprocess.run(['sh', os.path.join(PERF, 'run.sh')] + list(args), capture_output=True, text=True)

    def test_refusals(self):
        self.assertEqual(self.run_sh('--print', 'nothing').returncode, 2)
        self.assertEqual(self.run_sh('--print', 'boot', 'PERF_X=$(reboot)').returncode, 2)
        self.assertEqual(self.run_sh('--print', 'boot', 'PERF_X="a"').returncode, 2)
        self.assertEqual(self.run_sh('--print', 'boot', 'OTHER=1').returncode, 2)
        self.assertEqual(self.run_sh('--print', 'boot', 'PERF_ROOT=/tmp').returncode, 2)
        self.assertEqual(self.run_sh('../x', 'boot').returncode, 2)

    def test_print(self):
        done = self.run_sh('--print', 'launch', 'PERF_RUNS=3', 'PERF_APPS=com.android.settings home')
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn(': "${PERF_RUNS:=3}"', done.stdout)
        self.assertIn(': "${PERF_APPS:=com.android.settings home}"', done.stdout)
        self.assertIn('perf_env launch', done.stdout)


class StaticTest(unittest.TestCase):
    """What the phone's shell and toybox may lack, and what must not be printed."""

    def scripts(self):
        folder = os.path.join(PERF, 'phone')
        return [os.path.join(folder, n) for n in sorted(os.listdir(folder)) if n.endswith('.sh')]

    def test_portable(self):
        import re
        for path in self.scripts():
            text = open(path).read()
            body = '\n'.join(l for l in text.splitlines() if not l.lstrip().startswith('#'))
            for pattern, why in ((r'\bawk\b', 'awk is not assumed on the phone'), (r'\[\[', 'not POSIX'),
                                 (r'^\s*function\s', 'not POSIX'), (r'\blocal\s', 'not POSIX'),
                                 (r'/system/bin/', 'commands are taken from PATH'),
                                 (r'/proc/version\b', 'carries the build user and host'),
                                 (r'ro\.serialno|androidboot\.serialno|wifimacaddr', 'identifiers')):
                self.assertIsNone(re.search(pattern, body, re.M), '%s: %s' % (os.path.basename(path), why))
            for shell in shells():
                done = subprocess.run([shell, '-n', path], capture_output=True, text=True)
                self.assertEqual(done.returncode, 0, '%s -n %s: %s' % (shell, path, done.stderr))


if __name__ == '__main__':
    os.makedirs(WORK, exist_ok=True)
    unittest.main()
