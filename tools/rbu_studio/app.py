#!/usr/bin/env python3
"""
RBU Studio — All-in-One Custom Song Importer, 4-Lane Visual Editor & PSP Packager
for Rock Band Unplugged (UnpluggedDeluxe v2.4.1-fork).

Zero external pip dependencies (pure Python stdlib + HTML5 Canvas / Web Audio).

Usage:
  # Launch Visual Studio Web Editor in your browser:
  python tools/rbu_studio/app.py

  # Headless 1-click CLI converter (Clone Hero / YARG / RhythmVerse -> PSP CUSTOMS/):
  python tools/rbu_studio/app.py --convert <folder_or_chart> --out <ULUS10418_or_CUSTOMS_dir> [--id MYSONG]
"""
from __future__ import annotations

import argparse
import base64
import json
import mimetypes
import os
import re
import shutil
import string
import struct
import subprocess
import sys
import tempfile
import threading
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Dict, List, Optional
from urllib.parse import urlparse

STUDIO_DIR = Path(__file__).resolve().parent
WEB_DIR = STUDIO_DIR / "web"
TOOLS_DIR = STUDIO_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from rbu_studio.atm_pipeline import (
    AUDIO_EXTS,
    build_atm_and_preview,
    decode_atm,
    detect_audio_tools,
    discover_audio_stem_groups,
    discover_audio_stems,
    merge_stem_group_if_needed,
)
from rbu_studio.chart_importer import (
    _fill_missing_difficulties,
    auto_generate_overdrive,
    generate_lower_difficulties,
    import_any_chart,
    parse_song_ini,
)
from rbu_studio.chart_polisher import polish_chart
from rbu_studio.rb3con_importer import (
    extract_rb3con_to_folder,
    is_stfs_bytes,
    is_stfs_package,
)
from rbu_studio.rbu_format import (
    DIFF_NAMES,
    RBUChart,
    RBU_DIFFICULTIES,
    RBU_EFFECTS,
    RBU_ERAS,
    RBU_GENRES,
    TRACK_NAMES,
    TempoPoint,
    read_rbu,
    write_rbu,
)


def sanitize_song_id(name: str) -> str:
    clean = re.sub(r"[^A-Za-z0-9]", "", (name or "CUSTOMSONG").upper())
    if not clean:
        clean = "CUSTOMSONG"
    return clean[:18]


def detect_psp_customs_dirs() -> List[str]:
    """Find connected PSP drives or local workspace ULUS10418 folders."""
    found: List[str] = []
    # Check Windows drive letters D..Z for PSP/GAME/ULUS10418
    for letter in string.ascii_uppercase[3:]:
        p = Path(f"{letter}:/PSP/GAME/ULUS10418")
        try:
            if p.is_dir():
                found.append(str(p / "CUSTOMS"))
        except OSError:
            pass
    # Also check workspace parent (e.g. C:\Proyectos\rockband\PSP\GAME\ULUS10418)
    ws_psp = STUDIO_DIR.parent.parent.parent / "PSP" / "GAME" / "ULUS10418"
    if ws_psp.is_dir():
        s = str(ws_psp / "CUSTOMS")
        if s not in found:
            found.append(s)
    return found


def inspect_atm_codec(atm_path: Path) -> Dict[str, object]:
    """Decode the first 64 bytes of track 0 to verify ATRAC3 (0x0270) vs ATRAC3+ (0xFFFE)."""
    tracks = decode_atm(atm_path, max_bytes_per_track=64)
    t0 = tracks[0]
    if len(t0) < 36 or t0[:4] != b"RIFF" or t0[8:16] != b"WAVEfmt ":
        return {"ok": False, "error": "Decoded track 0 is not a valid RIFF/WAVE ATRAC3 header"}
    fmt_tag, chans, srate, brate, balign = struct.unpack_from("<HHIIH", t0, 20)
    kbps = round((brate * 8.0) / 1000.0, 1)
    is_atrac3 = (fmt_tag == 0x0270)
    return {
        "ok": is_atrac3 and srate == 44100 and (45.0 <= kbps <= 80.0),
        "format_tag": f"0x{fmt_tag:04X}",
        "codec": "ATRAC3 (PSP OK)" if is_atrac3 else ("ATRAC3+ (INCOMPATIBLE with RBU!)" if fmt_tag == 0xFFFE else "Unknown"),
        "channels": chans,
        "sample_rate": srate,
        "kbps": kbps,
        "block_align": balign,
    }


