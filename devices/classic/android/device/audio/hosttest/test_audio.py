#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of the audio configuration of the CAF audio HAL (Q20_AUDIO_HAL=caf). Run by run.sh.

Checks the files of ../ against the mixer controls of the kernel's sound card q20-classic-snd, kept in
q20-classic-snd-controls.txt (made from `audio-tone ctl list` on a phone, see --controls-from below):

  mixer_paths.xml   every control name exists on the card; every enumerated value is one of the
                    control's items; every integer is inside the control's range and a boolean is 0 or
                    1; every value is given for every channel of the control (no id= attribute);
                    the top-level values switch everything off (first item, 0, lowest gain; EAR PA
                    Gain at POS_2_DB, the lower of its two) and cover every control a path uses; a
                    gain may be raised only in a path and only up to its cap (RX5 Digital Volume 84
                    = 0 dB, LINEOUT2/4 Volume 8, the value BB10 leaves; RX1 Digital Volume 84;
                    DEC3/DEC4 Volume 104 = +20 dB, ADC3/ADC4 Volume 2, BB10's handset value); EAR PA
                    Gain is never POS_6_DB; only the paths "speaker", "deep-buffer-playback",
                    "handset-mic", "audio-record", "handset" (earpiece) and "voice-call" exist, with
                    the settings that played and recorded on the phone (the earpiece's and the
                    voice call's are not tested on a phone yet); the two capture paths name
                    transmit-side controls only and the playback paths none; "voice-call" names the
                    two voice mixer controls of the audio DSP and nothing else, and no other path
                    names them; nothing feeds a microphone to an output (no receive mixer into a
                    transmit port, no IIR or ANC, no digital microphone); no Bluetooth, FM or other
                    DSP port control appears.
  audio_platform_info.xml
                    only the primary output's use case may open a PCM device for playback and only the
                    primary input's use case (audio-record) for capture, both device 0, and the voice
                    call both directions of device 3 (CS-Voice); an alias names a codec output device
                    and a playback device path, or a mono codec input device and a capture device
                    path.
  primary_audio_policy_configuration.xml
                    the primary module offers the speaker and the built-in microphone only: one
                    48 kHz stereo 16-bit output and one 48 kHz mono 16-bit input, no flags on the
                    input.
  primary_audio_policy_configuration_voice.xml
                    the same module plus the earpiece (attached device, device port, connection from
                    the primary output) and nothing else; for images with the voice gate.
  device.mk, BoardConfig.mk, audio/voice.prop, android/patches
                    the dev flavour builds the CAF HAL and installs the three files, standard builds
                    the stub; the build switch that leaves voice out is not set, no feature switch
                    or low-latency primary output is; the run-time voice property is set by
                    voice.prop for the dev flavour only, and device.mk installs the policy with the
                    earpiece under exactly the same condition (the plain one otherwise); both patches
                    that provide the switches are in the series, in order.

Every check is also run against altered copies, which it must refuse.

  python3 -I test_audio.py --controls-from <audio-tone ctl list output>
prints the control list in the format of q20-classic-snd-controls.txt (header lines not included).

No phone, no Android source tree, no network.
"""
import os
import re
import sys
import unittest
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
AUDIO = os.path.dirname(HERE)
DEVICE = os.path.dirname(AUDIO)
ROOT = os.path.abspath(os.path.join(DEVICE, '..', '..', '..', '..'))
CONTROLS = os.path.join(HERE, 'q20-classic-snd-controls.txt')
MIXER_PATHS = os.path.join(AUDIO, 'mixer_paths.xml')
PLATFORM_INFO = os.path.join(AUDIO, 'audio_platform_info.xml')
POLICY = os.path.join(AUDIO, 'primary_audio_policy_configuration.xml')
VOICE_POLICY = os.path.join(AUDIO, 'primary_audio_policy_configuration_voice.xml')
# The condition of the voice gate, the same in BoardConfig.mk (audio/voice.prop) and device.mk (the policy with the
# earpiece).
VOICE_GATE = 'ifeq ($(or $(BB2DROID_FLAVOUR),dev),dev)'
PATCH = 'hardware_qcom-caf_msm8960_audio-q20-voice-call-switch.patch'
PROPERTY_PATCH = 'hardware_qcom-caf_msm8960_audio-q20-voice-call-property.patch'
VOLUME_PATCH = 'hardware_qcom-caf_msm8960_audio-q20-voice-call-codec-volume.patch'
MICROPHONE_PATCH = 'hardware_qcom-caf_msm8960_audio-q20-same-microphone-path.patch'
VOICE_PROP = os.path.join(AUDIO, 'voice.prop')

# The highest value a path may set; every other gain stays at its lowest. Microphone gains: decimator
# (digital) at most +20 dB, ADC (analog) at most BB10's handset value, for now. DEC4/ADC3 are the second
# microphone's, which has no path yet.
GAIN_CAPS = {'RX5 Digital Volume': 84, 'LINEOUT2 Volume': 8, 'LINEOUT4 Volume': 8, 'RX1 Digital Volume': 84,
             'DEC3 Volume': 104, 'DEC4 Volume': 104, 'ADC3 Volume': 2, 'ADC4 Volume': 2}
# The earpiece amplifier's gain is an enumeration whose first item is the higher one: it stays at the lower.
EAR_PA, EAR_PA_VALUE = 'EAR PA Gain', 'POS_2_DB'
GAIN = re.compile(r'(Volume|Gain)$')
# The paths, and the settings that played tones and recorded on the phone (gains are checked against the
# caps; the gains a path must set are in PATH_GAINS).
PATHS = {
    'deep-buffer-playback': {'SLIMBUS_0_RX Audio Mixer MultiMedia1': '1'},
    'speaker': {'RX5 MIX1 INP1': 'RX1', 'RX6 DSM MUX': 'DSM_INV'},
    'audio-record': {'MultiMedia1 Mixer SLIM_0_TX': '1'},
    'handset-mic': {'SLIM_0_TX Channels': 'One', 'DEC3 MUX': 'ADC4', 'SLIM TX7 MUX': 'DEC3'},
    # The earpiece and the voice call (kernel patches 0125-0128), used in calls on the phone.
    'handset': {'RX1 MIX1 INP1': 'RX1', 'DAC1 Switch': '1', EAR_PA: EAR_PA_VALUE},
    'voice-call': {'SLIM_0_RX_Voice Mixer CSVoice': '1', 'Voice_Tx Mixer SLIM_0_TX_Voice': '1'},
}
PATH_GAINS = {
    'speaker': ('RX5 Digital Volume', 'LINEOUT2 Volume', 'LINEOUT4 Volume'),
    'handset-mic': ('ADC4 Volume', 'DEC3 Volume'),
    'handset': ('RX1 Digital Volume',),
}
# Capture paths name transmit-side controls only; playback paths name none of them.
CAPTURE_PATHS = ('audio-record', 'handset-mic')
# The voice call's use case connects both directions; it names the voice mixer controls only.
VOICE_PATH = 'voice-call'
VOICE_CONTROLS = ('SLIM_0_RX_Voice Mixer CSVoice', 'Voice_Tx Mixer SLIM_0_TX_Voice')
# The device paths an alias may name.
OUTPUT_DEVICE_PATHS = ('speaker', 'handset')
INPUT_DEVICE_PATHS = ('handset-mic',)
TX_SIDE = re.compile(r'^(SLIM TX\d+ MUX|DEC\d+ (MUX|Volume)|ADC\d Volume|SLIM_0_TX Channels|MultiMedia1 Mixer SLIM_0_TX)$')
# Settings that would feed a microphone to an output, or use inputs this board does not have.
LOOPBACK_NAMES = re.compile(r'^(IIR\d|ANC\d)')
LOOPBACK_VALUES = ((re.compile(r'^SLIM TX\d+ MUX$'), 'RMIX'), (re.compile(r'^RX\d MIX\d INP\d$'), 'IIR'),
                   (re.compile(r'^DEC\d+ MUX$'), 'DMIC'))
# The two controls on the audio DSP side this file may name (playback and capture routing of
# MultiMedia1); everything else is the codec's or the card's.
DSP_CONTROLS = ('SLIMBUS_0_RX Audio Mixer MultiMedia1', 'MultiMedia1 Mixer SLIM_0_TX')
DSP_SIDE = re.compile(r'Audio Mixer|Port Mixer|Voice|VoLTE|Voip|Stub|_Tx Mixer|^MultiMedia\d|^HDMI|RX Volume|'
                      r'EQ |SRS|EC_REF|VOC_EXT|_HL Switch|Slowtalk|TTY|INTERNAL|AFE|AUX_PCM|SEC_|PRI_|MI2S|'
                      r'SLIMBUS_[1-9]')
# Use cases of hal/msm8960/platform.c that audio_platform_info.xml can name (usecase_name_index).
USE_CASES = (
    'USECASE_AUDIO_PLAYBACK_DEEP_BUFFER USECASE_AUDIO_PLAYBACK_LOW_LATENCY USECASE_AUDIO_PLAYBACK_MULTI_CH '
    'USECASE_AUDIO_PLAYBACK_OFFLOAD USECASE_AUDIO_RECORD USECASE_AUDIO_RECORD_COMPRESS '
    'USECASE_AUDIO_RECORD_LOW_LATENCY USECASE_AUDIO_PLAYBACK_FM USECASE_AUDIO_HFP_SCO USECASE_AUDIO_HFP_SCO_WB '
    'USECASE_VOICE_CALL USECASE_VOICE2_CALL USECASE_VOLTE_CALL USECASE_QCHAT_CALL USECASE_VOWLAN_CALL '
    'USECASE_COMPRESS_VOIP_CALL USECASE_INCALL_REC_UPLINK USECASE_INCALL_REC_DOWNLINK '
    'USECASE_INCALL_REC_UPLINK_AND_DOWNLINK USECASE_INCALL_REC_UPLINK_COMPRESS '
    'USECASE_INCALL_REC_DOWNLINK_COMPRESS USECASE_INCALL_REC_UPLINK_AND_DOWNLINK_COMPRESS '
    'USECASE_INCALL_MUSIC_UPLINK USECASE_INCALL_MUSIC_UPLINK2 USECASE_AUDIO_SPKR_CALIB_RX '
    'USECASE_AUDIO_SPKR_CALIB_TX USECASE_AUDIO_PLAYBACK_AFE_PROXY USECASE_AUDIO_RECORD_AFE_PROXY').split()
# The use cases that may open PCM device 0: the primary output (playback) and the primary input (capture).
PCM_OPENERS = {('USECASE_AUDIO_PLAYBACK_DEEP_BUFFER', 'out'): 0, ('USECASE_AUDIO_RECORD', 'in'): 0,
               ('USECASE_VOICE_CALL', 'out'): 3, ('USECASE_VOICE_CALL', 'in'): 3}
# Codec devices the HAL can pick, as the alias table may name them: outputs onto a playback path, mono
# inputs onto a capture path. Two-channel and dual-microphone inputs get no alias.
OUTPUT_DEVICES = ('SND_DEVICE_OUT_VOICE_HANDSET', 'SND_DEVICE_OUT_VOICE_SPEAKER', 'SND_DEVICE_OUT_SPEAKER_REVERSE',
                  'SND_DEVICE_OUT_HEADPHONES', 'SND_DEVICE_OUT_SPEAKER_AND_HEADPHONES')
INPUT_DEVICES = ('SND_DEVICE_IN_SPEAKER_MIC', 'SND_DEVICE_IN_SPEAKER_MIC_AEC', 'SND_DEVICE_IN_SPEAKER_MIC_NS',
                 'SND_DEVICE_IN_SPEAKER_MIC_AEC_NS', 'SND_DEVICE_IN_VOICE_SPEAKER_MIC', 'SND_DEVICE_IN_VOICE_REC_MIC',
                 'SND_DEVICE_IN_VOICE_REC_MIC_NS', 'SND_DEVICE_IN_CAMCORDER_MIC')


class Refused(Exception):
    pass


# ---------------------------------------------------------------- the card's controls

class Control:
    def __init__(self, kind, name, count, low=None, high=None, items=()):
        self.kind, self.name, self.count = kind, name, count
        self.low, self.high, self.items = low, high, tuple(items)

    def check(self, value):
        """The value as the HAL would write it, or Refused."""
        if self.kind == 'ENUMERATED':
            if value not in self.items:
                raise Refused('%r is not an item of %r (%s)' % (value, self.name, ', '.join(self.items)))
            return value
        if not re.fullmatch(r'-?\d+', value):
            raise Refused('%r: %r is not an integer' % (self.name, value))
        number = int(value)
        low, high = (0, 1) if self.kind == 'BOOLEAN' else (self.low, self.high)
        if not low <= number <= high:
            raise Refused('%r: %d is outside %d..%d' % (self.name, number, low, high))
        return number

    def off(self):
        return self.items[0] if self.kind == 'ENUMERATED' else (0 if self.kind == 'BOOLEAN' else self.low)


def load_controls(path=CONTROLS):
    controls = {}
    with open(path, encoding='utf-8') as source:
        for number, line in enumerate(source, 1):
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            fields = line.split('\t')
            kind = fields[0]
            try:
                if kind == 'BOOLEAN' and len(fields) == 3:
                    control = Control(kind, fields[1], int(fields[2]))
                elif kind == 'INTEGER' and len(fields) == 5:
                    control = Control(kind, fields[1], int(fields[2]), int(fields[3]), int(fields[4]))
                elif kind == 'ENUMERATED' and len(fields) == 4:
                    control = Control(kind, fields[1], int(fields[2]), items=fields[3].split('|'))
                else:
                    raise ValueError(line)
            except ValueError:
                raise Refused('%s:%d: malformed line' % (path, number))
            if control.name in controls:
                raise Refused('%s:%d: %r listed twice' % (path, number, control.name))
            controls[control.name] = control
    return controls


LISTING = re.compile(r"^AUDIOTONE ctl numid=\d+ iface=MIXER name='([^'\t]*)' index=0 device=\d+ subdevice=\d+ "
                     r"type=(BOOLEAN|INTEGER|ENUMERATED) access=\S+ count=(\d+) (.*)$")


def controls_from_listing(text):
    """Lines of the control list from the output of `audio-tone ctl list`."""
    out = []
    for line in text.splitlines():
        if not line.startswith('AUDIOTONE ctl numid='):
            continue
        found = LISTING.match(line)
        if not found:
            raise Refused('unexpected listing line: %s' % line)
        name, kind, count, rest = found.groups()
        if kind == 'ENUMERATED':
            items = re.fullmatch(r"items=\d+ names=(.*)", rest)
            names = re.findall(r"'([^'|]*)'", items.group(1)) if items else []
            if not names:
                raise Refused('no items: %s' % line)
            out.append('\t'.join((kind, name, count, '|'.join(names))))
        elif kind == 'INTEGER':
            ranges = re.match(r'min=(-?\d+) max=(-?\d+)', rest)
            if not ranges:
                raise Refused('no range: %s' % line)
            out.append('\t'.join((kind, name, count) + ranges.groups()))
        else:
            out.append('\t'.join((kind, name, count)))
    return out


# ---------------------------------------------------------------- mixer_paths.xml

def check_mixer_paths(root, controls):
    """Refused for the first problem of a parsed mixer_paths.xml; else the paths as {name: {control: value}}."""
    if root.tag != 'mixer':
        raise Refused('the root element is %r, not mixer' % root.tag)

    def setting(element, where):
        if element.tag != 'ctl':
            raise Refused('%s: unexpected element %r' % (where, element.tag))
        if set(element.attrib) != {'name', 'value'}:
            raise Refused('%s: a ctl has the attributes %s (name and value only; a value is for every channel)'
                          % (where, sorted(element.attrib)))
        name = element.get('name')
        if name not in controls:
            raise Refused('%s: the card has no control %r' % (where, name))
        control = controls[name]
        value = control.check(element.get('value'))
        if name not in DSP_CONTROLS + VOICE_CONTROLS and DSP_SIDE.search(name):
            raise Refused('%s: %r is a control of the audio DSP or of voice, not of the speaker or the '
                          'microphone' % (where, name))
        return name, value

    defaults, paths = {}, {}
    for element in root:
        if element.tag == 'path':
            path = element.get('name')
            if path in paths:
                raise Refused('path %r defined twice' % path)
            paths[path] = {}
            for child in element:
                name, value = setting(child, 'path %r' % path)
                if name in paths[path]:
                    raise Refused('path %r sets %r twice' % (path, name))
                paths[path][name] = value
        else:
            name, value = setting(element, 'top level')
            if name in defaults:
                raise Refused('top level sets %r twice' % name)
            defaults[name] = value

    for name, value in defaults.items():
        control = controls[name]
        off = EAR_PA_VALUE if name == EAR_PA else control.off()
        if value != off:
            raise Refused('top level: %r = %r; everything starts off (%r)' % (name, value, off))
    for name, control in controls.items():
        if control.kind == 'INTEGER' and GAIN.search(name) and name in defaults and defaults[name] != control.low:
            raise Refused('top level: gain %r is not at its lowest' % name)

    if sorted(paths) != sorted(PATHS):
        raise Refused('paths %s; expected exactly %s' % (sorted(paths), sorted(PATHS)))
    for path, settings in paths.items():
        for name, value in settings.items():
            if name not in defaults:
                raise Refused('path %r sets %r, which has no top-level value to return to' % (path, name))
            if (path == VOICE_PATH) != (name in VOICE_CONTROLS):
                raise Refused('path %r sets %r: the voice mixer controls belong to the %r path, which names '
                              'nothing else' % (path, name, VOICE_PATH))
            if path != VOICE_PATH and (path in CAPTURE_PATHS) != bool(TX_SIDE.match(name)):
                raise Refused('path %r sets %r: capture paths name transmit-side controls only, playback paths '
                              'none' % (path, name))
            if name == EAR_PA and value != EAR_PA_VALUE:
                raise Refused('path %r sets %r to %r: the earpiece amplifier stays at %r' % (path, name, value, EAR_PA_VALUE))
            if LOOPBACK_NAMES.match(name):
                raise Refused('path %r sets %r: no IIR filter or ANC (a path from a microphone to an output)'
                              % (path, name))
            for pattern, prefix in LOOPBACK_VALUES:
                if pattern.match(name) and str(value).startswith(prefix):
                    raise Refused('path %r sets %r to %r: a receive mixer into a transmit port, an IIR filter '
                                  'into a receive mixer or a digital microphone' % (path, name, value))
            control = controls[name]
            if control.kind == 'INTEGER' and GAIN.search(name):
                cap = GAIN_CAPS.get(name)
                if cap is None:
                    raise Refused('path %r raises %r, which has no cap and must stay at its lowest' % (path, name))
                if value > cap:
                    raise Refused('path %r sets %r to %d, above its cap %d' % (path, name, value, cap))
        for name, value in PATHS[path].items():
            if str(settings.get(name)) != value:
                raise Refused('path %r: %r must be %r (the setting tested on the phone), not %r'
                              % (path, name, value, settings.get(name)))
    for path, names in PATH_GAINS.items():
        for name in names:
            if name not in paths[path]:
                raise Refused('the %s path does not set %r' % (path, name))
    if paths['speaker']['LINEOUT2 Volume'] != paths['speaker']['LINEOUT4 Volume']:
        raise Refused('LINEOUT2 and LINEOUT4 drive the two ends of the speaker and must have the same gain')
    return paths


# ---------------------------------------------------------------- audio_platform_info.xml

def check_platform_info(root, path_names):
    """path_names: the paths of mixer_paths.xml; those in CAPTURE_PATHS are capture paths."""
    if root.tag != 'audio_platform_info':
        raise Refused('the root element is %r' % root.tag)
    sections = [child.tag for child in root]
    if any(tag not in ('pcm_ids', 'device_names') for tag in sections) or len(set(sections)) != len(sections):
        raise Refused('sections %s: only one pcm_ids and one device_names (no acdb_ids, no backend_names)' % sections)
    ids = {}
    for usecase in root.iter('usecase'):
        if list(usecase.attrib) != ['name', 'type', 'id']:
            raise Refused('usecase attributes %s: the HAL reads name, type, id in this order' % list(usecase.attrib))
        name, kind, number = usecase.get('name'), usecase.get('type'), usecase.get('id')
        if name not in USE_CASES or kind not in ('in', 'out') or not re.fullmatch(r'-?\d+', number):
            raise Refused('bad usecase entry %s' % dict(usecase.attrib))
        if (name, kind) in ids:
            raise Refused('%s %s given twice' % (name, kind))
        ids[(name, kind)] = int(number)
    for name in USE_CASES:
        for kind in ('in', 'out'):
            want = PCM_OPENERS.get((name, kind), -1)
            if ids.get((name, kind)) != want:
                raise Refused('%s %s has PCM id %s, not %s: only the primary output (playback) and the primary '
                              'input (capture) open PCM device 0 and the voice call device 3 (CS-Voice), every '
                              'other use case must be -1' % (name, kind, ids.get((name, kind)), want))
    named = set()
    for device in root.iter('device'):
        if list(device.attrib) != ['name', 'alias']:
            raise Refused('device attributes %s' % list(device.attrib))
        name, alias = device.get('name'), device.get('alias')
        if name in named:
            raise Refused('alias for %r given twice' % name)
        named.add(name)
        if name in OUTPUT_DEVICES:
            if alias not in path_names or alias not in OUTPUT_DEVICE_PATHS:
                raise Refused('alias %r of output device %r is not a playback device path of mixer_paths.xml %s'
                              % (alias, name, OUTPUT_DEVICE_PATHS))
        elif name in INPUT_DEVICES:
            if alias not in path_names or alias not in INPUT_DEVICE_PATHS:
                raise Refused('alias %r of input device %r is not a capture device path of mixer_paths.xml %s'
                              % (alias, name, INPUT_DEVICE_PATHS))
        else:
            raise Refused('alias for %r: only the codec output devices %s and the mono input devices %s'
                          % (name, OUTPUT_DEVICES, INPUT_DEVICES))


# ---------------------------------------------------------------- primary_audio_policy_configuration.xml

EARPIECE_PORT = ('Earpiece', 'AUDIO_DEVICE_OUT_EARPIECE', 'sink')
EARPIECE_LINK = ('mix', 'Earpiece', 'primary output')


def check_policy(root, voice=False):
    """The plain module (speaker and built-in microphone), or with voice=True the same plus the earpiece."""
    if root.tag != 'module' or root.get('name') != 'primary' or root.get('halVersion') != '2.0':
        raise Refused('not the primary module with halVersion 2.0: %s %s' % (root.tag, dict(root.attrib)))
    attached = [item.text for item in root.iter('item')]
    want = (['Earpiece'] if voice else []) + ['Speaker', 'Built-In Mic']
    if attached != want or root.findtext('defaultOutputDevice') != 'Speaker':
        raise Refused('attached devices %s; %s only, and the speaker is the default' % (attached, want))
    ports = [(port.get('tagName'), port.get('type'), port.get('role')) for port in root.iter('devicePort')]
    want = ([EARPIECE_PORT] if voice else []) + [('Speaker', 'AUDIO_DEVICE_OUT_SPEAKER', 'sink'),
                                                 ('Built-In Mic', 'AUDIO_DEVICE_IN_BUILTIN_MIC', 'source')]
    if ports != want:
        raise Refused('device ports %s; %s only' % (ports, want))
    mixes = list(root.iter('mixPort'))
    if [(mix.get('name'), mix.get('role'), mix.get('flags')) for mix in mixes] != [
            ('primary output', 'source', 'AUDIO_OUTPUT_FLAG_PRIMARY'), ('primary input', 'sink', None)]:
        raise Refused('mix ports %s; one primary output, one input without flags'
                      % [dict(mix.attrib) for mix in mixes])
    profiles = [[dict(profile.attrib) for profile in mix.iter('profile')] for mix in mixes]
    if profiles[0] != [{'name': '', 'format': 'AUDIO_FORMAT_PCM_16_BIT', 'samplingRates': '48000',
                        'channelMasks': 'AUDIO_CHANNEL_OUT_STEREO'}]:
        raise Refused('output profiles %s; 16-bit stereo at 48 kHz only' % profiles[0])
    if profiles[1] != [{'name': '', 'format': 'AUDIO_FORMAT_PCM_16_BIT', 'samplingRates': '48000',
                        'channelMasks': 'AUDIO_CHANNEL_IN_MONO'}]:
        raise Refused('input profiles %s; 16-bit mono at 48 kHz only (what recorded on the phone)' % profiles[1])
    links = [(link.get('type'), link.get('sink'), link.get('sources')) for link in root.iter('route')]
    want = ([EARPIECE_LINK] if voice else []) + [('mix', 'Speaker', 'primary output'), ('mix', 'primary input', 'Built-In Mic')]
    if links != want:
        raise Refused('connections %s' % links)


def structure(root):
    """Every element of a module with its attributes and text, comments left out, in document order."""
    return [(element.tag, sorted(element.attrib.items()), (element.text or '').strip()) for element in root.iter()]


def check_policy_pair(plain, voice):
    """The voice module is the plain one plus the three elements of the earpiece, nothing else."""
    check_policy(plain)
    check_policy(voice, voice=True)
    extra = {('item', (), 'Earpiece'),
             ('devicePort', (('role', 'sink'), ('tagName', 'Earpiece'), ('type', 'AUDIO_DEVICE_OUT_EARPIECE')), ''),
             ('route', (('sink', 'Earpiece'), ('sources', 'primary output'), ('type', 'mix')), '')}
    rest = [(tag, attrib, txt) for tag, attrib, txt in structure(voice) if (tag, tuple(attrib), txt) not in extra]
    if rest != structure(plain):
        raise Refused('the voice policy differs from the plain one in more than the earpiece')


def parse(path):
    return ET.parse(path).getroot()


def text(*path):
    with open(os.path.join(*path), encoding='utf-8') as source:
        return source.read()


def code_lines(makefile):
    return [line for line in makefile.splitlines() if line.strip() and not line.lstrip().startswith('#')]


# ---------------------------------------------------------------- tests

class Controls(unittest.TestCase):
    def test_list(self):
        controls = load_controls()
        self.assertEqual(len(controls), 441)
        kinds = [control.kind for control in controls.values()]
        self.assertEqual((kinds.count('BOOLEAN'), kinds.count('INTEGER'), kinds.count('ENUMERATED')), (277, 94, 70))
        self.assertEqual((controls['RX5 Digital Volume'].low, controls['RX5 Digital Volume'].high), (0, 124))
        self.assertEqual((controls['LINEOUT2 Volume'].low, controls['LINEOUT4 Volume'].high), (0, 12))
        self.assertEqual(controls['RX6 DSM MUX'].items, ('CIC_OUT', 'DSM_INV'))
        # The capture controls of kernel patches 0094/0095, as the phone listed them.
        self.assertEqual(controls['SLIM_0_TX Channels'].items, ('One', 'Two'))
        self.assertEqual((controls['DEC3 Volume'].low, controls['DEC3 Volume'].high), (0, 124))
        self.assertEqual((controls['ADC4 Volume'].low, controls['ADC4 Volume'].high), (0, 3))
        self.assertEqual(controls['DEC3 MUX'].items, ('ZERO', 'DMIC3', 'ADC4'))
        self.assertIn('DEC3', controls['SLIM TX7 MUX'].items)
        self.assertEqual(controls['MultiMedia1 Mixer SLIM_0_TX'].kind, 'BOOLEAN')

    def test_caps(self):
        # The caps themselves: digital microphone gain at most +20 dB, analog at most BB10's handset value,
        # and every capped control exists with a range that contains its cap.
        controls = load_controls()
        for name, cap in GAIN_CAPS.items():
            self.assertTrue(controls[name].low <= cap <= controls[name].high, name)
            if name.startswith('DEC'):
                self.assertLessEqual(cap, 104, name)
            if name.startswith('ADC'):
                self.assertLessEqual(cap, 2, name)

    def test_listing_conversion(self):
        listing = '\n'.join([
            "AUDIOTONE card card=0 id='x' driver='q20-classic-snd'",
            "AUDIOTONE ctl numid=1 iface=MIXER name='EAR PA Gain' index=0 device=0 subdevice=0 type=ENUMERATED "
            "access=rw count=1 items=2 names='POS_6_DB','POS_2_DB'",
            "AUDIOTONE ctl numid=2 iface=MIXER name='LINEOUT1 Volume' index=0 device=0 subdevice=0 type=INTEGER "
            "access=rw+tlv count=1 min=0 max=12 step=0",
            "AUDIOTONE ctl numid=3 iface=MIXER name='DAC1 Switch' index=0 device=0 subdevice=0 type=BOOLEAN "
            "access=rw count=1 min=0 max=1 step=0",
            "AUDIOTONE ctl_count controls=3 listed=3"])
        self.assertEqual(controls_from_listing(listing), [
            'ENUMERATED\tEAR PA Gain\t1\tPOS_6_DB|POS_2_DB', 'INTEGER\tLINEOUT1 Volume\t1\t0\t12',
            'BOOLEAN\tDAC1 Switch\t1'])
        with self.assertRaises(Refused):
            controls_from_listing("AUDIOTONE ctl numid=4 iface=CARD name='x' index=0 device=0 subdevice=0 "
                                  "type=BOOLEAN access=rw count=1 min=0 max=1 step=0")


class MixerPaths(unittest.TestCase):
    def setUp(self):
        self.controls = load_controls()
        with open(MIXER_PATHS, encoding='utf-8') as source:
            self.source = source.read()

    def refused(self, old, new, count=1):
        self.assertEqual(self.source.count(old), count, old)
        changed = self.source.replace(old, new)
        with self.assertRaises(Refused, msg=new):
            check_mixer_paths(ET.fromstring(changed), self.controls)

    def test_repository_file(self):
        paths = check_mixer_paths(parse(MIXER_PATHS), self.controls)
        speaker = paths['speaker']
        self.assertLessEqual(speaker['RX5 Digital Volume'], 84)
        self.assertLessEqual(speaker['LINEOUT2 Volume'], 8)
        mic = paths['handset-mic']
        self.assertEqual(mic['ADC4 Volume'], 2)
        self.assertTrue(84 <= mic['DEC3 Volume'] <= 104, mic['DEC3 Volume'])
        earpiece = paths['handset']
        self.assertEqual(earpiece[EAR_PA], EAR_PA_VALUE)
        self.assertLessEqual(earpiece['RX1 Digital Volume'], 84)
        self.assertEqual(sorted(paths['voice-call']), sorted(VOICE_CONTROLS))

    def test_unknown_control(self):
        self.refused('<ctl name="RX5 MIX1 INP1" value="RX1" />', '<ctl name="RX5 MIX1 INP 1" value="RX1" />')

    def test_enumerated_value_not_an_item(self):
        self.refused('<ctl name="RX6 DSM MUX" value="DSM_INV" />', '<ctl name="RX6 DSM MUX" value="DSM_INVERT" />')

    def test_integer_outside_range(self):
        self.refused('<ctl name="LINEOUT4 Volume" value="6" />', '<ctl name="LINEOUT4 Volume" value="13" />')
        self.refused('<ctl name="SLIMBUS_0_RX Audio Mixer MultiMedia1" value="1" />',
                     '<ctl name="SLIMBUS_0_RX Audio Mixer MultiMedia1" value="2" />')
        self.refused('<ctl name="RX5 Digital Volume" value="74" />', '<ctl name="RX5 Digital Volume" value="7x" />')

    def test_gain_above_cap(self):
        self.refused('<ctl name="RX5 Digital Volume" value="74" />', '<ctl name="RX5 Digital Volume" value="85" />')
        self.refused('<ctl name="LINEOUT2 Volume" value="6" />\n        <ctl name="LINEOUT4 Volume" value="6" />',
                     '<ctl name="LINEOUT2 Volume" value="9" />\n        <ctl name="LINEOUT4 Volume" value="9" />')

    def test_microphone_gain_above_cap(self):
        self.refused('<ctl name="DEC3 Volume" value="94" />', '<ctl name="DEC3 Volume" value="105" />')
        self.refused('<ctl name="ADC4 Volume" value="2" />', '<ctl name="ADC4 Volume" value="3" />')

    def test_microphone_gain_missing(self):
        self.refused('        <ctl name="DEC3 Volume" value="94" />\n    </path>', '    </path>')

    def test_unequal_speaker_halves(self):
        self.refused('<ctl name="LINEOUT4 Volume" value="6" />', '<ctl name="LINEOUT4 Volume" value="5" />')

    def test_uncapped_gain_raised(self):
        self.refused('<ctl name="LINEOUT4 Volume" value="6" />',
                     '<ctl name="LINEOUT4 Volume" value="6" />\n        <ctl name="RX6 Digital Volume" value="40" />')

    def test_defaults_off(self):
        self.refused('<ctl name="LINEOUT2 Volume" value="0" />', '<ctl name="LINEOUT2 Volume" value="1" />')
        self.refused('<ctl name="RX6 DSM MUX" value="CIC_OUT" />', '<ctl name="RX6 DSM MUX" value="DSM_INV" />')
        self.refused('<ctl name="SLIMBUS_0_RX Audio Mixer MultiMedia1" value="0" />',
                     '<ctl name="SLIMBUS_0_RX Audio Mixer MultiMedia1" value="1" />')
        self.refused('<ctl name="MultiMedia1 Mixer SLIM_0_TX" value="0" />',
                     '<ctl name="MultiMedia1 Mixer SLIM_0_TX" value="1" />')
        self.refused('<ctl name="SLIM_0_TX Channels" value="One" />\n    <ctl name="SLIM TX1 MUX"',
                     '<ctl name="SLIM_0_TX Channels" value="Two" />\n    <ctl name="SLIM TX1 MUX"')
        self.refused('<ctl name="DEC3 Volume" value="0" />', '<ctl name="DEC3 Volume" value="84" />')

    def test_path_control_without_default(self):
        self.refused('    <ctl name="RX6 DSM MUX" value="CIC_OUT" />\n', '')

    def test_tested_settings(self):
        self.refused('<ctl name="RX5 MIX1 INP1" value="RX1" />', '<ctl name="RX5 MIX1 INP1" value="RX2" />')
        self.refused('<ctl name="DEC3 MUX" value="ADC4" />', '<ctl name="DEC3 MUX" value="ZERO" />')
        self.refused('<ctl name="SLIM TX7 MUX" value="DEC3" />', '<ctl name="SLIM TX7 MUX" value="DEC4" />')
        self.refused('<ctl name="SLIM_0_TX Channels" value="One" />\n        <ctl name="DEC3 MUX"',
                     '<ctl name="SLIM_0_TX Channels" value="Two" />\n        <ctl name="DEC3 MUX"')
        self.refused('<ctl name="MultiMedia1 Mixer SLIM_0_TX" value="1" />',
                     '<ctl name="MultiMedia1 Mixer SLIM_0_TX" value="0" />')

    def test_capture_and_playback_kept_apart(self):
        # A transmit-side control in a playback path, a receive-side one in a capture path.
        self.refused('<ctl name="LINEOUT4 Volume" value="6" />',
                     '<ctl name="LINEOUT4 Volume" value="6" />\n        <ctl name="SLIM TX8 MUX" value="DEC4" />')
        self.refused('<ctl name="DEC3 Volume" value="94" />',
                     '<ctl name="DEC3 Volume" value="94" />\n        <ctl name="RX6 DSM MUX" value="DSM_INV" />')
        self.refused('<ctl name="MultiMedia1 Mixer SLIM_0_TX" value="1" />',
                     '<ctl name="SLIMBUS_0_RX Audio Mixer MultiMedia1" value="1" />')

    def test_no_microphone_to_output(self):
        # A receive mixer into a transmit port, an IIR filter fed by a decimator and mixed into the
        # speaker, a digital microphone.
        self.refused('<ctl name="SLIM TX7 MUX" value="DEC3" />',
                     '<ctl name="SLIM TX7 MUX" value="DEC3" />\n        <ctl name="SLIM TX8 MUX" value="RMIX1" />')
        self.refused('<ctl name="RX6 DSM MUX" value="DSM_INV" />',
                     '<ctl name="RX6 DSM MUX" value="DSM_INV" />\n        <ctl name="RX5 MIX1 INP2" value="IIR1" />')
        self.refused('<ctl name="RX6 DSM MUX" value="DSM_INV" />',
                     '<ctl name="RX6 DSM MUX" value="DSM_INV" />\n        <ctl name="IIR1 INP1 MUX" value="DEC3" />')
        self.refused('<ctl name="RX6 DSM MUX" value="DSM_INV" />',
                     '<ctl name="RX6 DSM MUX" value="DSM_INV" />\n        <ctl name="ANC1 MUX" value="ADC4" />')
        self.refused('<ctl name="DEC3 MUX" value="ADC4" />',
                     '<ctl name="DEC3 MUX" value="ADC4" />\n        <ctl name="DEC4 MUX" value="DMIC4" />')

    def test_earpiece(self):
        # The louder value of the earpiece amplifier, in the path or at the top level; a gain above the cap; a
        # missing gain.
        self.refused('        <ctl name="EAR PA Gain" value="POS_2_DB" />\n        <ctl name="RX1 Digital Volume"',
                     '        <ctl name="EAR PA Gain" value="POS_6_DB" />\n        <ctl name="RX1 Digital Volume"')
        self.refused('    <ctl name="EAR PA Gain" value="POS_2_DB" />\n\n', '    <ctl name="EAR PA Gain" value="POS_6_DB" />\n\n')
        self.refused('<ctl name="RX1 Digital Volume" value="64" />', '<ctl name="RX1 Digital Volume" value="85" />')
        self.refused('        <ctl name="RX1 Digital Volume" value="64" />\n', '')
        self.refused('<ctl name="RX1 MIX1 INP1" value="RX1" />', '<ctl name="RX1 MIX1 INP1" value="RX2" />')

    def test_voice_call_path(self):
        # The voice mixer controls only in the voice-call path, both of them, and nothing else there.
        self.refused('        <ctl name="Voice_Tx Mixer SLIM_0_TX_Voice" value="1" />\n', '')
        self.refused('<ctl name="Voice_Tx Mixer SLIM_0_TX_Voice" value="1" />',
                     '<ctl name="Voice_Tx Mixer SLIM_0_TX_Voice" value="1" />\n        <ctl name="DAC1 Switch" value="1" />')
        self.refused('<ctl name="RX1 Digital Volume" value="64" />',
                     '<ctl name="RX1 Digital Volume" value="64" />\n        <ctl name="SLIM_0_RX_Voice Mixer CSVoice" value="1" />')
        self.refused('<ctl name="SLIM_0_RX_Voice Mixer CSVoice" value="0" />', '<ctl name="SLIM_0_RX_Voice Mixer CSVoice" value="1" />')
        self.refused('<ctl name="SLIM_0_RX_Voice Mixer CSVoice" value="1" />', '<ctl name="SLIM_0_RX_Voice Mixer Voip" value="1" />')

    def test_voice_and_dsp_controls(self):
        for name, value in (('Voice Stub Tx Mixer SLIM_1_TX', '1'), ('SLIMBUS_0_RX_Voice Mixer CSVoice', '1'),
                            ('INTERNAL_BT_SCO_RX Audio Mixer MultiMedia1', '1'), ('LPA RX Volume', '0')):
            self.refused('<ctl name="LINEOUT4 Volume" value="6" />',
                         '<ctl name="LINEOUT4 Volume" value="6" />\n        <ctl name="%s" value="%s" />' % (name, value))
        for name, value in (('Voice_Tx Mixer SLIM_0_TX_Voice', '1'), ('Voip_Tx Mixer SLIM_0_TX_Voip', '1'),
                            ('SLIMBUS_0_RX Port Mixer SLIM_0_TX', '1'), ('MultiMedia1 Mixer VOC_REC_UL', '1'),
                            ('MultiMedia4 Mixer SLIM_0_TX', '1')):
            self.refused('<ctl name="DEC3 Volume" value="94" />',
                         '<ctl name="DEC3 Volume" value="94" />\n        <ctl name="%s" value="%s" />' % (name, value))

    def test_extra_or_missing_path(self):
        self.refused('</mixer>', '<path name="voice2-call"><ctl name="DAC1 Switch" value="0" /></path>\n</mixer>')
        self.refused('<path name="voice-call">', '<path name="voice2-call">')
        self.refused('<path name="handset">', '<path name="voice-handset">')
        self.refused('<path name="deep-buffer-playback">', '<path name="low-latency-playback">')
        self.refused('</mixer>', '<path name="echo-reference"><ctl name="DAC1 Switch" value="0" /></path>\n</mixer>')
        self.refused('<path name="handset-mic">', '<path name="speaker-mic">')
        self.refused('<path name="audio-record">', '<path name="low-latency-record">')

    def test_channel_index(self):
        self.refused('<ctl name="RX5 Digital Volume" value="74" />', '<ctl name="RX5 Digital Volume" id="0" value="74" />')


class PlatformInfo(unittest.TestCase):
    def setUp(self):
        with open(PLATFORM_INFO, encoding='utf-8') as source:
            self.source = source.read()
        self.paths = sorted(PATHS)

    def refused(self, old, new):
        self.assertEqual(self.source.count(old), 1, old)
        with self.assertRaises(Refused, msg=new):
            check_platform_info(ET.fromstring(self.source.replace(old, new)), self.paths)

    def test_repository_file(self):
        check_platform_info(parse(PLATFORM_INFO), self.paths)

    def test_other_use_case_opens_a_device(self):
        self.refused('<usecase name="USECASE_VOICE_CALL" type="out" id="3" />',
                     '<usecase name="USECASE_VOICE_CALL" type="out" id="2" />')
        self.refused('<usecase name="USECASE_VOICE_CALL" type="in" id="3" />',
                     '<usecase name="USECASE_VOICE_CALL" type="in" id="-1" />')
        for name in ('USECASE_VOICE2_CALL', 'USECASE_VOLTE_CALL', 'USECASE_INCALL_MUSIC_UPLINK'):
            self.refused('<usecase name="%s" type="out" id="-1" />' % name, '<usecase name="%s" type="out" id="3" />' % name)
        self.refused('<usecase name="USECASE_AUDIO_PLAYBACK_DEEP_BUFFER" type="out" id="0" />',
                     '<usecase name="USECASE_AUDIO_PLAYBACK_DEEP_BUFFER" type="out" id="15" />')
        for name in ('USECASE_AUDIO_RECORD_LOW_LATENCY', 'USECASE_INCALL_REC_UPLINK', 'USECASE_COMPRESS_VOIP_CALL',
                     'USECASE_AUDIO_RECORD_AFE_PROXY', 'USECASE_AUDIO_RECORD_COMPRESS'):
            self.refused('<usecase name="%s" type="in" id="-1" />' % name, '<usecase name="%s" type="in" id="0" />' % name)
        self.refused('<usecase name="USECASE_AUDIO_RECORD" type="out" id="-1" />',
                     '<usecase name="USECASE_AUDIO_RECORD" type="out" id="0" />')

    def test_capture_use_case(self):
        self.refused('<usecase name="USECASE_AUDIO_RECORD" type="in" id="0" />',
                     '<usecase name="USECASE_AUDIO_RECORD" type="in" id="-1" />')
        self.refused('<usecase name="USECASE_AUDIO_RECORD" type="in" id="0" />',
                     '<usecase name="USECASE_AUDIO_RECORD" type="in" id="1" />')

    def test_use_case_left_out(self):
        self.refused('        <usecase name="USECASE_AUDIO_RECORD_LOW_LATENCY" type="in" id="-1" />\n', '')

    def test_aliases(self):
        for alias in ('handset-mic', 'voice-call', 'deep-buffer-playback', 'voice-handset'):
            self.refused('<device name="SND_DEVICE_OUT_VOICE_HANDSET" alias="handset" />',
                         '<device name="SND_DEVICE_OUT_VOICE_HANDSET" alias="%s" />' % alias)
        self.refused('<device name="SND_DEVICE_IN_VOICE_SPEAKER_MIC" alias="handset-mic" />',
                     '<device name="SND_DEVICE_IN_VOICE_SPEAKER_MIC" alias="audio-record" />')
        self.refused('<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />',
                     '<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="speaker" />')
        self.refused('<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />',
                     '<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="camcorder-mic" />')
        # Devices with a path of their own, and two-channel or dual-microphone inputs: no alias.
        for name in ('SND_DEVICE_IN_HANDSET_MIC', 'SND_DEVICE_IN_SPEAKER_STEREO_DMIC', 'SND_DEVICE_IN_HANDSET_DMIC',
                     'SND_DEVICE_IN_VOICE_REC_DMIC_STEREO', 'SND_DEVICE_IN_HEADSET_MIC', 'SND_DEVICE_OUT_SPEAKER',
                     'SND_DEVICE_OUT_HANDSET', 'SND_DEVICE_IN_VOICE_DMIC'):
            self.refused('<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />',
                         '<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />\n'
                         '        <device name="%s" alias="handset-mic" />' % name)
        self.refused('<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />',
                     '<device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />\n'
                     '        <device name="SND_DEVICE_IN_CAMCORDER_MIC" alias="handset-mic" />')

    def test_no_calibration_table(self):
        self.refused('</audio_platform_info>',
                     '<acdb_ids><device name="SND_DEVICE_OUT_SPEAKER" acdb_id="14" /></acdb_ids>\n</audio_platform_info>')


class Policy(unittest.TestCase):
    def setUp(self):
        with open(POLICY, encoding='utf-8') as source:
            self.source = source.read()
        with open(VOICE_POLICY, encoding='utf-8') as source:
            self.voice_source = source.read()

    @staticmethod
    def module(text):
        return ET.fromstring(text.split('?>', 1)[1])

    def refused(self, old, new):
        self.assertEqual(self.source.count(old), 1, old)
        with self.assertRaises(Refused, msg=new):
            check_policy(self.module(self.source.replace(old, new)))

    def voice_refused(self, old, new):
        self.assertEqual(self.voice_source.count(old), 1, old)
        with self.assertRaises(Refused, msg=new):
            check_policy_pair(parse(POLICY), self.module(self.voice_source.replace(old, new)))

    def test_repository_files(self):
        check_policy(parse(POLICY))
        check_policy(parse(VOICE_POLICY), voice=True)
        check_policy_pair(parse(POLICY), parse(VOICE_POLICY))

    def test_refusals(self):
        self.refused('samplingRates="48000" channelMasks="AUDIO_CHANNEL_OUT_STEREO"',
                     'samplingRates="44100,48000" channelMasks="AUDIO_CHANNEL_OUT_STEREO"')
        self.refused('flags="AUDIO_OUTPUT_FLAG_PRIMARY"', 'flags="AUDIO_OUTPUT_FLAG_PRIMARY|AUDIO_OUTPUT_FLAG_FAST"')
        self.refused('<item>Built-In Mic</item>', '<item>Built-In Mic</item>\n        <item>Built-In Back Mic</item>')
        self.refused('    </mixPorts>', '        <mixPort name="second input" role="sink">\n'
                                         '        </mixPort>\n    </mixPorts>')
        self.refused('halVersion="2.0"', 'halVersion="3.0"')

    def test_no_earpiece_without_the_voice_gate(self):
        # The plain module with the earpiece's elements, all of them or one alone.
        self.refused('        <item>Speaker</item>\n', '        <item>Earpiece</item>\n        <item>Speaker</item>\n')
        self.refused('    <devicePorts>\n', '    <devicePorts>\n        <devicePort tagName="Earpiece" '
                     'type="AUDIO_DEVICE_OUT_EARPIECE" role="sink">\n        </devicePort>\n')
        self.refused('    <routes>\n', '    <routes>\n        <route type="mix" sink="Earpiece" sources="primary output"/>\n')

    def test_voice_policy_refusals(self):
        self.voice_refused('        <item>Earpiece</item>\n', '')
        self.voice_refused('<route type="mix" sink="Earpiece" sources="primary output"/>\n', '')
        self.voice_refused('type="AUDIO_DEVICE_OUT_EARPIECE"', 'type="AUDIO_DEVICE_OUT_TELEPHONY_TX"')
        # Anything else that differs from the plain module.
        self.voice_refused('samplingRates="48000" channelMasks="AUDIO_CHANNEL_OUT_STEREO"',
                           'samplingRates="44100,48000" channelMasks="AUDIO_CHANNEL_OUT_STEREO"')
        self.voice_refused('    <routes>\n', '    <routes>\n        <route type="mix" sink="primary input" '
                           'sources="Built-In Mic"/>\n')

    def test_input_refusals(self):
        self.refused('samplingRates="48000" channelMasks="AUDIO_CHANNEL_IN_MONO"',
                     'samplingRates="16000,48000" channelMasks="AUDIO_CHANNEL_IN_MONO"')
        self.refused('channelMasks="AUDIO_CHANNEL_IN_MONO"', 'channelMasks="AUDIO_CHANNEL_IN_MONO,AUDIO_CHANNEL_IN_STEREO"')
        self.refused('<mixPort name="primary input" role="sink">',
                     '<mixPort name="primary input" role="sink" flags="AUDIO_INPUT_FLAG_FAST">')
        self.refused('<item>Built-In Mic</item>\n', '')
        self.refused('<route type="mix" sink="primary input" sources="Built-In Mic"/>',
                     '<route type="mix" sink="primary input" sources="Built-In Mic,Telephony Rx"/>')
        self.refused('type="AUDIO_DEVICE_IN_BUILTIN_MIC"', 'type="AUDIO_DEVICE_IN_BACK_MIC"')


class Build(unittest.TestCase):
    def test_device_makefile(self):
        device = text(DEVICE, 'device.mk')
        self.assertIn('ifeq ($(BB2DROID_FLAVOUR),dev)\nQ20_AUDIO_HAL ?= caf\nelse\nQ20_AUDIO_HAL ?= stub\nendif\n', device)
        start = device.index('ifeq ($(Q20_AUDIO_HAL),caf)\n')
        caf = device[start:device.index('\nelse\nPRODUCT_PACKAGES += \\\n    audio.primary.default', start)]
        self.assertIn('audio.primary.msm8960', caf)
        for name in ('mixer_paths.xml', 'audio_platform_info.xml'):
            self.assertIn('$(LOCAL_PATH)/audio/%s:$(TARGET_COPY_OUT_VENDOR)/etc/%s' % (name, name), caf)
        # The policy: the one with the earpiece only under the voice gate, the plain one otherwise.
        self.assertIn(VOICE_GATE + '\nQ20_AUDIO_POLICY := primary_audio_policy_configuration_voice.xml\nelse\n'
                      'Q20_AUDIO_POLICY := primary_audio_policy_configuration.xml\nendif\n', caf)
        self.assertIn('$(LOCAL_PATH)/audio/$(Q20_AUDIO_POLICY):$(TARGET_COPY_OUT_VENDOR)/etc/'
                      'primary_audio_policy_configuration.xml', caf)
        self.assertEqual('\n'.join(code_lines(device)).count('primary_audio_policy_configuration_voice.xml'), 1)
        self.assertEqual('\n'.join(code_lines(device)).count('Q20_AUDIO_POLICY'), 3)
        self.assertNotIn('audio.primary.default', caf)
        self.assertEqual('\n'.join(code_lines(device)).count('audio.primary.msm8960'), 1)

    def test_board_switches(self):
        board = code_lines(text(DEVICE, 'BoardConfig.mk'))
        # Voice is decided at run time (the property), not built out; the property only for the dev flavour.
        self.assertEqual([line for line in board if 'AUDIO_FEATURE_DISABLED_VOICE_CALL' in line], [])
        self.assertIn(VOICE_GATE + '\nTARGET_VENDOR_PROP += $(DEVICE_PATH)/audio/voice.prop\nendif', '\n'.join(board))
        self.assertEqual('\n'.join(board).count('audio/voice.prop'), 1)
        self.assertEqual(code_lines(text(VOICE_PROP)), ['ro.vendor.q20.audio.voice=true'])
        self.assertEqual([line for line in board if re.match(
            r'\s*(AUDIO_FEATURE_ENABLED_|AUDIO_USE_LL_AS_PRIMARY_OUTPUT|BOARD_USES_LEGACY_ALSA_AUDIO|DOLBY_|'
            r'BOARD_HAVE_\w*CSDCLIENT|USE_CUSTOM_AUDIO_POLICY)', line)], [])

    def test_patch_in_the_series(self):
        series = [line.split('|') for line in code_lines(text(ROOT, 'android', 'patches', 'series.txt'))]
        entries = [[field.strip() for field in line] for line in series if line[1].strip() == 'hardware/qcom-caf/msm8960/audio']
        self.assertEqual(len(entries), 4)
        grade, _, action, _, name, subject = entries[0]
        self.assertEqual((grade, action, name), ('required', 'patch', PATCH))
        patch = text(ROOT, 'android', 'patches', PATCH)
        self.assertIn('Subject: [PATCH] %s\n' % subject, patch)
        self.assertIn('+ifeq ($(strip $(AUDIO_FEATURE_DISABLED_VOICE_CALL)),true)\n+    LOCAL_CFLAGS += -DVOICE_CALL_DISABLED\n', patch)
        self.assertEqual(patch.count('+#ifdef VOICE_CALL_DISABLED\n'), 6)
        self.assertNotIn('Signed-off-by:', patch)
        # The run-time switch, after it: the same six places refuse unless the property is true, and the
        # voice PCM gets periods the kernel accepts.
        grade, _, action, _, name, subject = entries[1]
        self.assertEqual((grade, action, name), ('required', 'patch', PROPERTY_PATCH))
        patch = text(ROOT, 'android', 'patches', PROPERTY_PATCH)
        # The subject line of the patch header, with its folded continuation joined (RFC 5322 folding).
        header = patch.split('\n\n', 1)[0].replace('\n ', ' ')
        self.assertIn('Subject: [PATCH] %s\n' % subject, header + '\n')
        self.assertIn('ro.vendor.q20.audio.voice=true', subject)
        self.assertIn('+#define VOICE_CALL_PROPERTY "ro.vendor.q20.audio.voice"\n', patch)
        self.assertEqual(patch.count('property_get_bool(VOICE_CALL_PROPERTY, false)'), 6)
        self.assertIn('-    .period_size = 160,\n+    .period_size = 1024,\n', patch)
        self.assertNotIn('Signed-off-by:', patch)
        # The call volume as the codec's digital gain, after it: the call's earpiece or speaker gain, from the
        # old fixed earpiece level up to the cap of mixer_paths.xml and never above it, set again after a
        # device change of a call.
        grade, _, action, _, name, subject = entries[2]
        self.assertEqual((grade, action, name), ('required', 'patch', VOLUME_PATCH))
        patch = text(ROOT, 'android', 'patches', VOLUME_PATCH)
        self.assertIn('Subject: [PATCH] %s\n' % subject, patch)
        self.assertIn('+#define Q20_CALL_GAIN_MIN 64\n+#define Q20_CALL_GAIN_MAX 84\n', patch)
        self.assertLessEqual(84, GAIN_CAPS['RX1 Digital Volume'])
        self.assertLessEqual(84, GAIN_CAPS['RX5 Digital Volume'])
        for control in ('RX1 Digital Volume', 'RX5 Digital Volume'):
            self.assertIn('+        name = "%s";\n' % control, patch)
        self.assertIn('+    q20_set_call_codec_gain(adev, 100 - volume);\n', patch)
        self.assertIn('+    if (adev->mode == AUDIO_MODE_IN_CALL)\n+        voice_set_volume(adev, adev->voice.volume);\n', patch)
        self.assertNotIn('Signed-off-by:', patch)
        # A running capture keeps its device when the new one has the same mixer path, and only a capture.
        grade, _, action, _, name, subject = entries[3]
        self.assertEqual((grade, action, name), ('required', 'patch', MICROPHONE_PATCH))
        patch = text(ROOT, 'android', 'patches', MICROPHONE_PATCH)
        header = patch.split('\n\n', 1)[0].replace('\n ', ' ')
        self.assertIn('Subject: [PATCH] %s\n' % subject, header + '\n')
        self.assertIn('+    if (usecase->type == PCM_CAPTURE &&\n+        usecase->in_snd_device != SND_DEVICE_NONE &&\n', patch)
        self.assertIn('+        strcmp(platform_get_snd_device_name(usecase->in_snd_device),\n', patch)
        self.assertNotIn('Signed-off-by:', patch)


def main():
    if sys.argv[1:2] == ['--controls-from']:
        if len(sys.argv) != 3:
            sys.exit('usage: test_audio.py --controls-from <audio-tone ctl list output>')
        with open(sys.argv[2], encoding='utf-8') as source:
            print('\n'.join(controls_from_listing(source.read())))
        return
    unittest.main(verbosity=1)


if __name__ == '__main__':
    main()
