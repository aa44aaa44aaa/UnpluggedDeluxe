"""
Universal chart importer for Rock Band Unplugged (pure Python, zero pip dependencies).
Supports:
  - Clone Hero / YARG / RhythmVerse folders (song.ini + notes.mid or notes.chart)
  - Standalone .mid (Rock Band / Fortnite Festival / Clone Hero)
  - Standalone .chart (Clone Hero text format)
  - Smart 5-lane -> 4-lane PSP reduction, pitched vocals -> 4-lane melodic mapping,
    automatic Easy/Medium/Hard down-charting, and Overdrive/Solo extraction.
"""
from __future__ import annotations

import configparser
import re
import struct
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .rbu_format import (
    DifficultyChart,
    Gem,
    MeasureChange,
    PPQ,
    RBUChart,
    RBU_GENRES,
    Solo,
    TempoPoint,
)

# Standard Rock Band / Fortnite Festival MIDI note ranges per difficulty
# (Easy=0, Medium=1, Hard=2, Expert=3)
RB_DIFF_BASES = (60, 72, 84, 96)  # C3, C4, C5, C6
OD_NOTE = 116
SOLO_NOTE = 103

# Lane bitmasks for Rock Band Unplugged PSP (Left=1, Up=2, Triangle=4, Circle=8)
LANE_BITS = (1, 2, 4, 8)

# Genre keyword mapping -> RBU genre index (0..19)
GENRE_KEYWORDS = [
    ("metal", 9),
    ("nu-metal", 12),
    ("numetal", 12),
    ("punk", 15),
    ("grunge", 7),
    ("emo", 4),
    ("indie", 8),
    ("prog", 14),
    ("classic", 2),
    ("southern", 17),
    ("blues", 1),
    ("country", 3),
    ("fusion", 5),
    ("jazz", 5),
    ("glam", 6),
    ("new wave", 10),
    ("synth", 10),
    ("novelty", 11),
    ("pop", 13),
    ("hip", 18),
    ("rap", 18),
    ("r&b", 18),
    ("urban", 18),
    ("alt", 0),
    ("rock", 16),
]


def map_genre_to_rbu(genre_str: str) -> int:
    s = (genre_str or "").strip().lower()
    if not s:
        return 16  # Rock
    for idx, gname in enumerate(RBU_GENRES):
        if gname.lower() == s:
            return idx
    for kw, idx in GENRE_KEYWORDS:
        if kw in s:
            return idx
    return 19  # Other


def map_year_to_era(year_val: str | int) -> int:
    m = re.search(r"(19\d\d|20\d\d)", str(year_val or ""))
    if not m:
        return 4  # 2000s
    y = int(m.group(1))
    if y < 1970:
        return 0
    if y < 1980:
        return 1
    if y < 1990:
        return 2
    if y < 2000:
        return 3
    return 4


def parse_song_ini(ini_path: Path) -> Dict[str, str]:
    """Read Clone Hero / YARG / Phase Shift song.ini cleanly."""
    result: Dict[str, str] = {}
    if not ini_path.is_file():
        return result
    raw = ini_path.read_text(encoding="utf-8-sig", errors="replace")
    # Some song.ini files omit [song] header
    if "[song]" not in raw.lower():
        raw = "[song]\n" + raw
    cp = configparser.ConfigParser(interpolation=None, strict=False)
    try:
        cp.read_string(raw)
    except configparser.Error:
        for line in raw.splitlines():
            if "=" in line and not line.strip().startswith((";", "#", "[")):
                k, v = line.split("=", 1)
                result[k.strip().lower()] = v.strip()
        return result
    for sec in cp.sections():
        for k, v in cp.items(sec):
            result[k.strip().lower()] = v.strip()
    return result


def _clamp_tier(val: Optional[str], default: int = 2) -> int:
    try:
        n = int(str(val).strip())
        if n < 0:
            return 0
        return min(5, n)
    except (ValueError, TypeError):
        return default


# ---------------------------------------------------------------------------
# Pure-Python Standard MIDI File (.mid) Parser
# ---------------------------------------------------------------------------

