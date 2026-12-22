#!/usr/bin/env python3
"""
UnpluggedDeluxe Custom Song Validator & Installer Helper
Validates .RBU charts, .ATM audio headers, folder structure, and _PREVIEW.AT3 files
before copying custom songs to a PSP Memory Stick or PPSSPP folder.

Usage:
  python tools/check_customs.py <path_to_ULUS10418_or_MUSIC_folder>
  python tools/check_customs.py --install --music <MUSIC_dir> --id ZMYSONG --atm song.ATM --rbu song.rbu [--preview song_PREVIEW.AT3]
"""
import argparse
import os
import shutil
import struct
import sys
from pathlib import Path

CUSTOM_LOAD_SIZE = 244  # sizeof(CustomSong) - MAX_CUSTOM_LEN (48)
DIFF_NAMES = ("Easy", "Medium", "Hard", "Expert")


def validate_rbu(rbu_path: Path):
    errors = []
    warnings = []
    data = rbu_path.read_bytes()
    if len(data) < CUSTOM_LOAD_SIZE + 16:
        return None, [f"File too small ({len(data)} bytes)"], warnings

    ver, disp_b, artist_b, diff, genre, era, init_trk, tdiffs = struct.unpack_from(
        "<i48s48siiiiI", data, 0
    )
    disp = disp_b.split(b"\x00", 1)[0].decode("latin1", "replace")
    artist = artist_b.split(b"\x00", 1)[0].decode("latin1", "replace")

    if ver not in (1, 2):
        warnings.append(f"Unexpected .rbu version={ver} (expected 1 or 2)")
    if not disp.strip():
        warnings.append("Empty display_name in .rbu header")
    if not artist.strip():
        warnings.append("Empty artist_name in .rbu header")
    if not (0 <= diff <= 6):
        warnings.append(f"difficulty={diff} out of range 0..6 (plugin will clamp to 0)")
    if not (0 <= genre <= 19):
        warnings.append(f"genre={genre} out of range 0..19 (plugin will clamp to 0)")
    if not (0 <= era <= 4):
        warnings.append(f"era={era} out of range 0..4 (plugin will clamp to 0)")
    if not (0 <= init_trk <= 3):
        warnings.append(f"initial_track={init_trk} out of range 0..3 (plugin will clamp to 0)")

    pos = CUSTOM_LOAD_SIZE
    maps = {}
    try:
        for name, item_sz in (("tempo", 12), ("beat", 8), ("measure", 16)):
            cnt = struct.unpack_from("<I", data, pos)[0]
            pos += 4
            if cnt == 0 or cnt > 32768:
                errors.append(f"Invalid {name} map count={cnt}")
                return None, errors, warnings
            if pos + cnt * item_sz > len(data):
                errors.append(f"Truncated {name} map (count={cnt})")
                return None, errors, warnings
            maps[name] = cnt
            pos += cnt * item_sz

        diff_summary = []
        for d in range(4):
            sec_sz = struct.unpack_from("<i", data, pos)[0]
            pos += 4
            if sec_sz < 0 or pos + sec_sz > len(data):
                errors.append(f"Invalid section_size={sec_sz} for {DIFF_NAMES[d]}")
                return None, errors, warnings
            sec_start = pos
            sec_end = pos + sec_sz

            gems = []
            for t in range(4):
                ng = struct.unpack_from("<i", data, pos)[0]
                pos += 4
                if ng < 0 or ng > 32768:
                    errors.append(f"{DIFF_NAMES[d]} track {t}: invalid num_gems={ng}")
                    return None, errors, warnings
                gems.append(ng)
                pos += ng * 20

            bars = []
            for t in range(4):
                nb = struct.unpack_from("<i", data, pos)[0]
                pos += 4
                if nb < 0 or nb > 16384:
                    errors.append(f"{DIFF_NAMES[d]} track {t}: invalid num_bars={nb}")
                    return None, errors, warnings
                bars.append(nb)
                pos += nb * 16

            solos = [0, 0, 0, 0]
            if ver >= 2:
                solos = []
                for t in range(4):
                    ns = struct.unpack_from("<i", data, pos)[0]
                    pos += 4
                    if ns < 0 or ns > 256:
                        errors.append(f"{DIFF_NAMES[d]} track {t}: invalid num_solos={ns}")
                        return None, errors, warnings
                    solos.append(ns)
                    pos += ns * 20
                    if ns > 4:
                        warnings.append(
                            f"{DIFF_NAMES[d]} track {t} has {ns} solos (UI displays max 4; plugin clamps safely)"
                        )

            if pos != sec_end:
                warnings.append(
                    f"{DIFF_NAMES[d]} section_size mismatch (header={sec_sz}, parsed={pos - sec_start})"
                )
            if 0 in gems and d == 3:
                warnings.append(f"Expert has empty track(s): gems={gems} (safe on v2.1.0-fork+)")
            diff_summary.append((gems, bars, solos))
            pos = sec_end
    except struct.error as exc:
        errors.append(f"Unexpected EOF parsing .rbu: {exc}")
        return None, errors, warnings

    info = {
        "version": ver,
        "title": disp,
        "artist": artist,
        "size": len(data),
        "maps": maps,
        "expert_gems": diff_summary[3][0],
        "expert_bars": diff_summary[3][1],
        "expert_solos": diff_summary[3][2],
    }
    return info, errors, warnings


