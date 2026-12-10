#!/usr/bin/env python3
"""Build the front-panel emulator: the firmware's UI, mixer and command code
compiled to WebAssembly with clang (no Emscripten or wasi-libc needed), embedded
in one self-contained page at docs/emulator/index.html.

Run: python3 tools/make_emulator.py
"""
import base64
import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = ["emu/emu.c", "src/ui/ui.c", "src/ui/gfx.c", "src/ui/fonts.c", "src/mixer.c", "src/control.c", "src/cec.c"]


def main():
    out_dir = os.path.join(ROOT, "docs", "emulator")
    os.makedirs(out_dir, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        wasm = os.path.join(tmp, "mixer.wasm")
        cmd = ["clang", "--target=wasm32", "-O2", "-ffreestanding", "-nostdlibinc", "-nostdlib",
               "-isystem", "emu/libc", "-I", "emu/host", "-I", "src",
               "-Wall", "-Wno-unused-function",
               "-Wl,--no-entry", "-Wl,--export-dynamic", "-Wl,--allow-undefined",
               "-Wl,-z,stack-size=131072", "-o", wasm] + SOURCES
        subprocess.run(cmd, cwd=ROOT, check=True)
        data = open(wasm, "rb").read()
    page = open(os.path.join(ROOT, "emu", "page.html")).read()
    page = page.replace("@@WASM@@", base64.b64encode(data).decode())
    path = os.path.join(out_dir, "index.html")
    with open(path, "w") as f:
        f.write(page)
    print(f"wrote {os.path.relpath(path, ROOT)} ({len(data)} bytes of wasm)")


if __name__ == "__main__":
    main()
