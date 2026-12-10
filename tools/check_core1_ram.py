#!/usr/bin/env python3
"""Check that the core-1 audio code only touches RAM.

Disassembles each function reachable from core1_main and engine_tick and fails if any of them:
  * lives outside SRAM,
  * branches/calls to code outside SRAM, or
  * has a literal-pool word pointing into flash (XIP), i.e. reads const data from flash.

Usage: check_core1_ram.py <objdump> <elf>
"""
import re
import subprocess
import sys

ROOTS = ["core1_main", "engine_tick"]   # thread mode, and the SysTick handler
SRAM = (0x20000000, 0x20082000)
FLASH = (0x10000000, 0x11000000)


def main():
    objdump, elf = sys.argv[1], sys.argv[2]
    dis = subprocess.run([objdump, "-d", "--no-show-raw-insn", elf],
                         capture_output=True, text=True, check=True).stdout
    funcs = {}
    cur = None
    for line in dis.splitlines():
        m = re.match(r"^([0-9a-f]{8}) <(.+)>:$", line)
        if m:
            cur = m.group(2)
            funcs[cur] = {"addr": int(m.group(1), 16), "lines": []}
        elif cur:
            funcs[cur]["lines"].append(line)

    ok = True
    seen, todo = set(), list(ROOTS)
    while todo:
        name = todo.pop()
        if name in seen:
            continue
        seen.add(name)
        f = funcs.get(name)
        if f is None:
            print(f"FAIL: {name} not found")
            ok = False
            continue
        if not SRAM[0] <= f["addr"] < SRAM[1]:
            print(f"FAIL: {name} is at 0x{f['addr']:08x} (not SRAM)")
            ok = False
        for line in f["lines"]:
            b = re.search(r"\s(bl|blx|b(?:\.w)?)\s+([0-9a-f]+) <([^>+]+)", line)
            if b:
                target, tname = int(b.group(2), 16), b.group(3)
                if tname != name:
                    if not SRAM[0] <= target < SRAM[1]:
                        print(f"FAIL: {name} calls {tname} at 0x{target:08x} (not SRAM)")
                        ok = False
                    elif b.group(1) in ("bl", "blx"):
                        todo.append(tname)
            w = re.search(r"\.word\s+0x([0-9a-f]{8})", line)
            if w:
                val = int(w.group(1), 16)
                if FLASH[0] <= val < FLASH[1]:
                    print(f"FAIL: {name} literal 0x{val:08x} points into flash")
                    ok = False
    print(("PASS" if ok else "FAIL") + ": checked " + ", ".join(sorted(seen)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
