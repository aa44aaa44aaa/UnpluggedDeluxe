#!/usr/bin/env python3
"""
Self-contained build & packaging script for UnpluggedDeluxe (user PRX + kernel UDBootstrap PRX).
Works directly with pspdev toolchain (no GNU make required).
"""
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
DIST = ROOT / "dist"


def find_pspdev() -> Path:
    env = os.environ.get("PSPDEV")
    candidates = []
    if env:
        candidates.append(Path(env))
    which_gcc = shutil.which("psp-gcc")
    if which_gcc:
        candidates.append(Path(which_gcc).resolve().parent.parent)
    candidates.extend([
        Path.home() / "pspdev",
        Path("/usr/local/pspdev"),
        Path("/opt/pspdev"),
    ])
    for c in candidates:
        if (c / "bin" / "psp-gcc").exists():
            return c
    raise RuntimeError("pspdev toolchain not found. Set PSPDEV or install into ~/pspdev.")


def run(cmd, cwd=ROOT):
    print("+", " ".join(str(x) for x in cmd))
    subprocess.run(cmd, cwd=str(cwd), check=True)


def build_user_prx(pspdev: Path) -> Path:
    pspsdk = pspdev / "psp" / "sdk"
    psp_gcc = pspdev / "bin" / "psp-gcc"
    psp_fixup = pspdev / "bin" / "psp-fixup-imports"
    psp_prxgen = pspdev / "bin" / "psp-prxgen"

    obj_dir = BUILD / "obj_user"
    obj_dir.mkdir(parents=True, exist_ok=True)

    inc_flags = [
        f"-I{ROOT / 'include'}",
        f"-I{ROOT}",
        f"-I{pspdev / 'psp' / 'include'}",
        f"-I{pspsdk / 'include'}",
    ]
    cflags = [
        "-Os", "-ffunction-sections", "-fdata-sections", "-G0",
        "-Wall", "-Wextra", "-fshort-wchar", "-fno-pic",
        "-mno-check-zero-division", "-std=c99", "-D_PSP_FW_VERSION=660",
    ]

    sources = [
        "src/imports.S",
        "src/hook_game_init.S",
        "src/bump_alloc.c",
        "src/log.c",
        "src/config.c",
        "src/game_profile.c",
        "src/utils.c",
        "src/custom_man.c",
        "src/custom_loader.c",
        "src/pspmalloc.c",
        "src/main.c",
        "src/exports.c",
    ]

    objs = []
    for src in sources:
        src_path = ROOT / src
        obj_path = obj_dir / (Path(src).stem + ".o")
        run([psp_gcc, *inc_flags, *cflags, "-c", str(src_path), "-o", str(obj_path)])
        objs.append(obj_path)

    elf_path = BUILD / "UnpluggedDeluxe.elf"
    prx_path = BUILD / "UnpluggedDeluxe.prx"

    ldflags = [
        f"-L{pspdev / 'psp' / 'lib'}",
        f"-L{pspsdk / 'lib'}",
        f"-Wl,-q,-T{pspsdk / 'lib' / 'linkfile.prx'}",
        "-nostartfiles",
        "-Wl,-zmax-page-size=128",
        "-Wl,--gc-sections",
    ]
    libs = ["-lm", "-lpspdebug", "-lpspdisplay", "-lpspge", "-lpspctrl", "-lpspuser"]

    run([psp_gcc, *cflags, *objs, *ldflags, *libs, "-o", str(elf_path)])
    run([psp_fixup, str(elf_path)])
    mark_elf_stubs_weak(elf_path, {"sceNet", "sceNetInet", "sceNetApctl", "sceAtrac3plus"})
    run([psp_prxgen, str(elf_path), str(prx_path)])
    return prx_path


def build_bootstrap_prx(pspdev: Path) -> Path:
    pspsdk = pspdev / "psp" / "sdk"
    psp_gcc = pspdev / "bin" / "psp-gcc"
    psp_fixup = pspdev / "bin" / "psp-fixup-imports"
    psp_prxgen = pspdev / "bin" / "psp-prxgen"

    obj_dir = BUILD / "obj_boot"
    obj_dir.mkdir(parents=True, exist_ok=True)

    inc_flags = [
        f"-I{ROOT / 'bootstrap'}",
        f"-I{pspdev / 'psp' / 'include'}",
        f"-I{pspsdk / 'include'}",
    ]
    cflags = [
        "-Os", "-ffunction-sections", "-fdata-sections", "-G0",
        "-Wall", "-Wextra", "-fno-pic",
        "-mno-check-zero-division", "-std=c99", "-D_PSP_FW_VERSION=660",
    ]

    sources = [
        "bootstrap/src/main.c",
        "bootstrap/src/exports.c",
    ]

    objs = []
    for src in sources:
        src_path = ROOT / src
        obj_path = obj_dir / (Path(src).stem + ".o")
        run([psp_gcc, *inc_flags, *cflags, "-c", str(src_path), "-o", str(obj_path)])
        objs.append(obj_path)

    elf_path = BUILD / "UDBootstrap.elf"
    prx_path = BUILD / "UDBootstrap.prx"

    ldflags = [
        f"-L{pspdev / 'psp' / 'lib'}",
        f"-L{pspsdk / 'lib'}",
        f"-Wl,-q,-T{pspsdk / 'lib' / 'linkfile.prx'}",
        "-nostartfiles",
        "-Wl,-zmax-page-size=128",
        "-Wl,--gc-sections",
    ]
    libs = [
        "-nostdlib",
        "-lpspmodinfo",
        "-lpspsdk",
        "-lpspkernel",
        "-lpspctrl_driver",
    ]

    run([psp_gcc, *cflags, *objs, *ldflags, *libs, "-o", str(elf_path)])
    run([psp_fixup, str(elf_path)])
    mark_elf_stubs_weak(elf_path, {"sceNet", "sceNetInet", "sceNetApctl", "sceAtrac3plus"})
    run([psp_prxgen, str(elf_path), str(prx_path)])
    return prx_path