def _read_vlq(buf: bytes, pos: int) -> Tuple[int, int]:
    val = 0
    while pos < len(buf):
        b = buf[pos]
        pos += 1
        val = (val << 7) | (b & 0x7F)
        if not (b & 0x80):
            break
    return val, pos


def parse_midi_file(mid_path: Path) -> Tuple[int, Dict[str, List[Tuple[int, str, tuple]]]]:
    """
    Parse a Standard MIDI File (.mid) into:
      (ticks_per_beat, {track_name: [(abs_tick, event_type, args), ...]})
    """
    data = mid_path.read_bytes()
    if len(data) < 14 or data[:4] != b"MThd":
        raise ValueError("Not a valid Standard MIDI file (missing MThd)")

    hdr_len = struct.unpack_from(">I", data, 4)[0]
    _fmt, n_tracks, division = struct.unpack_from(">HHH", data, 8)
    if division & 0x8000:
        tpq = 480
    else:
        tpq = division or 480

    pos = 8 + hdr_len
    tracks: Dict[str, List[Tuple[int, str, tuple]]] = {}

    for t_idx in range(n_tracks):
        if pos + 8 > len(data) or data[pos : pos + 4] != b"MTrk":
            break
        trk_len = struct.unpack_from(">I", data, pos + 4)[0]
        pos += 8
        trk_end = min(len(data), pos + trk_len)

        abs_tick = 0
        running_status = 0
        trk_name = f"TRACK_{t_idx}"
        events: List[Tuple[int, str, tuple]] = []

        while pos < trk_end:
            delta, pos = _read_vlq(data, pos)
            abs_tick += delta
            if pos >= trk_end:
                break

            status = data[pos]
            if status < 0x80:
                status = running_status
            else:
                pos += 1
                if status < 0xF0:
                    running_status = status

            if status == 0xFF:
                if pos >= trk_end:
                    break
                meta_type = data[pos]
                pos += 1
                mlen, pos = _read_vlq(data, pos)
                mdata = data[pos : pos + mlen]
                pos += mlen
                if meta_type == 0x03:  # Track Name
                    name = mdata.decode("latin1", "replace").strip()
                    if name:
                        trk_name = name
                elif meta_type == 0x51 and len(mdata) == 3:  # Set Tempo
                    tempo_us = (mdata[0] << 16) | (mdata[1] << 8) | mdata[2]
                    events.append((abs_tick, "tempo", (tempo_us,)))
                elif meta_type == 0x58 and len(mdata) >= 2:  # Time Signature
                    num = mdata[0]
                    den = 1 << mdata[1]
                    events.append((abs_tick, "timesig", (num, den)))
                elif meta_type == 0x2F:  # End of Track
                    break
            elif status in (0xF0, 0xF7):
                slen, pos = _read_vlq(data, pos)
                pos += slen
            else:
                ev_type = status & 0xF0
                if ev_type in (0x80, 0x90, 0xA0, 0xB0, 0xE0):
                    if pos + 2 > trk_end:
                        break
                    d1, d2 = data[pos], data[pos + 1]
                    pos += 2
                    if ev_type == 0x90 and d2 > 0:
                        events.append((abs_tick, "note_on", (d1, d2)))
                    elif ev_type == 0x80 or (ev_type == 0x90 and d2 == 0):
                        events.append((abs_tick, "note_off", (d1,)))
                elif ev_type in (0xC0, 0xD0):
                    pos += 1
                else:
                    break

        key = trk_name.upper()
        if key in tracks:
            tracks[key].extend(events)
        else:
            tracks[key] = events
        pos = trk_end

    return tpq, tracks


def _scale_tick(tick: int, src_tpq: int) -> int:
    if src_tpq == PPQ:
        return int(tick)
    return int(round(tick * (PPQ / float(src_tpq))))


