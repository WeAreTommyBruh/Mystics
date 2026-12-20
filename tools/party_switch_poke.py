#!/usr/bin/env python3
"""Build a PS2_POKE string that swaps battle place PLACE for character CHAR
(data only: list, battle stat block, unit name and HP/MP; the 3D model stays).
Usage: party_switch_poke.py <state file> <frame> <place 0-2> <char 0-4>
Unit base 0x53D4A0 is what the Avalon quick state holds in *(0x49F018);
read it from the state for others."""
import sys, struct
st, frame, place, ch = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
d = open(st, 'rb').read()[0x5C4:0x5C4 + (32 << 20)]
h = lambda a: struct.unpack_from('<H', d, a)[0]
ub = struct.unpack_from('<I', d, 0x49F018)[0] & 0x1FFFFFF
t = 0x3FB7B0 + ch * 0x48          # character status table (HP/MP/stats/status)
rec = 0x3FDCA8 + ch * 0x1D8       # party record (level, EXP, name)
lvl = d[rec + 0x1AA]
mxhp, hp, mxmp, mp, a, b, c, dd, e, f, g, hh = [h(t + o) for o in range(0x20, 0x38, 2)]
row = lambda x, y: [lvl, x, y, hh, a, b, c, (b + c) // 2, dd, e, f, g, 100]
blk = b''.join(struct.pack('<I', v) for v in row(mxhp, mxmp) + row(hp, mp))
blk += b'\0' * (0x74 - len(blk)) + d[t:t + 0x20]
U = ub + place * 0x1560
pk = lambda a, bs: '%d:%x:%s' % (frame, a, bs.hex())
print(';'.join([pk(0x314808 + 4 * place, struct.pack('<i', ch)),
                pk(0x417528 + 0xB0 * place, blk),
                pk(U + 0x1308, d[rec + 0x1AC:rec + 0x1B4]),
                pk(U + 0x1460, struct.pack('<4I', hp, mp, hp, mp))]))
