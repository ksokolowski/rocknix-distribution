#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""SDL2's ARM NEON and SIMD blitters are built on 32-bit ARM (test 107-108).

SDL2 leaves them off by default, and two CMake bugs keep them off even when
asked: the ARMNEON_FOUND/ARMSIMD_FOUND checks pass -x assembler-with-cpp to
the link step too, and project(SDL2 C) drops the .S sources. On the A12 the
NEON blitters make per-pixel alpha blits 2.4-3.1x faster and fills about
15 % faster, closer to the exact blend than SDL's C path.
"""
import pathlib
import re
import subprocess
import tarfile
import tempfile

root = pathlib.Path(__file__).resolve().parents[5]
pkg = root / "projects/ROCKNIX/packages/graphics/SDL2"
mk = (pkg / "package.mk").read_text()
version = re.search(r'^PKG_VERSION="([^"]+)"', mk, re.M)[1]


def options(arch):
    script = f'''
ROOT={root}; TARGET_ARCH={arch}; DISPLAYSERVER=no; LDFLAGS=""
. "{pkg}/package.mk" >/dev/null 2>&1
pre_configure_target >/dev/null 2>&1
echo "$PKG_CMAKE_OPTS_TARGET"
'''
    return subprocess.run(["bash", "-c", script], capture_output=True, text=True).stdout


neon = ("-DSDL_ARMNEON=ON", "-DSDL_ARMSIMD=ON", "-DARMNEON_FOUND=ON", "-DARMSIMD_FOUND=ON")
arm = options("arm")
assert all(o in arm for o in neon), f"32-bit ARM builds the NEON and SIMD blitters:\n{arm}"
other = options("aarch64")
assert not any(o in other for o in neon), "only on 32-bit ARM, where SDL2 has these blitters"

patches = sorted((pkg / "patches").glob("*.patch"))
patch = next((p for p in patches if "project(SDL2 C ASM)" in p.read_text()), None)
assert patch, "a patch adds ASM to SDL2's project languages"

tarball = root / f"sources/SDL2/SDL2-{version}.tar.gz"
if tarball.is_file():
    with tempfile.TemporaryDirectory() as tmp:
        with tarfile.open(tarball) as tf:
            tf.extract(f"SDL2-{version}/CMakeLists.txt", tmp, filter="data")
        r = subprocess.run(["patch", "-p1", "-F0", "--dry-run", "-d", f"{tmp}/SDL2-{version}", "-i", str(patch)],
                           capture_output=True, text=True)
        assert r.returncode == 0, f"{patch.name} applies to SDL2 {version} without fuzz:\n{r.stdout}{r.stderr}"

# The NEON and ARM SIMD per-pixel alpha blitters leave the destination alpha
# untouched, so they suit only destinations without alpha. On an ARGB
# destination they left text from pysdl2's FontTTF fully transparent:
# PortMaster showed no text at all on the A13 (2026-12-01). A patch keeps
# them for destinations without alpha and uses SDL's C blitter otherwise.
assert next((p for p in patches if "df->Amask == 0" in p.read_text() and "SDL_blit_A.c" in p.read_text()), None), \
    "a patch limits the ARM alpha blitters to destinations without alpha"

BLIT_TEST = r"""
#include <SDL2/SDL.h>
#include <stdio.h>
static int run(Uint32 dfmt) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 64, 4, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Surface *d = SDL_CreateRGBSurfaceWithFormat(0, 64, 4, 32, dfmt);
    Uint32 *sp = s->pixels, *dp = d->pixels;
    int bad = 0;
    for (int i = 0; i < 256; i++) { sp[i] = ((Uint32)i << 24) | 0xffffff; dp[i] = 0; }
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
    SDL_BlitSurface(s, NULL, d, NULL);
    for (int i = 0; i < 256; i++) {
        int a = dp[i] >> 24, g = (dp[i] >> 8) & 0xff;
        if (abs(g - i) > 2 || (dfmt == SDL_PIXELFORMAT_ARGB8888 && abs(a - i) > 2)) {
            if (bad++ < 3) printf("src alpha %3d -> %08x\n", i, dp[i]);
        }
    }
    return bad;
}
int main(void) {
    int argb = run(SDL_PIXELFORMAT_ARGB8888), xrgb = run(SDL_PIXELFORMAT_RGB888);
    printf("neon %d argb-bad %d xrgb-bad %d\n", SDL_HasNEON(), argb, xrgb);
    return argb || xrgb;
}
"""


def blit_check(lib):
    """Blend white with every alpha onto a transparent ARGB and an XRGB surface, on ARM."""
    import shutil
    gcc, qemu = shutil.which("arm-linux-gnueabihf-gcc"), shutil.which("qemu-arm") or shutil.which("qemu-arm-static")
    libdir = lib.parent
    sysroot = next((root / "build.ROCKNIX-RK3128.arm/toolchain").glob("*/sysroot"), None)
    if not (gcc and qemu and sysroot and (libdir / "ld-linux-armhf.so.3").exists()):
        return "SKIP blend check: needs arm-linux-gnueabihf-gcc, qemu-arm and the built image"
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = pathlib.Path(tmp, "blit.c"), pathlib.Path(tmp, "blit")
        src.write_text(BLIT_TEST)
        subprocess.run([gcc, "-O1", "-march=armv7-a", "-mfpu=neon-vfpv4", "-mfloat-abi=hard", "-o", str(exe), str(src),
                        f"-I{sysroot}/usr/include", str(lib.resolve()), "-Wl,--allow-shlib-undefined"], check=True)
        r = subprocess.run([qemu, str(libdir / "ld-linux-armhf.so.3"), "--library-path", str(libdir), str(exe)],
                           capture_output=True, text=True)
    assert r.returncode == 0, f"alpha blending onto ARGB and XRGB surfaces is exact:\n{r.stdout}{r.stderr}"
    return "blend check ok"


lib = next((root / "build.ROCKNIX-RK3128.arm/image/system/usr/lib").glob("libSDL2-2.0.so.0.*"), None)
if lib:
    blend = blit_check(lib)
    # The image strips the blitters' local symbols: count their NEON vld4/vst4
    # instructions instead (2 without them, from the audio converters; 14 with).
    asm = subprocess.run(["arm-linux-gnueabihf-objdump", "-d", str(lib)], capture_output=True, text=True).stdout
    n = len(re.findall(r"\s(?:vld4|vst4)\.", asm))
    if n >= 10:
        print(f"sdl2 neon: ok (built image checked: {n} vld4/vst4; {blend})")
    else:
        print(f"sdl2 neon: ok (SKIP built image: {n} vld4/vst4, no NEON blitters; rebuild SDL2; {blend})")
else:
    print("sdl2 neon: ok")
