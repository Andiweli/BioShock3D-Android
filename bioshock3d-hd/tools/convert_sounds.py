#!/usr/bin/env python3
"""
Extracts all sounds from the game archives (bio*.dat) and stores them as Android
playable files in app/src/main/assets/snd/:
  QCP (Qualcomm PureVoice)  -> s_<fnv1a32>.ogg   (needs ffmpeg with libvorbis)
  MIDI                      -> s_<fnv1a32>.mid   (copied 1:1)
The runtime computes the same FNV-1a hash over the buffer the game passes to
ISoundPlayer and plays the matching file.
"""
import glob, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.join(HERE, '..', 'app', 'src', 'main', 'assets', 'game')
OUT = os.path.join(HERE, '..', 'app', 'src', 'main', 'assets', 'snd')

def fnv1a(b):
    h = 0x811c9dc5
    for x in b:
        h ^= x
        h = (h * 0x01000193) & 0xffffffff
    return h

def parse(fn):
    d = open(fn, 'rb').read()
    ver, x, cnt = struct.unpack_from('<HHI', d, 0)
    p = 8
    ents = []
    for _ in range(cnt):
        id_, pad, fl, nl = struct.unpack_from('<IHII', d, p); p += 14
        name = d[p:p + nl].decode('latin1'); p += nl
        off = struct.unpack_from('<I', d, p)[0]; p += 4
        ents.append((name, off))
    offs = sorted(set(o for _, o in ents)) + [len(d)]
    for name, off in ents:
        end = offs[offs.index(off) + 1]
        yield name, d[off + 8:end]          # 8 byte entry header is not passed to the player

def main():
    os.makedirs(OUT, exist_ok=True)
    seen = {}
    for fn in sorted(glob.glob(os.path.join(GAME, 'bio*.dat'))):
        for name, data in parse(fn):
            ext = name.rsplit('.', 1)[-1].lower()
            if ext not in ('qcp', 'mid'):
                continue
            h = fnv1a(data)
            if h in seen:
                continue
            seen[h] = name
            if ext == 'mid':
                open(os.path.join(OUT, 's_%08x.mid' % h), 'wb').write(data)
                continue
            with tempfile.NamedTemporaryFile(suffix='.qcp', delete=False) as t:
                t.write(data)
                tmp = t.name
            out = os.path.join(OUT, 's_%08x.ogg' % h)
            r = subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', tmp, '-ac', '1', '-ar', '22050',
                                '-c:a', 'libvorbis', '-q:a', '3', out])
            os.unlink(tmp)
            if r.returncode != 0:
                print('conversion failed:', name, file=sys.stderr)
    with open(os.path.join(OUT, 'index.txt'), 'w') as f:
        for h, n in sorted(seen.items(), key=lambda kv: kv[1]):
            f.write('s_%08x  %s\n' % (h, n))
    print('%d sounds written to %s' % (len(seen), OUT))

if __name__ == '__main__':
    main()
