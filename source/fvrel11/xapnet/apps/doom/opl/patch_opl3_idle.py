#!/usr/bin/env python3
"""0179: skip silent OPL operators in Nuked OPL3 (Chocolate Doom 3.1.0 opl3.c).

An operator whose key is off and whose envelope is fully released (eg_rout 0x1ff)
outputs nothing; its envelope and phase do not change until the next key-on, and a
key-on resets the phase anyway. Doom's music uses at most 18 of the 36 operators and
usually fewer, so most of the per-sample work goes away. Output differs only by the
-1/0 LSB a released operator can still produce.
跳過已靜音的 OPL 運算子（key off 且包絡已釋放完），省下大部分每取樣運算。
"""
import re, sys
p = sys.argv[1]
s = open(p).read()
helper = '''
/* XDOS 0179: idle operators are skipped (see patch_opl3_idle.py). */
static void OPL3_ProcessSlot(opl3_slot *slot)
{
    if (!slot->key && slot->eg_gen == envelope_gen_num_release && slot->eg_rout == 0x1ff)
    {
        slot->out = 0;
        slot->prout = 0;
        slot->fbmod = 0;
        slot->eg_out = 0x1ff;
        return;
    }
    OPL3_SlotCalcFB(slot);
    OPL3_EnvelopeCalc(slot);
    OPL3_PhaseGenerate(slot);
    OPL3_SlotGenerate(slot);
}

void OPL3_Generate(opl3_chip *chip, Bit16s *buf)
'''
assert s.count('void OPL3_Generate(opl3_chip *chip, Bit16s *buf)\n') == 1
s = s.replace('void OPL3_Generate(opl3_chip *chip, Bit16s *buf)\n', helper.lstrip('\n'), 1)
block = re.compile(r'OPL3_SlotCalcFB\(&chip->slot\[ii\]\);\s*OPL3_EnvelopeCalc\(&chip->slot\[ii\]\);\s*'
                   r'OPL3_PhaseGenerate\(&chip->slot\[ii\]\);\s*OPL3_SlotGenerate\(&chip->slot\[ii\]\);')
s, n = block.subn('OPL3_ProcessSlot(&chip->slot[ii]);', s)
assert n == 4, n
open(p, 'w').write(s)
print('opl3.c: idle-operator skip applied')
