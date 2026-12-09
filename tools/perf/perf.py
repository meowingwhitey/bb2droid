#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Results of the performance measurements: small CSV files, metrics, before/after comparison.

    perf.py summarize DIR                 read DIR/*.txt (the "PERF" lines run.sh kept), write
                                          the CSV files and DIR/metrics.csv, print the metrics
    perf.py chooser LOG [--out DIR]       timings of the boot chooser's own log (state/boot.log
                                          on BB10): DIR/chooser-steps.csv, DIR/chooser-metrics.csv
    perf.py compare DIR_A DIR_B [--csv F] the metrics of two result folders side by side, and the
                                          settings (env.csv) that differ

A result folder holds one configuration ("before", "after-zram-768", ...): run each measurement
there as often as you like; repeated runs are pooled (launch) or reduced to their median (the
others), and the column n says how many went in. Python 3 standard library only.

Nothing here reads raw logs from the phone: the phone-side scripts print only the numbers. The
chooser log is read on the computer, and only step names and durations are written out.
"""

import csv
import datetime
import glob
import os
import re
import statistics
import sys

# ------------------------------------------------------------------------------------------------
# Result lines


def parse_line(line):
    """'PERF kind k=v ...' -> (kind, {k: v}), or None."""
    line = line.strip()
    if not line.startswith('PERF '):
        return None
    parts = line.split()
    if len(parts) < 2:
        return None
    fields = {}
    for part in parts[2:]:
        if '=' in part:
            key, value = part.split('=', 1)
            fields[key] = value
    return parts[1], fields


def read_records(path):
    with open(path, encoding='utf-8', errors='replace') as handle:
        return [r for r in (parse_line(line) for line in handle) if r]


def num(value):
    """A number from a field, or None."""
    if value is None:
        return None
    try:
        return float(value)
    except ValueError:
        return None


def median(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def env_of(records):
    return {f.get('key'): f.get('value', '') for k, f in records if k == 'env' and 'key' in f}


def kind_of(records, path):
    kind = env_of(records).get('kind')
    if kind:
        return kind
    base = os.path.basename(path)
    return base.split('-', 1)[0].split('.', 1)[0]


# ------------------------------------------------------------------------------------------------
# Boot timeline

BOOT_TIMINGS = ('ZygotePreload', 'PreloadClasses', 'PreloadResources', 'StartPackageManagerService',
                'UpdatePackagesIfNeeded', 'PerformFstrimIfNeeded', 'StartActivityManager',
                'PhaseActivityManagerReady', 'StartSystemUI', 'SystemUserUnlock')
BOOT_EVENTS = {'boot_progress_start': 'zygote_init', 'boot_progress_preload_start': 'preload_start',
               'boot_progress_preload_end': 'preload_end', 'boot_progress_system_run': 'system_run',
               'boot_progress_pms_start': 'pms_start', 'boot_progress_pms_ready': 'pms_ready',
               'boot_progress_ams_ready': 'ams_ready', 'boot_progress_enable_screen': 'enable_screen'}


def delay_ms(text):
    """'2s345ms' or '987ms' (from a Displayed line) -> ms."""
    match = re.fullmatch(r'(?:(\d+)s)?(?:(\d+)ms)?', (text or '').lstrip('+'))
    if not match or not any(match.groups()):
        return None
    return int(match.group(1) or 0) * 1000 + int(match.group(2) or 0)


def boot_file(records):
    """-> (rows for boot.csv, metrics {name: value})."""
    rows, m = [], {}
    props = {}
    for kind, f in records:
        if kind == 'boottime':
            props[f.get('name')] = num(f.get('value'))
    for name, value in sorted(props.items(), key=lambda item: str(item[0])):
        if value is None:
            continue
        if name == 'init' or not name.startswith('init.'):
            rows.append(('boottime', name, round(value / 1e9, 3), ''))
        else:
            rows.append(('boottime', name, '', int(value)))
    marks = {}
    for kind, f in records:
        t = num(f.get('t'))
        if kind == 'mark' and t is not None:
            marks.setdefault(f.get('ev'), t)
            rows.append(('kernel-log', f.get('ev'), t, ''))
        elif kind == 'slowcmd':
            rows.append(('slow-init-command', '%s:%s' % (f.get('action'), f.get('cmd')), t, f.get('ms')))
        elif kind == 'execwait':
            ms = num(f.get('s'))
            rows.append(('init-exec', f.get('cmd'), t, int(ms * 1000) if ms is not None else ''))
            cmd = f.get('cmd', '')
            for step in ('data-prep', 'data-check', 'wifi-mac'):
                if step in cmd and ms is not None:
                    m['boot.%s_s' % step.replace('-', '_')] = ms
        elif kind == 'event':
            rows.append(('event', f.get('tag'), t, f.get('value')))
        elif kind == 'timing':
            rows.append(('timing', '%s:%s' % (f.get('tag'), f.get('name')), t, f.get('ms')))
            if f.get('name') in BOOT_TIMINGS:
                m['boot.timing.%s_ms' % f.get('name')] = num(f.get('ms'))
        elif kind == 'displayed':
            rows.append(('displayed', f.get('component'), t, delay_ms(f.get('delay'))))
        elif kind == 'dmesg':
            m['boot.kernel_log_first_s'] = num(f.get('first_t'))

    def prop_s(name):
        value = props.get(name)
        return value / 1e9 if value is not None else None

    m['boot.kernel_done_s'] = marks.get('kernel_done')
    m['boot.init_start_s'] = prop_s('init') if 'init' in props else marks.get('init_first_stage')
    m['boot.first_stage_ms'] = props.get('init.first_stage')
    m['boot.selinux_ms'] = props.get('init.selinux')
    m['boot.cold_boot_wait_ms'] = props.get('init.cold_boot_wait')
    m['boot.mount_all_early_ms'] = props.get('init.mount_all.early')
    m['boot.mount_all_late_ms'] = props.get('init.mount_all.late')
    m['boot.second_stage_s'] = marks.get('init_second_stage')
    m['boot.late_fs_s'] = marks.get('late_fs')
    m['boot.post_fs_data_s'] = marks.get('post_fs_data')
    m['boot.zygote_start_s'] = prop_s('zygote') if 'zygote' in props else prop_s('zygote_secondary')
    m['boot.surfaceflinger_start_s'] = prop_s('surfaceflinger')
    events = {}
    for kind, f in records:
        if kind == 'event' and f.get('tag') in BOOT_EVENTS:
            events.setdefault(BOOT_EVENTS[f['tag']], num(f.get('value')))
        elif kind == 'event' and f.get('tag') in ('sf_stop_bootanim', 'wm_boot_animation_done'):
            events.setdefault('bootanim_done_t', num(f.get('t')))
    for name in ('zygote_init', 'system_run', 'pms_start', 'pms_ready', 'ams_ready', 'enable_screen'):
        if events.get(name) is not None:
            m['boot.%s_s' % name] = events[name] / 1000
    if events.get('preload_start') is not None and events.get('preload_end') is not None:
        m['boot.preload_s'] = (events['preload_end'] - events['preload_start']) / 1000
    m['boot.bootanim_done_s'] = events.get('bootanim_done_t')
    completed = marks.get('boot_completed')
    if completed is None:
        for service in ('q20-keys', 'q20-anim-off', 'q20-stayon', 'q20-stayon-off'):
            if props.get(service) is not None:
                completed = props[service] / 1e9
                break
    m['boot.completed_s'] = completed
    home = next((f.get('component') for k, f in records if k == 'home'), None)
    for kind, f in records:
        if kind != 'displayed':
            continue
        component = f.get('component', '')
        if (home and component == home) or (not home and 'launcher' in component.lower()):
            m['boot.launcher_shown_s'] = num(f.get('t'))
            break
    return rows, {k: v for k, v in m.items() if v is not None}


# ------------------------------------------------------------------------------------------------
# Launch


def launch_rows(records):
    rows = []
    for kind, f in records:
        if kind == 'launch':
            rows.append((f.get('app'), f.get('mode', ''), f.get('run', ''), f.get('state', ''),
                         f.get('total_ms', ''), f.get('wait_ms', ''), f.get('status', '')))
    return rows


def launch_metrics(rows):
    m, units = {}, {}
    groups = {}
    for app, mode, _run, state, total, _wait, status in rows:
        if status != 'ok' or num(total) is None:
            continue
        groups.setdefault((app, mode), []).append((num(total), state))
    for (app, mode), samples in sorted(groups.items()):
        totals = [t for t, _ in samples]
        base = 'launch.%s.%s' % (app, mode)
        m[base + '_median_ms'] = statistics.median(totals)
        m[base + '_min_ms'] = min(totals)
        m[base + '_max_ms'] = max(totals)
        expected = 'COLD' if mode == 'cold' else None
        if expected:
            m[base + '_not_cold'] = sum(1 for _, s in samples if s != expected)
        else:
            m[base + '_cold'] = sum(1 for _, s in samples if s == 'COLD')
        for key in (base + '_median_ms', base + '_min_ms', base + '_max_ms'):
            units[key] = len(totals)
    return m, units


# ------------------------------------------------------------------------------------------------
# Memory


def mem_file(records):
    rows, kills, m = [], [], {}
    meminfo = {'start': {}, 'end': {}}
    zram = {'start': {}, 'end': {}}
    vmstat = {'start': {}, 'end': {}}
    switch = []
    for kind, f in records:
        phase = f.get('phase')
        if kind == 'meminfo' and phase in meminfo:
            meminfo[phase][f.get('key')] = num(f.get('kb'))
            rows.append((phase, 'meminfo', f.get('key'), f.get('kb')))
        elif kind == 'zram' and phase in zram:
            zram[phase][f.get('key')] = f.get('value')
            rows.append((phase, 'zram', f.get('key'), f.get('value')))
        elif kind == 'vmstat' and phase in vmstat:
            vmstat[phase][f.get('key')] = num(f.get('value'))
            rows.append((phase, 'vmstat', f.get('key'), f.get('value')))
        elif kind == 'swap':
            rows.append((phase, 'swap', f.get('dev'), '%s/%s' % (f.get('used_kb'), f.get('size_kb'))))
        elif kind == 'lmk':
            rows.append((phase, 'lmk', 'minfree', f.get('minfree')))
            rows.append((phase, 'lmk', 'adj', f.get('adj')))
        elif kind == 'proccount':
            rows.append((phase, 'processes', f.get('category'), f.get('n')))
            if phase == 'end' and f.get('category') == 'cached':
                m['mem.cached_processes_end'] = num(f.get('n'))
        elif kind == 'dmem':
            fields = f.get('line', '').split(',')
            rows.append((phase, 'dumpsys', fields[0], ','.join(fields[1:])))
            if phase == 'end' and fields[0] == 'lostram' and len(fields) > 1:
                m['mem.dumpsys_lost_kb'] = num(fields[1])
        elif kind == 'memround':
            rows.append(('round%s' % f.get('round'), 'round', 'MemFree', f.get('MemFree')))
            rows.append(('round%s' % f.get('round'), 'round', 'Cached', f.get('Cached')))
            rows.append(('round%s' % f.get('round'), 'round', 'SwapFree', f.get('SwapFree')))
        elif kind == 'switch' and f.get('status') == 'ok':
            switch.append((int(num(f.get('round')) or 0), f.get('app'), f.get('state'), num(f.get('total_ms'))))
        elif kind == 'kill':
            kills.append((f.get('t'), f.get('src'), f.get('name'), f.get('adj'), f.get('kb', ''), f.get('reason', '')))
    end, start = meminfo['end'], meminfo['start']
    m['mem.total_kb'] = end.get('MemTotal')
    m['mem.free_start_kb'] = start.get('MemFree')
    m['mem.free_end_kb'] = end.get('MemFree')
    m['mem.cached_end_kb'] = end.get('Cached')
    m['mem.anon_end_kb'] = end.get('AnonPages')
    if end.get('SwapTotal') is not None and end.get('SwapFree') is not None:
        m['mem.swap_used_end_kb'] = end['SwapTotal'] - end['SwapFree']
    orig, compr = num(zram['end'].get('orig_data_size')), num(zram['end'].get('compr_data_size'))
    if orig is not None:
        m['zram.orig_end_kb'] = orig / 1024
    if compr is not None:
        m['zram.compr_end_kb'] = compr / 1024
    if orig and compr:
        m['zram.ratio_end'] = round(orig / compr, 2)
    used = num(zram['end'].get('mem_used_total'))
    if used is not None:
        m['zram.mem_used_end_kb'] = used / 1024

    def delta(prefix):
        total = None
        for key, value in vmstat['end'].items():
            if key == prefix or (prefix.endswith('_') and key.startswith(prefix)):
                before = vmstat['start'].get(key)
                if value is not None and before is not None:
                    total = (total or 0) + value - before
        return total

    for name in ('pswpin', 'pswpout', 'pgmajfault', 'allocstall', 'pgscan_kswapd_', 'pgscan_direct_',
                 'pgsteal_kswapd_', 'pgsteal_direct_'):
        value = delta(name)
        if value is not None:
            m['vm.%s_delta' % name.rstrip('_')] = value
    for src in ('kernel', 'lmkd', 'am'):
        m['kills.%s' % src] = sum(1 for k in kills if k[1] == src)
    if switch:
        m['switch.launches'] = len(switch)
        m['switch.reloads'] = sum(1 for r, _a, s, _t in switch if r >= 2 and s == 'COLD')
        m['switch.round1_median_ms'] = median([t for r, _a, _s, t in switch if r == 1])
        m['switch.later_median_ms'] = median([t for r, _a, _s, t in switch if r >= 2])
    return rows, kills, {k: v for k, v in m.items() if v is not None}


# ------------------------------------------------------------------------------------------------
# CPU (also used by the battery file, which records the same snapshots)

STAT_FIELDS = ('user', 'nice', 'system', 'idle', 'iowait', 'irq', 'softirq')


def temp_c(value):
    """Thermal zone value -> degrees C: millidegrees and decidegrees are recognised by size."""
    if value is None:
        return None
    if abs(value) >= 1000:
        return value / 1000
    if abs(value) >= 150:
        return value / 10
    return value


def cpu_file(records, prefix='cpu'):
    """-> (cpu rows, freq rows, idle rows, proc rows, metrics)."""
    stat = {'start': {}, 'end': {}}
    freq = {'start': {}, 'end': {}}
    idle = {'start': {}, 'end': {}}
    times = {}
    thermal = {}
    m = {}
    procs = []
    for kind, f in records:
        phase = f.get('phase')
        if kind == 'cpustat' and phase in stat:
            stat[phase][f.get('cpu')] = [num(f.get(k)) or 0 for k in STAT_FIELDS]
            times[phase] = num(f.get('t'))
        elif kind == 'freq' and phase in freq:
            freq[phase][(f.get('cpu'), f.get('khz'))] = num(f.get('ticks')) or 0
        elif kind == 'cpuidle' and phase in idle:
            idle[phase][(f.get('cpu'), f.get('state'))] = num(f.get('time_us')) or 0
        elif kind == 'thermal' and phase == 'end':
            thermal[f.get('zone')] = temp_c(num(f.get('temp')))
        elif kind == 'proc':
            procs.append((f.get('name'), num(f.get('ticks'))))
        elif kind == 'load' and phase == 'end':
            m['%s.load1_end' % prefix] = num(f.get('avg1'))
        elif kind == 'cpu' and phase == 'end':
            m['%s.cpu%s_online' % (prefix, f.get('cpu'))] = num(f.get('online'))
        elif kind == 'q20clk':
            hz = num(f.get('hz'))
            if hz:
                m['%s.%s_measured_mhz' % (prefix, f.get('core'))] = round(hz / 1e6, 1)
        elif kind == 'q20volt':
            uv = num(f.get('now_uv'))
            if uv:
                m['%s.%s_mv' % (prefix, f.get('core'))] = uv / 1000
    cpu_rows, freq_rows, idle_rows = [], [], []
    for cpu, end in sorted(stat['end'].items()):
        begin = stat['start'].get(cpu)
        if not begin:
            continue
        d = [e - b for e, b in zip(end, begin)]
        total = sum(d)
        if total <= 0:
            continue
        busy = total - d[3] - d[4]
        cpu_rows.append((cpu, round(100 * busy / total, 1), round(100 * d[3] / total, 1),
                         round(100 * d[4] / total, 1)))
        m['%s.%s_busy_pct' % (prefix, 'all' if cpu == 'cpu' else cpu)] = round(100 * busy / total, 1)
    window = None
    if times.get('start') is not None and times.get('end') is not None:
        window = times['end'] - times['start']
        m['%s.window_s' % prefix] = round(window, 1)
    per_cpu = {}
    for (cpu, khz), ticks in freq['end'].items():
        d = ticks - freq['start'].get((cpu, khz), 0)
        per_cpu.setdefault(cpu, []).append((num(khz) or 0, d))
    for cpu, items in sorted(per_cpu.items()):
        total = sum(d for _, d in items)
        if total <= 0:
            continue
        for khz, d in sorted(items):
            freq_rows.append((cpu, int(khz), round(100 * d / total, 1)))
        m['%s.cpu%s_mean_mhz' % (prefix, cpu)] = round(sum(k * d for k, d in items) / total / 1000)
    for (cpu, state), t in sorted(idle['end'].items()):
        d = t - idle['start'].get((cpu, state), 0)
        pct = round(100 * d / (window * 1e6), 1) if window else ''
        idle_rows.append((cpu, state, int(d), pct))
    if thermal:
        soc = [v for z, v in thermal.items() if v is not None and z and 'tsens' in z]
        if soc:
            m['%s.soc_temp_max_end_c' % prefix] = max(soc)
        for zone, value in thermal.items():
            if zone and 'batt' in zone and value is not None:
                m['%s.battery_temp_end_c' % prefix] = value
    total_ticks = sum(t for _, t in procs if t) or 0
    proc_rows = [(name, int(t), round(100 * t / total_ticks, 1) if total_ticks else '') for name, t in procs if t]
    return cpu_rows, freq_rows, idle_rows, proc_rows, {k: v for k, v in m.items() if v is not None}


# ------------------------------------------------------------------------------------------------
# Battery


def battery_file(records):
    """-> (rows, metrics). Current is positive into the cell, so drain = -current."""
    rows, m = [], {}
    samples = []
    states = [f.get('state') for k, f in records if k == 'batt_state']
    for kind, f in records:
        if kind != 'batt':
            continue
        sample = {k: num(f.get(k)) for k in ('t', 'cap', 'uv', 'ua', 'ua_avg', 'uah', 'full_uah', 'temp')}
        sample['status'] = f.get('status', '')
        sample['usb'] = f.get('usb', '')
        samples.append(sample)
        rows.append((sample['t'], sample['cap'],
                     sample['uv'] / 1000 if sample['uv'] is not None else '',
                     sample['ua'] / 1000 if sample['ua'] is not None else '',
                     sample['ua_avg'] / 1000 if sample['ua_avg'] is not None else '',
                     sample['uah'] / 1000 if sample['uah'] is not None else '',
                     sample['status'], sample['usb'],
                     temp_c(sample['temp']) if sample['temp'] is not None else ''))
    # Only a sampler run (state running) gives drain figures; a single "now" sample does not.
    if not samples or 'running' not in states:
        return rows, m
    m['battery.samples'] = len(samples)
    m['battery.usb_online_samples'] = sum(1 for s in samples if s['usb'] == '1')
    if 'usb_still_online' in states:
        m['battery.usb_never_unplugged'] = 1
    first, last = samples[0], samples[-1]
    if first['t'] is not None and last['t'] is not None and last['t'] > first['t']:
        hours = (last['t'] - first['t']) / 3600
        m['battery.duration_s'] = round(last['t'] - first['t'])
        if first['uah'] is not None and last['uah'] is not None:
            used = (first['uah'] - last['uah']) / 1000
            m['battery.charge_used_mah'] = round(used, 1)
            m['battery.drain_from_charge_ma'] = round(used / hours, 1)
        if first['cap'] is not None and last['cap'] is not None:
            m['battery.capacity_drop_pct'] = first['cap'] - last['cap']
            m['battery.pct_per_hour'] = round((first['cap'] - last['cap']) / hours, 2)
    avg = [s['ua_avg'] for s in samples if s['ua_avg'] is not None]
    now = [s['ua'] for s in samples if s['ua'] is not None]
    if avg:
        m['battery.drain_avg_ma'] = round(-statistics.mean(avg) / 1000, 1)
    if now:
        m['battery.drain_now_ma'] = round(-statistics.mean(now) / 1000, 1)
    drain = m.get('battery.drain_avg_ma') or m.get('battery.drain_now_ma')
    full = last.get('full_uah')
    if drain and drain > 0 and full:
        m['battery.projected_hours'] = round(full / 1000 / drain, 1)
    temps = [temp_c(s['temp']) for s in samples if s['temp'] is not None]
    if temps:
        m['battery.temp_max_c'] = max(temps)
    return rows, m


# ------------------------------------------------------------------------------------------------
# Screen response


FLIP_BUCKETS = ('<13', '13-15.5', '15.5-18', '18-21', '21-29', '29-37', '37-54', '54-104', '>=104')


def ui_file(records):
    rows, m = [], {}
    for kind, f in records:
        if kind == 'fliphist':
            for i, label in enumerate(FLIP_BUCKETS):
                value = f.get('g%d' % i)
                rows.append(('flip_gap_ms', label, value))
        elif kind == 'flipsum':
            moving, late, max_us = num(f.get('moving')), num(f.get('late')), num(f.get('max_us'))
            if moving is not None:
                m['ui.frames'] = moving
            if late is not None:
                m['ui.late_frames'] = late
                if moving:
                    m['ui.late_pct'] = round(100 * late / moving, 1)
            if max_us is not None:
                m['ui.max_gap_ms'] = round(max_us / 1000, 1)
        elif kind == 'gfx':
            key = f.get('key', '')
            value = f.get('value', '')
            rows.append(('gfxinfo', key, value))
            short = {'Total_frames_rendered': 'gfx_frames', 'Janky_frames': 'gfx_janky',
                     '50th_percentile': 'gfx_p50_ms', '90th_percentile': 'gfx_p90_ms',
                     '95th_percentile': 'gfx_p95_ms', '99th_percentile': 'gfx_p99_ms'}.get(key)
            if short:
                m['ui.' + short] = num(value.rstrip('ms'))
    return rows, {k: v for k, v in m.items() if v is not None}


# ------------------------------------------------------------------------------------------------
# summarize


def write_csv(path, header, rows):
    with open(path, 'w', newline='', encoding='utf-8') as handle:
        writer = csv.writer(handle)
        writer.writerow(header)
        writer.writerows(rows)


def fmt(value):
    if isinstance(value, float):
        return ('%.3f' % value).rstrip('0').rstrip('.')
    return str(value)


def summarize(folder, quiet=False):
    files = sorted(glob.glob(os.path.join(folder, '*.txt')))
    if not files:
        raise SystemExit('perf.py: no result files (*.txt) in %s' % folder)
    per_kind = {}
    env_rows = {}
    for path in files:
        records = read_records(path)
        kind = kind_of(records, path)
        per_kind.setdefault(kind, []).append((os.path.basename(path), records))
        for key, value in env_of(records).items():
            env_rows.setdefault(key, set()).add(value)
    metrics = {}   # name -> list of per-file values
    counts = {}    # name -> n when not the number of files

    def add(values):
        for name, value in values.items():
            metrics.setdefault(name, []).append(value)

    boot_rows, launch_all, mem_rows, kill_rows = [], [], [], []
    cpu_rows, freq_rows, idle_rows, proc_rows, batt_rows, ui_rows = [], [], [], [], [], []
    for kind, items in sorted(per_kind.items()):
        for name, records in items:
            if kind == 'boot':
                rows, values = boot_file(records)
                boot_rows += [(name,) + r for r in rows]
                add(values)
            elif kind == 'launch':
                rows = launch_rows(records)
                launch_all += [(name,) + r for r in rows]
                _, _, _, _, values = cpu_file(records, 'launch_cpu')
                add({k: v for k, v in values.items() if k.endswith('busy_pct') or 'temp' in k})
            elif kind == 'memory':
                rows, kills, values = mem_file(records)
                mem_rows += [(name,) + r for r in rows]
                kill_rows += [(name,) + k for k in kills]
                add(values)
            elif kind == 'cpu':
                c, fr, idl, pr, values = cpu_file(records)
                cpu_rows += [(name,) + r for r in c]
                freq_rows += [(name,) + r for r in fr]
                idle_rows += [(name,) + r for r in idl]
                proc_rows += [(name,) + r for r in pr]
                add(values)
            elif kind == 'battery':
                rows, values = battery_file(records)
                batt_rows += [(name,) + r for r in rows]
                if 'battery.samples' in values:
                    c, fr, idl, pr, cvalues = cpu_file(records, 'battery_cpu')
                    proc_rows += [(name,) + r for r in pr]
                    values.update(cvalues)
                add(values)
            elif kind == 'ui':
                rows, values = ui_file(records)
                ui_rows += [(name,) + r for r in rows]
                add(values)
    if launch_all:
        values, ns = launch_metrics([r[1:] for r in launch_all])
        for key, value in values.items():
            metrics[key] = [value]
            counts[key] = ns.get(key, 1)
    out = []
    for name in sorted(metrics):
        values = metrics[name]
        out.append((name, median(values), counts.get(name, len(values))))
    write_csv(os.path.join(folder, 'metrics.csv'), ('metric', 'value', 'n'),
              [(n, fmt(v), c) for n, v, c in out if v is not None])
    write_csv(os.path.join(folder, 'env.csv'), ('key', 'value'),
              [(k, '|'.join(sorted(v))) for k, v in sorted(env_rows.items())])
    tables = (
        ('boot.csv', ('file', 'source', 'event', 't_s', 'ms'), boot_rows),
        ('launch.csv', ('file', 'app', 'mode', 'run', 'state', 'total_ms', 'wait_ms', 'status'), launch_all),
        ('memory.csv', ('file', 'phase', 'table', 'key', 'value'), mem_rows),
        ('kills.csv', ('file', 't_s', 'source', 'name', 'adj', 'kb', 'reason'), kill_rows),
        ('cpu.csv', ('file', 'cpu', 'busy_pct', 'idle_pct', 'iowait_pct'), cpu_rows),
        ('cpufreq.csv', ('file', 'cpu', 'khz', 'pct'), freq_rows),
        ('cpuidle.csv', ('file', 'cpu', 'state', 'us', 'pct'), idle_rows),
        ('processes.csv', ('file', 'name', 'ticks', 'pct'), proc_rows),
        ('battery.csv', ('file', 't_s', 'capacity_pct', 'voltage_mv', 'current_ma', 'current_avg_ma',
                         'charge_mah', 'status', 'usb_online', 'temp_c'), batt_rows),
        ('ui.csv', ('file', 'table', 'key', 'value'), ui_rows),
    )
    for filename, header, rows in tables:
        path = os.path.join(folder, filename)
        if rows:
            write_csv(path, header, rows)
        elif os.path.exists(path):
            os.remove(path)
    if not quiet:
        for name, value, n in out:
            if value is not None:
                print('%-46s %12s  n=%d' % (name, fmt(value), n))
    return {n: v for n, v, _ in out if v is not None}


# ------------------------------------------------------------------------------------------------
# Boot chooser log

LOG_LINE = re.compile(r'^(\d{4})-(\d\d)-(\d\d) (\d\d):(\d\d):(\d\d) (.*)$')
MONTHS = ('jan', 'feb', 'mar', 'apr', 'may', 'jun', 'jul', 'aug', 'sep', 'oct', 'nov', 'dec')
SELFTEST_STEPS = re.compile(r'^(mmucycle\d|dry-mmucycle\.\w+)$')


def qnx_boot_time(text):
    """The boot= value of a flow's first line (BB10's BootTime, words joined by '_') -> datetime."""
    words = [w for w in re.split(r'[_ ]+', text or '') if w]
    month = day = clock = year = None
    for word in words:
        low = word.lower()[:3]
        if month is None and low in MONTHS and not word.isdigit():
            month = MONTHS.index(low) + 1
        elif re.fullmatch(r'\d\d?:\d\d:\d\d', word):
            clock = [int(x) for x in word.split(':')]
        elif re.fullmatch(r'\d{4}', word):
            year = int(word)
        elif re.fullmatch(r'\d\d?', word) and month is not None and day is None:
            day = int(word)
    if None in (month, day, clock, year):
        return None
    try:
        return datetime.datetime(year, month, day, *clock)
    except ValueError:
        return None


def abort_category(reason):
    low = reason.lower()
    for key, words in (('cancelled', ('cancel',)), ('self-test', ('self-test', 'cpu1')),
                       ('trustzone', ('trustzone', 'tz ')), ('screen', ('screen',)),
                       ('card', ('card', 'sd ')), ('loader', ('loader',)),
                       ('memory-reservation', ('reservation',)), ('lock', ('lock',)),
                       ('battery', ('battery',))):
        if any(w in low for w in words):
            return key
    return 'other'


class Flow:
    def __init__(self, origin, start, boot_text):
        self.origin = origin
        self.start = start
        self.boot = qnx_boot_time(boot_text)
        self.steps = []          # (name, start datetime, seconds, detail)
        self.outcome = 'bbos'
        self.end = None
        self.request = None
        self.open = {}
        self.pending = None      # (name, start, detail): ends at the next line
        self.marks = {}

    def mark(self, name, when):
        self.marks.setdefault(name, when)

    def step(self, name, begin, end, detail=''):
        self.steps.append((name, begin, (end - begin).total_seconds(), detail))


def chooser_parse(lines):
    flows, flow = [], None
    request = None
    for raw in lines:
        match = LOG_LINE.match(raw.rstrip('\n'))
        if not match:
            continue
        when = datetime.datetime(*[int(x) for x in match.groups()[:6]])
        text = match.group(7)
        if flow and flow.pending:
            name, begin, detail = flow.pending
            flow.step(name, begin, when, detail)
            flow.pending = None
        if text.startswith('serve: Start Android confirmed'):
            request = when
            continue
        start = re.match(r'==== boot-chooser (boot begin|go\((\w*)\))', text)
        if start:
            origin = 'boot' if start.group(1) == 'boot begin' else 'go-' + (start.group(2) or 'ssh')
            boot = re.search(r' boot=(\S+)', text)
            flow = Flow(origin, when, boot.group(1) if boot else '')
            if origin == 'go-app' and request and 0 <= (when - request).total_seconds() < 600:
                flow.request = request
            request = None
            flows.append(flow)
            continue
        if not flow:
            continue
        flow.end = when
        m = re.match(r'settle (\d+) s', text)
        if m:
            flow.pending = ('settle', when, m.group(1) + ' s set')
            continue
        m = re.match(r'locked \(', text)
        if m:
            flow.mark('lock_wait', when)
            continue
        if text.startswith('waited ') and 'for the unlock' in text and 'lock_wait' in flow.marks:
            flow.step('unlock-wait', flow.marks['lock_wait'], when)
            continue
        if text.startswith('chooser: auto='):
            flow.mark('chooser', when)
            continue
        m = re.match(r'choice: (\w+) \(how=(\S+)', text)
        if m:
            if 'chooser' in flow.marks:
                flow.step('chooser', flow.marks['chooser'], when, '%s/%s' % (m.group(1), m.group(2)))
            flow.mark('choice', when)
            continue
        if text.startswith('Android path begin'):
            flow.mark('path', when)
            flow.outcome = 'started'
            continue
        m = re.match(r'step (\S+) begin try=(\d+)', text)
        if m:
            flow.open[m.group(1)] = (when, m.group(2))
            continue
        m = re.match(r'step (\S+) end rc=(\d+)', text)
        if m and m.group(1) in flow.open:
            begin, tries = flow.open.pop(m.group(1))
            name = m.group(1)
            kind = 'self-test' if SELFTEST_STEPS.match(name) else 'loader-' + name
            flow.step(kind, begin, when, '%s rc=%s try=%s' % (name, m.group(2), tries))
            continue
        if text.startswith('self-tests:') and 'skipping' in text:
            flow.mark('selftests_skipped', when)
            continue
        if text.startswith('reserve '):
            flow.mark('reserve_first', when)
            flow.marks['reserve_last'] = when
            continue
        # "waiting N s + 2 s for ..." (older choosers) or "waiting N s for ..., then exporting at once".
        m = re.match(r'waiting (\d+) s (?:\+ 2 s )?for the next stock watchdog pet', text)
        if m:
            flow.marks['pet_wait'] = (when, m.group(1))
            continue
        # A pet wait ends with the first export at the pet, the next TrustZone status read (older
        # choosers, or after the tries at the pet), or an abort or a cancel.
        if 'pet_wait' in flow.marks and text.startswith(('export rc=', 'bide status', 'ANDROID-ABORT')):
            begin, announced = flow.marks.pop('pet_wait')
            flow.step('watchdog-pet-wait', begin, when, 'announced %s s' % announced)
        if text.startswith('export rc='):
            flow.step('export', when, when, text.split()[1])
            continue
        if text.startswith('launch deferred:'):
            flow.step('deferred', when, when)
            continue
        if re.match(r'wake 1:', text):
            flow.marks['wake'] = when
            continue
        if text.startswith('LAUNCH handoff-loader'):
            flow.mark('launch', when)
            if 'wake' in flow.marks:
                flow.step('prelaunch', flow.marks['wake'], when)
            flow.outcome = 'launch'
            continue
        if text.startswith('armed=0: rehearsal finished'):
            flow.mark('launch', when)
            if 'wake' in flow.marks:
                flow.step('prelaunch', flow.marks['wake'], when)
            flow.outcome = 'rehearsal'
            continue
        if text.startswith('handoff returned rc='):
            flow.outcome = 'loader-returned'
            flow.marks.pop('launch', None)
            continue
        m = re.match(r'ANDROID-ABORT: (.*)', text)
        if m:
            flow.outcome = 'abort-' + abort_category(m.group(1))
            continue
    return flows


def chooser_report(flows):
    """-> (step rows, metrics of the flows that reached the launch (or the rehearsal's end))."""
    rows = []
    reached = []
    for index, flow in enumerate(flows, 1):
        for name, begin, seconds, detail in flow.steps:
            rows.append((index, flow.origin, name, int((begin - flow.start).total_seconds()),
                         int(seconds), detail))
        rows.append((index, flow.origin, 'outcome', '', '', flow.outcome))
        if flow.outcome in ('launch', 'rehearsal') and 'launch' in flow.marks:
            reached.append(flow)
    per = {}

    def put(name, value):
        if value is not None:
            per.setdefault(name, []).append(value)

    for flow in reached:
        launch = flow.marks['launch']

        def total(kind):
            values = [s for n, _b, s, _d in flow.steps if n == kind]
            return sum(values) if values else None

        put('chooser.flow_to_launch_s', (launch - flow.start).total_seconds())
        if 'path' in flow.marks:
            put('chooser.path_to_launch_s', (launch - flow.marks['path']).total_seconds())
        if flow.request:
            put('chooser.request_to_launch_s', (launch - flow.request).total_seconds())
        put('chooser.settle_s', total('settle'))
        put('chooser.unlock_wait_s', total('unlock-wait'))
        put('chooser.chooser_s', total('chooser'))
        put('chooser.self_tests_s', total('self-test') if 'selftests_skipped' not in flow.marks else 0)
        put('chooser.loader_info_s', total('loader-info'))
        put('chooser.loader_check_s', total('loader-check'))
        put('chooser.dry_run_s', total('loader-dry'))
        put('chooser.dry_runs', len([1 for n, *_ in flow.steps if n == 'loader-dry']))
        put('chooser.watchdog_pet_wait_s', total('watchdog-pet-wait') or 0)
        put('chooser.watchdog_pets_waited', len([1 for n, *_ in flow.steps if n == 'watchdog-pet-wait']))
        put('chooser.deferred', len([1 for n, *_ in flow.steps if n == 'deferred']))
        put('chooser.prelaunch_s', total('prelaunch'))
        if 'reserve_first' in flow.marks and 'path' in flow.marks:
            put('chooser.reserve_s', (flow.marks['reserve_last'] - flow.marks['reserve_first']).total_seconds())
        if flow.boot:
            gap = (launch - flow.boot).total_seconds()
            # BootTime and the log may be in different time zones; only a plausible gap is used.
            if 0 < gap < 6 * 3600:
                put('chooser.bb10_boot_to_launch_s', gap)
                put('chooser.bb10_boot_to_flow_s', (flow.start - flow.boot).total_seconds())
    metrics = {name: (median(values), len(values)) for name, values in per.items()}
    metrics['chooser.flows'] = (len(flows), 1)
    metrics['chooser.flows_reaching_launch'] = (len(reached), 1)
    metrics['chooser.rehearsals'] = (len([f for f in reached if f.outcome == 'rehearsal']), 1)
    return rows, metrics


def chooser(path, out):
    with open(path, encoding='utf-8', errors='replace') as handle:
        flows = chooser_parse(handle)
    rows, metrics = chooser_report(flows)
    if out:
        os.makedirs(out, exist_ok=True)
        write_csv(os.path.join(out, 'chooser-steps.csv'),
                  ('flow', 'origin', 'step', 'start_s', 'seconds', 'detail'), rows)
        write_csv(os.path.join(out, 'chooser-metrics.csv'), ('metric', 'value', 'n'),
                  [(k, fmt(v), n) for k, (v, n) in sorted(metrics.items()) if v is not None])
    for row in rows:
        print('flow %s %-8s %-18s %6s %6s  %s' % row)
    for name, (value, n) in sorted(metrics.items()):
        if value is not None:
            print('%-40s %10s  n=%d' % (name, fmt(value), n))
    return rows, metrics


# ------------------------------------------------------------------------------------------------
# compare


def read_metrics(folder):
    values = {}
    for path in sorted(glob.glob(os.path.join(folder, '*metrics.csv'))):
        with open(path, newline='', encoding='utf-8') as handle:
            for row in csv.DictReader(handle):
                values[row['metric']] = (num(row['value']), row.get('n', ''))
    return values


def read_env(folder):
    path = os.path.join(folder, 'env.csv')
    if not os.path.exists(path):
        return {}
    with open(path, newline='', encoding='utf-8') as handle:
        return {row['key']: row['value'] for row in csv.DictReader(handle)}


def compare(a, b, csv_path=None):
    ma, mb = read_metrics(a), read_metrics(b)
    rows = []
    for name in sorted(set(ma) | set(mb)):
        va, na = ma.get(name, (None, ''))
        vb, nb = mb.get(name, (None, ''))
        delta = vb - va if va is not None and vb is not None else None
        pct = 100 * delta / va if delta is not None and va else None
        rows.append((name, va, na, vb, nb, delta, pct))
    print('%-46s %12s %12s %12s %8s' % ('metric', os.path.basename(a.rstrip('/')),
                                         os.path.basename(b.rstrip('/')), 'delta', '%'))
    for name, va, _na, vb, _nb, delta, pct in rows:
        print('%-46s %12s %12s %12s %8s' % (name, '-' if va is None else fmt(va), '-' if vb is None else fmt(vb),
                                             '' if delta is None else fmt(round(delta, 3)),
                                             '' if pct is None else '%+.1f' % pct))
    ea, eb = read_env(a), read_env(b)
    differ = [(k, ea.get(k, '-'), eb.get(k, '-')) for k in sorted(set(ea) | set(eb))
              if ea.get(k) != eb.get(k) and k not in ('uptime_s', 'kind')]
    if differ:
        print('\nsettings that differ:')
        for key, va, vb in differ:
            print('  %-40s %s -> %s' % (key, va, vb))
    if csv_path:
        write_csv(csv_path, ('metric', 'a', 'n_a', 'b', 'n_b', 'delta', 'delta_pct'),
                  [(n, '' if va is None else fmt(va), na, '' if vb is None else fmt(vb), nb,
                    '' if d is None else fmt(round(d, 3)), '' if p is None else '%.1f' % p)
                   for n, va, na, vb, nb, d, p in rows])
    return rows, differ


def main(argv):
    if len(argv) >= 2 and argv[0] == 'summarize':
        summarize(argv[1])
    elif len(argv) >= 2 and argv[0] == 'chooser':
        out = argv[argv.index('--out') + 1] if '--out' in argv else None
        chooser(argv[1], out)
    elif len(argv) >= 3 and argv[0] == 'compare':
        out = argv[argv.index('--csv') + 1] if '--csv' in argv else None
        compare(argv[1], argv[2], out)
    else:
        sys.stderr.write(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
