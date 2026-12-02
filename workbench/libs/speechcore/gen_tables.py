#!/usr/bin/env python3
"""Regenerates speechcore's built-in tables from speech.iff.

    python3 workbench/libs/speechcore/gen_tables.py workbench/devs/speech/speech.iff

Copyright (C) 2026, The AROS Development Team. All rights reserved.

speech.iff is narrator-ts's `npm run export:aros` output, which the devices
load from DEVS:Speech at runtime. The tables compiled into speechcore are the
fallback when that file is absent; this keeps them the same translator and the
same voice. It rewrites the bodies of the arrays in speech_data.c and
speech_voice.c, their counts, and the count macros in speech_data.h, keeping
each array's layout, so a run on the file they came from changes nothing.

Translator strings are interned: each distinct one is stored once, in the
order the rules first use it, and rules address them by offset. The catch-all
rule that ends the table, with an empty match, is dropped, as
SCResourceDecode drops it.
"""
import os
import re
import struct
import sys


def chunks(data):
    if data[:4] != b'FORM' or data[8:12] != b'NARR':
        sys.exit('not a FORM NARR')
    found = {}
    at = 12
    while at < len(data):
        name = data[at:at + 4].decode('latin-1')
        length = struct.unpack('>I', data[at + 4:at + 8])[0]
        found[name] = data[at + 8:at + 8 + length]
        at += 8 + length + (length & 1)
    return found


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, n):
        if self.at + n > len(self.data):
            sys.exit('truncated chunk')
        self.at += n
        return self.data[self.at - n:self.at]

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack('>H', self.take(2))[0]

    def u32(self):
        return struct.unpack('>I', self.take(4))[0]

    def string(self):
        return self.take(self.u8())

    def done(self, what):
        if self.at != len(self.data):
            sys.exit(f'{what}: trailing bytes')


# --- reading ---------------------------------------------------------------

def translator(ltrs):
    r = Reader(ltrs)
    if r.u16() != 128:
        sys.exit('LTRS: expected 128 character classes')
    classes = [r.u16() for _ in range(128)]
    wildcards = r.string()
    vowels = [r.string() for _ in range(r.u8())]
    if r.u16() != 28:
        sys.exit('LTRS: expected 28 buckets')
    buckets = []
    for b in range(28):
        count = r.u16()
        rules = []
        for n in range(count):
            left, match, right, output = (r.string() for _ in range(4))
            term = r.u8()
            if not match:
                if b != 27 or n + 1 != count:
                    sys.exit('LTRS: empty match before the end of the table')
                continue
            rules.append((left, match, right, output, term))
        buckets.append(rules)
    r.done('LTRS')
    stress_eligible = any(rule[4] != ord('`') for bucket in buckets for rule in bucket)
    return {
        'classes': classes, 'wildcards': wildcards, 'vowels': vowels, 'buckets': buckets,
        'force_stress': 1 if vowels and not stress_eligible else 0,
    }


def rules(data, test_base):
    r = Reader(data)
    out, tests = [], []
    for _ in range(r.u16()):
        fields = [r.u8() for _ in range(7)]
        amount = r.u8()
        out.append(fields + [test_base + len(tests), amount])
        tests += list(r.take(amount))
    r.done('rules')
    return out, tests


