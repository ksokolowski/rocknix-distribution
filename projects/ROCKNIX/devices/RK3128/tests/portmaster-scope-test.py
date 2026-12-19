#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""PortMaster's GUI runs in games.slice, like games.

ES starts PortMaster as a tool (`Start PortMaster.sh` through /usr/bin/run),
not through runemu, so nothing ran in games.slice. On the A12 (2026-12-05)
a12-controls took that for the ES menu: the screen went dark after five
minutes without a press while PortMaster's first start of a new version
took three, and it looked hung. start_portmaster.sh now starts PortMaster.sh
in its own games.slice scope when systemd runs, and directly otherwise.
"""
import os
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[5]
script = (root / "projects/ROCKNIX/packages/apps/portmaster/scripts/start_portmaster.sh").read_text()

body = re.search(r"^function portmaster_scope\(\) \{\n.*?^\}\n", script, re.M | re.S)
assert body, "start_portmaster.sh defines portmaster_scope()"
assert re.search(r"^portmaster_scope \./PortMaster\.sh 2>/dev/null$", script, re.M), "PortMaster.sh starts through it"
assert not re.search(r"^\./PortMaster\.sh", script, re.M), "no direct start left"


def run(systemd):
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t)
        log = tmp / "log"
        (tmp / "systemd-run").write_text(f'#!/bin/sh\necho "systemd-run $*" >> {log}\n')
        (tmp / "systemd-run").chmod(0o755)
        (tmp / "target").write_text(f'#!/bin/sh\necho "direct $*" >> {log}\n')
        (tmp / "target").chmod(0o755)
        marker = tmp / "systemd" if systemd else tmp / "absent"
        if systemd:
            marker.mkdir()
        fn = body[0].replace("/run/systemd/system", str(marker))
        subprocess.run(["bash", "-c", fn + f'portmaster_scope {tmp}/target arg'], check=True,
                       env=dict(os.environ, PATH=f"{tmp}:{os.environ['PATH']}"))
        return log.read_text()


out = run(True)
assert out.startswith("systemd-run --scope") and "--slice=games.slice" in out, out
assert re.search(r"--unit=portmaster-\d+", out) and out.rstrip().endswith("/target arg"), out
assert run(False).strip().startswith("direct arg"), "without systemd it starts directly"
print("portmaster scope: ok (games.slice scope under systemd, direct otherwise)")