def _extract_note_spans(events: List[Tuple[int, str, tuple]], src_tpq: int) -> List[Tuple[int, int, int]]:
    """Return list of (start_tick_480, duration_tick_480, pitch)."""
    active: Dict[int, int] = {}
    spans: List[Tuple[int, int, int]] = []
    for tick, ev, args in events:
        if ev == "note_on":
            pitch = args[0]
            if pitch in active:
                st = active[pitch]
                spans.append((_scale_tick(st, src_tpq), max(60, _scale_tick(tick - st, src_tpq)), pitch))
            active[pitch] = tick
        elif ev == "note_off":
            pitch = args[0]
            if pitch in active:
                st = active.pop(pitch)
                spans.append((_scale_tick(st, src_tpq), max(60, _scale_tick(tick - st, src_tpq)), pitch))
    spans.sort(key=lambda x: (x[0], x[2]))
    return spans


def _map_5lane_to_4lane(lanes_0_to_4: List[int], prev_lane: int) -> int:
    """
    Smart 5-lane (0..4) -> 4-lane PSP bitmask (1, 2, 4, 8):
      - If chart already only uses 0..3, maps 1:1.
      - Collapses 5th lane (4/Orange) cleanly to lane 3 (Circle=8), shifting
        simultaneous 3+4 chords to (2, 3) so notes never disappear and chords
        stay comfortable on PSP (max 2 notes).
    """
    uniq = sorted(set(lanes_0_to_4))
    if not uniq:
        return 1
    if len(uniq) == 1:
        x = uniq[0]
        if x <= 2:
            return LANE_BITS[x]
        if x == 3:
            # Differentiate Blue(3) vs Orange(4) slightly using previous lane contour
            return LANE_BITS[2] if prev_lane == 8 else LANE_BITS[3]
        return LANE_BITS[3]

    # Chord (2+ notes): preserve outer contour with max 2 comfortable PSP lanes
    lo = min(uniq)
    hi = max(uniq)
    l1 = min(3, lo)
    l2 = min(3, hi)
    if l1 == l2:
        l1 = max(0, l2 - 1)
    return LANE_BITS[l1] | LANE_BITS[l2]


def _extract_track_difficulties_from_midi(
    spans: List[Tuple[int, int, int]], is_vocals: bool = False
) -> Tuple[List[List[Gem]], List[List[Solo]]]:
    """Extract 4 difficulties of Gems + Solos from a MIDI track's note spans."""
    od_ranges: List[Tuple[int, int]] = []
    solo_ranges: List[Tuple[int, int]] = []

    for st, dur, pitch in spans:
        if pitch == OD_NOTE:
            od_ranges.append((st, st + dur))
        elif pitch == SOLO_NOTE:
            solo_ranges.append((st, st + dur))

    diff_gems: List[List[Gem]] = [[], [], [], []]
    diff_solos: List[List[Solo]] = [[], [], [], []]

    # Distinguish Fortnite Festival 4-lane vocals (only 60..63, 72..75, 84..87, 96..99)
    # from standard Rock Band / GH pitched vocals (chromatic pitches across 36..84).
    rb_lane_pitches = {b + k for b in RB_DIFF_BASES for k in range(5)}
    if is_vocals:
        non_lane_vocal_notes = [p for _, _, p in spans if 36 <= p <= 83 and p not in rb_lane_pitches]
        has_rb_lanes = (len(non_lane_vocal_notes) == 0) and any(p in rb_lane_pitches for _, _, p in spans)
    else:
        has_rb_lanes = any(p in rb_lane_pitches for _, _, p in spans)

    if is_vocals and not has_rb_lanes:
        # Pitched vocal track (MIDI notes 36..84): map melodic pitch contour to 4 RBU lanes!
        vocal_notes = [(st, dur, p) for st, dur, p in spans if 36 <= p <= 84]
        if vocal_notes:
            pitches = [p for _, _, p in vocal_notes]
            p_min, p_max = min(pitches), max(pitches)
            p_span = max(1, p_max - p_min)
            expert_gems: List[Gem] = []
            last_tick = -9999
            for st, dur, p in vocal_notes:
                if st - last_tick < 120:
                    continue
                lane_idx = min(3, int(((p - p_min) / float(p_span)) * 3.99))
                dt = dur if dur > 200 else 60
                expert_gems.append(Gem(ms=0.0, tick=st, duration_ms=60, duration_ticks=dt, lane=LANE_BITS[lane_idx]))
                last_tick = st
            diff_gems[3] = expert_gems
    else:
        for d_idx, base in enumerate(RB_DIFF_BASES):
            # Group simultaneous notes by tick (within 15-tick tolerance)
            raw_notes = [(st, dur, p - base) for st, dur, p in spans if base <= p <= base + 4]
            if not raw_notes:
                continue
            groups: List[Tuple[int, int, List[int]]] = []
            for st, dur, lane in raw_notes:
                if groups and abs(st - groups[-1][0]) <= 15:
                    groups[-1][2].append(lane)
                    groups[-1] = (groups[-1][0], max(groups[-1][1], dur), groups[-1][2])
                else:
                    groups.append((st, dur, [lane]))

            gems: List[Gem] = []
            prev_mask = 1
            for st, dur, lanes in groups:
                mask = _map_5lane_to_4lane(lanes, prev_mask)
                prev_mask = mask
                dt = dur if dur > 200 else 60
                gems.append(Gem(ms=0.0, tick=st, duration_ms=60, duration_ticks=dt, lane=mask))
            diff_gems[d_idx] = gems

    # Apply Overdrive flags & solos to all populated difficulties
    for d_idx in range(4):
        gems = diff_gems[d_idx]
        if od_ranges and gems:
            _apply_overdrive_ranges(gems, od_ranges)
        if solo_ranges and gems:
            diff_solos[d_idx] = [
                Solo(ms=0.0, ms_duration=0.0, tick=s0, tick_duration=max(1, s1 - s0))
                for s0, s1 in solo_ranges[:4]
            ]

    return diff_gems, diff_solos