def mark_elf_stubs_weak(elf_path: Path, lib_names: set):
    """Set PSP_LIB_ATTR_LATE_BIND (0x4000) on specified .lib.stub imports so real PSP
    loadcore allows loading the PRX before sceUtilityLoadNetModule() loads pspnet."""
    import struct
    data = bytearray(elf_path.read_bytes())
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    shs = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    shstr = bytes(data[shs[shstrndx][4]:shs[shstrndx][4] + shs[shstrndx][5]])
    def sname(o):
        return shstr[o:shstr.index(0, o)].decode("latin1")
    by_name = {sname(s[0]): s for s in shs}
    st = by_name.get(".lib.stub")
    if not st:
        return
    def read_str(va):
        for s in shs:
            if s[3] and s[3] <= va < s[3] + s[5]:
                off = s[4] + (va - s[3])
                return bytes(data[off:data.index(0, off)]).decode("latin1")
        return ""
    patched = []
    for i in range(0, st[5], 20):
        off = st[4] + i
        nm_va, ver, attr = struct.unpack_from("<IHH", data, off)
        nm = read_str(nm_va)
        if nm in lib_names and not (attr & 0x4000):
            struct.pack_into("<H", data, off + 6, attr | 0x4000)
            patched.append(nm)
    if patched:
        elf_path.write_bytes(data)
        print(f"  Marked weak (late-bind 0x4009) stubs for real PSP: {', '.join(patched)}")


def build_rbmulti_prx(pspdev: Path) -> Path:
    pspsdk = pspdev / "psp" / "sdk"
    psp_gcc = pspdev / "bin" / "psp-gcc"
    psp_fixup = pspdev / "bin" / "psp-fixup-imports"
    psp_prxgen = pspdev / "bin" / "psp-prxgen"
    psp_build_exports = pspdev / "bin" / "psp-build-exports"

    rbm_dir = ROOT / "rbmulti"
    obj_dir = BUILD / "obj_rbmulti"
    obj_dir.mkdir(parents=True, exist_ok=True)

    # Generate exports.c from exports.exp
    exp_c = obj_dir / "exports.c"
    res = subprocess.run(
        [str(psp_build_exports), "-b", str(rbm_dir / "src" / "exports.exp")],
        check=True,
        stdout=subprocess.PIPE,
    )
    exp_c.write_bytes(res.stdout)

    inc_flags = [
        f"-I{pspsdk / 'include'}",
        f"-I{rbm_dir / 'src'}",
    ]
    cflags = [
        "-O2", "-G0", "-Wall", "-Wno-unused-function",
        "-fno-builtin", "-ffreestanding", "-fno-strict-aliasing",
        "-D_PSP_FW_VERSION=660",
    ]

    sources = [
        rbm_dir / "src" / "main.c",
        rbm_dir / "src" / "util.c",
        rbm_dir / "src" / "hooks.c",
        rbm_dir / "src" / "net.c",
        rbm_dir / "src" / "ui.c",
        rbm_dir / "src" / "mp.c",
        rbm_dir / "src" / "custom.c",
        rbm_dir / "src" / "practice_audio.c",
        rbm_dir / "src" / "thunk.S",
        exp_c,
    ]

    objs = []
    for src_path in sources:
        obj_path = obj_dir / (src_path.stem + ".o")
        run([psp_gcc, *inc_flags, *cflags, "-c", str(src_path), "-o", str(obj_path)])
        objs.append(obj_path)

    elf_path = BUILD / "rbmulti.elf"
    prx_path = BUILD / "rbmulti.prx"

    ldflags = [
        f"-specs={pspsdk / 'lib' / 'prxspecs'}",
        f"-Wl,-q,-T{pspsdk / 'lib' / 'linkfile.prx'}",
        "-nostartfiles", "-nostdlib",
        f"-L{pspsdk / 'lib'}",
        "-Wl,-zmax-page-size=128",
    ]
    libs = [
        "-lpspnet_apctl", "-lpspnet_inet", "-lpspnet", "-lpsputility",
        "-lpspwlan", "-lpspatrac3", "-lpspge", "-lpspdisplay",
        "-lpspctrl", "-lpspuser", "-lgcc",
    ]

    run([psp_gcc, *cflags, *objs, *ldflags, *libs, "-o", str(elf_path)])
    run([psp_fixup, str(elf_path)])
    mark_elf_stubs_weak(elf_path, {"sceNet", "sceNetInet", "sceNetApctl", "sceAtrac3plus"})
    run([psp_prxgen, str(elf_path), str(prx_path)])
    return prx_path


