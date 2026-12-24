"""
Pure-Python Rock Band Unplugged .ATM encoder/decoder (HC-128 eSTREAM cipher)
and automated 66 kbps ATRAC3 audio stem + 30s preview pipeline.

Format notes / attribution:
  The Rock Band Unplugged .ATM container header and HC-128 key/IV derivation
  follow the game format documented by maodus/ATMTool.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import tempfile
import wave
from pathlib import Path
from typing import Dict, List, Optional, Tuple

TRACK_FILENAMES = (
    "drums.at3",
    "bass_guitar.at3",
    "lead_guitar.at3",
    "vocals.at3",
    "fill.at3",
)

AUDIO_EXTS = (".ogg", ".opus", ".mp3", ".wav", ".flac", ".m4a", ".at3")

# Stem filename matching keywords (Clone Hero / YARG / Rock Band multi-track conventions)
STEM_PATTERNS = {
    0: ("drums", "drum"),                         # Drums
    1: ("bass", "rhythm"),                        # Bass
    2: ("guitar", "lead"),                        # Guitar
    3: ("vocals", "vocal", "vox"),                # Vocals
    4: ("song", "backing", "fill", "crowd", "keys"),  # Backing / Fill
}


# ---------------------------------------------------------------------------
# Standard eSTREAM HC-128 Stream Cipher (pure Python)
# ---------------------------------------------------------------------------

def _rotr32(x: int, n: int) -> int:
    return ((x >> n) | ((x << (32 - n)) & 0xFFFFFFFF)) & 0xFFFFFFFF


def _hc128_crypt(key16: bytes, iv16: bytes, data: bytes) -> bytes:
    """Encrypt or decrypt bytes using standard eSTREAM HC-128."""
    k = struct.unpack("<4I", key16)
    iv = struct.unpack("<4I", iv16)

    w = [0] * 1280
    for i in range(4):
        w[i] = k[i]
        w[i + 4] = k[i]
        w[i + 8] = iv[i]
        w[i + 12] = iv[i]

    for i in range(16, 1280):
        x = w[i - 2]
        f2 = (_rotr32(x, 17) ^ _rotr32(x, 19) ^ (x >> 10)) & 0xFFFFFFFF
        y = w[i - 15]
        f1 = (_rotr32(y, 7) ^ _rotr32(y, 18) ^ (y >> 3)) & 0xFFFFFFFF
        w[i] = (f2 + w[i - 7] + f1 + w[i - 16] + i) & 0xFFFFFFFF

    P = w[256:768]
    Q = w[768:1280]

    # Run 1024 internal setup steps
    for i in range(512):
        j = i
        p_a = P[(j - 3) & 511]
        p_b = P[(j - 10) & 511]
        p_c = P[(j - 511) & 511]
        g1 = ((_rotr32(p_a, 10) ^ _rotr32(p_c, 23)) + _rotr32(p_b, 8)) & 0xFFFFFFFF
        P[j] = (P[j] + g1) & 0xFFFFFFFF
        x = P[(j - 12) & 511]
        h1 = (Q[x & 0xFF] + Q[256 + ((x >> 16) & 0xFF)]) & 0xFFFFFFFF
        P[j] = (h1 ^ P[j]) & 0xFFFFFFFF

    for i in range(512):
        j = i
        q_a = Q[(j - 3) & 511]
        q_b = Q[(j - 10) & 511]
        q_c = Q[(j - 511) & 511]
        g2 = (((q_a << 10 | q_a >> 22) ^ (q_c << 23 | q_c >> 9)) + (q_b << 8 | q_b >> 24)) & 0xFFFFFFFF
        Q[j] = (Q[j] + g2) & 0xFFFFFFFF
        x = Q[(j - 12) & 511]
        h2 = (P[x & 0xFF] + P[256 + ((x >> 16) & 0xFF)]) & 0xFFFFFFFF
        Q[j] = (h2 ^ Q[j]) & 0xFFFFFFFF

    n = len(data)
    n_words = (n + 3) // 4
    padded = data if (n % 4 == 0) else (data + b"\x00" * (4 - (n % 4)))
    words = list(struct.unpack(f"<{n_words}I", padded))
    out_words = [0] * n_words

    counter = 0
    for idx in range(n_words):
        j = counter & 511
        if counter < 512:
            p_a = P[(j - 3) & 511]
            p_b = P[(j - 10) & 511]
            p_c = P[(j - 511) & 511]
            g1 = (
                (((p_a >> 10) | ((p_a << 22) & 0xFFFFFFFF)) ^ ((p_c >> 23) | ((p_c << 9) & 0xFFFFFFFF)))
                + ((p_b >> 8) | ((p_b << 24) & 0xFFFFFFFF))
            ) & 0xFFFFFFFF
            P[j] = (P[j] + g1) & 0xFFFFFFFF
            x = P[(j - 12) & 511]
            ks = ((Q[x & 0xFF] + Q[256 + ((x >> 16) & 0xFF)]) ^ P[j]) & 0xFFFFFFFF
        else:
            q_a = Q[(j - 3) & 511]
            q_b = Q[(j - 10) & 511]
            q_c = Q[(j - 511) & 511]
            g2 = (
                ((((q_a << 10) & 0xFFFFFFFF) | (q_a >> 22)) ^ (((q_c << 23) & 0xFFFFFFFF) | (q_c >> 9)))
                + (((q_b << 8) & 0xFFFFFFFF) | (q_b >> 24))
            ) & 0xFFFFFFFF
            Q[j] = (Q[j] + g2) & 0xFFFFFFFF
            x = Q[(j - 12) & 511]
            ks = ((P[x & 0xFF] + P[256 + ((x >> 16) & 0xFF)]) ^ Q[j]) & 0xFFFFFFFF
        out_words[idx] = words[idx] ^ ks
        counter = (counter + 1) & 1023

    return struct.pack(f"<{n_words}I", *out_words)[:n]


def _atm_secret_key(header_words: Tuple[int, ...]) -> bytes:
    # ATMHeader layout: [0]=key4, [2]=key2, [4]=key1, [13]=key3
    k0 = (header_words[4] ^ 0x5156B456) & 0xFFFFFFFF
    k1 = (header_words[2] ^ 0x28CBD70B) & 0xFFFFFFFF
    k2 = (header_words[13] ^ 0x4B5AEFFC) & 0xFFFFFFFF
    k3 = (header_words[0] ^ 0x6165E84B) & 0xFFFFFFFF
    return struct.pack("<4I", k0, k1, k2, k3)


def _atm_init_vector(header_bytes: bytes, num_tracks: int, track: int) -> bytes:
    unk = ((8 - num_tracks) * 4) // num_tracks + 1
    iv = bytearray(16)
    for i in range(16):
        off = ((track * unk + (i % unk)) - track) + num_tracks * 4 + 0x14
        atm_byte = header_bytes[off]
        last_byte = 0 if i == 0 else iv[i - 1]
        # C operator precedence: `+` binds tighter than `^`!
        # atm_byte ^ (last_byte + ~atm_byte + i + track)
        rhs = (last_byte + ((~atm_byte) & 0xFF) + i + track) & 0xFF
        iv[i] = (atm_byte ^ rhs) & 0xFF
    return bytes(iv)


def decode_atm(atm_path: Path | str, max_bytes_per_track: Optional[int] = None) -> List[bytes]:
    """Decode a Rock Band Unplugged .ATM file into 5 raw .at3 track byte buffers."""
    raw = Path(atm_path).read_bytes()
    if len(raw) < 56:
        raise ValueError("ATM file too short (< 56 bytes)")

    header_bytes = raw[:56]
    hw = struct.unpack("<14I", header_bytes)
    num_tracks = hw[1]
    chunk_size = hw[3]
    track_sizes = list(hw[5 : 5 + num_tracks])
    total_bytes = sum(track_sizes)
    max_len = max(track_sizes) if track_sizes else 0

    # De-interleave 400-byte chunks
    enc_tracks = [bytearray() for _ in range(num_tracks)]
    pos = 56
    chunks_read = 0
    last_chunk = total_bytes // chunk_size
    read_sz = chunk_size
    total_read = 0

    while total_read < total_bytes and pos < len(raw):
        if chunks_read > last_chunk:
            rem = max_len % chunk_size
            read_sz = rem if rem > 0 else chunk_size
        for i in range(num_tracks):
            chunk = raw[pos : pos + read_sz]
            pos += read_sz
            remaining = track_sizes[i] - len(enc_tracks[i])
            if remaining > 0:
                take = min(remaining, len(chunk))
                enc_tracks[i].extend(chunk[:take])
                total_read += take
                chunks_read += 1

    secret_key = _atm_secret_key(hw)
    dec_tracks: List[bytes] = []
    for i in range(num_tracks):
        iv = _atm_init_vector(header_bytes, num_tracks, i)
        buf = bytes(enc_tracks[i][: max_bytes_per_track] if max_bytes_per_track else enc_tracks[i])
        dec = bytearray(_hc128_crypt(secret_key, iv, buf))
        if len(dec) >= 8:
            w0, w1 = struct.unpack_from("<II", dec, 0)
            struct.pack_into("<II", dec, 0, w0 ^ total_bytes, w1 ^ total_bytes)
        dec_tracks.append(bytes(dec))

    return dec_tracks


def encode_atm(track_buffers: List[bytes], output_path: Path | str) -> Path:
    """Encode 5 raw 66 kbps .at3 track byte buffers into a valid RBU .ATM file."""
    if len(track_buffers) != 5:
        raise ValueError(f"Expected 5 .at3 tracks, got {len(track_buffers)}")

    chunk_size = 400
    track_sizes = [len(b) for b in track_buffers]
    total_bytes = sum(track_sizes)
    max_len = max(track_sizes)

    hw = (
        0xDEADBEEF,  # key1
        5,           # num_tracks
        0xDEADBEEF,  # key2
        chunk_size,  # chunk_size
        0xDEADBEEF,  # key3
        track_sizes[0],
        track_sizes[1],
        track_sizes[2],
        track_sizes[3],
        track_sizes[4],
        0xDEADBEEF,  # key4
        0xDEADBEEF,  # word10
        0xDEADBEEF,  # word11
        0xDEADBEEF,  # word12
    )
    header_bytes = struct.pack("<14I", *hw)
    secret_key = _atm_secret_key(hw)

    enc_tracks: List[bytes] = []
    for i in range(5):
        buf = bytearray(track_buffers[i])
        if len(buf) >= 8:
            w0, w1 = struct.unpack_from("<II", buf, 0)
            struct.pack_into("<II", buf, 0, w0 ^ total_bytes, w1 ^ total_bytes)
        iv = _atm_init_vector(header_bytes, 5, i)
        enc_tracks.append(_hc128_crypt(secret_key, iv, bytes(buf)))

    out = bytearray(header_bytes)
    offsets = [0] * 5
    chunks_written = 0
    total_written = 0
    last_chunk = total_bytes // chunk_size
    write_sz = chunk_size

    while total_written < total_bytes:
        if chunks_written > last_chunk:
            rem = max_len % chunk_size
            write_sz = rem if rem > 0 else chunk_size
        for i in range(5):
            off = offsets[i]
            flen = track_sizes[i]
            if off >= flen:
                out.extend(b"\x00" * write_sz)
            else:
                rem_len = flen - off
                take = min(rem_len, write_sz)
                out.extend(enc_tracks[i][off : off + take])
                if take < write_sz:
                    out.extend(b"\x00" * (write_sz - take))
                offsets[i] += take
                total_written += take
                chunks_written += 1

    out_path = Path(output_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(out))
    return out_path


# ---------------------------------------------------------------------------
# External Audio Toolchain Detection & Stem -> 66 kbps ATRAC3 Pipeline
# ---------------------------------------------------------------------------

def detect_audio_tools(extra_dirs: Optional[List[Path]] = None) -> Dict[str, Optional[str]]:
    """Locate ffmpeg, at3tool, atracdenc, and ATMTool on PATH or tools/bin/."""
    search_dirs: List[Path] = []
    studio_root = Path(__file__).resolve().parent
    search_dirs.extend([
        studio_root / "bin",
        studio_root.parent / "bin",
        studio_root.parent.parent / "tools" / "bin",
    ])
    if extra_dirs:
        search_dirs.extend(extra_dirs)

    def _find(names: Tuple[str, ...]) -> Optional[str]:
        for d in search_dirs:
            for nm in names:
                cand = d / nm
                if cand.is_file():
                    return str(cand)
        for nm in names:
            w = shutil.which(nm)
            if w:
                return w
        return None

    return {
        "ffmpeg": _find(("ffmpeg.exe", "ffmpeg")),
        "at3tool": _find(("at3tool.exe", "at3tool", "psp_at3tool.exe")),
        "atracdenc": _find(("atracdenc.exe", "atracdenc")),
        "atmtool": _find(("ATMTool.exe", "ATMTool")),
    }


def discover_audio_stem_groups(folder: Path) -> Dict[int, List[Path]]:
    """
    Group ALL matching audio stems per RBU slot (handles GH5/RB multi-drum stems
    like drums_1.opus + drums_2.opus + drums_3.opus + drums_4.opus cleanly!).
      0=Drums, 1=Bass, 2=Guitar, 3=Vocals, 4=Fill/Backing
    """
    groups: Dict[int, List[Path]] = {}
    if not folder.is_dir():
        if folder.is_file() and folder.suffix.lower() in AUDIO_EXTS:
            return {4: [folder]}
        return groups

    audio_files = [
        f for f in sorted(folder.iterdir())
        if f.is_file() and f.suffix.lower() in AUDIO_EXTS and not f.stem.lower().endswith("_preview")
    ]
    if len(audio_files) == 1:
        return {4: [audio_files[0]]}

    for f in audio_files:
        low = f.stem.lower()
        matched = False
        for slot, keywords in STEM_PATTERNS.items():
            if any(kw in low for kw in keywords):
                groups.setdefault(slot, []).append(f)
                matched = True
                break
        if not matched:
            groups.setdefault(4, []).append(f)

    if not groups and audio_files:
        groups[4] = [audio_files[0]]
    return groups


def discover_audio_stems(folder: Path) -> Dict[int, Path]:
    """Return single primary file per slot (for callers expecting 1 path/slot)."""
    groups = discover_audio_stem_groups(folder)
    return {k: v[0] for k, v in groups.items() if v}


def merge_stem_group_if_needed(files: List[Path], out_path: Path, tools: Dict[str, Optional[str]]) -> Path:
    """If a slot has multiple files (e.g. drums_1..4.opus), mix them into one clean file via ffmpeg."""
    if len(files) == 1:
        return files[0]
    ffmpeg = tools.get("ffmpeg")
    if not ffmpeg:
        return files[0]
    cmd = [ffmpeg, "-y"]
    for f in files:
        cmd.extend(["-i", str(f)])
    fc = f"amix=inputs={len(files)}:duration=longest:dropout_transition=0:normalize=0,alimiter=limit=0.95"
    cmd.extend(["-filter_complex", fc, "-c:a", "libvorbis", "-q:a", "5", str(out_path)])
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0 or not out_path.is_file():
        wav_fb = out_path.with_suffix(".wav")
        cmd[-4:] = [str(wav_fb)]
        subprocess.run(cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        return wav_fb
    return out_path


def _write_silent_wav(path: Path, duration_sec: float, sample_rate: int = 44100, channels: int = 1) -> None:
    n_frames = max(sample_rate, int(round(duration_sec * sample_rate)))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        chunk = b"\x00" * (sample_rate * channels * 2)
        rem = n_frames
        while rem > 0:
            take = min(rem, sample_rate)
            wf.writeframes(chunk[: take * channels * 2])
            rem -= take


def _wrap_oma_atrac3_as_psp_at3(oma_path: Path, at3_path: Path, stereo: bool = False) -> None:
    """
    Convert an atracdenc ATRAC3 LP2 (.oma) file into a Sony PSP-compliant RIFF/WAVE .AT3 file.
    In ATRAC3 LP2 (codingMode=0, independent channels), each 384-byte frame holds
    two independent 192-byte mono 66.15 kbps frames.
      - stereo=False (for RBU .ATM tracks): extracts channel 0 (192 B/frame) and
        writes the exact 76-byte mono 66.2 kbps RIFF/WAVE 0x0270 header expected by RBU.
      - stereo=True (for _PREVIEW.AT3 fallback): keeps full 384 B/frame stereo 132.3 kbps
        with bytes_per_frame = 0x1000 (4096) as required by Sony sceAtrac.
    """
    raw = oma_path.read_bytes()
    if len(raw) < 96 or raw[:3] != b"EA3":
        raise RuntimeError(f"Unexpected OMA output from atracdenc ({oma_path})")
    hdr_sz = struct.unpack_from(">H", raw, 4)[0]
    payload = raw[hdr_sz:]
    n_frames = len(payload) // 384
    if n_frames <= 0:
        raise RuntimeError("atracdenc produced 0 ATRAC3 frames")

    if stereo:
        audio_data = payload[: n_frames * 384]
        channels = 2
        avg_bps = 16538
        block_align = 384
        bytes_per_frame = 0x1000  # 1024 samples * 2ch * 2B
    else:
        audio_data = b"".join(payload[i * 384 : i * 384 + 192] for i in range(n_frames))
        channels = 1
        avg_bps = 8269
        block_align = 192
        bytes_per_frame = 0x0800  # 1024 samples * 1ch * 2B

    # Sony sceAtrac requires fact.total_samples + fact.delay (1024) <= n_frames * 1024!
    # Matching Sony at3tool (-2 frames margin so hardware decoder never reads past EOF).
    n_samples = max(1024, (n_frames - 2) * 1024) if n_frames > 2 else n_frames * 1024
    fmt_extra = struct.pack("<HIHHHH", 1, bytes_per_frame, 0, 0, 1, 0)
    fmt_chunk = struct.pack(
        "<4sIHHIIHHH", b"fmt ", 32, 0x0270, channels, 44100, avg_bps, block_align, 0, 14
    ) + fmt_extra
    fact_chunk = struct.pack("<4sIII", b"fact", 8, n_samples, 1024)
    data_chunk = struct.pack("<4sI", b"data", len(audio_data)) + audio_data
    body = b"WAVE" + fmt_chunk + fact_chunk + data_chunk
    at3_path.write_bytes(struct.pack("<4sI", b"RIFF", len(body)) + body)


def _wrap_oma_atrac3plus_as_psp_at3(oma_path: Path, at3_path: Path) -> None:
    """
    Convert an atracdenc ATRAC3plus (.oma) file into a Sony PSP-compliant 52-byte
    WAVE_FORMAT_EXTENSIBLE (0xFFFE) RIFF/WAVE .AT3 preview file matching stock
    Rock Band Unplugged _PREVIEW.AT3 headers byte-for-byte.
    """
    raw = oma_path.read_bytes()
    if len(raw) < 96 or raw[:3] != b"EA3" or raw[32] != 1:
        raise RuntimeError(f"Unexpected ATRAC3+ OMA output from atracdenc ({oma_path})")
    hdr_sz = struct.unpack_from(">H", raw, 4)[0]
    cfg_bytes = raw[34:36]
    cfg = struct.unpack_from(">H", raw, 34)[0]
    frame_size = ((cfg & 0x03FF) + 1) * 8
    payload = raw[hdr_sz:]
    n_frames = len(payload) // frame_size
    if n_frames <= 0:
        raise RuntimeError("atracdenc produced 0 ATRAC3+ frames")

    audio_data = payload[: n_frames * frame_size]
    avg_bps = int(round(frame_size * 44100 / 2048))
    guid = bytes.fromhex("bfaa23e958cb7144a119fffa01e4ce62")
    fmt_chunk = (
        struct.pack(
            "<4sIHHIIHHHHI",
            b"fmt ", 52, 0xFFFE, 2, 44100, avg_bps, frame_size, 0, 34, 2048, 3,
        )
        + guid
        + struct.pack("<H", 1)
        + cfg_bytes
        + b"\x00" * 8
    )
    n_samples = max(2048, (n_frames - 2) * 2048) if n_frames > 2 else n_frames * 2048
    fact_chunk = struct.pack("<4sIII", b"fact", 8, n_samples, 2048)
    data_chunk = struct.pack("<4sI", b"data", len(audio_data)) + audio_data
    body = b"WAVE" + fmt_chunk + fact_chunk + data_chunk
    at3_path.write_bytes(struct.pack("<4sI", b"RIFF", len(body)) + body)


def _encode_wav_to_at3(
    wav_path: Path, at3_path: Path, tools: Dict[str, Optional[str]], stereo: bool = False
) -> None:
    if tools.get("at3tool"):
        br = "128" if stereo else "66"
        subprocess.run(
            [tools["at3tool"], "-e", "-br", br, str(wav_path), str(at3_path)],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return
    if tools.get("atracdenc"):
        oma_tmp = at3_path.with_suffix(".oma")
        if stereo:
            # Rock Band Unplugged _PREVIEW.AT3 files are stereo ATRAC3+ (0xFFFE)
            r = subprocess.run(
                [tools["atracdenc"], "-e", "atrac3plus", "-i", str(wav_path), "-o", str(oma_tmp)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            if r.returncode == 0 and oma_tmp.is_file() and oma_tmp.stat().st_size > 96:
                try:
                    _wrap_oma_atrac3plus_as_psp_at3(oma_tmp, at3_path)
                    return
                finally:
                    try:
                        oma_tmp.unlink()
                    except OSError:
                        pass
        subprocess.run(
            [tools["atracdenc"], "-e", "atrac3", "-i", str(wav_path), "-o", str(oma_tmp)],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        _wrap_oma_atrac3_as_psp_at3(oma_tmp, at3_path, stereo=stereo)
        try:
            oma_tmp.unlink()
        except OSError:
            pass
        return
    raise RuntimeError(
        "No ATRAC3 encoder found. Place 'at3tool.exe' or 'atracdenc.exe' "
        "into tools/rbu_studio/bin/ or add it to PATH."
    )


def build_atm_and_preview(
    audio_source: Optional[Path] = None,
    out_atm: Path = Path("out.ATM"),
    out_preview: Optional[Path] = None,
    duration_sec: float = 180.0,
    preview_start_ms: int = 30000,
    extra_tool_dirs: Optional[List[Path]] = None,
    explicit_stems: Optional[Dict[int, Path]] = None,
    volume_db: float = 0.0,
    audio_offset_ms: int = 0,
) -> Dict[str, str]:
    """
    Full automated audio pipeline:
      source folder / single mp3 / explicit 5 stems -> 5x 44.1kHz mono WAVs -> 5x 66 kbps .AT3 -> .ATM
      + optional full-band mixed 30-second fade-in/fade-out _PREVIEW.AT3!
    """
    tools = detect_audio_tools(extra_tool_dirs)
    if not tools.get("ffmpeg"):
        raise RuntimeError(
            "ffmpeg not found. Install ffmpeg (or place ffmpeg.exe in tools/rbu_studio/bin/) "
            "to convert MP3/OGG/WAV audio to PSP 66 kbps ATRAC3."
        )
    if not (tools.get("at3tool") or tools.get("atracdenc")):
        raise RuntimeError(
            "at3tool.exe (or atracdenc.exe) not found. Place at3tool.exe or atracdenc.exe in "
            "tools/rbu_studio/bin/ to encode 66 kbps ATRAC3 tracks."
        )

    stems: Dict[int, Path] = {}
    if explicit_stems:
        stems = {int(k): Path(v) for k, v in explicit_stems.items() if v and Path(v).is_file()}
    if not stems and audio_source:
        stems = discover_audio_stems(audio_source)
    if not stems:
        raise FileNotFoundError("No audio stems provided or found.")

    # Determine actual max audio duration from ffmpeg if possible
    target_dur = max(15.0, duration_sec)
    vol_db = max(-12.0, min(12.0, float(volume_db or 0.0)))
    vol_prefix = f"volume={vol_db:+.1f}dB,alimiter=limit=0.98," if abs(vol_db) > 0.05 else ""
    off_ms = max(-30000, min(30000, int(round(audio_offset_ms or 0))))
    delay_prefix = f"adelay={off_ms}:all=1," if off_ms > 0 else ""
    trim_args = ["-ss", f"{abs(off_ms) / 1000.0:.3f}"] if off_ms < 0 else []

    with tempfile.TemporaryDirectory(prefix="rbu_atm_") as td:
        tmp = Path(td)
        at3_buffers: List[bytes] = []

        for slot in range(5):
            wav_p = tmp / f"track_{slot}.wav"
            at3_p = tmp / TRACK_FILENAMES[slot]
            src = stems.get(slot)

            if src and src.suffix.lower() == ".at3" and not vol_prefix and off_ms == 0:
                at3_buffers.append(src.read_bytes())
                continue

            if src:
                subprocess.run(
                    [
                        tools["ffmpeg"], "-y", *trim_args, "-i", str(src),
                        "-ac", "1", "-ar", "44100", "-sample_fmt", "s16",
                        "-af", f"{delay_prefix}{vol_prefix}apad=whole_dur={target_dur:.2f}",
                        "-t", f"{target_dur:.2f}",
                        str(wav_p),
                    ],
                    check=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )
            else:
                _write_silent_wav(wav_p, target_dur, sample_rate=44100, channels=1)

            _encode_wav_to_at3(wav_p, at3_p, tools)
            at3_buffers.append(at3_p.read_bytes())

        encode_atm(at3_buffers, out_atm)

        # Build 30-second stereo preview with smooth fade-in / fade-out
        # Mix all provided stems together so the menu preview sounds like the full band!
        if out_preview is not None:
            start_s = max(0.0, (preview_start_ms - off_ms) / 1000.0)
            if start_s + 20.0 > target_dur:
                start_s = max(0.0, target_dur * 0.25)
            prev_wav = tmp / "preview.wav"
            stem_list = [stems[k] for k in sorted(stems.keys())]

            def _render_preview(ss: float) -> None:
                if len(stem_list) == 1:
                    subprocess.run(
                        [
                            tools["ffmpeg"], "-y", "-ss", f"{ss:.2f}", "-i", str(stem_list[0]),
                            "-t", "30", "-ac", "2", "-ar", "44100", "-sample_fmt", "s16",
                            "-af", f"{vol_prefix}afade=t=in:st=0:d=1.5,afade=t=out:st=28:d=2",
                            str(prev_wav),
                        ],
                        check=True,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                    )
                else:
                    cmd = [tools["ffmpeg"], "-y"]
                    for sp in stem_list:
                        cmd.extend(["-ss", f"{ss:.2f}", "-t", "30", "-i", str(sp)])
                    fc = (
                        f"amix=inputs={len(stem_list)}:duration=longest:dropout_transition=0:normalize=0,"
                        f"{vol_prefix}alimiter=limit=0.95,afade=t=in:st=0:d=1.5,afade=t=out:st=28:d=2"
                    )
                    cmd.extend([
                        "-filter_complex", fc,
                        "-ac", "2", "-ar", "44100", "-sample_fmt", "s16",
                        str(prev_wav),
                    ])
                    subprocess.run(cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

            _render_preview(start_s)
            # If seek went past a short audio clip, retry cleanly from 0s
            if not prev_wav.is_file() or prev_wav.stat().st_size < 4096:
                _render_preview(0.0)
            _encode_wav_to_at3(prev_wav, out_preview, tools, stereo=True)

    return {
        "atm": str(out_atm),
        "preview": str(out_preview) if out_preview else "",
        "stems_used": ",".join(f"{k}:{v.name}" for k, v in sorted(stems.items())),
    }
