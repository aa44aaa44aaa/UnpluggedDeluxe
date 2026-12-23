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
    run([psp_prxgen, str(elf_path), str(prx_path)])
    return prx_path


def package_dist(user_prx: Path, boot_prx: Path):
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
    package_dist(user_prx, boot_prx)


if __name__ == "__main__":
    main()
