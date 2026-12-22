#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# The FM-1 in a browser: compiles the app (firmware/src/dinghy.c) to WebAssembly with web/web.c in place of the
# hardware, and writes web/bang.wasm and web/emulator-built.html (the page with the module inside: one file, opens
# from anywhere). Needs clang with the wasm32 target and wasm-ld (Ubuntu: apt install clang lld).
set -e
cd "$(dirname "$0")/.."
clang --target=wasm32 -O2 -nostdlib -ffreestanding -fno-builtin -Wall -Wno-unused-function -Wno-missing-field-initializers \
    -DDINGHY_WEB -DAPP_VER='"web"' -Ifirmware/hal -Ifirmware/src -Ifirmware/gen \
    -Wl,--no-entry -Wl,--export-memory -Wl,-z,stack-size=262144 -Wl,--initial-memory=4194304 \
    -o web/bang.wasm firmware/src/dinghy.c
python3 - <<'PY'
import base64, pathlib
w = base64.b64encode(pathlib.Path("web/bang.wasm").read_bytes()).decode()
page = pathlib.Path("web/emulator.html").read_text()
pathlib.Path("web/emulator-built.html").write_text(page.replace("/*@WASM@*/", w))
print("web/bang.wasm", len(w) * 3 // 4, "B -> web/emulator-built.html")
PY