class StudioState:
    """Thread-safe session state for the local web studio."""
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.temp_dir = Path(tempfile.mkdtemp(prefix="rbu_studio_"))
        self.chart: RBUChart = RBUChart()
        self.chart.rebuild_derived_structures(min_duration_ms=120000.0)
        self.audio_path: Optional[Path] = None
        # 5 explicit stem slots: 0=Drums, 1=Bass, 2=Guitar, 3=Vocals, 4=Backing/Fill
        self.stems: Dict[int, Path] = {}
        self.source_dir: Optional[Path] = None
        self.existing_atm: Optional[Path] = None
        self.existing_preview: Optional[Path] = None
        self.preview_start_ms: int = 30000
        self.audio_offset_ms: int = 0
        self.song_id: str = "MYCUSTOM"

    def stems_payload(self) -> Dict[str, str]:
        return {str(k): v.name for k, v in sorted(self.stems.items()) if v and v.is_file()}


STATE = StudioState()


class StudioHandler(BaseHTTPRequestHandler):
    def log_message(self, fmt: str, *args) -> None:
        # Keep terminal quiet unless needed
        pass

    def _send_json(self, payload: dict, status: int = 200) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _read_json(self) -> dict:
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length > 0 else b"{}"
        return json.loads(raw.decode("utf-8"))

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path

        if path == "/api/status":
            with STATE.lock:
                audio_name = STATE.audio_path.name if STATE.audio_path and STATE.audio_path.is_file() else ""
                atm_info = None
                if STATE.existing_atm and STATE.existing_atm.is_file():
                    try:
                        atm_info = inspect_atm_codec(STATE.existing_atm)
                    except Exception as exc:
                        atm_info = {"ok": False, "error": str(exc)}
                self._send_json({
                    "tools": detect_audio_tools(),
                    "psp_dirs": detect_psp_customs_dirs(),
                    "genres": RBU_GENRES,
                    "eras": RBU_ERAS,
                    "difficulties": RBU_DIFFICULTIES,
                    "effects_catalog": RBU_EFFECTS,
                    "tracks": list(TRACK_NAMES),
                    "diff_names": list(DIFF_NAMES),
                    "has_audio": bool(audio_name) or bool(STATE.stems),
                    "audio_name": audio_name,
                    "stems": STATE.stems_payload(),
                    "audio_offset_ms": STATE.audio_offset_ms,
                    "song_id": STATE.song_id,
                    "existing_atm": str(STATE.existing_atm) if STATE.existing_atm else "",
                    "atm_info": atm_info,
                    "chart": STATE.chart.to_dict(),
                })
            return

        if path.startswith("/api/stem-audio/"):
            slot_str = path.rsplit("/", 1)[-1]
            if not slot_str.isdigit() or int(slot_str) not in range(5):
                self.send_error(HTTPStatus.BAD_REQUEST, "Invalid stem slot")
                return
            slot = int(slot_str)
            with STATE.lock:
                sp = STATE.stems.get(slot)
            if not sp or not sp.is_file():
                self.send_error(HTTPStatus.NOT_FOUND, "Stem not loaded")
                return
            self._serve_file_range(self._browser_playable_audio(sp))
            return

        if path == "/api/audio":
            with STATE.lock:
                ap = STATE.audio_path
            if not ap or not ap.is_file():
                self.send_error(HTTPStatus.NOT_FOUND, "No audio loaded")
                return
            self._serve_file_range(self._browser_playable_audio(ap))
            return

        if path == "/api/download-rbu":
            with STATE.lock:
                tmp_rbu = STATE.temp_dir / f"{STATE.song_id}.RBU"
                raw = write_rbu(STATE.chart, tmp_rbu, rebuild=True)
                fname = f"{STATE.song_id}.RBU"
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Disposition", f'attachment; filename="{fname}"')
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return

        # Serve static UI files from tools/rbu_studio/web/
        rel = "index.html" if path in ("/", "") else path.lstrip("/")
        file_path = (WEB_DIR / rel).resolve()
        if not str(file_path).startswith(str(WEB_DIR.resolve())) or not file_path.is_file():
            self.send_error(HTTPStatus.NOT_FOUND, "File not found")
            return

        ctype, _ = mimetypes.guess_type(str(file_path))
        data = file_path.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", (ctype or "application/octet-stream") + ("; charset=utf-8" if (ctype or "").startswith("text/") or str(file_path).endswith(".js") else ""))
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _browser_playable_audio(self, file_path: Path) -> Path:
        """
        Convert hi-res / .flac / .m4a / .opus stems to a cached 44.1 kHz stereo OGG
        for guaranteed Web Audio decoding in all browsers (e.g. 24-bit/96kHz FLAC),
        while keeping the original lossless file for PSP .ATM encoding.
        """
        if file_path.suffix.lower() not in (".flac", ".m4a", ".opus"):
            return file_path
        tools = detect_audio_tools()
        ffmpeg = tools.get("ffmpeg")
        if not ffmpeg:
            return file_path
        st = file_path.stat()
        cache_name = f"preview_{file_path.stem}_{st.st_size}_{int(st.st_mtime)}.ogg"
        cached = STATE.temp_dir / re.sub(r"[^A-Za-z0-9_.-]", "_", cache_name)
        if cached.is_file() and cached.stat().st_size > 1024:
            return cached
        r = subprocess.run(
            [ffmpeg, "-y", "-i", str(file_path), "-ar", "44100", "-ac", "2", "-c:a", "libvorbis", "-q:a", "5", str(cached)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        if r.returncode == 0 and cached.is_file() and cached.stat().st_size > 1024:
            return cached
        return file_path

    def _serve_file_range(self, file_path: Path) -> None:
        size = file_path.stat().st_size
        ext_mime = {
            ".flac": "audio/flac",
            ".ogg": "audio/ogg",
            ".opus": "audio/ogg",
            ".wav": "audio/wav",
            ".mp3": "audio/mpeg",
            ".m4a": "audio/mp4",
        }
        ctype = ext_mime.get(file_path.suffix.lower())
        if not ctype:
            ctype, _ = mimetypes.guess_type(str(file_path))
            ctype = ctype or "audio/mpeg"
        rng = self.headers.get("Range")
        if rng and rng.startswith("bytes="):
            parts = rng[6:].split("-")
            start = int(parts[0]) if parts[0] else 0
            end = int(parts[1]) if len(parts) > 1 and parts[1] else size - 1
            end = min(end, size - 1)
            length = max(0, end - start + 1)
            with file_path.open("rb") as f:
                f.seek(start)
                chunk = f.read(length)
            self.send_response(HTTPStatus.PARTIAL_CONTENT)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
            self.send_header("Content-Length", str(len(chunk)))
            self.end_headers()
            self.wfile.write(chunk)
        else:
            data = file_path.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    def _read_raw_upload_to_file(self, dest: Path) -> int:
        """Stream raw binary POST body directly to disk (handles large FLAC/WAV files)."""
        length = int(self.headers.get("Content-Length", "0"))
        remaining = length
        with dest.open("wb") as f:
            while remaining > 0:
                chunk = self.rfile.read(min(65536, remaining))
                if not chunk:
                    break
                f.write(chunk)
                remaining -= len(chunk)
        return length - remaining

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path
        ctype = (self.headers.get("Content-Type") or "").lower()
        is_raw_bin = ctype.startswith("application/octet-stream")
        try:
            # Fast streaming binary upload path for large files (.flac, .wav, .rb3con, .atm, etc.)
            if is_raw_bin and path == "/api/upload-stem":
                from urllib.parse import unquote
                slot = int(self.headers.get("X-Slot", "-1"))
                if slot not in range(5):
                    self._send_json({"ok": False, "error": "Slot must be 0..4"}, 400)
                    return
                filename = Path(unquote(self.headers.get("X-Filename", f"stem_{slot}.flac"))).name
                dest = STATE.temp_dir / f"stem{slot}_{filename}"
                self._read_raw_upload_to_file(dest)
                with STATE.lock:
                    STATE.stems[slot] = dest
                    if STATE.audio_path is None:
                        STATE.audio_path = dest
                    stems_out = STATE.stems_payload()
                self._send_json({"ok": True, "slot": slot, "filename": filename, "stems": stems_out})
                return

            if is_raw_bin and path == "/api/upload":
                from urllib.parse import unquote
                filename = Path(unquote(self.headers.get("X-Filename", "upload.bin"))).name
                dest = STATE.temp_dir / filename
                self._read_raw_upload_to_file(dest)
                self._handle_uploaded_file(dest, filename)
                return

            body = self._read_json()

            if path == "/api/new":
                title = str(body.get("title", "New Custom Song"))[:47]
                artist = str(body.get("artist", "Artist"))[:47]
                bpm = max(40.0, min(300.0, float(body.get("bpm", 120.0))))
                dur_s = max(30.0, min(900.0, float(body.get("duration_sec", 180.0))))
                chart = RBUChart(
                    title=title,
                    artist=artist,
                    tempos=[TempoPoint(0.0, 0, int(round(60_000_000.0 / bpm)))],
                )
                chart.rebuild_derived_structures(min_duration_ms=dur_s * 1000.0)
                with STATE.lock:
                    STATE.chart = chart
                    STATE.song_id = sanitize_song_id(title)
                    STATE.source_dir = None
                    STATE.existing_atm = None
                    STATE.existing_preview = None
                    if not body.get("keep_audio"):
                        STATE.audio_path = None
                        STATE.stems = {}
                self._send_json({
                    "ok": True,
                    "song_id": STATE.song_id,
                    "stems": STATE.stems_payload(),
                    "chart": chart.to_dict(),
                })
                return

            if path == "/api/import-path":
                src = Path(str(body.get("path", "")).strip().strip('"'))
                if not src.exists():
                    self._send_json({"ok": False, "error": f"Path not found: {src}"}, 400)
                    return
                con_warnings: List[str] = []
                if src.is_file() and is_stfs_package(src):
                    con_dir = STATE.temp_dir / f"rb3con_{sanitize_song_id(src.stem)}"
                    if con_dir.exists():
                        shutil.rmtree(con_dir, ignore_errors=True)
                    con_res = extract_rb3con_to_folder(src, con_dir)
                    con_warnings = list(con_res.get("warnings", []))
                    src = con_dir
                chart, meta = import_any_chart(src)
                src_dir = src if src.is_dir() else src.parent
                stem_groups = discover_audio_stem_groups(src_dir)
                tools = detect_audio_tools()
                stems: Dict[int, Path] = {}
                slot_labels = ("drums", "bass", "guitar", "vocals", "backing")
                for slot, flist in stem_groups.items():
                    non_at3 = [f for f in flist if f.suffix.lower() != ".at3"]
                    if not non_at3:
                        continue
                    if len(non_at3) > 1:
                        merged_p = STATE.temp_dir / f"merged_{slot_labels[slot]}.ogg"
                        stems[slot] = merge_stem_group_if_needed(non_at3, merged_p, tools)
                    else:
                        stems[slot] = non_at3[0]
                # Pick best browser-playable audio (mp3/ogg/wav/flac/m4a)
                browser_audio = None
                for slot in (4, 2, 0, 1, 3):
                    cand = stems.get(slot)
                    if cand and cand.suffix.lower() != ".at3":
                        browser_audio = cand
                        break
                atms = sorted([f for f in src_dir.iterdir() if f.is_file() and f.suffix.lower() == ".atm"])
                prevs = sorted([f for f in src_dir.iterdir() if f.is_file() and f.name.upper().endswith("_PREVIEW.AT3")])
                atm_info = None
                if atms:
                    try:
                        atm_info = inspect_atm_codec(atms[0])
                    except Exception as exc:
                        atm_info = {"ok": False, "error": str(exc)}
                with STATE.lock:
                    STATE.chart = chart
                    STATE.source_dir = src_dir
                    STATE.audio_path = browser_audio
                    STATE.stems = stems
                    STATE.existing_atm = atms[0] if atms else None
                    STATE.existing_preview = prevs[0] if prevs else None
                    STATE.song_id = sanitize_song_id(chart.title or src_dir.name)
                    try:
                        STATE.preview_start_ms = int(meta.get("preview_start_time", "30000") or "30000")
                    except ValueError:
                        STATE.preview_start_ms = 30000
                self._send_json({
                    "ok": True,
                    "song_id": STATE.song_id,
                    "has_audio": browser_audio is not None or bool(STATE.stems),
                    "audio_name": browser_audio.name if browser_audio else "",
                    "stems": STATE.stems_payload(),
                    "existing_atm": str(atms[0]) if atms else "",
                    "atm_info": atm_info,
                    "stems_found": [
                        f"{k}:{'+'.join(x.name for x in v)}" for k, v in sorted(stem_groups.items())
                    ],
                    "warnings": con_warnings,
                    "chart": chart.to_dict(),
                })
                return

            if path == "/api/upload-stem":
                slot = int(body.get("slot", -1))
                if slot not in range(5):
                    self._send_json({"ok": False, "error": "Slot must be 0..4"}, 400)
                    return
                filename = Path(str(body.get("filename", f"stem_{slot}.wav"))).name
                raw = base64.b64decode(str(body.get("data_b64", "")))
                dest = STATE.temp_dir / f"stem{slot}_{filename}"
                dest.write_bytes(raw)
                with STATE.lock:
                    STATE.stems[slot] = dest
                    if STATE.audio_path is None:
                        STATE.audio_path = dest
                    stems_out = STATE.stems_payload()
                self._send_json({"ok": True, "slot": slot, "filename": filename, "stems": stems_out})
                return

            if path == "/api/clear-stem":
                slot = int(body.get("slot", -1))
                with STATE.lock:
                    if slot == -1:
                        STATE.stems.clear()
                        STATE.audio_path = None
                    else:
                        STATE.stems.pop(slot, None)
                    stems_out = STATE.stems_payload()
                self._send_json({"ok": True, "stems": stems_out})
                return

            if path == "/api/extract-atm-stems":
                tools = detect_audio_tools()
                if not tools.get("ffmpeg"):
                    self._send_json({"ok": False, "error": "ffmpeg not found in tools/rbu_studio/bin/"}, 400)
                    return
                with STATE.lock:
                    atm_p = STATE.existing_atm
                if not atm_p or not atm_p.is_file():
                    self._send_json({"ok": False, "error": "No .ATM file loaded to extract stems from"}, 400)
                    return
                tracks = decode_atm(atm_p)
                stem_names = ("drums", "bass", "guitar", "vocals", "backing")
                extracted: Dict[int, Path] = {}
                for i, raw_at3 in enumerate(tracks[:5]):
                    at3_tmp = STATE.temp_dir / f"extracted_{stem_names[i]}.at3"
                    ogg_tmp = STATE.temp_dir / f"extracted_{stem_names[i]}.ogg"
                    at3_tmp.write_bytes(raw_at3)
                    # Convert each decoded ATRAC3 track to compact browser-playable OGG/WAV
                    r = subprocess.run(
                        [tools["ffmpeg"], "-y", "-i", str(at3_tmp), "-c:a", "libvorbis", "-q:a", "4", str(ogg_tmp)],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                    )
                    if r.returncode != 0 or not ogg_tmp.is_file():
                        wav_tmp = STATE.temp_dir / f"extracted_{stem_names[i]}.wav"
                        subprocess.run(
                            [tools["ffmpeg"], "-y", "-i", str(at3_tmp), str(wav_tmp)],
                            check=True,
                            stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE,
                        )
                        extracted[i] = wav_tmp
                    else:
                        extracted[i] = ogg_tmp
                with STATE.lock:
                    STATE.stems = extracted
                    STATE.audio_path = extracted.get(4) or extracted.get(0)
                    stems_out = STATE.stems_payload()
                self._send_json({"ok": True, "stems": stems_out})
                return

            if path == "/api/upload":
                filename = Path(str(body.get("filename", "upload.bin"))).name
                raw_b64 = str(body.get("data_b64", ""))
                raw = base64.b64decode(raw_b64)
                dest = STATE.temp_dir / filename
                dest.write_bytes(raw)
                self._handle_uploaded_file(dest, filename)
                return

            if path == "/api/save-chart":
                chart = RBUChart.from_dict(body.get("chart", {}))
                with STATE.lock:
                    STATE.chart = chart
                    if body.get("song_id"):
                        STATE.song_id = sanitize_song_id(str(body["song_id"]))
                    if "audio_offset_ms" in body:
                        STATE.audio_offset_ms = max(-30000, min(30000, int(round(float(body["audio_offset_ms"] or 0)))))
                self._send_json({"ok": True, "song_id": STATE.song_id, "chart": chart.to_dict()})
                return

            if path == "/api/auto-split-bars":
                chart = RBUChart.from_dict(body.get("chart", {}))
                max_ms = max(1200.0, min(10000.0, float(body.get("max_bar_ms", 3200.0))))
                scope = str(body.get("scope", "track"))  # "track", "all_diffs", or "all"
                diff_idx = max(0, min(3, int(body.get("diff", 3))))
                track_idx = max(0, min(3, int(body.get("track", 2))))
                total_splits = 0
                diffs = range(4) if scope in ("all_diffs", "all") else [diff_idx]
                tracks = range(4) if scope == "all" else [track_idx]
                for d in diffs:
                    for t in tracks:
                        total_splits += chart.auto_split_long_bars(d, t, max_bar_ms=max_ms)
                chart.rebuild_derived_structures()
                with STATE.lock:
                    STATE.chart = chart
                self._send_json({"ok": True, "splits": total_splits, "chart": chart.to_dict()})
                return

            if path == "/api/reset-bars":
                chart = RBUChart.from_dict(body.get("chart", {}))
                scope = str(body.get("scope", "track"))
                diff_idx = max(0, min(3, int(body.get("diff", 3))))
                track_idx = max(0, min(3, int(body.get("track", 2))))
                diffs = range(4) if scope in ("all_diffs", "all") else [diff_idx]
                tracks = range(4) if scope == "all" else [track_idx]
                for d in diffs:
                    for t in tracks:
                        chart.difficulties[d].custom_bars[t] = False
                        chart.difficulties[d].bars[t] = []
                chart.rebuild_derived_structures()
                with STATE.lock:
                    STATE.chart = chart
                self._send_json({"ok": True, "chart": chart.to_dict()})
                return

            if path == "/api/polish-chart":
                chart = RBUChart.from_dict(body.get("chart", {}))
                action = str(body.get("action", "humanize"))
                scope = str(body.get("scope", "track"))
                diff_idx = max(0, min(3, int(body.get("diff", 3))))
                track_idx = max(0, min(3, int(body.get("track", 2))))
                level = max(1, min(5, int(body.get("level", 2))))
                stats = polish_chart(
                    chart, action=action, diff_idx=diff_idx, track_idx=track_idx, scope=scope, level=level
                )
                with STATE.lock:
                    STATE.chart = chart
                self._send_json({"ok": True, "stats": stats, "chart": chart.to_dict()})
                return

            if path == "/api/auto-diff":
                chart = RBUChart.from_dict(body.get("chart", {}))
                # Overwrite Easy/Medium/Hard from Expert on all populated tracks
                for t in range(4):
                    exp = chart.difficulties[3].gems[t]
                    if exp:
                        easy, med, hard = generate_lower_difficulties(exp)
                        chart.difficulties[0].gems[t] = easy
                        chart.difficulties[1].gems[t] = med
                        chart.difficulties[2].gems[t] = hard
                    for d in range(4):
                        auto_generate_overdrive(chart.difficulties[d].gems[t])
                chart.rebuild_derived_structures()
                with STATE.lock:
                    STATE.chart = chart
                self._send_json({"ok": True, "chart": chart.to_dict()})
                return

            if path == "/api/export":
                chart = RBUChart.from_dict(body.get("chart", {}))
                song_id = sanitize_song_id(str(body.get("song_id") or chart.title))
                out_root = Path(str(body.get("out_dir") or (STUDIO_DIR / "output" / "CUSTOMS")).strip().strip('"'))
                build_audio = bool(body.get("build_audio", True))
                build_preview = bool(body.get("build_preview", True))
                volume_db = max(-12.0, min(12.0, float(body.get("volume_db", 0.0) or 0.0)))
                audio_offset_ms = max(-30000, min(30000, int(round(float(body.get("audio_offset_ms", 0) or 0)))))

                dest = out_root / song_id
                dest.mkdir(parents=True, exist_ok=True)
                rbu_out = dest / f"{song_id}.RBU"
                write_rbu(chart, rbu_out, rebuild=True)

                result = {
                    "ok": True,
                    "folder": str(dest),
                    "rbu": str(rbu_out),
                    "atm": "",
                    "preview": "",
                    "warnings": [],
                }

                with STATE.lock:
                    STATE.chart = chart
                    STATE.song_id = song_id
                    STATE.audio_offset_ms = audio_offset_ms
                    ex_atm = STATE.existing_atm
                    ex_prev = STATE.existing_preview
                    src_dir = STATE.source_dir
                    aud_path = STATE.audio_path
                    exp_stems = dict(STATE.stems)
                    prev_ms = STATE.preview_start_ms

                if build_audio:
                    atm_out = dest / f"{song_id}.ATM"
                    prev_out = (dest / f"{song_id}_PREVIEW.AT3") if build_preview else None
                    audio_src = src_dir if (src_dir and discover_audio_stems(src_dir)) else aud_path

                    # If user explicitly loaded custom stems or requested volume/offset shift, encode fresh ATM
                    prefer_new_stems = bool(body.get("prefer_stems", bool(exp_stems))) or (abs(volume_db) > 0.05) or (audio_offset_ms != 0)
                    if ex_atm and ex_atm.is_file() and body.get("reuse_existing_atm", True) and not prefer_new_stems:
                        info = inspect_atm_codec(ex_atm)
                        if info.get("ok"):
                            shutil.copy2(ex_atm, atm_out)
                            result["atm"] = str(atm_out)
                            if ex_prev and ex_prev.is_file() and prev_out:
                                shutil.copy2(ex_prev, prev_out)
                                result["preview"] = str(prev_out)
                        else:
                            result["warnings"].append(
                                f"Skipped existing ATM ({ex_atm.name}): {info.get('codec')} {info.get('kbps')} kbps — re-encoding required."
                            )
                            ex_atm = None

                    if not result["atm"] and (exp_stems or audio_src):
                        try:
                            info = build_atm_and_preview(
                                audio_source=audio_src,
                                out_atm=atm_out,
                                out_preview=prev_out,
                                duration_sec=chart.get_duration_ms() / 1000.0 + 3.0,
                                preview_start_ms=prev_ms,
                                explicit_stems=exp_stems if exp_stems else None,
                                volume_db=volume_db,
                                audio_offset_ms=audio_offset_ms,
                            )
                            result["atm"] = info["atm"]
                            result["preview"] = info["preview"]
                        except Exception as exc:
                            result["warnings"].append(f"Audio encoding skipped: {exc}")
                    elif not result["atm"]:
                        result["warnings"].append(
                            "No audio stems loaded; exported .RBU only. Add your .ATM file to the folder before playing."
                        )

                self._send_json(result)
                return

            self._send_json({"ok": False, "error": f"Unknown endpoint: {path}"}, 404)
        except Exception as exc:
            self._send_json({"ok": False, "error": str(exc)}, 500)

    def _handle_uploaded_file(self, dest: Path, filename: str) -> None:
        ext = dest.suffix.lower()

        if is_stfs_package(dest):
            con_dir = STATE.temp_dir / f"rb3con_{sanitize_song_id(dest.stem)}"
            if con_dir.exists():
                shutil.rmtree(con_dir, ignore_errors=True)
            con_res = extract_rb3con_to_folder(dest, con_dir)
            chart, meta = import_any_chart(con_dir)
            stem_groups = discover_audio_stem_groups(con_dir)
            tools = detect_audio_tools()
            stems: Dict[int, Path] = {}
            slot_labels = ("drums", "bass", "guitar", "vocals", "backing")
            for slot, flist in stem_groups.items():
                non_at3 = [f for f in flist if f.suffix.lower() != ".at3"]
                if not non_at3:
                    continue
                if len(non_at3) > 1:
                    stems[slot] = merge_stem_group_if_needed(
                        non_at3, STATE.temp_dir / f"merged_{slot_labels[slot]}.ogg", tools
                    )
                else:
                    stems[slot] = non_at3[0]
            browser_audio = None
            for slot in (4, 2, 0, 1, 3):
                if slot in stems:
                    browser_audio = stems[slot]
                    break
            with STATE.lock:
                STATE.chart = chart
                STATE.source_dir = con_dir
                STATE.audio_path = browser_audio
                STATE.stems = stems
                STATE.existing_atm = None
                STATE.existing_preview = None
                STATE.song_id = sanitize_song_id(chart.title or dest.stem)
                try:
                    STATE.preview_start_ms = int(meta.get("preview_start_time", "30000") or "30000")
                except ValueError:
                    STATE.preview_start_ms = 30000
                stems_out = STATE.stems_payload()
            self._send_json({
                "ok": True,
                "kind": "rb3con",
                "song_id": STATE.song_id,
                "stems": stems_out,
                "warnings": con_res.get("warnings", []),
                "chart": chart.to_dict(),
            })
            return

        if ext in (".mid", ".chart", ".rbu"):
            ini = parse_song_ini(STATE.temp_dir / "song.ini")
            chart, _ = import_any_chart(dest)
            with STATE.lock:
                STATE.chart = chart
                STATE.song_id = sanitize_song_id(chart.title or dest.stem)
                if ini:
                    STATE.preview_start_ms = int(ini.get("preview_start_time", "30000") or "30000")
            self._send_json({"ok": True, "kind": "chart", "song_id": STATE.song_id, "chart": chart.to_dict()})
            return

        if ext == ".ini":
            ini = parse_song_ini(dest)
            with STATE.lock:
                from rbu_studio.chart_importer import _apply_song_ini
                _apply_song_ini(STATE.chart, ini)
                STATE.song_id = sanitize_song_id(STATE.chart.title)
                res_chart = STATE.chart.to_dict()
            self._send_json({"ok": True, "kind": "ini", "song_id": STATE.song_id, "chart": res_chart})
            return

        if ext == ".atm":
            atm_info = inspect_atm_codec(dest)
            with STATE.lock:
                STATE.existing_atm = dest
            self._send_json({"ok": True, "kind": "atm", "existing_atm": str(dest), "atm_info": atm_info})
            return

        if ext in AUDIO_EXTS:
            low = dest.stem.lower()
            slot = 4
            if "drum" in low:
                slot = 0
            elif "bass" in low or "rhythm" in low:
                slot = 1
            elif "guitar" in low or "lead" in low:
                slot = 2
            elif "vocal" in low or "vox" in low:
                slot = 3
            with STATE.lock:
                STATE.stems[slot] = dest
                STATE.audio_path = dest
                if STATE.source_dir is None:
                    STATE.source_dir = STATE.temp_dir
                stems_out = STATE.stems_payload()
            self._send_json({"ok": True, "kind": "audio", "slot": slot, "audio_name": filename, "stems": stems_out})
            return

        self._send_json({"ok": False, "error": f"Unsupported file extension: {ext}"}, 400)


def run_cli_convert(args) -> int:
    src = Path(args.convert)
    con_tmp = None
    if src.is_file() and is_stfs_package(src):
        con_tmp = Path(tempfile.mkdtemp(prefix="rbu_cli_con_"))
        con_res = extract_rb3con_to_folder(src, con_tmp)
        for w in con_res.get("warnings", []):
            print(f"[WARN] {w}")
        src = con_tmp
    try:
        return _run_cli_convert_inner(src, args)
    finally:
        if con_tmp and con_tmp.exists():
            shutil.rmtree(con_tmp, ignore_errors=True)


def _run_cli_convert_inner(src: Path, args) -> int:
    chart, meta = import_any_chart(src)
    song_id = sanitize_song_id(args.id or chart.title or src.stem)

    out_base = Path(args.out)
    # If user passed ULUS10418 root, automatically place inside CUSTOMS/
    if (out_base / "MUSIC").is_dir() or out_base.name.upper() == "ULUS10418":
        out_base = out_base / "CUSTOMS"

    dest = out_base / song_id
    dest.mkdir(parents=True, exist_ok=True)
    rbu_path = dest / f"{song_id}.RBU"
    write_rbu(chart, rbu_path, rebuild=True)

    print(f"[OK] Built RBU: {rbu_path}")
    print(f"     Title:    {chart.title} - {chart.artist}")
    print(f"     Duration: {chart.get_duration_ms() / 1000.0:.1f}s | Expert gems: {[len(t) for t in chart.difficulties[3].gems]}")

    if not args.no_audio:
        src_dir = src if src.is_dir() else src.parent
        atm_out = dest / f"{song_id}.ATM"
        prev_out = dest / f"{song_id}_PREVIEW.AT3"
        try:
            prev_ms = int(meta.get("preview_start_time", "30000") or "30000")
        except ValueError:
            prev_ms = 30000

        try:
            stem_groups = discover_audio_stem_groups(src_dir)
            tools = detect_audio_tools()
            with tempfile.TemporaryDirectory(prefix="rbu_cli_merge_") as mtd:
                merged_stems: Dict[int, Path] = {}
                for slot, flist in stem_groups.items():
                    if len(flist) > 1:
                        merged_stems[slot] = merge_stem_group_if_needed(
                            flist, Path(mtd) / f"merged_{slot}.ogg", tools
                        )
                    elif flist:
                        merged_stems[slot] = flist[0]
                info = build_atm_and_preview(
                    audio_source=src_dir,
                    out_atm=atm_out,
                    out_preview=prev_out,
                    duration_sec=chart.get_duration_ms() / 1000.0 + 3.0,
                    preview_start_ms=prev_ms,
                    explicit_stems=merged_stems if merged_stems else None,
                    volume_db=float(getattr(args, "volume_db", 0.0) or 0.0),
                )
            print(f"[OK] Built ATM: {info['atm']} (stems: {info['stems_used']})")
            if info["preview"]:
                print(f"[OK] Built Preview: {info['preview']}")
        except Exception as exc:
            print(f"[WARN] Audio build skipped: {exc}")
            print(f"       (.RBU is ready; place ffmpeg.exe + at3tool.exe in tools/rbu_studio/bin/ to auto-build .ATM)")

    print(f"\nReady for PSP (UnpluggedDeluxe v2.4.1-fork): {dest}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="RBU Studio — Rock Band Unplugged Custom Song Importer & Visual Editor")
    parser.add_argument("--convert", help="CLI mode: convert a Clone Hero / YARG folder, .mid, or .chart into CUSTOMS/<ID>/")
    parser.add_argument("--out", default=str(STUDIO_DIR / "output" / "CUSTOMS"), help="Output CUSTOMS (or ULUS10418) folder for --convert")
    parser.add_argument("--id", help="Optional song folder ID (default: derived from song title)")
    parser.add_argument("--no-audio", action="store_true", help="Skip .ATM/.AT3 audio conversion in --convert mode")
    parser.add_argument("--volume-db", type=float, default=0.0, help="Gain adjustment in dB (-12..+12) when building .ATM")
    parser.add_argument("--host", default="127.0.0.1", help="Web server host (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8765, help="Web server port (default: 8765)")
    parser.add_argument("--no-browser", action="store_true", help="Do not auto-open browser")
    args = parser.parse_args()

    if args.convert:
        return run_cli_convert(args)

    server = ThreadingHTTPServer((args.host, args.port), StudioHandler)
    url = f"http://{args.host}:{args.port}/"
    print(f"=== RBU Studio running at {url} ===")
    print("Press Ctrl+C to stop.")
    if not args.no_browser:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down RBU Studio...")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
