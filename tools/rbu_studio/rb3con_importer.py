"""
Pure-Python Xbox 360 Rock Band 3 CON / LIVE / PIRS (STFS) package importer for RBU Studio.
Zero external Python packages required (uses stdlib + bundled ffmpeg for .mogg audio splitting).

STFS container layout & songs.dta parsing adapted from mabifield/rbu-custom-songs
(tools/rb3con.py, MIT License) and Free60 STFS documentation.
"""
from __future__ import annotations

import math
import re
import shutil
import struct
import subprocess
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .atm_pipeline import detect_audio_tools

STFS_BLOCK = 0x1000
STFS_PER_L0 = 0xAA
STFS_PER_L1 = 0x70E4

# C3 / Magma Rock Band 3 rank thresholds -> 0..6 tier
RB3_RANK_THRESHOLDS = {
    "drum":   [124, 151, 178, 242, 345, 448],
    "guitar": [139, 176, 221, 267, 333, 409],
    "bass":   [135, 181, 228, 293, 364, 436],
    "vocals": [132, 175, 218, 279, 353, 427],
    "band":   [163, 215, 243, 267, 292, 345],
    "keys":   [153, 211, 269, 327, 385, 443],
}


def is_stfs_package(path: Path) -> bool:
    try:
        with path.open("rb") as f:
            return f.read(4) in (b"CON ", b"LIVE", b"PIRS")
    except OSError:
        return False


def is_stfs_bytes(data: bytes) -> bool:
    return len(data) >= 0x400 and data[:4] in (b"CON ", b"LIVE", b"PIRS")