def _apply_overdrive_ranges(gems: List[Gem], od_ranges: List[Tuple[int, int]]) -> None:
    for s0, s1 in od_ranges:
        in_od = [g for g in gems if s0 <= g.tick <= s1]
        if not in_od:
            continue
        for g in in_od[:-1]:
            g.overdrive = 1
        in_od[-1].overdrive = 2


def auto_generate_overdrive(gems: List[Gem], period_measures: int = 12) -> None:
    """If a track has no Overdrive phrases, place balanced 2-measure OD phrases automatically."""
    if not gems or any(g.overdrive > 0 for g in gems):
        return
    measure_ticks = PPQ * 4
    max_tick = gems[-1].tick
    od_ranges: List[Tuple[int, int]] = []
    cur = measure_ticks * 8
    while cur + measure_ticks * 2 < max_tick:
        od_ranges.append((cur, cur + measure_ticks * 2 - 1))
        cur += measure_ticks * period_measures
    _apply_overdrive_ranges(gems, od_ranges)


def generate_lower_difficulties(expert_gems: List[Gem]) -> Tuple[List[Gem], List[Gem], List[Gem]]:
    """
    Automatically down-chart Expert -> (Easy, Medium, Hard) when lower difficulties
    are missing (very common in Clone Hero charts!).
    """
    if not expert_gems:
        return [], [], []

    def _single_lane(mask: int) -> int:
        for b in LANE_BITS:
            if mask & b:
                return b
        return 1

    # Hard: keep ~82% of notes (min spacing 180 ticks = ~dotted 16th), keep chords
    hard: List[Gem] = []
    last_t = -9999
    for g in expert_gems:
        if g.tick - last_t >= 180 or g.overdrive == 2:
            hard.append(Gem(0.0, g.tick, 60, g.duration_ticks, g.lane, g.overdrive))
            last_t = g.tick

    # Medium: min spacing 360 ticks (8th/quarter notes), single notes only
    medium: List[Gem] = []
    last_t = -9999
    for g in expert_gems:
        if g.tick - last_t >= 360 or g.overdrive == 2:
            medium.append(Gem(0.0, g.tick, 60, g.duration_ticks, _single_lane(g.lane), g.overdrive))
            last_t = g.tick

    # Easy: min spacing 480 ticks (quarter notes), single notes on first 3 lanes
    easy: List[Gem] = []
    last_t = -9999
    for g in expert_gems:
        if g.tick - last_t >= 480 or g.overdrive == 2:
            lane = _single_lane(g.lane)
            if lane == 8:
                lane = 4
            easy.append(Gem(0.0, g.tick, 60, g.duration_ticks, lane, g.overdrive))
            last_t = g.tick

    return easy, medium, hard


