#!/usr/bin/env python3
"""make-cold.py <profdata> <generated folder> <llvm-profdata>: writes port/legaia2.cold's text, the translated files that hardly run.

Each of them did less than 0.03 % of all the translated code's work in the play that port/make-profile.sh counted. build.sh compiles
them quickly (ps2-native-recomp/cmake/cold.cmake). The names are addresses in the game's program, nothing from the disc.
"""
import os, re, subprocess, sys

profile, generated, tool = sys.argv[1:4]
units = sorted(f[:-4] for f in os.listdir(generated) if re.fullmatch(r'unit_[0-9A-F]{4}\.cpp', f))
counts, name = {}, ''
shown = subprocess.run([tool, 'show', '--all-functions', '--counts', profile], capture_output=True, text=True, check=True).stdout
for line in shown.splitlines():
    if re.match(r'  \S', line):
        name = line.strip()
    elif 'Block counts:' in line or 'Function count:' in line:
        unit = re.search(r'unit_[0-9A-F]{4}|legaia2/vu\d_\d+', name)
        if unit:
            counts[unit[0]] = counts.get(unit[0], 0) + sum(int(n) for n in re.findall(r'\d+', line.split(':', 1)[1]))
total = sum(counts.values())
if not total:
    sys.exit('no counts of translated code in ' + profile)
cold = [u for u in units if counts.get(u, 0) < total * 0.0003]
print('# Translated files that hardly run (port/make-cold.py): %d of %d, together %.2f %% of the work counted in play.' % (
    len(cold), len(units), 100 * sum(counts.get(u, 0) for u in cold) / total))
print('\n'.join(cold))