class STFSContainer:
    """Minimal read-only Xbox 360 STFS (CON/LIVE/PIRS) reader."""

    def __init__(self, path: Path) -> None:
        self.b = path.read_bytes()
        b = self.b
        if len(b) < 0x400 or b[:4] not in (b"CON ", b"LIVE", b"PIRS"):
            raise ValueError("El archivo no es un paquete Xbox 360 STFS válido (CON/LIVE/PIRS)")
        self.header_size = struct.unpack_from(">I", b, 0x340)[0]
        self.first_table = (self.header_size + 0xFFF) & ~0xFFF
        sep = b[0x37B]
        self.table_blocks = 1 if (sep & 1) else 2
        self.ft_blocks = struct.unpack_from("<H", b, 0x37C)[0]
        self.ft_start = b[0x37E] | (b[0x37F] << 8) | (b[0x380] << 16)

    def block_offset(self, blk: int) -> int:
        t = self.table_blocks
        adj = 0
        if blk >= STFS_PER_L0:
            adj += (blk // STFS_PER_L0 + 1) * t
        if blk >= STFS_PER_L1:
            adj += (blk // STFS_PER_L1 + 1) * t
        return self.first_table + (t + blk + adj) * STFS_BLOCK

    def _next_block(self, blk: int) -> int:
        g = blk // STFS_PER_L0
        table = self.first_table if g == 0 else self.block_offset(g * STFS_PER_L0) - self.table_blocks * STFS_BLOCK
        off = table + (blk % STFS_PER_L0) * 0x18
        return int.from_bytes(self.b[off + 0x15 : off + 0x18], "big")

    def list_files(self) -> List[dict]:
        out: List[dict] = []
        blk = self.ft_start
        for _ in range(self.ft_blocks):
            base = self.block_offset(blk)
            for i in range(STFS_BLOCK // 0x40):
                e = self.b[base + i * 0x40 : base + (i + 1) * 0x40]
                if len(e) < 0x40 or not e[0]:
                    continue
                fl = e[0x28]
                name = e[: fl & 0x3F].decode("latin-1", "replace")
                out.append({
                    "name": name,
                    "is_dir": (fl & 0x80) != 0,
                    "contiguous": (fl & 0x40) != 0,
                    "blocks": int.from_bytes(e[0x29:0x2C], "little"),
                    "start": int.from_bytes(e[0x2F:0x32], "little"),
                    "parent": struct.unpack_from(">h", e, 0x32)[0],
                    "size": struct.unpack_from(">I", e, 0x34)[0],
                })
            blk += 1
        for f in out:
            p, m, depth = f["name"], f["parent"], 0
            while 0 <= m < len(out) and depth < 32:
                p = out[m]["name"] + "/" + p
                m = out[m]["parent"]
                depth += 1
            f["path"] = p
        return out

    def read_entry(self, entry: dict) -> bytes:
        buf = bytearray()
        blk = entry["start"]
        rem = entry["size"]
        for _ in range(entry["blocks"]):
            off = self.block_offset(blk)
            take = min(STFS_BLOCK, rem)
            buf.extend(self.b[off : off + take])
            rem -= take
            if rem <= 0:
                break
            blk = (blk + 1) if entry["contiguous"] else self._next_block(blk)
        return bytes(buf[: entry["size"]])


def parse_dta(text: str) -> list:
    cleaned = re.sub(r";[^\n]*", "", text)
    tokens = re.findall(r'"[^"]*"|\'[^\']*\'|[()]|[^\s()]+', cleaned)
    stack: list = [[]]
    for tok in tokens:
        if tok == "(":
            stack.append([])
        elif tok == ")":
            if len(stack) > 1:
                node = stack.pop()
                stack[-1].append(node)
        else:
            if tok[0] in "\"'":
                val = tok[1:-1]
            else:
                try:
                    val = float(tok) if "." in tok else int(tok)
                except ValueError:
                    val = tok
            stack[-1].append(val)
    return stack[0]


def find_dta_key(node, key: str):
    if isinstance(node, list):
        if node and node[0] == key:
            return node[1:]
        for item in node:
            res = find_dta_key(item, key)
            if res is not None:
                return res
    return None


def _rank_to_tier(inst: str, rank_val) -> Optional[int]:
    if not rank_val:
        return None
    try:
        r = int(rank_val)
    except (ValueError, TypeError):
        return None
    return min(5, sum(1 for thr in RB3_RANK_THRESHOLDS.get(inst, []) if r >= thr))


def _probe_ogg_channels(ogg_path: Path, ffmpeg: str) -> int:
    """Detect Vorbis channel count from Ogg Vorbis identification header or ffmpeg stderr."""
    raw = ogg_path.read_bytes()[:4096]
    idx = raw.find(b"\x01vorbis")
    if idx >= 0 and idx + 12 <= len(raw):
        return raw[idx + 11]
    r = subprocess.run([ffmpeg, "-i", str(ogg_path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    err = r.stderr.decode("utf-8", "replace")
    m = re.search(r"Audio:.*?,\s*(\d+)\s*channels", err)
    if m:
        return int(m.group(1))
    if "stereo" in err:
        return 2
    if "mono" in err:
        return 1
    return 2


def _extract_stem_with_ffmpeg(
    ogg_path: Path,
    out_path: Path,
    channels: List[int],
    vols: List[float],
    ffmpeg: str,
) -> Optional[Path]:
    """
    Mix specific 0-based channel indices from a multi-channel .ogg (extracted from .mogg)
    into a single mono .ogg stem using ffmpeg's `pan` filter, and skip silent stems.
    """
    if not channels:
        return None
    terms = []
    for c in channels:
        db = float(vols[c]) if c < len(vols) else 0.0
        gain = min(2.0, math.pow(10.0, db / 20.0))
        terms.append(f"{gain:.4f}*c{c}")
    pan_expr = f"pan=mono|c0={'+'.join(terms)}"

    # Quick max-volume check on the first 45s + full mix to skip dummy silent channels
    r_vol = subprocess.run(
        [ffmpeg, "-hide_banner", "-i", str(ogg_path), "-af", f"{pan_expr},volumedetect", "-f", "null", "-"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    err = r_vol.stderr.decode("utf-8", "replace")
    m_max = re.search(r"max_volume:\s*(-?[\d.]+)\s*dB", err)
    if m_max and float(m_max.group(1)) <= -60.0:
        return None  # Silent placeholder stem in non-multitrack CON

    r = subprocess.run(
        [
            ffmpeg, "-y", "-i", str(ogg_path),
            "-af", f"{pan_expr},alimiter=limit=0.95",
            "-c:a", "libvorbis", "-q:a", "4",
            str(out_path),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if r.returncode != 0 or not out_path.is_file():
        wav_fb = out_path.with_suffix(".wav")
        subprocess.run(
            [ffmpeg, "-y", "-i", str(ogg_path), "-af", f"{pan_expr},alimiter=limit=0.95", str(wav_fb)],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return wav_fb
    return out_path


def extract_rb3con_to_folder(con_path: Path, dst_dir: Path) -> Dict[str, object]:
    """
    Extract a Rock Band 3 Xbox 360 CON/LIVE package into a standard Clone Hero / RBU folder:
      dst_dir/notes.mid, dst_dir/song.ini, and split stem audio files (drums/bass/guitar/vocals/song).
    """
    stfs = STFSContainer(con_path)
    entries = stfs.list_files()
    dst_dir.mkdir(parents=True, exist_ok=True)
    raw_dir = dst_dir / "_raw_con"
    raw_dir.mkdir(parents=True, exist_ok=True)

    found: Dict[str, Path] = {}
    for e in entries:
        if e["is_dir"]:
            continue
        ext = Path(e["name"]).suffix.lower()
        key = {".dta": "dta", ".mid": "mid", ".mogg": "mogg"}.get(ext)
        if not key or key in found:
            continue
        out_f = raw_dir / Path(e["name"]).name
        out_f.write_bytes(stfs.read_entry(e))
        found[key] = out_f

    if "dta" not in found or "mid" not in found:
        names = [e["path"] for e in entries if not e["is_dir"]]
        raise ValueError(f"El paquete CON no contiene songs.dta y .mid (contiene: {', '.join(names[:8])})")

    dta = parse_dta(found["dta"].read_bytes().decode("latin-1", "replace"))
    info = {
        k: (find_dta_key(dta, k) or [None])[0]
        for k in ("name", "artist", "album_name", "year_released", "genre", "song_length")
    }
    prev = find_dta_key(dta, "preview") or [30000]
    rank_node = find_dta_key(dta, "rank") or []
    ranks = {x[0]: x[1] for x in rank_node if isinstance(x, list) and len(x) == 2}

    tracks_node = find_dta_key(dta, "tracks")
    tracks_map: Dict[str, List[int]] = {}
    if tracks_node and isinstance(tracks_node[0], list):
        for item in tracks_node[0]:
            if isinstance(item, list) and len(item) == 2:
                chs = item[1] if isinstance(item[1], list) else [item[1]]
                tracks_map[str(item[0])] = [int(c) for c in chs if isinstance(c, (int, float))]

    vols_raw = find_dta_key(dta, "vols") or []
    vols = vols_raw[0] if (vols_raw and isinstance(vols_raw[0], list)) else vols_raw
    vols_f = [float(v) for v in vols if isinstance(v, (int, float))]

    # Copy MIDI
    mid_dst = dst_dir / "notes.mid"
    shutil.copy2(found["mid"], mid_dst)

    # Write song.ini
    ini_lines = [
        "[song]",
        f"name = {info['name'] or con_path.stem}",
        f"artist = {info['artist'] or 'Unknown Artist'}",
        f"album = {info['album_name'] or ''}",
        f"year = {info['year_released'] or ''}",
        f"genre = {str(info['genre'] or 'rock').capitalize()}",
        f"preview_start_time = {int(prev[0]) if prev and prev[0] is not None else 30000}",
    ]
    for ini_k, dta_k in (
        ("diff_drums", "drum"),
        ("diff_bass", "bass"),
        ("diff_guitar", "guitar"),
        ("diff_vocals", "vocals"),
        ("diff_band", "band"),
    ):
        tier = _rank_to_tier(dta_k, ranks.get(dta_k))
        if tier is not None:
            ini_lines.append(f"{ini_k} = {tier}")
    (dst_dir / "song.ini").write_text("\n".join(ini_lines) + "\n", encoding="utf-8")

    # Extract multitrack .mogg audio if present and unencrypted
    stems_written: List[str] = []
    warnings: List[str] = []
    if "mogg" in found:
        mg = found["mogg"].read_bytes()
        if len(mg) >= 8:
            ver, ogg_off = struct.unpack_from("<II", mg, 0)
            if ver != 0x0A:
                warnings.append(
                    f"El .mogg está cifrado (versión 0x{ver:X}, típico de DLC oficial Harmonix). "
                    "Se importó la partitura MIDI; carga el audio por separado o usa una versión Clone Hero."
                )
            else:
                tools = detect_audio_tools()
                ffmpeg = tools.get("ffmpeg")
                ogg_tmp = raw_dir / "audio.ogg"
                ogg_tmp.write_bytes(mg[ogg_off:])
                if not ffmpeg:
                    warnings.append("No se encontró ffmpeg para separar los canales del .mogg.")
                else:
                    n_ch = _probe_ogg_channels(ogg_tmp, ffmpeg)
                    used_chs = set()
                    slot_map = [
                        ("drum", "drums"),
                        ("bass", "bass"),
                        ("guitar", "guitar"),
                        ("vocals", "vocals"),
                    ]
                    for dta_k, out_stem in slot_map:
                        chs = [c for c in tracks_map.get(dta_k, []) if 0 <= c < n_ch]
                        used_chs.update(chs)
                        if chs:
                            out_p = _extract_stem_with_ffmpeg(
                                ogg_tmp, dst_dir / f"{out_stem}.ogg", chs, vols_f, ffmpeg
                            )
                            if out_p:
                                stems_written.append(out_p.name)

                    # Remaining channels (backing, keys, crowd) -> song.ogg
                    rem_chs = [c for c in range(n_ch) if c not in used_chs]
                    if rem_chs:
                        out_p = _extract_stem_with_ffmpeg(
                            ogg_tmp, dst_dir / "song.ogg", rem_chs, vols_f, ffmpeg
                        )
                        if out_p:
                            stems_written.append(out_p.name)

    shutil.rmtree(raw_dir, ignore_errors=True)
    return {
        "dir": str(dst_dir),
        "title": info["name"] or con_path.stem,
        "artist": info["artist"] or "Unknown Artist",
        "stems": stems_written,
        "warnings": warnings,
    }