def validate_atm(atm_path: Path):
    errors = []
    warnings = []
    sz = atm_path.stat().st_size
    if sz < 64:
        return [f"ATM too small ({sz} bytes)"], warnings
    with atm_path.open("rb") as f:
        hdr = f.read(64)
    magic, tracks = struct.unpack_from("<II", hdr, 0)
    if magic != 0xDEADBEEF:
        errors.append(f"Invalid ATM magic 0x{magic:08X} (expected 0xDEADBEEF)")
    if tracks != 5:
        warnings.append(f"ATM track count={tracks} (expected 5: drums/bass/guitar/vocals/backing)")
    return errors, warnings


def check_custom_folder(folder: Path):
    name = folder.name
    upper = name.upper()
    errors = []
    warnings = []

    if not upper.startswith("Z"):
        errors.append(f"Folder '{name}' does not start with 'Z'")
    if name != upper:
        warnings.append(f"Folder name '{name}' is not UPPERCASE (recommended: '{upper}')")
    if len(name) >= 48:
        errors.append(f"Folder name too long ({len(name)} >= 48 chars)")

    rbu = folder / f"{upper}.RBU"
    if not rbu.exists():
        # Case-insensitive lookup
        rbu_hits = [p for p in folder.iterdir() if p.is_file() and p.suffix.lower() == ".rbu"]
        if rbu_hits:
            rbu = rbu_hits[0]
            if rbu.name.upper() != f"{upper}.RBU":
                errors.append(f"Found '{rbu.name}', but expected '{upper}.RBU'")
        else:
            errors.append(f"Missing required chart file '{upper}.RBU'")
            rbu = None

    atm = folder / f"{upper}.ATM"
    if not atm.exists():
        atm_hits = [p for p in folder.iterdir() if p.is_file() and p.suffix.lower() == ".atm"]
        if atm_hits:
            atm = atm_hits[0]
            if atm.name.upper() != f"{upper}.ATM":
                errors.append(f"Found '{atm.name}', but expected '{upper}.ATM'")
        else:
            errors.append(f"Missing required audio file '{upper}.ATM'")
            atm = None

    preview = folder / f"{upper}_PREVIEW.AT3"
    if not preview.exists():
        warnings.append(
            f"Missing '{upper}_PREVIEW.AT3' (v2.1.0-fork+ falls back to CONSTANTMOTION_PREVIEW.AT3 automatically)"
        )

    if not (folder / "BEATMATCH.STR.EDAT").exists():
        warnings.append("Missing BEATMATCH.STR.EDAT (required until 0-DLC mode is enabled)")

    rbu_info = None
    if rbu:
        rbu_info, r_err, r_warn = validate_rbu(rbu)
        errors.extend(r_err)
        warnings.extend(r_warn)

    if atm:
        a_err, a_warn = validate_atm(atm)
        errors.extend(a_err)
        warnings.extend(a_warn)

    return rbu_info, errors, warnings


