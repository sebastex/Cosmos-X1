"""Reads the INSPECT lines of a run (ab.py test `inspect`) and prints, per inspected word, a tick-by-tick table of the
whole path: input, mode (1 = learned links muted), surprise, active voxel share per field (I M R O = Input, Memory,
Reasoning, Output slices), learned share of each field's input, closeness of each field to the word's own state,
the mouth's overlap with the word's shape, with each of its letters in order, and the mouth's strongest letter.
Then a short diagnosis per word: where the signal is lost.
    python tools/ab/inspect_view.py RESULT_TXT [--every N]
"""
import json
import sys


def rows(path):
    return [json.loads(l.split(' ', 1)[1]) for l in open(path, errors='replace') if l.startswith('INSPECT ')]


def fmt(a, n=2):
    return ' '.join(f'{x:.{n}f}' for x in a)


def main(path, every=1):
    by = {}
    for r in rows(path):
        by.setdefault((r['word'], r['kind']), []).append(r)
    for (w, kind), rs in by.items():
        print(f'\n=== {w} ({kind}) ===')
        print(f"{'t':>3} {'in':>2} {'mode':>4} {'sur':>4} | {'voxels active I M R O':>23} | {'learned share I M R O':>23} | "
              f"{'close to own I M R O':>23} | mouth word | letters ({w}) | top")
        for r in rs:
            if r['t'] % every and r['in'] in ('', '#'):
                continue
            print(f"{r['t']:>3} {r['in'] or '.':>2} {r['mode']:.2f} {r['sur']:.2f} | {fmt(r['vox'], 3):>23} | "
                  f"{fmt(r['learned_share']):>23} | {fmt(r['ref']):>23} | {r['mouth_word']:.3f}      | "
                  f"{fmt(r['letters'])} | {r['top'][0][0]} {r['top'][0][1]:.2f}")
        # diagnosis: where does the signal die?
        after = [r for r in rs if r['in'] == '']
        heard = [r for r in rs if r['in'] != '']
        if not after or not heard:
            continue
        peak_mouth = max(r['mouth_word'] for r in rs)
        last = after[-1]
        print(f"  -> peak mouth match {peak_mouth:.3f}; Output field closeness after input: {after[0]['ref'][3]:.2f} -> "
              f"{last['ref'][3]:.2f}; learned share in silence (I M R O): {fmt(after[min(5, len(after) - 1)]['learned_share'])}; "
              f"mode in silence {after[min(5, len(after) - 1)]['mode']:.2f}")
        if kind in ('plan', 'hear') and len(w) > 1:
            first = [r['letters'][0] for r in after[:10]]
            rest = [max(r['letters'][1:]) if len(r['letters']) > 1 else 0 for r in after[:10]]
            print(f"  -> letter plan in the 10 ticks after: first letter {max(first):.2f}, best other letter {max(rest):.2f}")


if __name__ == '__main__':
    a = sys.argv[1:]
    every = int(a[a.index('--every') + 1]) if '--every' in a else 1
    main(a[0], every)
