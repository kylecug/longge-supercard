#!/usr/bin/env python3
#
# Builds res/pinyin.bin: the first letter of the pinyin of the CJK characters U+4E00 .. U+9FFF, one
# byte each ('A'..'Z', 0 if it has none). The XMB menu jumps through the lists by the first letter of
# the names with it (L/R). The output is committed, so the build does not need pypinyin.
#
# Usage: pinyin-table.py <output file>     (needs pypinyin)

import sys
from pypinyin import pinyin, Style

FIRST, LAST = 0x4E00, 0x9FFF
out = bytearray()
for cp in range(FIRST, LAST + 1):
    p = pinyin(chr(cp), style=Style.NORMAL, errors=lambda c: ["?"], strict=False)
    letter = p[0][0][:1].upper() if p and p[0] and p[0][0] else ""
    out.append(ord(letter) if "A" <= letter <= "Z" else 0)
open(sys.argv[1], "wb").write(out)