def voice(c):
    r = Reader(c['VNAM'])
    count = r.u16()
    names = [r.take(2).rstrip(b'\0').decode('latin-1') for _ in range(count)]
    r.done('VNAM')
    r = Reader(c['VATR'])
    attrs = [r.u32() for _ in range(count)]
    r.done('VATR')

    def vectors(data, names_):
        if len(data) != count * len(names_):
            sys.exit('voice vector chunk has the wrong size')
        return {n: list(data[i * count:(i + 1) * count]) for i, n in enumerate(names_)}

    v = {'count': count, 'names': names, 'attrs': attrs}
    v.update(vectors(c['VPRM'], ['F1', 'F2', 'F3', 'A1', 'A2', 'A3', 'Voicing', 'Rank', 'Weight',
                                 'TransitionIn', 'TransitionOut', 'Mouth']))
    v.update(vectors(c['VALT'], ['AltF1', 'AltF2', 'AltF3']))
    v.update(vectors(c['VDUR'], ['Stressed', 'Unstressed']))
    v['Gain'] = list(c['VGAN'])
    v['Wave'] = list(c['VWAV'])
    v['Amp'] = list(c['VAMP'])
    v['AllophoneRules'], tests1 = rules(c['VRL1'], 0)
    v['FrameRules'], tests2 = rules(c['VRL2'], len(tests1))
    v['RuleTests'] = tests1 + tests2
    r = Reader(c['VFRI'])
    fricatives, length = r.u16(), r.u16()
    v['Fricatives'] = [list(r.take(length)) for _ in range(fricatives)]
    r.done('VFRI')
    return v


# --- writing ---------------------------------------------------------------

def body(source, declaration):
    """The span of an array's body: from after `declaration ... {\\n` to before `};`."""
    at = source.find(declaration)
    if at < 0:
        sys.exit(f'{declaration} not found')
    begin = source.index('{\n', at) + 2
    return begin, source.index('\n};', begin) + 1


def width(text):
    """How many values the first row of an existing body holds."""
    return len([v for v in text.split('\n', 1)[0].split(',') if v.strip()])


def numbers(values, per_row, indent='    '):
    return ''.join(indent + ', '.join(str(v) for v in values[at:at + per_row]) + ',\n'
                   for at in range(0, len(values), per_row))


def put(source, declaration, render):
    begin, end = body(source, declaration)
    return source[:begin] + render(source[begin:end]) + source[end:]


def flat(source, declaration, values):
    return put(source, declaration, lambda old: numbers(values, width(old)))


def structs(source, declaration, rows):
    return put(source, declaration, lambda old: ''.join(
        '    { ' + ', '.join(str(v) for v in row) + ' },\n' for row in rows))


def strings(source, declaration, values, per_row=None):
    def render(old):
        n = per_row or len(re.findall(r'"[^"]*"', old.split('\n', 1)[0]))
        quoted = [f'"{v}"' for v in values]
        return ''.join('    ' + ', '.join(quoted[at:at + n]) + ',\n' for at in range(0, len(quoted), n))
    return put(source, declaration, render)


def nested(source, declaration, tables):
    def render(old):
        inner = old.split('{\n', 1)[1]
        n = len([v for v in inner.split('\n', 1)[0].split(',') if v.strip()])
        return ''.join('    {\n' + numbers(t, n, '        ') + '    },\n' for t in tables)
    return put(source, declaration, render)


def scalar(source, pattern, value):
    out, n = re.subn(pattern, lambda m: m.group(1) + str(value), source)
    if n != 1:
        sys.exit(f'{pattern} not found exactly once')
    return out


def write_translator(source, t):
    pool, offsets = bytearray(), {}

    def intern(s):
        if s not in offsets:
            offsets[s] = len(pool)
            pool.extend(s + b'\0')
        return offsets[s]

    table = [(intern(a), intern(b), intern(c), intern(d), term)
             for bucket in t['buckets'] for a, b, c, d, term in bucket]
    source = flat(source, 'const uint16_t SCTransClasses[128]', t['classes'])
    source = re.sub(r'const char SCTransStrings\[\d+\]', f'const char SCTransStrings[{len(pool)}]', source)
    source = flat(source, 'const char SCTransStrings[', list(pool))
    source = structs(source, 'const struct SCTransRule SCTransRules[]', table)
    source = scalar(source, r'(const uint16_t SCTransRuleCount = )\d+', len(table))
    firsts, first = [], 0
    for bucket in t['buckets']:
        firsts.append((first, len(bucket)))
        first += len(bucket)
    source = structs(source, 'const struct SCTransBucket SCTransBuckets[28]', firsts)
    source = scalar(source, r'(const char SCTransWildcards\[\] = )"[^"]*"', '"' + t['wildcards'].decode('latin-1') + '"')
    source = strings(source, 'const char SCTransVowels[][3]', [v.decode('latin-1') for v in t['vowels']])
    source = scalar(source, r'(const uint8_t SCTransVowelCount = )\d+', len(t['vowels']))
    return re.sub(
        r'(SCTransClasses, SCTransStrings, SCTransRules, SCTransBuckets,\n    )\d+(, SCTransWildcards, SCTransVowels, )\d+, \d+',
        rf'\g<1>{len(table)}\g<2>{len(t["vowels"])}, {t["force_stress"]}', source)


