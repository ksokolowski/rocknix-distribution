#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Cards set up before the menu policy move to schedutil once.

The ES menu runs schedutil, games performance (owner 2026-10-25, test 77).
New cards get system.cpugovernor=schedutil from the image. Before that,
008-perfmode wrote "performance" on first boot (the A12 kernel has no
ondemand), and the A13's card still had it on 2026-12-05. The RK3128
governor quirk switches a stored "performance" to schedutil once and leaves
a marker, so a later choice in ES stays. Other values are never touched.
The quirk runs before 008-perfmode (platform quirks come first).
"""
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[5]
quirk = (root / "projects/ROCKNIX/packages/hardware/quirks/platforms/RK3128/010-governors").read_text()
functions = (root / "projects/ROCKNIX/packages/rocknix/profile.d/001-functions").read_text()
get_setting = re.search(r"^function get_setting\(\) \{\n.*?^\}\n", functions, re.M | re.S)[0]

body = re.search(r"^function a12_menu_governor_migration\(\) \{\n.*?^\}\n", quirk, re.M | re.S)
assert body, "010-governors defines a12_menu_governor_migration()"
assert re.search(r"^a12_menu_governor_migration /storage/\.config/a12-menu-governor-migrated$", quirk, re.M), \
    "010-governors runs the migration with its marker on /storage"
assert re.search(r"^\. /etc/profile\.d/001-functions$", quirk, re.M), "the quirk loads get_setting/set_setting"

# set_setting's own file handling needs /storage; this stand-in edits the same file the same way.
SET = '''set_setting() { sed -i "/^$1=/d" "$J_CONF"; echo "$1=$2" >> "$J_CONF"; }
'''


def boot(tmp, cfg_text):
    cfg = tmp / "system.cfg"
    if cfg_text is not None:
        cfg.write_text(cfg_text)
    elif cfg.exists():
        pass
    script = f'J_CONF={cfg}\n{get_setting}{SET}{body[0]}a12_menu_governor_migration "$1"\n'
    subprocess.run(["bash", "-c", script, "-", str(tmp / "marker")], check=True, capture_output=True)
    return re.findall(r"^system\.cpugovernor=(.*)$", cfg.read_text(), re.M), (tmp / "marker").exists()


cases = [
    ("system.cpugovernor=performance\nglobal.cpugovernor=performance\n", ["schedutil"]),
    ("system.cpugovernor=schedutil\n", ["schedutil"]),
    ("system.cpugovernor=powersave\n", ["powersave"]),
    ("global.cpugovernor=performance\n", []),		# unset: the image default and 008-perfmode decide
]
for text, want in cases:
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t)
        got, marked = boot(tmp, text)
        assert got == want, f"{text!r}: {got}"
        assert marked, "the marker is written whatever the value"
        assert "global.cpugovernor=performance" in (tmp / "system.cfg").read_text() or "global" not in text

# After the migration, a deliberate performance choice in ES stays.
with tempfile.TemporaryDirectory() as t:
    tmp = pathlib.Path(t)
    boot(tmp, "system.cpugovernor=performance\n")
    (tmp / "system.cfg").write_text("system.cpugovernor=performance\n")
    got, _ = boot(tmp, None)
    assert got == ["performance"], f"a later choice was overwritten: {got}"
print("governor migration: ok (performance -> schedutil once, choices after it kept)")