def cmd_check(target: Path) -> int:
    if not target.exists():
        print(f"ERROR: Path not found: {target}")
        return 1

    # Detect if user passed ULUS10418 root or MUSIC/ directly
    music_dir = target / "MUSIC" if (target / "MUSIC").is_dir() else target
    parent_dir = music_dir.parent

    print(f"Scanning MUSIC directory: {music_dir}\n")

    # Warn if any Z* folder was accidentally placed outside MUSIC/
    if parent_dir.is_dir() and parent_dir != music_dir:
        stray = [
            p for p in parent_dir.iterdir()
            if p.is_dir() and p.name.upper().startswith("Z")
        ]
        for s in stray:
            print(f"[!] MISPLACED FOLDER: '{s}' is outside MUSIC/! Move it into '{music_dir / s.name.upper()}'")
        if stray:
            print()

    # Check template DLC presence
    has_yournrf = (music_dir / "YOURENOROCKNROLLFUN").is_dir()
    has_cm = (music_dir / "CONSTANTMOTION").is_dir()
    print(f"Template DLC check: YOURENOROCKNROLLFUN={'OK' if has_yournrf else 'MISSING'} | CONSTANTMOTION={'OK' if has_cm else 'MISSING'}\n")

    customs = sorted(
        [p for p in music_dir.iterdir() if p.is_dir() and p.name.upper().startswith("Z")]
    )
    if not customs:
        print("No Z* custom song folders found inside MUSIC/.")
        return 0

    total_errors = 0
    for folder in customs:
        info, errs, warns = check_custom_folder(folder)
        status = "FAIL" if errs else ("WARN" if warns else "OK")
        header = f"[{status}] {folder.name}"
        if info:
            header += f" — {info['title']} - {info['artist']} (v{info['version']}, {info['size']} B)"
        print(header)
        if info:
            print(
                f"       Expert gems={info['expert_gems']} bars={info['expert_bars']} solos={info['expert_solos']}"
            )
        for e in errs:
            print(f"       ERROR: {e}")
            total_errors += 1
        for w in warns:
            print(f"       WARN:  {w}")

    print(f"\nChecked {len(customs)} custom folder(s), {total_errors} error(s).")
    return 1 if total_errors else 0


def cmd_install(args) -> int:
    music_dir = Path(args.music)
    song_id = args.id.upper()
    if not song_id.startswith("Z"):
        song_id = "Z" + song_id

    atm_src = Path(args.atm)
    rbu_src = Path(args.rbu)
    if not atm_src.is_file() or not rbu_src.is_file():
        print("ERROR: Both --atm and --rbu must point to existing files.")
        return 1

    # Validate before installing
    info, r_err, r_warn = validate_rbu(rbu_src)
    a_err, a_warn = validate_atm(atm_src)
    if r_err or a_err:
        print("Validation failed, aborting install:")
        for e in r_err + a_err:
            print(f"  ERROR: {e}")
        return 1

    template = music_dir / args.template
    if not template.is_dir():
        print(f"ERROR: Template DLC folder not found: {template}")
        return 1

    dest = music_dir / song_id
    if dest.exists():
        print(f"ERROR: Destination already exists: {dest}")
        return 1

    shutil.copytree(template, dest)
    # Remove template .ATM and old preview
    for f in dest.iterdir():
        if f.is_file() and f.suffix.lower() == ".atm":
            f.unlink()

    shutil.copy2(atm_src, dest / f"{song_id}.ATM")
    shutil.copy2(rbu_src, dest / f"{song_id}.RBU")

    if args.preview:
        shutil.copy2(Path(args.preview), dest / f"{song_id}_PREVIEW.AT3")
    else:
        # Rename template preview if present
        old_previews = [f for f in dest.iterdir() if f.is_file() and f.name.upper().endswith("_PREVIEW.AT3")]
        if old_previews:
            old_previews[0].rename(dest / f"{song_id}_PREVIEW.AT3")

    print(f"Installed '{song_id}' ({info['title']} - {info['artist']}) -> {dest}")
    for w in r_warn + a_warn:
        print(f"  WARN: {w}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate or install UnpluggedDeluxe custom songs.")
    parser.add_argument("target", nargs="?", help="Path to ULUS10418 or MUSIC directory to validate")
    parser.add_argument("--install", action="store_true", help="Install a custom song from .ATM + .rbu")
    parser.add_argument("--music", help="Path to PSP/GAME/ULUS10418/MUSIC directory (for --install)")
    parser.add_argument("--id", help="Custom song folder ID, e.g. ZMYSONG (for --install)")
    parser.add_argument("--atm", help="Path to custom .ATM file (for --install)")
    parser.add_argument("--rbu", help="Path to custom .rbu file (for --install)")
    parser.add_argument("--preview", help="Optional path to custom _PREVIEW.AT3 file")
    parser.add_argument("--template", default="CONSTANTMOTION", help="Template DLC folder name (default: CONSTANTMOTION)")
    args = parser.parse_args()

    if args.install:
        if not (args.music and args.id and args.atm and args.rbu):
            parser.error("--install requires --music, --id, --atm, and --rbu")
        return cmd_install(args)

    if not args.target:
        parser.print_help()
        return 1
    return cmd_check(Path(args.target))


if __name__ == "__main__":
    sys.exit(main())
