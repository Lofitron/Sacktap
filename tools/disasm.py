#!/usr/bin/env python3
"""Debug disassembler: dis.py <file> <base_hex> <addr_hex> <count> [thumb|arm]"""
import sys, capstone
f, base, addr, n = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16), int(sys.argv[4])
thumb = len(sys.argv) < 6 or sys.argv[5] == 'thumb'
data = open(f, 'rb').read()
md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB if thumb else capstone.CS_MODE_ARM)
off = addr - base
for i, ins in enumerate(md.disasm(data[off:off + n * 4], addr)):
    if i >= n: break
    print(f"{ins.address:08X}: {ins.bytes.hex():10} {ins.mnemonic} {ins.op_str}")