def _fill_missing_difficulties(chart: RBUChart) -> None:
    """Ensure Easy/Medium/Hard/Expert are all populated if Expert (or any diff) exists."""
    for t in range(4):
        # Find highest populated difficulty for this track
        source_gems = None
        for d in (3, 2, 1, 0):
            if chart.difficulties[d].gems[t]:
                source_gems = chart.difficulties[d].gems[t]
                break
        if not source_gems:
            continue
        if not chart.difficulties[3].gems[t]:
            chart.difficulties[3].gems[t] = [
                Gem(0.0, g.tick, 60, g.duration_ticks, g.lane, g.overdrive) for g in source_gems
            ]
        easy, med, hard = generate_lower_difficulties(chart.difficulties[3].gems[t])
        if not chart.difficulties[2].gems[t]:
            chart.difficulties[2].gems[t] = hard
        if not chart.difficulties[1].gems[t]:
            chart.difficulties[1].gems[t] = med
        if not chart.difficulties[0].gems[t]:
            chart.difficulties[0].gems[t] = easy

        for d in range(4):
            auto_generate_overdrive(chart.difficulties[d].gems[t])


# ---------------------------------------------------------------------------
# Clone Hero .chart Parser
# ---------------------------------------------------------------------------

def import_chart_file(chart_path: Path, song_ini: Optional[Dict[str, str]] = None) -> RBUChart:
    text = chart_path.read_text(encoding="utf-8-sig", errors="replace")
    sections: Dict[str, List[str]] = {}
    cur_sec: Optional[str] = None
    for line in text.splitlines():
        s = line.strip()
        if not s or s in ("{", "}"):
            continue
        if s.startswith("[") and s.endswith("]"):
            cur_sec = s[1:-1].strip()
            sections[cur_sec] = []
        elif cur_sec is not None:
            sections[cur_sec].append(s)

    song_sec: Dict[str, str] = {}
    for line in sections.get("Song", []):
        if "=" in line:
            k, v = line.split("=", 1)
            song_sec[k.strip().lower()] = v.strip().strip('"')

    resolution = int(song_sec.get("resolution", "192") or "192")
    chart = RBUChart()
    chart.title = (song_sec.get("name") or chart_path.stem)[:47]
    chart.artist = (song_sec.get("artist") or "Unknown Artist")[:47]
    chart.genre = map_genre_to_rbu(song_sec.get("genre", ""))
    chart.era = map_year_to_era(song_sec.get("year", ""))

    # Parse [SyncTrack]
    tempos: List[TempoPoint] = []
    measures: List[MeasureChange] = []
    m_num = 0
    for line in sections.get("SyncTrack", []):
        m = re.match(r"^(\d+)\s*=\s*([BT])\s+(.+)$", line)
        if not m:
            continue
        tick = _scale_tick(int(m.group(1)), resolution)
        kind = m.group(2)
        parts = m.group(3).split()
        if kind == "B" and parts:
            milli_bpm = int(parts[0])
            bpm = max(20.0, milli_bpm / 1000.0)
            tempos.append(TempoPoint(ms=0.0, tick=tick, tempo_us=int(round(60_000_000.0 / bpm))))
        elif kind == "TS" or (kind == "T" and parts):
            num = int(parts[0])
            den = (1 << int(parts[1])) if len(parts) > 1 else 4
            measures.append(MeasureChange(measure=m_num, numerator=num, denominator=den, tick=tick))
            m_num += 1
        elif line.find("= TS ") != -1:
            pass

    # Handle TS lines explicitly (`tick = TS num [den_pow]`)
    for line in sections.get("SyncTrack", []):
        m = re.match(r"^(\d+)\s*=\s*TS\s+(\d+)(?:\s+(\d+))?", line)
        if m:
            tick = _scale_tick(int(m.group(1)), resolution)
            num = int(m.group(2))
            den = (1 << int(m.group(3))) if m.group(3) else 4
            if not any(x.tick == tick for x in measures):
                measures.append(MeasureChange(measure=len(measures), numerator=num, denominator=den, tick=tick))

    chart.tempos = tempos or [TempoPoint(0.0, 0, 500000)]
    chart.measures = measures or [MeasureChange(0, 4, 4, 0)]

    # Map Clone Hero sections -> (rbu_track_idx, diff_idx)
    sec_map = {
        "EasyDrums": (0, 0), "MediumDrums": (0, 1), "HardDrums": (0, 2), "ExpertDrums": (0, 3),
        "EasyDoubleBass": (1, 0), "MediumDoubleBass": (1, 1), "HardDoubleBass": (1, 2), "ExpertDoubleBass": (1, 3),
        "EasySingle": (2, 0), "MediumSingle": (2, 1), "HardSingle": (2, 2), "ExpertSingle": (2, 3),
        "EasyKeyboard": (3, 0), "MediumKeyboard": (3, 1), "HardKeyboard": (3, 2), "ExpertKeyboard": (3, 3),
    }

    for sec_name, (t_idx, d_idx) in sec_map.items():
        if sec_name not in sections:
            continue
        grouped: Dict[int, Tuple[int, List[int]]] = {}
        od_ranges: List[Tuple[int, int]] = []
        for line in sections[sec_name]:
            m_n = re.match(r"^(\d+)\s*=\s*N\s+(\d+)\s+(\d+)", line)
            if m_n:
                tk = _scale_tick(int(m_n.group(1)), resolution)
                lane = int(m_n.group(2))
                dur = _scale_tick(int(m_n.group(3)), resolution)
                if lane <= 4:
                    if tk in grouped:
                        grouped[tk][1].append(lane)
                        grouped[tk] = (max(grouped[tk][0], dur), grouped[tk][1])
                    else:
                        grouped[tk] = (dur, [lane])
                continue
            m_s = re.match(r"^(\d+)\s*=\s*S\s+2\s+(\d+)", line)
            if m_s:
                tk = _scale_tick(int(m_s.group(1)), resolution)
                dur = _scale_tick(int(m_s.group(2)), resolution)
                od_ranges.append((tk, tk + dur))

        gems: List[Gem] = []
        prev_mask = 1
        for tk in sorted(grouped.keys()):
            dur, lanes = grouped[tk]
            mask = _map_5lane_to_4lane(lanes, prev_mask)
            prev_mask = mask
            dt = dur if dur > 200 else 60
            gems.append(Gem(ms=0.0, tick=tk, duration_ms=60, duration_ticks=dt, lane=mask))
        if od_ranges and gems:
            _apply_overdrive_ranges(gems, od_ranges)
        chart.difficulties[d_idx].gems[t_idx] = gems

    if song_ini:
        _apply_song_ini(chart, song_ini)

    _fill_missing_difficulties(chart)
    chart.initial_track = _pick_initial_track(chart)
    chart.rebuild_derived_structures()
    return chart