def package_dist(user_prx: Path, boot_prx: Path, rbmulti_prx: Path = None):
    DIST.mkdir(parents=True, exist_ok=True)

    # Copy loose ready-to-use files into dist/UnpluggedDeluxe/
    out_folder = DIST / "UnpluggedDeluxe"
    if out_folder.exists():
        shutil.rmtree(out_folder)
    out_folder.mkdir(parents=True, exist_ok=True)
    shutil.copy2(user_prx, out_folder / "UnpluggedDeluxe.prx")
    shutil.copy2(boot_prx, out_folder / "UDBootstrap.prx")
    shutil.copy2(ROOT / "data" / "UnpluggedDeluxe.ini", out_folder / "UnpluggedDeluxe.ini")
    shutil.copy2(ROOT / "data" / "plugin.ini", out_folder / "plugin.ini")

    # Package PSP-UnpluggedDeluxe.zip
    psp_zip = DIST / "PSP-UnpluggedDeluxe.zip"
    with zipfile.ZipFile(psp_zip, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.write(boot_prx, "UnpluggedDeluxe/UDBootstrap.prx")
        zf.write(user_prx, "UnpluggedDeluxe/UnpluggedDeluxe.prx")
        zf.write(ROOT / "data" / "UnpluggedDeluxe.ini", "UnpluggedDeluxe/UnpluggedDeluxe.ini")

    # Package PPSSPP-UnpluggedDeluxe.zip
    ppsspp_zip = DIST / "PPSSPP-UnpluggedDeluxe.zip"
    with zipfile.ZipFile(ppsspp_zip, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.write(user_prx, "UnpluggedDeluxe/UnpluggedDeluxe.prx")
        zf.write(ROOT / "data" / "plugin.ini", "UnpluggedDeluxe/plugin.ini")
        zf.write(ROOT / "data" / "UnpluggedDeluxe.ini", "UnpluggedDeluxe/UnpluggedDeluxe.ini")

    # Package PPSSPP-RBMulti-US.zip & PSP-RBMulti-US.zip (USA ULUS10418 multiplayer companion plugin, MIT)
    if rbmulti_prx and rbmulti_prx.is_file():
        shutil.copy2(rbmulti_prx, out_folder / "rbmulti.prx")
        rbm_zip = DIST / "PPSSPP-RBMulti-US.zip"
        with zipfile.ZipFile(rbm_zip, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.write(rbmulti_prx, "rbmulti/rbmulti.prx")
            zf.write(ROOT / "rbmulti" / "plugin.ini", "rbmulti/plugin.ini")
            zf.write(ROOT / "rbmulti" / "LICENSE", "rbmulti/LICENSE")
        psp_rbm_zip = DIST / "PSP-RBMulti-US.zip"
        with zipfile.ZipFile(psp_rbm_zip, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.write(boot_prx, "UnpluggedDeluxe/UDBootstrap.prx")
            zf.write(user_prx, "UnpluggedDeluxe/UnpluggedDeluxe.prx")
            zf.write(ROOT / "data" / "UnpluggedDeluxe.ini", "UnpluggedDeluxe/UnpluggedDeluxe.ini")
            zf.write(rbmulti_prx, "UnpluggedDeluxe/rbmulti.prx")
            zf.write(ROOT / "rbmulti" / "LICENSE", "UnpluggedDeluxe/LICENSE-rbmulti.txt")
        print(f"  {rbmulti_prx} ({rbmulti_prx.stat().st_size} bytes)")
        print(f"  {rbm_zip} ({rbm_zip.stat().st_size} bytes)")
        print(f"  {psp_rbm_zip} ({psp_rbm_zip.stat().st_size} bytes)")

    print(f"\nBuilt & packaged successfully:")
    print(f"  {user_prx} ({user_prx.stat().st_size} bytes)")
    print(f"  {boot_prx} ({boot_prx.stat().st_size} bytes)")
    print(f"  {psp_zip} ({psp_zip.stat().st_size} bytes)")
    print(f"  {ppsspp_zip} ({ppsspp_zip.stat().st_size} bytes)")


def main():
    pspdev = find_pspdev()
    BUILD.mkdir(parents=True, exist_ok=True)
    user_prx = build_user_prx(pspdev)
    boot_prx = build_bootstrap_prx(pspdev)
    rbmulti_prx = build_rbmulti_prx(pspdev) if (ROOT / "rbmulti" / "src" / "main.c").is_file() else None
    package_dist(user_prx, boot_prx, rbmulti_prx)


if __name__ == "__main__":
    main()
