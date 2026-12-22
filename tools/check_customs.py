#!/usr/bin/env python3
"""
UnpluggedDeluxe Custom Song Validator & Installer Helper
Validates .RBU charts, .ATM audio headers, folder structure, and _PREVIEW.AT3 files
before copying custom songs to a PSP Memory Stick or PPSSPP folder.

Usage:
  python tools/check_customs.py <path_to_ULUS10418_or_MUSIC_folder>
  python tools/check_customs.py --install --root <ULUS10418_dir> --id MYSONG --atm song.ATM --rbu song.rbu [--preview song_PREVIEW.AT3]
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
    tempos = []
    beats = []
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
            if name == "tempo":
                tempos = [struct.unpack_from("<fii", data, pos + (cnt - 1) * 12)]
            elif name == "beat":
                beats = [struct.unpack_from("<ii", data, pos + (cnt - 1) * 8)]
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
        "duration_s": max(
            (tempos[-1][0] + (beats[-1][0] - tempos[-1][1]) * (tempos[-1][2] / 480000.0)) / 1000.0
            if (tempos and beats and beats[-1][0] > tempos[-1][1]) else 0.0,
            0.0,
        ),
        "expert_gems": diff_summary[3][0],
        "expert_bars": diff_summary[3][1],
        "expert_solos": diff_summary[3][2],
    }
    return info, errors, warnings


def validate_atm(atm_path: Path, expected_duration_s: float = 0.0):
    errors = []
    warnings = []
    sz = atm_path.stat().st_size
    if sz < 64:
        return [f"ATM too small ({sz} bytes)"], warnings
    with atm_path.open("rb") as f:
        hdr = f.read(64)
    magic, tracks, _, chunk_sz, _, ts0 = struct.unpack_from("<IIIIII", hdr, 0)
    if magic != 0xDEADBEEF:
        errors.append(f"Invalid ATM magic 0x{magic:08X} (expected 0xDEADBEEF)")
    if tracks != 5:
        warnings.append(f"ATM track count={tracks} (expected 5: drums/bass/guitar/vocals/backing)")
    if expected_duration_s > 15.0 and ts0 > 0:
        # Official RBU ATRAC3 tracks are ~66 kbps (~8.3 - 9.2 KB/s per track)
        kbps = (ts0 * 8.0) / (expected_duration_s * 1000.0)
        if kbps > 110.0 or kbps < 40.0:
            warnings.append(
                f"ATM bitrate/length mismatch: ~{kbps:.0f} kbps/track for {expected_duration_s:.0f}s chart "
                f"(expected ~66 kbps ATRAC3; song may fail to play audio on PSP!)"
            )

    # Exact HC-128 header codec verification (ATRAC3 0x0270 vs incompatible ATRAC3+ 0xFFFE)
    try:
        from rbu_studio.atm_pipeline import decode_atm
        t0 = decode_atm(atm_path, max_bytes_per_track=64)[0]
        if len(t0) >= 36 and t0[:4] == b"RIFF" and t0[8:16] == b"WAVEfmt ":
            fmt_tag, chans, srate, brate, _ = struct.unpack_from("<HHIIH", t0, 20)
            real_kbps = (brate * 8.0) / 1000.0
            if fmt_tag == 0xFFFE:
                errors.append(
                    f"ATM track 0 uses ATRAC3+ (0xFFFE, {real_kbps:.1f} kbps) — Rock Band Unplugged requires ATRAC3 (0x0270, 66 kbps)!"
                )
            elif fmt_tag != 0x0270:
                warnings.append(f"Unexpected ATM audio format tag 0x{fmt_tag:04X} (expected 0x0270 ATRAC3)")
    except Exception:
        pass

    return errors, warnings


def check_custom_folder(folder: Path, is_customs_dir: bool = False):
    name = folder.name
    upper = name.upper()
    errors = []
    warnings = []

    if not is_customs_dir and not upper.startswith("Z"):
        errors.append(f"Folder '{name}' inside MUSIC/ does not start with 'Z'")
    if len(name) >= 47:
        errors.append(f"Folder name too long ({len(name)} >= 47 chars)")

    rbu_hits = [p for p in folder.iterdir() if p.is_file() and p.suffix.lower() == ".rbu"]
    rbu = rbu_hits[0] if rbu_hits else None
    if not rbu:
        errors.append("Missing required .RBU chart file")

    atm_hits = [p for p in folder.iterdir() if p.is_file() and p.suffix.lower() == ".atm"]
    atm = atm_hits[0] if atm_hits else None
    if not atm:
        errors.append("Missing required .ATM audio file")

    at3_hits = [p for p in folder.iterdir() if p.is_file() and p.suffix.lower() == ".at3"]
    if not at3_hits:
        warnings.append("No .AT3 preview found (v2.3.0-fork uses automatic fallback)")

    rbu_info = None
    if rbu:
        rbu_info, r_err, r_warn = validate_rbu(rbu)
        errors.extend(r_err)
        warnings.extend(r_warn)

    if atm:
        a_err, a_warn = validate_atm(atm, rbu_info["duration_s"] if rbu_info else 0.0)
        errors.extend(a_err)
        warnings.extend(a_warn)

    return rbu_info, errors, warnings


def cmd_check(target: Path) -> int:
    if not target.exists():
        print(f"ERROR: Path not found: {target}")
        return 1

    # Detect if user passed ULUS10418 root, CUSTOMS/, or MUSIC/
    if (target / "MUSIC").is_dir() or (target / "CUSTOMS").is_dir():
        root_dir = target
    elif target.name.upper() in ("MUSIC", "CUSTOMS"):
        root_dir = target.parent
    else:
        root_dir = target

    customs_dir = root_dir / "CUSTOMS"
    music_dir = root_dir / "MUSIC"

    print(f"Scanning game directory: {root_dir}\n")

    # Warn if any Z* folder was accidentally placed directly in ULUS10418/
    stray = [
        p for p in root_dir.iterdir()
        if p.is_dir() and p.name.upper().startswith("Z")
    ]
    for s in stray:
        print(f"[!] MISPLACED FOLDER: '{s}' is outside CUSTOMS/ or MUSIC/! Move it into '{customs_dir / s.name}'")
    if stray:
        print()

    folders_to_check = []
    if customs_dir.is_dir():
        for p in sorted(customs_dir.iterdir()):
            if p.is_dir() and not p.name.startswith("."):
                folders_to_check.append((p, True))

    if music_dir.is_dir():
        for p in sorted(music_dir.iterdir()):
            if p.is_dir() and p.name.upper().startswith("Z"):
                folders_to_check.append((p, False))

    if not folders_to_check:
        print("No custom song folders found in CUSTOMS/ or MUSIC/Z*.")
        return 0

    total_errors = 0
    for folder, is_customs in folders_to_check:
        info, errs, warns = check_custom_folder(folder, is_customs_dir=is_customs)
        status = "FAIL" if errs else ("WARN" if warns else "OK")
        tag = "CUSTOMS" if is_customs else "MUSIC"
        header = f"[{status}] ({tag}) {folder.name}"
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

    print(f"\nChecked {len(folders_to_check)} custom folder(s), {total_errors} error(s).")
    return 1 if total_errors else 0


def cmd_install(args) -> int:
    root_dir = Path(args.root)
    song_id = args.id.upper()

    atm_src = Path(args.atm)
    rbu_src = Path(args.rbu)
    if not atm_src.is_file() or not rbu_src.is_file():
        print("ERROR: Both --atm and --rbu must point to existing files.")
        return 1

    # Validate before installing
    info, r_err, r_warn = validate_rbu(rbu_src)
    a_err, a_warn = validate_atm(atm_src, info["duration_s"] if info else 0.0)
    if r_err or a_err:
        print("Validation failed, aborting install:")
        for e in r_err + a_err:
            print(f"  ERROR: {e}")
        return 1

    dest = root_dir / "CUSTOMS" / song_id
    dest.mkdir(parents=True, exist_ok=True)

    shutil.copy2(atm_src, dest / f"{song_id}.ATM")
    shutil.copy2(rbu_src, dest / f"{song_id}.RBU")
    if args.preview:
        shutil.copy2(Path(args.preview), dest / f"{song_id}_PREVIEW.AT3")

    print(f"Installed '{song_id}' ({info['title']} - {info['artist']}) -> {dest} (2-file drop-in, 0 template files copied!)")
    for w in r_warn + a_warn:
        print(f"  WARN: {w}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate or install UnpluggedDeluxe custom songs.")
    parser.add_argument("target", nargs="?", help="Path to ULUS10418, CUSTOMS, or MUSIC directory to validate")
    parser.add_argument("--install", action="store_true", help="Install a custom song cleanly into CUSTOMS/ (no DLC template needed)")
    parser.add_argument("--root", help="Path to PSP/GAME/ULUS10418 directory (for --install)")
    parser.add_argument("--id", help="Custom song folder name, e.g. MYSONG (for --install)")
    parser.add_argument("--atm", help="Path to custom .ATM file (for --install)")
    parser.add_argument("--rbu", help="Path to custom .rbu file (for --install)")
    parser.add_argument("--preview", help="Optional path to custom _PREVIEW.AT3 file")
    args = parser.parse_args()

    if args.install:
        if not (args.root and args.id and args.atm and args.rbu):
            parser.error("--install requires --root, --id, --atm, and --rbu")
        return cmd_install(args)

    if not args.target:
        parser.print_help()
        return 1
    return cmd_check(Path(args.target))


if __name__ == "__main__":
    sys.exit(main())
