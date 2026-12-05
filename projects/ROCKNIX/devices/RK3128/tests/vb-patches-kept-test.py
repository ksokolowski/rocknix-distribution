#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The A12's Virtual Boy speed-ups stay: as patches, or in the pinned source.

beetle_vb ran at 1.1-1.5x headless on the A12 before our five changes; with
them the owner plays Virtual Boy games at full speed (2026-10-25: "fully
playable now", a rare system the A12/A13 can run thanks to them). They went
upstream as libretro/beetle-vb-libretro #97-#100 (tracker VB01-VB05), merged
2026-12-03, and the package now follows libretro master without the patches.
A sync or bump must not lose them silently: either all five patches are
here, or the pinned source contains each change (one marker per change).
"""
import pathlib
import re
import tarfile

root = pathlib.Path(__file__).resolve().parents[5]
patches = root / "projects/ROCKNIX/devices/RK3128/patches/beetle-vb-lr"
pkg = (root / "projects/ROCKNIX/packages/emulators/libretro/beetle-vb-lr/package.mk").read_text()
emus = (root / "projects/ROCKNIX/packages/virtual/emulators/package.mk").read_text()

expected = {
    "0001": "vip-stage-anaglyph-output-and-write-it-row-by-row",
    "0002": "skip-idle-xpstts-polling-loops-in-whole-loop-periods",
    "0003": "v810-load-and-store-plain-memory-directly",
    "0004": "idle-skip-take-the-register-snapshot-only-for-repeating-loops",
    "0005": "vip-skip-fully-transparent-background-character-rows",
}
# What each change added, as merged upstream (absent from d5ae54c).
markers = {
    "0001": ("mednafen/vb/vip.c", "vtbl1_u8"),
    "0002": ("libretro.cpp", "IdlePoll"),
    "0003": ("mednafen/hw_cpu/v810/v810_cpu.h", "DataFastR"),
    "0004": ("libretro.cpp", "regs_valid"),
    "0005": ("mednafen/vb/vip_draw.inc", "if(!pixels)"),
}

a12 = re.search(r"^  RK3128\)\n(.*?)\n    ;;", emus, re.M | re.S)[1]
assert "beetle-vb-lr" in re.search(r'LIBRETRO_CORES="([^"]*)"', a12)[1].split(), "the A12 ships beetle_vb"

if patches.exists():
    have = {p.name[:4]: p.name[5:-6] for p in patches.glob("*.patch")}
    for number, name in expected.items():
        assert have.get(number) == name, f"Virtual Boy patch {number}-{name} is missing"
    print("vb patches kept: ok (as patches)")
    raise SystemExit(0)

version = re.search(r'^PKG_VERSION="([0-9a-f]+)"', pkg, re.M)[1]
tarball = root / f"sources/beetle-vb-lr/beetle-vb-lr-{version}.tar.gz"
if not tarball.exists():
    print(f"vb patches kept: ok (SKIP: no patches, and the {version[:10]} source is not downloaded to check)")
    raise SystemExit(0)
with tarfile.open(tarball) as tar:
    top = tar.getnames()[0].split("/")[0]
    for number, (path, marker) in markers.items():
        member = tar.extractfile(f"{top}/{path}")
        assert member and marker in member.read().decode(errors="replace"), \
            f"no patches and the pinned beetle-vb {version[:10]} lacks change {number} ({marker} in {path})"
print("vb patches kept: ok (all five upstream in the pinned source)")