def import_midi_file(mid_path: Path, song_ini: Optional[Dict[str, str]] = None) -> RBUChart:
    tpq, tracks = parse_midi_file(mid_path)
    chart = RBUChart()
    chart.title = mid_path.stem[:47]
    chart.artist = "Unknown Artist"

    # Extract tempo & time signature events from all tracks (usually track 0)
    tempos: List[TempoPoint] = []
    measures: List[MeasureChange] = []
    for evs in tracks.values():
        for tk, kind, args in evs:
            st = _scale_tick(tk, tpq)
            if kind == "tempo":
                tempos.append(TempoPoint(ms=0.0, tick=st, tempo_us=args[0]))
            elif kind == "timesig":
                measures.append(MeasureChange(measure=len(measures), numerator=args[0], denominator=args[1], tick=st))

    chart.tempos = tempos or [TempoPoint(0.0, 0, 500000)]
    chart.measures = measures or [MeasureChange(0, 4, 4, 0)]

    # Match instrument MIDI tracks (supports both Rock Band & Fortnite Festival track names)
    track_candidates = [
        (0, ("PART DRUMS", "PLASTIC DRUMS", "DRUMS")),
        (1, ("PART BASS", "PLASTIC BASS", "BASS")),
        (2, ("PART GUITAR", "PLASTIC GUITAR", "GUITAR", "PART LEAD")),
        (3, ("PART VOCALS", "VOCALS", "PART KEYS", "KEYS")),
    ]

    for rbu_t, names in track_candidates:
        matched_events = None
        for cand in names:
            if cand in tracks:
                matched_events = tracks[cand]
                break
        if not matched_events:
            continue
        spans = _extract_note_spans(matched_events, tpq)
        dgems, dsolos = _extract_track_difficulties_from_midi(spans, is_vocals=(rbu_t == 3))
        for d in range(4):
            if dgems[d]:
                chart.difficulties[d].gems[rbu_t] = dgems[d]
            if dsolos[d]:
                chart.difficulties[d].solos[rbu_t] = dsolos[d]

    if song_ini:
        _apply_song_ini(chart, song_ini)

    _fill_missing_difficulties(chart)
    chart.initial_track = _pick_initial_track(chart)
    chart.rebuild_derived_structures()
    return chart


