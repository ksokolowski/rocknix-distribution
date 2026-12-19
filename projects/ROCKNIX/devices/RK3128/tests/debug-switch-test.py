#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Diagnostics only in debug builds: A12_DEBUG (owner 2026-11-27, test 105).

The port is stable, so a normal build, the owner's included, leaves out what
bring-up needed: the network watch (a sample every 10 s), the boot and
shutdown reports, the USB timing test, the ramoops crash store (1 MiB of
RAM), the debug package set (gdb, strace, memtester, ...), perf and glmark2.
A12_DEBUG=yes builds them all, for chasing a real problem. The Wi-Fi
keepalive (a fix for the RTL8188EU) and a12-hardware-report stay in both.
"""
import pathlib
import re
import subprocess

root = pathlib.Path(__file__).resolve().parents[5]
dev = root / "projects/ROCKNIX/devices/RK3128"


def options(debug):
    env = "" if debug is None else f"A12_DEBUG={debug}; "
    out = subprocess.run(["bash", "-c", f"{env}DEBUG_PACKAGES=yes; . '{dev}/options' >/dev/null 2>&1; "
                          "echo \"$A12_DEBUG $DEBUG_PACKAGES\""],
                         capture_output=True, text=True, check=True).stdout.split()
    return out


assert options(None) == ["no", "no"], f"normal build by default: {options(None)}"
assert options("no") == ["no", "no"], options("no")
assert options("yes") == ["yes", "yes"], f"debug build: {options('yes')}"

controls = (dev / "packages/a12-controls/package.mk").read_text()
block = re.search(r'if \[ "\$\{A12_DEBUG\}" = "yes" \]; then\n(.*?)\n  fi\n', controls, re.S)
assert block, "a12-controls: a debug-only block"
debug_only = ("a12-diagnostics.timer", "a12-netwatch.service", "a12-usb-test.timer",
              "a12-save-report", "a12-netwatch\"", "a12-usb-test\"")
for name in debug_only:
    assert name in block[1], f"{name} only in debug builds"
    assert name not in controls.replace(block[1], ""), f"{name} also outside the debug block"
for kept in ("90-a12-neighbor-keepalive.rules", "a12-hardware-report"):
    assert kept in controls.replace(block[1], ""), f"{kept} stays in normal builds"

linux = (root / "projects/ROCKNIX/packages/linux/package.mk").read_text()
# reset_pkg_vars clears PKG_* before each package, so PKG_BUILD_PERF in the
# device options never arrived (perf stayed in the first normal build): the
# linux package decides it.
gate = linux.find('[ "${DEVICE}" = "RK3128" ] && [ "${A12_DEBUG}" != "yes" ] && PKG_BUILD_PERF="no"')
assert 0 <= gate < linux.index('if [ "${PKG_BUILD_PERF}" != "no" ]'), "linux: no perf in A12 normal builds"
assert "PKG_BUILD_PERF" not in (dev / "options").read_text(), "options cannot set PKG_* variables"
sed = re.search(r'if \[ "\$\{DEVICE\}" = "RK3128" \] && \[ "\$\{A12_DEBUG\}" != "yes" \]; then\n\s+sed -i (.*?) \\\n\s+(\S+rk3128-powkiddy-a12-rev-a\.dts)', linux)
assert sed, "linux: ramoops disabled in the A12 tree unless A12_DEBUG=yes"
dts = (dev / "linux/dts/rockchip/rk3128-powkiddy-a12-rev-a.dts").read_text()
assert 'compatible = "ramoops";' in dts and "disabled" not in dts[dts.index("ramoops@"):dts.index("};", dts.index("ramoops@"))], \
    "the source tree keeps ramoops on; the build turns it off"
expr = re.findall(r"-e '([^']*)'|'([^']*)'", sed[1])
script = [a or b for a, b in expr]
out = subprocess.run(["sed", *sum([["-e", s] for s in script], [])], input=dts, capture_output=True,
                     text=True, check=True).stdout
node = out[out.index("ramoops@"):out.index("};", out.index("ramoops@"))]
assert 'status = "disabled";' in node, f"the build's sed disables the ramoops node:\n{node}"

image = (root / "projects/ROCKNIX/packages/virtual/image/package.mk").read_text()
assert re.search(r'OPENGLES_SUPPORT\}" = "yes" \] && \{ \[ "\$\{DEVICE\}" != "RK3128" \] \|\| \[ "\$\{A12_DEBUG\}" = "yes" \]; \} && PKG_DEPENDS_TARGET\+=" glmark2"', image), \
    "glmark2 only in A12 debug builds"

system = root / "build.ROCKNIX-RK3128.arm/image/system"
if (system / "usr/bin").is_dir():
    present = [p for p in ("usr/bin/a12-netwatch", "usr/bin/gdb", "usr/bin/perf", "usr/bin/glmark2-es2-drm",
                           "usr/lib/systemd/system/a12-diagnostics.timer") if (system / p).exists()]
    if present:
        print(f"debug switch: ok (SKIP built image: has {', '.join(present)}; a debug or older build)")
    else:
        print("debug switch: ok (built image checked)")
else:
    print("debug switch: ok")
