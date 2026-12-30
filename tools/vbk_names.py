#!/usr/bin/env python3
"""Names of the game's sounds.

  vbk_names.py list <game/AUDIO>            every sound of every bank: bank, name, bytes, rate
  vbk_names.py log  <game/AUDIO> <run.log>  the sounds a run started (GT_SNDLOG=1), counted by name

A bank (*.vbk, magic KNBV) holds its sounds as 'VAGp' records: size at +12 and rate at +16 (big endian), the
name at +32 (16 bytes). GT_SNDLOG=1 (runtime/src/dsound.c) prints 16 data bytes of every buffer that starts to
play; those bytes are searched in the banks to find the name.
"""
import collections, glob, os, re, struct, sys


def banks(folder):
    return {os.path.basename(f)[:-4]: open(f, 'rb').read() for f in sorted(glob.glob(os.path.join(folder, '*.vbk')))}


def records(d):
    for m in re.finditer(b'VAGp', d):
        o = m.start()
        size, rate = struct.unpack('>II', d[o + 12:o + 20])
        yield o, d[o + 32:o + 48].split(b'\0')[0].decode('latin1'), size, rate


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ('list', 'log'):
        sys.exit(__doc__)
    bk = banks(sys.argv[2])
    if sys.argv[1] == 'list':
        print('bank\tname\tbytes\trate')
        for b, d in bk.items():
            for _, name, size, rate in records(d):
                print('%s\t%s\t%d\t%d' % (b, name, size, rate))
        return
    count = collections.Counter()
    for line in open(sys.argv[3], 'rb'):
        m = re.search(rb'\[snd\] (\d+) Hz (\d+) bytes vol (-?\d+) loop (\d)(?: group \d)? : ([0-9a-f]{32})', line)
        if not m:
            continue
        key, name = bytes.fromhex(m.group(5).decode()), '? (a stream or a sound not in the banks)'
        for b, d in bk.items():
            p = d.find(key)
            if p >= 0:
                o = d.rfind(b'VAGp', 0, p)
                name = '%s/%s' % (b, d[o + 32:o + 48].split(b'\0')[0].decode('latin1'))
                break
        count[(name, int(m.group(1)), 'loop' if m.group(4) == b'1' else 'once')] += 1
    for (name, rate, loop), n in count.most_common():
        print('%4d  %-28s %6d Hz  %s' % (n, name, rate, loop))


if __name__ == '__main__':
    main()
