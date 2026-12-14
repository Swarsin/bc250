"""Deterministic long-context text for Qwen4 sweeps and needle retrieval tests.

Filler is varied, seeded, log-style prose (no repeated blocks, so MTP and caching are not
flattered). Needles are project launch codes planted at fixed fractional depths.
  python3 haystack.py raw OUT CHARS          raw text for q36-bench --prompt-file
"""
import random, sys

NAMES = ['Hana Petrov', 'Omar Lindqvist', 'Ines Okafor', 'Tomas Reyes', 'Yuki Brandt', 'Ravi Moreau',
         'Lena Vasquez', 'Pavel Osei', 'Mira Halvorsen', 'Kofi Tanaka', 'Sofia Novak', 'Arjun Keller',
         'Elif Duarte', 'Bruno Achebe', 'Nora Castillo', 'Felix Ivanova', 'Amara Lund', 'Jonah Ferreira']
PLACES = ['Dock 7', 'the north warehouse', 'the glassworks', 'the old signal tower', 'Pier 3', 'the rope yard',
          'the cold store', 'the river lock', 'the tram depot', 'the salt barn', 'the ferry office',
          'the lamp workshop', 'the customs shed', 'the hill reservoir', 'the archive basement']
OBJECTS = ['pump', 'crane', 'boiler', 'conveyor', 'lantern array', 'bell frame', 'loading ramp', 'generator',
           'gate winch', 'water filter', 'clock mechanism', 'cable drum', 'ventilation fan', 'scale']
PARTS = ['bearing', 'gasket', 'drive belt', 'hinge', 'valve seat', 'pressure gauge', 'fuse block', 'chain',
         'brake pad', 'seal ring', 'spring', 'switch plate', 'pulley', 'coupling']
STATES = ['slightly worn', 'loose', 'corroded at the edge', 'in good order', 'noisy under load', 'cracked',
          'freshly greased', 'misaligned by a few millimetres', 'warm to the touch', 'stiff in cold weather']
ACTIONS = ['logged a work order', 'ordered a replacement', 'tightened the fittings', 'tested it twice',
           'photographed the damage', 'called the supplier', 'cleaned the housing', 'left a note for the night shift',
           'measured the clearance', 'marked it with yellow tape']
WEATHER = ['under a gray sky', 'in light rain', 'while fog rolled in from the bay', 'on a bright cold morning',
           'during a gusty afternoon', 'after a quiet sunset', 'in steady drizzle', 'under a pale winter sun']
EXTRAS = ['The canteen ran out of lentil soup again.', 'A delivery van blocked the side gate for an hour.',
          'Someone repainted the safety lines near the stairs.', 'The radio played old harbour songs all shift.',
          'Two gulls fought over a sandwich on the roof.', 'The tide was higher than the almanac predicted.',
          'A trainee asked about the history of the building.', 'The heating in the office failed briefly.',
          'Visitors from the regional council toured the site.', 'The coffee machine was finally repaired.']
PROJECTS = ['Juniper', 'Basalt', 'Heron', 'Quartz', 'Lantern', 'Meridian', 'Saffron', 'Tundra', 'Cobalt',
            'Willow', 'Orchid', 'Falcon']

def code(rng):
    return f"{rng.randint(1000, 9999)}-{rng.choice('ABCDEFGHJKLMNPQRSTUVWXYZ')}{rng.choice('ABCDEFGHJKLMNPQRSTUVWXYZ')}"

def entry(rng, n):
    a, b = rng.sample(NAMES, 2)
    s = (f"Entry {n}: {a} inspected the {rng.choice(OBJECTS)} at {rng.choice(PLACES)} {rng.choice(WEATHER)} and "
         f"found the {rng.choice(PARTS)} {rng.choice(STATES)}; {b} {rng.choice(ACTIONS)} before "
         f"{rng.randint(6, 22):02d}:{rng.choice(['00', '15', '30', '45'])}.")
    if rng.random() < 0.35:
        s += ' ' + rng.choice(EXTRAS)
    if rng.random() < 0.2:
        s += f" Crate {rng.randint(100, 9999)} was moved from {rng.choice(PLACES)} to {rng.choice(PLACES)}."
    return s

def filler(chars, seed=20261214, start=1):
    rng = random.Random(seed)
    out, n, size = [], start, 0
    while size < chars:
        para = ' '.join(entry(rng, n + i) for i in range(rng.randint(3, 6)))
        n += para.count('Entry ')
        out.append(para)
        size += len(para) + 2
    return out, n

def needle_doc(chars, depths=(0.1, 0.5, 0.9), seed=7):
    """Return (text, answers): 12 project codes, the asked three at `depths`, others spread evenly."""
    rng = random.Random(seed)
    codes = {p: code(rng) for p in PROJECTS}
    paras, _ = filler(chars, seed=seed*1000 + 3)
    asked = PROJECTS[:len(depths)]
    placements = {p: d for p, d in zip(asked, depths)}
    others = PROJECTS[len(depths):]
    for i, p in enumerate(others):
        placements[p] = (i + 0.5)/len(others)
    for p, d in sorted(placements.items(), key=lambda kv: -kv[1]):
        idx = min(len(paras) - 1, int(d*len(paras)))
        paras.insert(idx, f"Security notice: the launch code for project {p} is {codes[p]}. Keep it with the shift log.")
    return '\n\n'.join(paras), {p: codes[p] for p in asked}

if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == 'raw':
        paras, _ = filler(int(sys.argv[3]))
        with open(sys.argv[2], 'x') as f:
            f.write('\n\n'.join(paras))
    else:
        sys.exit(__doc__)
