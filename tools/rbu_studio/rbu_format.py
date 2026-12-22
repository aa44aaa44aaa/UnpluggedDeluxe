"""
Full binary .RBU (v1/v2) reader, writer, and chart structure builder for Rock Band Unplugged.
Zero external dependencies — pure Python stdlib.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

CUSTOM_LOAD_SIZE = 244  # sizeof(CustomSong) - MAX_CUSTOM_LEN (48)
MAX_CUSTOM_LEN = 48
PPQ = 480

TRACK_NAMES = ("Drums", "Bass", "Guitar", "Vocals")
DIFF_NAMES = ("Easy", "Medium", "Hard", "Expert")

RBU_DIFFICULTIES = [
    "Warmup",
    "Apprentice",
    "Solid",
    "Moderate",
    "Challenging",
    "Nightmare",
    "Impossible",
]

RBU_ERAS = [
    "1960s",
    "1970s",
    "1980s",
    "1990s",
    "2000s",
]

RBU_GENRES = [
    "Alternative",
    "Blues",
    "Classic Rock",
    "Country",
    "Emo",
    "Fusion",
    "Glam",
    "Grunge",
    "Indie Rock",
    "Metal",
    "New Wave",
    "Novelty",
    "Nu-Metal",
    "Pop-Rock",
    "Prog",
    "Punk",
    "Rock",
    "Southern Rock",
    "Urban",
    "Other",
]


@dataclass
class TempoPoint:
    ms: float
    tick: int
    tempo_us: int  # microseconds per quarter note (60_000_000 / bpm)

    @property
    def bpm(self) -> float:
        return 60_000_000.0 / self.tempo_us if self.tempo_us > 0 else 120.0


@dataclass
class BeatPoint:
    tick: int
    level: int  # 1 = downbeat (measure start), 0 = normal beat


@dataclass
class MeasureChange:
    measure: int
    numerator: int
    denominator: int
    tick: int


@dataclass
class Gem:
    ms: float
    tick: int
    duration_ms: int
    duration_ticks: int
    lane: int        # bitmask: 1=Lane1(Red), 2=Lane2(Yellow), 4=Lane3(Green), 8=Lane4(Blue)
    overdrive: int = 0  # 0=normal, 1=OD phrase note (0x02000000), 2=OD phrase end (0x06000000)

    def to_dict(self) -> dict:
        return {
            "ms": round(self.ms, 3),
            "tick": int(self.tick),
            "duration_ms": int(self.duration_ms),
            "duration_ticks": int(self.duration_ticks),
            "lane": int(self.lane) & 0xF,
            "overdrive": int(self.overdrive),
        }

    @classmethod
    def from_dict(cls, d: dict) -> "Gem":
        return cls(
            ms=float(d["ms"]),
            tick=int(d["tick"]),
            duration_ms=int(d.get("duration_ms", 60)),
            duration_ticks=int(d.get("duration_ticks", 60)),
            lane=int(d["lane"]) & 0xF,
            overdrive=int(d.get("overdrive", 0)),
        )


@dataclass
class Bar:
    start_gem_id: int
    end_gem_id: int
    start_ms: float
    end_ms: float

    def to_dict(self) -> dict:
        return {
            "start_gem_id": int(self.start_gem_id),
            "end_gem_id": int(self.end_gem_id),
            "start_ms": round(self.start_ms, 3),
            "end_ms": round(self.end_ms, 3),
        }


@dataclass
class Solo:
    ms: float
    ms_duration: float
    tick: int
    tick_duration: int
    num_solo_gems: int = 0

    def to_dict(self) -> dict:
        return {
            "ms": round(self.ms, 3),
            "ms_duration": round(self.ms_duration, 3),
            "tick": int(self.tick),
            "tick_duration": int(self.tick_duration),
            "num_solo_gems": int(self.num_solo_gems),
        }

    @classmethod
    def from_dict(cls, d: dict) -> "Solo":
        return cls(
            ms=float(d["ms"]),
            ms_duration=float(d["ms_duration"]),
            tick=int(d["tick"]),
            tick_duration=int(d["tick_duration"]),
            num_solo_gems=int(d.get("num_solo_gems", 0)),
        )


@dataclass
class DifficultyChart:
    # Indexed by track: 0=Drums, 1=Bass, 2=Guitar, 3=Vocals
    gems: List[List[Gem]] = field(default_factory=lambda: [[], [], [], []])
    bars: List[List[Bar]] = field(default_factory=lambda: [[], [], [], []])
    solos: List[List[Solo]] = field(default_factory=lambda: [[], [], [], []])


@dataclass
class RBUChart:
    version: int = 2
    title: str = "Untitled Song"
    artist: str = "Unknown Artist"
    difficulty: int = 2      # 0..6
    genre: int = 16          # 0..19 (16 = Rock)
    era: int = 4             # 0..4  (4 = 2000s)
    initial_track: int = 2   # 0=Drums, 1=Bass, 2=Guitar, 3=Vocals
    track_diffs: List[int] = field(default_factory=lambda: [2, 2, 2, 2, 2])  # drums, guitar, bass, vocals, band

    tempos: List[TempoPoint] = field(default_factory=lambda: [TempoPoint(0.0, 0, 500000)])
    beats: List[BeatPoint] = field(default_factory=list)
    measures: List[MeasureChange] = field(default_factory=lambda: [MeasureChange(0, 4, 4, 0)])
    # 4 difficulties: 0=Easy, 1=Medium, 2=Hard, 3=Expert
    difficulties: List[DifficultyChart] = field(
        default_factory=lambda: [DifficultyChart() for _ in range(4)]
    )

    def tick_to_ms(self, tick: int) -> float:
        if not self.tempos:
            return tick * (500000.0 / (PPQ * 1000.0))
        tp = self.tempos[0]
        for t in self.tempos:
            if t.tick <= tick:
                tp = t
            else:
                break
        return tp.ms + (tick - tp.tick) * (tp.tempo_us / (PPQ * 1000.0))

    def ms_to_tick(self, ms: float) -> int:
        if not self.tempos or ms <= 0.0:
            return 0
        tp = self.tempos[0]
        for t in self.tempos:
            if t.ms <= ms:
                tp = t
            else:
                break
        us_per_tick = tp.tempo_us / (PPQ * 1000.0)
        if us_per_tick <= 0:
            return tp.tick
        return max(0, int(round(tp.tick + (ms - tp.ms) / us_per_tick)))

    def recompute_tempo_ms(self) -> None:
        if not self.tempos:
            self.tempos = [TempoPoint(0.0, 0, 500000)]
            return
        self.tempos.sort(key=lambda t: t.tick)
        if self.tempos[0].tick != 0:
            self.tempos.insert(0, TempoPoint(0.0, 0, self.tempos[0].tempo_us))
        self.tempos[0].ms = 0.0
        for i in range(1, len(self.tempos)):
            prev = self.tempos[i - 1]
            cur = self.tempos[i]
            cur.ms = prev.ms + (cur.tick - prev.tick) * (prev.tempo_us / (PPQ * 1000.0))

    def get_duration_ms(self) -> float:
        end_ms = 0.0
        if self.beats:
            end_ms = max(end_ms, self.tick_to_ms(self.beats[-1].tick))
        for diff in self.difficulties:
            for trk in diff.gems:
                for g in trk:
                    end_ms = max(end_ms, g.ms + g.duration_ms)
            for trk in diff.bars:
                if trk:
                    end_ms = max(end_ms, trk[-1].end_ms)
        return max(end_ms, 10000.0)

    def rebuild_derived_structures(self, min_duration_ms: float = 0.0) -> None:
        """
        Recompute tempo timestamps, beat map, per-measure BarInfo ranges, gem ms,
        and SoloEvent gem counts so the exported .RBU is always 100% consistent.
        """
        self.recompute_tempo_ms()
        if not self.measures:
            self.measures = [MeasureChange(0, 4, 4, 0)]
        self.measures.sort(key=lambda m: m.tick)
        if self.measures[0].tick != 0:
            self.measures.insert(0, MeasureChange(0, 4, 4, 0))

        # Determine song end tick
        max_tick = 0
        for diff in self.difficulties:
            for trk in diff.gems:
                for g in trk:
                    max_tick = max(max_tick, g.tick + max(g.duration_ticks, PPQ))
            for trk in diff.solos:
                for s in trk:
                    max_tick = max(max_tick, s.tick + s.tick_duration)
        if min_duration_ms > 0:
            max_tick = max(max_tick, self.ms_to_tick(min_duration_ms))
        if self.beats:
            max_tick = max(max_tick, self.beats[-1].tick)
        max_tick = max(max_tick + PPQ * 4, PPQ * 16)

        # Rebuild BeatInfo & measure boundaries from TimeSigChange list
        beats: List[BeatPoint] = []
        measure_ticks: List[int] = [0]
        cur_tick = 0
        ms_idx = 0
        while cur_tick <= max_tick:
            while ms_idx + 1 < len(self.measures) and self.measures[ms_idx + 1].tick <= cur_tick:
                ms_idx += 1
            sig = self.measures[ms_idx]
            num = max(1, min(16, sig.numerator))
            den = sig.denominator if sig.denominator in (2, 4, 8, 16) else 4
            beat_ticks = int(round(PPQ * (4.0 / den)))
            if beat_ticks <= 0:
                beat_ticks = PPQ
            for b in range(num):
                if cur_tick > max_tick:
                    break
                beats.append(BeatPoint(tick=cur_tick, level=1 if b == 0 else 0))
                cur_tick += beat_ticks
            measure_ticks.append(cur_tick)

        self.beats = beats
        measure_ms = [self.tick_to_ms(t) for t in measure_ticks]

        # Rebuild gem ms/duration_ms, bars, and solo gem counts for all 4 difficulties
        for diff in self.difficulties:
            for t in range(4):
                gems = sorted(diff.gems[t], key=lambda g: g.tick)
                # Deduplicate identical tick gems by ORing lanes
                merged: List[Gem] = []
                for g in gems:
                    if merged and merged[-1].tick == g.tick:
                        merged[-1].lane = (merged[-1].lane | g.lane) & 0xF
                        merged[-1].duration_ticks = max(merged[-1].duration_ticks, g.duration_ticks)
                        merged[-1].overdrive = max(merged[-1].overdrive, g.overdrive)
                    else:
                        merged.append(g)
                for g in merged:
                    g.ms = self.tick_to_ms(g.tick)
                    dt = max(60, min(65000, int(g.duration_ticks)))
                    g.duration_ticks = dt
                    g.duration_ms = max(
                        1, min(65000, int(round(self.tick_to_ms(g.tick + dt) - g.ms)))
                    )
                diff.gems[t] = merged

                # Build BarInfo for each measure interval [m_start, m_end)
                bars: List[Bar] = []
                gem_cursor = 0
                n_gems = len(merged)
                for m_i in range(len(measure_ticks) - 1):
                    s_tick = measure_ticks[m_i]
                    e_tick = measure_ticks[m_i + 1]
                    while gem_cursor < n_gems and merged[gem_cursor].tick < s_tick:
                        gem_cursor += 1
                    start_id = gem_cursor
                    while gem_cursor < n_gems and merged[gem_cursor].tick < e_tick:
                        gem_cursor += 1
                    end_id = gem_cursor
                    bars.append(
                        Bar(
                            start_gem_id=start_id,
                            end_gem_id=end_id,
                            start_ms=measure_ms[m_i],
                            end_ms=measure_ms[m_i + 1],
                        )
                    )
                diff.bars[t] = bars

                # Refresh solo timestamps & counts
                valid_solos: List[Solo] = []
                for s in sorted(diff.solos[t], key=lambda x: x.tick):
                    if s.tick_duration <= 0:
                        continue
                    s.ms = self.tick_to_ms(s.tick)
                    s.ms_duration = max(1.0, self.tick_to_ms(s.tick + s.tick_duration) - s.ms)
                    s_end = s.tick + s.tick_duration
                    s.num_solo_gems = sum(1 for g in merged if s.tick <= g.tick <= s_end)
                    if s.num_solo_gems > 0:
                        valid_solos.append(s)
                diff.solos[t] = valid_solos[:4]  # RBU UI supports up to 4 solo phrases per track

    def to_dict(self) -> dict:
        return {
            "version": self.version,
            "title": self.title,
            "artist": self.artist,
            "difficulty": self.difficulty,
            "genre": self.genre,
            "era": self.era,
            "initial_track": self.initial_track,
            "track_diffs": list(self.track_diffs),
            "duration_ms": round(self.get_duration_ms(), 1),
            "tempos": [
                {"ms": round(t.ms, 3), "tick": t.tick, "tempo_us": t.tempo_us, "bpm": round(t.bpm, 3)}
                for t in self.tempos
            ],
            "beats": [{"tick": b.tick, "level": b.level} for b in self.beats],
            "measures": [
                {"measure": m.measure, "numerator": m.numerator, "denominator": m.denominator, "tick": m.tick}
                for m in self.measures
            ],
            "difficulties": [
                {
                    "gems": [[g.to_dict() for g in trk] for trk in d.gems],
                    "bars": [[b.to_dict() for b in trk] for trk in d.bars],
                    "solos": [[s.to_dict() for s in trk] for trk in d.solos],
                }
                for d in self.difficulties
            ],
        }

    @classmethod
    def from_dict(cls, data: dict) -> "RBUChart":
        chart = cls(
            version=int(data.get("version", 2)),
            title=str(data.get("title", "Untitled"))[:47],
            artist=str(data.get("artist", "Unknown"))[:47],
            difficulty=max(0, min(6, int(data.get("difficulty", 2)))),
            genre=max(0, min(19, int(data.get("genre", 16)))),
            era=max(0, min(4, int(data.get("era", 4)))),
            initial_track=max(0, min(3, int(data.get("initial_track", 2)))),
            track_diffs=[max(0, min(5, int(x))) for x in data.get("track_diffs", [2, 2, 2, 2, 2])[:5]],
        )
        while len(chart.track_diffs) < 5:
            chart.track_diffs.append(2)

        chart.tempos = [
            TempoPoint(
                ms=float(t.get("ms", 0.0)),
                tick=int(t["tick"]),
                tempo_us=int(t["tempo_us"]) if "tempo_us" in t else int(round(60_000_000.0 / max(20.0, float(t.get("bpm", 120.0))))),
            )
            for t in data.get("tempos", [{"tick": 0, "tempo_us": 500000}])
        ]
        chart.measures = [
            MeasureChange(
                measure=int(m.get("measure", 0)),
                numerator=int(m.get("numerator", 4)),
                denominator=int(m.get("denominator", 4)),
                tick=int(m.get("tick", 0)),
            )
            for m in data.get("measures", [{"measure": 0, "numerator": 4, "denominator": 4, "tick": 0}])
        ]
        diffs_raw = data.get("difficulties", [])
        chart.difficulties = []
        for d_idx in range(4):
            dc = DifficultyChart()
            if d_idx < len(diffs_raw):
                dr = diffs_raw[d_idx]
                for t in range(4):
                    if t < len(dr.get("gems", [])):
                        dc.gems[t] = [Gem.from_dict(g) for g in dr["gems"][t]]
                    if t < len(dr.get("solos", [])):
                        dc.solos[t] = [Solo.from_dict(s) for s in dr["solos"][t]]
            chart.difficulties.append(dc)

        chart.rebuild_derived_structures()
        return chart


def pack_track_diffs(diffs: List[int]) -> int:
    # drum(0..3), guitar(4..7), bass(8..11), vocal(12..15), band(16..19)
    val = 0
    for i in range(5):
        v = max(0, min(5, int(diffs[i]))) if i < len(diffs) else 0
        val |= (v & 0xF) << (i * 4)
    return val


def unpack_track_diffs(bits: int) -> List[int]:
    return [(bits >> (i * 4)) & 0xF for i in range(5)]


def read_rbu(path: Path | str) -> RBUChart:
    data = Path(path).read_bytes()
    if len(data) < CUSTOM_LOAD_SIZE + 12:
        raise ValueError(f"RBU file too small: {len(data)} bytes")

    ver, disp_b, artist_b, diff, genre, era, init_trk, tdiffs = struct.unpack_from(
        "<i48s48siiiiI", data, 0
    )
    chart = RBUChart(
        version=ver,
        title=disp_b.split(b"\x00", 1)[0].decode("latin1", "replace"),
        artist=artist_b.split(b"\x00", 1)[0].decode("latin1", "replace"),
        difficulty=max(0, min(6, diff)),
        genre=max(0, min(19, genre)),
        era=max(0, min(4, era)),
        initial_track=max(0, min(3, init_trk)),
        track_diffs=unpack_track_diffs(tdiffs),
    )

    pos = CUSTOM_LOAD_SIZE

    n_tempos = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    chart.tempos = []
    for _ in range(n_tempos):
        ms, tick, tempo_us = struct.unpack_from("<fii", data, pos)
        pos += 12
        chart.tempos.append(TempoPoint(ms=ms, tick=tick, tempo_us=tempo_us))

    n_beats = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    chart.beats = []
    for _ in range(n_beats):
        tick, level = struct.unpack_from("<ii", data, pos)
        pos += 8
        chart.beats.append(BeatPoint(tick=tick, level=level))

    n_measures = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    chart.measures = []
    for _ in range(n_measures):
        measure, num, den, tick = struct.unpack_from("<iiii", data, pos)
        pos += 16
        chart.measures.append(MeasureChange(measure=measure, numerator=num, denominator=den, tick=tick))

    chart.difficulties = []
    for _ in range(4):
        sec_sz = struct.unpack_from("<i", data, pos)[0]
        pos += 4
        sec_end = pos + sec_sz
        dc = DifficultyChart()

        for t in range(4):
            ng = struct.unpack_from("<i", data, pos)[0]
            pos += 4
            gems: List[Gem] = []
            for _ in range(ng):
                ms, tick, dms, dtk, _u1, lane_byte, _u3, u4 = struct.unpack_from("<fiHHHBbi", data, pos)
                pos += 20
                od = 0
                if u4 == 0x06000000:
                    od = 2
                elif u4 == 0x02000000:
                    od = 1
                gems.append(
                    Gem(
                        ms=ms,
                        tick=tick,
                        duration_ms=dms,
                        duration_ticks=dtk,
                        lane=lane_byte & 0xF,
                        overdrive=od,
                    )
                )
            dc.gems[t] = gems

        for t in range(4):
            nb = struct.unpack_from("<i", data, pos)[0]
            pos += 4
            bars: List[Bar] = []
            for _ in range(nb):
                sg, eg, sms, ems = struct.unpack_from("<iiff", data, pos)
                pos += 16
                bars.append(Bar(start_gem_id=sg, end_gem_id=eg, start_ms=sms, end_ms=ems))
            dc.bars[t] = bars

        if ver >= 2 and pos < sec_end:
            for t in range(4):
                ns = struct.unpack_from("<i", data, pos)[0]
                pos += 4
                solos: List[Solo] = []
                for _ in range(ns):
                    sms, sdur, stk, stdur, nsg = struct.unpack_from("<ffiii", data, pos)
                    pos += 20
                    solos.append(
                        Solo(
                            ms=sms,
                            ms_duration=sdur,
                            tick=stk,
                            tick_duration=stdur,
                            num_solo_gems=nsg,
                        )
                    )
                dc.solos[t] = solos

        pos = sec_end
        chart.difficulties.append(dc)

    return chart


def write_rbu(chart: RBUChart, path: Path | str, rebuild: bool = True) -> bytes:
    if rebuild:
        chart.rebuild_derived_structures()

    out = bytearray()
    title_b = chart.title.encode("latin1", "replace")[: MAX_CUSTOM_LEN - 1].ljust(MAX_CUSTOM_LEN, b"\x00")
    artist_b = chart.artist.encode("latin1", "replace")[: MAX_CUSTOM_LEN - 1].ljust(MAX_CUSTOM_LEN, b"\x00")
    header = struct.pack(
        "<i48s48siiiiI124s",
        2,  # Always write v2 (supports solos)
        title_b,
        artist_b,
        max(0, min(6, int(chart.difficulty))),
        max(0, min(19, int(chart.genre))),
        max(0, min(4, int(chart.era))),
        max(0, min(3, int(chart.initial_track))),
        pack_track_diffs(chart.track_diffs),
        b"\x00" * 124,
    )
    assert len(header) == CUSTOM_LOAD_SIZE
    out.extend(header)

    # TempoMap
    out.extend(struct.pack("<I", len(chart.tempos)))
    for tp in chart.tempos:
        out.extend(struct.pack("<fii", float(tp.ms), int(tp.tick), int(tp.tempo_us)))

    # BeatMap
    out.extend(struct.pack("<I", len(chart.beats)))
    for bp in chart.beats:
        out.extend(struct.pack("<ii", int(bp.tick), int(bp.level)))

    # MeasureMap
    out.extend(struct.pack("<I", len(chart.measures)))
    for mp in chart.measures:
        out.extend(
            struct.pack("<iiii", int(mp.measure), int(mp.numerator), int(mp.denominator), int(mp.tick))
        )

    # 4 Difficulties
    for d_idx in range(4):
        dc = chart.difficulties[d_idx]
        sec = bytearray()

        for t in range(4):
            gems = dc.gems[t]
            sec.extend(struct.pack("<i", len(gems)))
            for g in gems:
                u3 = 8 if g.duration_ticks > 160 else 10
                u4 = 0x06000000 if g.overdrive == 2 else (0x02000000 if g.overdrive == 1 else 0)
                sec.extend(
                    struct.pack(
                        "<fiHHHBbi",
                        float(g.ms),
                        int(g.tick),
                        max(0, min(65535, int(g.duration_ms))),
                        max(0, min(65535, int(g.duration_ticks))),
                        0,
                        int(g.lane) & 0xF,
                        u3,
                        u4,
                    )
                )

        for t in range(4):
            bars = dc.bars[t]
            sec.extend(struct.pack("<i", len(bars)))
            for b in bars:
                sec.extend(
                    struct.pack(
                        "<iiff",
                        int(b.start_gem_id),
                        int(b.end_gem_id),
                        float(b.start_ms),
                        float(b.end_ms),
                    )
                )

        for t in range(4):
            solos = dc.solos[t]
            sec.extend(struct.pack("<i", len(solos)))
            for s in solos:
                sec.extend(
                    struct.pack(
                        "<ffiii",
                        float(s.ms),
                        float(s.ms_duration),
                        int(s.tick),
                        int(s.tick_duration),
                        int(s.num_solo_gems),
                    )
                )

        out.extend(struct.pack("<i", len(sec)))
        out.extend(sec)

    raw = bytes(out)
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(raw)
    return raw