def _apply_song_ini(chart: RBUChart, ini: Dict[str, str]) -> None:
    if ini.get("name"):
        chart.title = ini["name"][:47]
    if ini.get("artist"):
        chart.artist = ini["artist"][:47]
    if ini.get("genre"):
        chart.genre = map_genre_to_rbu(ini["genre"])
    if ini.get("year"):
        chart.era = map_year_to_era(ini["year"])

    # RBU TrackDifficulties order: [drums, guitar, bass, vocals, band]
    d_drums = _clamp_tier(ini.get("diff_drums"), 2)
    d_guitar = _clamp_tier(ini.get("diff_guitar"), 2)
    d_bass = _clamp_tier(ini.get("diff_bass"), 2)
    d_vocals = _clamp_tier(ini.get("diff_vocals"), 2)
    d_band = _clamp_tier(ini.get("diff_band"), int(round((d_drums + d_guitar + d_bass + d_vocals) / 4.0)))
    chart.track_diffs = [d_drums, d_guitar, d_bass, d_vocals, d_band]
    chart.difficulty = max(0, min(6, d_band + 1))


def _pick_initial_track(chart: RBUChart) -> int:
    """Pick the instrument track that has the earliest first note on Expert."""
    best_t = 2
    best_tick = 10**9
    for t in range(4):
        gems = chart.difficulties[3].gems[t]
        if gems and gems[0].tick < best_tick:
            best_tick = gems[0].tick
            best_t = t
    return best_t


def import_any_chart(source_path: Path | str) -> Tuple[RBUChart, Dict[str, str]]:
    """
    Auto-detect and import from a Clone Hero/RhythmVerse folder, .mid, .chart, or .rbu.
    Returns (RBUChart, extra_info_dict).
    """
    p = Path(source_path)
    meta: Dict[str, str] = {}

    if p.is_dir():
        ini = parse_song_ini(p / "song.ini")
        meta.update(ini)
        # Prefer notes.mid / *.mid, then notes.chart / *.chart, then *.rbu
        mids = sorted([f for f in p.iterdir() if f.is_file() and f.suffix.lower() == ".mid"])
        charts = sorted([f for f in p.iterdir() if f.is_file() and f.suffix.lower() == ".chart"])
        rbus = sorted([f for f in p.iterdir() if f.is_file() and f.suffix.lower() == ".rbu"])

        if mids:
            chart = import_midi_file(mids[0], ini)
            meta["source_chart"] = str(mids[0])
            return chart, meta
        if charts:
            chart = import_chart_file(charts[0], ini)
            meta["source_chart"] = str(charts[0])
            return chart, meta
        if rbus:
            from .rbu_format import read_rbu
            chart = read_rbu(rbus[0])
            meta["source_chart"] = str(rbus[0])
            return chart, meta
        raise FileNotFoundError(f"No .mid, .chart, or .rbu file found in {p}")

    ext = p.suffix.lower()
    ini = parse_song_ini(p.parent / "song.ini")
    meta.update(ini)
    meta["source_chart"] = str(p)
    if ext == ".mid":
        return import_midi_file(p, ini), meta
    if ext == ".chart":
        return import_chart_file(p, ini), meta
    if ext == ".rbu":
        from .rbu_format import read_rbu
        return read_rbu(p), meta
    raise ValueError(f"Unsupported chart file type: {ext}")
