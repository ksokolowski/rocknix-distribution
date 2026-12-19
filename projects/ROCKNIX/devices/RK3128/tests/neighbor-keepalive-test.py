#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Keepalive pings the gateway and configured peers, ignoring bad entries."""
import os
import pathlib
import subprocess
import tempfile

script = pathlib.Path(__file__).resolve().parents[1] / "packages/a12-controls/sources/a12-neighbor-keepalive"

with tempfile.TemporaryDirectory(prefix="a12-keepalive-") as temporary:
    directory = pathlib.Path(temporary)
    log = directory / "pings"
    (directory / "ping").write_text('#!/bin/sh\nfor last; do :; done\necho "$last" >> "%s"\n[ "$last" != 192.0.2.9 ]\n' % log)
    (directory / "ip").write_text('#!/bin/sh\necho "default via 192.0.2.1 dev wlan0"\n')
    (directory / "logger").write_text('#!/bin/sh\nexit 0\n')
    for name in ("ping", "ip", "logger"):
        (directory / name).chmod(0o755)
    config = directory / "a12-keepalive.conf"
    config.write_text('HOSTS="192.0.2.5 not-an-ip;reboot 192.0.2.9"\n')
    environment = dict(os.environ, PATH=f"{directory}:/usr/bin:/bin", A12_KEEPALIVE_CONFIG=str(config))
    result = subprocess.run(["sh", str(script)], env=environment)
    assert result.returncode == 0, result.returncode
    assert log.read_text().split() == ["192.0.2.1", "192.0.2.5", "192.0.2.9"], log.read_text()

    log.unlink()
    config.unlink()
    result = subprocess.run(["sh", str(script)], env=environment)
    assert result.returncode == 0
    assert log.read_text().split() == ["192.0.2.1"]
    # Loop mode: one long-running process, a round every interval.
    log.write_text("")
    looping = subprocess.Popen(["sh", str(script), "loop"], env=dict(environment, A12_KEEPALIVE_INTERVAL="0.2"))
    import time
    time.sleep(1.1)
    looping.terminate()
    looping.wait(timeout=5)
    rounds = log.read_text().split()
    assert 3 <= len(rounds) <= 8 and set(rounds) == {"192.0.2.1"}, rounds

# Only on adapters driven by rtl8xxxu: on 7.3 neither the RTL8188EU nor the
# RTL8192EU answers broadcast ARP (tests 111-112), rtw88 does. udev starts
# one loop per interface, bound to it, instead of a 20 s timer whose unit
# starts cost systemd, journald and D-Bus about 1.4 % of a core (test 110).
sources = pathlib.Path(__file__).resolve().parents[1] / "packages/a12-controls/sources"
rule = (sources / "90-a12-neighbor-keepalive.rules").read_text()
lines = [l for l in rule.splitlines() if l and not l.startswith("#")]
assert len(lines) == 1, lines
assert "idVendor" not in lines[0] and "idProduct" not in lines[0], "by driver, not by chip"
for part in ('ACTION=="add"', 'SUBSYSTEM=="net"', 'DRIVERS=="rtl8xxxu"',
             'TAG+="systemd"', 'ENV{SYSTEMD_WANTS}+="a12-neighbor-keepalive@%k.service"'):
    assert part in lines[0], f"{part} in the rule"
unit = (sources / "a12-neighbor-keepalive@.service").read_text()
for part in ("BindsTo=sys-subsystem-net-devices-%i.device", "After=sys-subsystem-net-devices-%i.device",
             "ExecStart=/usr/bin/a12-neighbor-keepalive loop"):
    assert part in unit, f"{part} in the unit"
assert "[Install]" not in unit, "started by udev, not enabled"
assert not (sources / "a12-neighbor-keepalive.timer").exists() and not (sources / "a12-neighbor-keepalive.service").exists()
mk = (sources.parent / "package.mk").read_text()
assert "90-a12-neighbor-keepalive.rules" in mk and "a12-neighbor-keepalive@.service" in mk
assert "a12-neighbor-keepalive.timer" not in mk
udevadm = subprocess.run(["sh", "-c", "command -v udevadm"], capture_output=True, text=True).stdout.strip()
if udevadm and subprocess.run([udevadm, "verify", "--help"], capture_output=True).returncode == 0:
    r = subprocess.run([udevadm, "verify", "--no-style", str(sources / "90-a12-neighbor-keepalive.rules")],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
print("neighbor keepalive: ok")
