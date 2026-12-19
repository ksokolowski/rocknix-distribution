#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""PortMaster ports on 32-bit ARM run the armhf gptokeyb (test 121).

PortMaster's self-update unpacks an aarch64 `gptokeyb` and `gptokeyb2`
over the armhf copies start_portmaster.sh made, so ports started after an
update had no gptokeyb and Select+Start could not close them. control.txt,
sourced by every port, puts the armhf builds back under the plain names
(port scripts end with `kill -9 $(pidof gptokeyb)`, so the name must stay).
Run the armhf block of control.txt against a temporary PortMaster folder.
"""
import os
import pathlib
import re
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[5]
control = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else \
    root / "projects/ROCKNIX/packages/apps/portmaster/sources/control.txt"
text = control.read_text()
block = re.search(r'^if \[ "\$\{DEVICE_ARCH\}" = "armhf" \]; then\n.*?^fi\n', text, re.M | re.S)
assert block, "control.txt has no armhf gptokeyb block"
assert re.search(r'^GPTOKEYB="\$ESUDO \$controlfolder/gptokeyb \$ESUDOKILL"$', text, re.M), \
    "GPTOKEYB must start the plain gptokeyb name"


def run(arch, files):
    with tempfile.TemporaryDirectory() as d:
        for name, data in files.items():
            pathlib.Path(d, name).write_bytes(data)
            os.chmod(pathlib.Path(d, name), 0o644)
        script = f'controlfolder="{d}"; DEVICE_ARCH={arch}\n' + block[0]
        subprocess.run(["bash", "-c", script], check=True)
        return {p.name: (p.read_bytes(), os.access(p, os.X_OK)) for p in pathlib.Path(d).iterdir()}


updated = {"gptokeyb": b"aarch64", "gptokeyb.armhf": b"armhf",
           "gptokeyb2": b"aarch64-2", "gptokeyb2.armhf": b"armhf-2"}
out = run("armhf", updated)
assert out["gptokeyb"] == (b"armhf", True), out["gptokeyb"]
assert out["gptokeyb2"] == (b"armhf-2", True), out["gptokeyb2"]

out = run("aarch64", updated)
assert out["gptokeyb"][0] == b"aarch64" and out["gptokeyb2"][0] == b"aarch64-2", out

out = run("armhf", {"gptokeyb": b"only"})
assert out == {"gptokeyb": (b"only", False)}, out

out = run("armhf", {"gptokeyb": b"armhf", "gptokeyb.armhf": b"armhf"})
assert out["gptokeyb"] == (b"armhf", False), "an identical copy is left alone"

print("portmaster-gptokeyb-test: OK")