def write_voice(data_c, voice_c, header, v):
    data_c = strings(data_c, 'const char SCVoiceNames[SC_VOICE_COUNT][3]', v['names'], per_row=1)
    data_c = flat(data_c, 'const uint32_t SCVoiceAttrs[', v['attrs'])
    for name in ['F1', 'F2', 'F3', 'A1', 'A2', 'A3', 'Voicing', 'Mouth', 'AltF1', 'AltF2', 'AltF3',
                 'Stressed', 'Unstressed']:
        data_c = flat(data_c, f'const uint8_t SCVoice{name}[', v[name])
    data_c = nested(data_c, 'const uint8_t SCVoiceFricatives[', v['Fricatives'])
    for name in ['Rank', 'Weight', 'TransitionIn', 'TransitionOut', 'Gain', 'Wave', 'Amp']:
        voice_c = flat(voice_c, f'const uint8_t SCVoice{name}[', v[name])
    voice_c = structs(voice_c, 'const struct SCRewriteRule SCVoiceAllophoneRules[]', v['AllophoneRules'])
    voice_c = scalar(voice_c, r'(const uint16_t SCVoiceAllophoneRuleCount = )\d+', len(v['AllophoneRules']))
    voice_c = structs(voice_c, 'const struct SCRewriteRule SCVoiceFrameRules[]', v['FrameRules'])
    voice_c = scalar(voice_c, r'(const uint16_t SCVoiceFrameRuleCount = )\d+', len(v['FrameRules']))
    voice_c = re.sub(r'const uint8_t SCVoiceRuleTests\[\d+\]', f'const uint8_t SCVoiceRuleTests[{len(v["RuleTests"])}]', voice_c)
    voice_c = flat(voice_c, 'const uint8_t SCVoiceRuleTests[', v['RuleTests'])
    voice_c = scalar(voice_c, r'(const uint16_t SCVoiceRuleTestCount = )\d+', len(v['RuleTests']))
    for macro, value in [('SC_VOICE_COUNT', v['count']),
                         ('SC_VOICE_FRICATIVE_COUNT', len(v['Fricatives'])),
                         ('SC_VOICE_FRICATIVE_LENGTH', len(v['Fricatives'][0])),
                         ('SC_VOICE_ALLOPHONE_RULE_COUNT', len(v['AllophoneRules'])),
                         ('SC_VOICE_FRAME_RULE_COUNT', len(v['FrameRules'])),
                         ('SC_VOICE_RULE_TEST_COUNT', len(v['RuleTests']))]:
        header = scalar(header, rf'(#define {macro} )\d+', value)
    return data_c, voice_c, header


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    c = chunks(open(sys.argv[1], 'rb').read())
    here = os.path.dirname(os.path.abspath(__file__))
    paths = [os.path.join(here, f) for f in ('speech_data.c', 'speech_voice.c', 'speech_data.h')]
    data_c, voice_c, header = (open(p).read() for p in paths)
    t = translator(c['LTRS'])
    v = voice(c)
    data_c = write_translator(data_c, t)
    data_c, voice_c, header = write_voice(data_c, voice_c, header, v)
    for path, text in zip(paths, (data_c, voice_c, header)):
        with open(path, 'w') as f:
            f.write(text)
    rules = sum(len(b) for b in t['buckets'])
    print(f'translator: {rules} rules; voice: {v["count"]} phonemes, '
          f'{len(v["AllophoneRules"])} + {len(v["FrameRules"])} rewrite rules')


if __name__ == '__main__':
    main()
