#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The image carries a current PortMaster and brings older installs up to it.

An old bundled PortMaster made a first start on the A13 (2026-12-03) walk
through several self-updates and restarts. The package bundles a recent
release, installs the checksum-verified download (not a second, unchecked
one) and start_portmaster.sh unpacks the bundled release over an install
that is missing or older than it; ports, settings and newer installs stay.
"""
import pathlib
import re
import subprocess
import tempfile
import zipfile

root = pathlib.Path(__file__).resolve().parents[5]
pkgdir = root / "projects/ROCKNIX/packages/apps/portmaster"
pkg = (pkgdir / "package.mk").read_text()
script = (pkgdir / "scripts/start_portmaster.sh").read_text()

version = re.search(r'^PKG_VERSION="([^"]+)"', pkg, re.M)[1]
assert version >= "2026.11.17-0700", f"bundled PortMaster {version} is older than the one verified on the A13"
install = pkg[pkg.index("makeinstall_target()"):]
assert "${PKG_URL}" not in install and "curl -Lo ${INSTALL}/usr/config/PortMaster/release" not in install, \
    "install the verified source zip, not a second download"
assert "${SOURCES}/${PKG_NAME}/${PKG_NAME}-${PKG_VERSION}.zip" in install, "the bundled zip comes from sources/"

body = re.search(r"^function install_bundled_portmaster\(\) \{\n.*?\n\}\n", script, re.M | re.S)
assert body, "start_portmaster.sh defines install_bundled_portmaster()"
assert re.search(r"^install_bundled_portmaster /usr/config/PortMaster/release/PortMaster.zip /storage/roms/ports$",
                 script, re.M), "start_portmaster.sh calls it for the bundled zip"


def bundle(path, ver):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("PortMaster/version", ver + "\n")
        z.writestr("PortMaster/PortMaster.sh", "#!/bin/sh\n")
        z.writestr("PortMaster/pugwash", ver)


def run(tmp, installed):
    ports = tmp / "ports"
    pm = ports / "PortMaster"
    if installed is not None:
        pm.mkdir(parents=True, exist_ok=True)
        (pm / "version").write_text(installed + "\n")
        (pm / "pugwash").write_text(installed)
        (pm / "keep.txt").write_text("user data")
    subprocess.run(["bash", "-c", body[0] + 'install_bundled_portmaster "$1" "$2"', "-", str(tmp / "b.zip"), str(ports)],
                   check=True, capture_output=True)
    return (pm / "pugwash").read_text(), (pm / "keep.txt").exists(), (pm / "PortMaster.sh").stat().st_mode & 0o111


cases = [
    (None, "2026.11.17-0700", False),			# missing: unpack
    ("2026.06.23-0015", "2026.11.17-0700", True),	# older: unpack over it, keep other files
    ("2026.11.17-0700", "2026.11.17-0700", True),	# same: leave it
    ("2026.12.01-0900", "2026.11.17-0700", True),	# newer (self-updated): leave it
]
for installed, bundled, keeps in cases:
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t)
        bundle(tmp / "b.zip", bundled)
        if installed and installed >= bundled:
            (tmp / "ports/PortMaster").mkdir(parents=True)
            (tmp / "ports/PortMaster/PortMaster.sh").write_text("old")
            (tmp / "ports/PortMaster/PortMaster.sh").chmod(0o755)
        got, kept, exe = run(tmp, installed)
        want = max(installed or "", bundled)
        assert got == want, f"installed {installed}, bundled {bundled}: got {got}"
        assert kept == keeps, f"installed {installed}: other files kept={kept}"
        assert exe, "PortMaster.sh is executable"
print(f"portmaster bundle: ok ({version}; missing/older installs refreshed, same/newer kept)")
