"""
Full binary .RBU (v1/v2 + optional RBFX screen-effects trailer) reader, writer,
and chart structure builder for Rock Band Unplugged.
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
SHORT_TICKS = 58
HOPO_TICKS = 170
RBFX_MAGIC = b"RBFX"
FX_OFF_ID = 36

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

# Verified in-game screen effects from RBU's BEATMATCH script VM (functions 38..52; 36 = OFF)
RBU_EFFECTS = [
    {"id": 42, "key": "fx42", "name": "VHS Morado", "color": "#a855f7"},
    {"id": 39, "key": "fx39", "name": "Visión Nocturna Verde", "color": "#22c55e"},
    {"id": 41, "key": "fx41", "name": "Rayas VHS", "color": "#94a3b8"},
    {"id": 40, "key": "fx40", "name": "B&N Antiguo VHS", "color": "#cbd5e1"},
    {"id": 47, "key": "fx47", "name": "Sepia", "color": "#d97706"},
    {"id": 48, "key": "fx48", "name": "Sepia Oscuro", "color": "#92400e"},
    {"id": 45, "key": "fx45", "name": "B&N Alto Contraste", "color": "#f8fafc"},
    {"id": 50, "key": "fx50", "name": "Película Antigua B&N", "color": "#64748b"},
    {"id": 49, "key": "fx49", "name": "Película Oscura Grano", "color": "#475569"},
    {"id": 46, "key": "fx46", "name": "Negativo", "color": "#06b6d4"},
    {"id": 51, "key": "fx51", "name": "Tinte Azul Verdoso", "color": "#0d9488"},
    {"id": 38, "key": "fx38", "name": "Desenfoque Movimiento", "color": "#60a5fa"},
    {"id": 52, "key": "fx52", "name": "Espejo / Caleidoscopio", "color": "#ec4899"},
]

VALID_EFFECT_IDS = {e["id"] for e in RBU_EFFECTS}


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
            ms=float(d.get("ms", 0.0)),
            tick=int(d["tick"]),
            duration_ms=int(d.get("duration_ms", 60)),
            duration_ticks=int(d.get("duration_ticks", SHORT_TICKS)),
            lane=int(d["lane"]) & 0xF,
            overdrive=int(d.get("overdrive", 0)),
        )


@dataclass
class Bar:
    start_gem_id: int
    end_gem_id: int
    start_ms: float
    end_ms: float
    start_tick: int = -1
    end_tick: int = -1

    def to_dict(self) -> dict:
        d = {
            "start_gem_id": int(self.start_gem_id),
            "end_gem_id": int(self.end_gem_id),
            "start_ms": round(self.start_ms, 3),
            "end_ms": round(self.end_ms, 3),
        }
        if self.start_tick >= 0:
            d["start_tick"] = int(self.start_tick)
        if self.end_tick >= 0:
            d["end_tick"] = int(self.end_tick)
        return d

    @classmethod
    def from_dict(cls, d: dict) -> "Bar":
        return cls(
            start_gem_id=int(d.get("start_gem_id", 0)),
            end_gem_id=int(d.get("end_gem_id", 0)),
            start_ms=float(d.get("start_ms", 0.0)),
            end_ms=float(d.get("end_ms", 0.0)),
            start_tick=int(d["start_tick"]) if "start_tick" in d and d["start_tick"] is not None else -1,
            end_tick=int(d["end_tick"]) if "end_tick" in d and d["end_tick"] is not None else -1,
        )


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
            ms=float(d.get("ms", 0.0)),
            ms_duration=float(d.get("ms_duration", 0.0)),
            tick=int(d["tick"]),
            tick_duration=int(d["tick_duration"]),
            num_solo_gems=int(d.get("num_solo_gems", 0)),
        )


@dataclass
class ScreenEffect:
    start_tick: int
    end_tick: int
    fx_id: int  # 38..52

    def to_dict(self) -> dict:
        return {
            "start_tick": int(self.start_tick),
            "end_tick": int(self.end_tick),
            "fx_id": int(self.fx_id),
        }

    @classmethod
    def from_dict(cls, d: dict) -> "ScreenEffect":
        return cls(
            start_tick=max(0, int(d["start_tick"])),
            end_tick=max(0, int(d["end_tick"])),
            fx_id=int(d["fx_id"]),
        )


@dataclass
class DifficultyChart:
    # Indexed by track: 0=Drums, 1=Bass, 2=Guitar, 3=Vocals
    gems: List[List[Gem]] = field(default_factory=lambda: [[], [], [], []])
    bars: List[List[Bar]] = field(default_factory=lambda: [[], [], [], []])
    solos: List[List[Solo]] = field(default_factory=lambda: [[], [], [], []])
    custom_bars: List[bool] = field(default_factory=lambda: [False, False, False, False])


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
    # Screen effects (stored in optional RBFX trailer, patched in RAM by UnpluggedDeluxe)
    effects: List[ScreenEffect] = field(default_factory=list)
    clear_template_fx: bool = True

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
        # Deduplicate same tick (keep last defined tempo at that tick)
        by_tick: Dict[int, TempoPoint] = {}
        for t in self.tempos:
            tk = max(0, int(t.tick))
            tu = max(100_000, min(3_000_000, int(t.tempo_us)))
            by_tick[tk] = TempoPoint(ms=0.0, tick=tk, tempo_us=tu)
        ordered = [by_tick[k] for k in sorted(by_tick.keys())]
        if ordered[0].tick != 0:
            ordered.insert(0, TempoPoint(0.0, 0, ordered[0].tempo_us))
        ordered[0].ms = 0.0
        for i in range(1, len(ordered)):
            prev = ordered[i - 1]
            cur = ordered[i]
            cur.ms = prev.ms + (cur.tick - prev.tick) * (prev.tempo_us / (PPQ * 1000.0))
        self.tempos = ordered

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

    def _build_bars_from_ticks(self, gems: List[Gem], boundary_ticks: List[int]) -> List[Bar]:
        """Build contiguous BarInfo list from monotonically increasing boundary ticks."""
        if len(boundary_ticks) < 2:
            return []
        bars: List[Bar] = []
        gem_cursor = 0
        n_gems = len(gems)
        for i in range(len(boundary_ticks) - 1):
            s_tick = int(boundary_ticks[i])
            e_tick = int(boundary_ticks[i + 1])
            if e_tick <= s_tick:
                continue
            while gem_cursor < n_gems and gems[gem_cursor].tick < s_tick:
                gem_cursor += 1
            start_id = gem_cursor
            while gem_cursor < n_gems and gems[gem_cursor].tick < e_tick:
                gem_cursor += 1
            end_id = gem_cursor
            bars.append(
                Bar(
                    start_gem_id=start_id,
                    end_gem_id=end_id,
                    start_ms=self.tick_to_ms(s_tick),
                    end_ms=self.tick_to_ms(e_tick),
                    start_tick=s_tick,
                    end_tick=e_tick,
                )
            )
        return bars

    def auto_split_long_bars(
        self, diff_idx: int, track_idx: int, max_bar_ms: float = 3200.0
    ) -> int:
        """
        Split overly long bars (e.g. slow-tempo 5s+ measures) evenly on beat/sub-beat
        boundaries so phrase switches stay responsive in-game. Returns number of splits.
        """
        dc = self.difficulties[diff_idx]
        cur_bars = dc.bars[track_idx]
        if not cur_bars:
            return 0
        new_bounds: List[int] = []
        splits = 0
        for b in cur_bars:
            st = b.start_tick if b.start_tick >= 0 else self.ms_to_tick(b.start_ms)
            et = b.end_tick if b.end_tick >= 0 else self.ms_to_tick(b.end_ms)
            if not new_bounds:
                new_bounds.append(st)
            dur = b.end_ms - b.start_ms
            span = et - st
            if dur > max_bar_ms and span >= PPQ * 2:
                parts = max(2, int(dur // max_bar_ms) + 1)
                # Quantize split points to nearest half-beat (240 ticks)
                step = max(240, int(round((span / float(parts)) / 240.0)) * 240)
                cur = st + step
                while cur + 240 <= et:
                    new_bounds.append(cur)
                    splits += 1
                    cur += step
            new_bounds.append(et)

        if splits > 0:
            dc.custom_bars[track_idx] = True
            dc.bars[track_idx] = self._build_bars_from_ticks(dc.gems[track_idx], new_bounds)
        return splits

    def rebuild_derived_structures(self, min_duration_ms: float = 0.0) -> None:
        """
        Recompute tempo timestamps, canonical TimeSigChange measure indices, beat map,
        BarInfo ranges (preserving custom user bar cuts), gem ms/durations, Solo button
        counts, and normalized screen effects so exported .RBU is always 100% consistent.
        """
        self.recompute_tempo_ms()

        # Normalize & deduplicate input TimeSigChanges by tick
        raw_ts: Dict[int, Tuple[int, int]] = {}
        for m in (self.measures or [MeasureChange(0, 4, 4, 0)]):
            tk = max(0, int(m.tick))
            num = max(1, min(16, int(m.numerator)))
            den = int(m.denominator) if int(m.denominator) in (2, 4, 8, 16) else 4
            raw_ts[tk] = (num, den)
        if 0 not in raw_ts:
            first_k = min(raw_ts.keys())
            raw_ts[0] = raw_ts[first_k]
        ts_list = sorted(raw_ts.items(), key=lambda x: x[0])

        # Determine song end tick without growing on repeated rebuilds
        content_max = 0
        for diff in self.difficulties:
            for trk in diff.gems:
                for g in trk:
                    content_max = max(content_max, g.tick + max(g.duration_ticks, PPQ))
            for trk in diff.solos:
                for s in trk:
                    content_max = max(content_max, s.tick + s.tick_duration)
        for ef in self.effects:
            content_max = max(content_max, ef.end_tick)
        max_tick = max(content_max + PPQ * 4, PPQ * 16)
        if min_duration_ms > 0:
            max_tick = max(max_tick, self.ms_to_tick(min_duration_ms))
        if self.beats:
            max_tick = max(max_tick, self.beats[-1].tick)

        # Rebuild BeatInfo, canonical MeasureChange (with real measure index!), and measure boundaries
        beats: List[BeatPoint] = []
        canon_measures: List[MeasureChange] = []
        measure_ticks: List[int] = [0]
        cur_tick = 0
        measure_idx = 0
        ts_idx = 0

        while cur_tick <= max_tick:
            while ts_idx + 1 < len(ts_list) and ts_list[ts_idx + 1][0] <= cur_tick:
                ts_idx += 1
            num, den = ts_list[ts_idx][1]
            if not canon_measures or (canon_measures[-1].numerator, canon_measures[-1].denominator) != (num, den):
                canon_measures.append(
                    MeasureChange(measure=measure_idx, numerator=num, denominator=den, tick=cur_tick)
                )
            beat_ticks = max(PPQ // 4, int(round(PPQ * (4.0 / den))))
            for b in range(num):
                if cur_tick > max_tick:
                    break
                beats.append(BeatPoint(tick=cur_tick, level=1 if b == 0 else 0))
                cur_tick += beat_ticks
            measure_ticks.append(cur_tick)
            measure_idx += 1

        self.measures = canon_measures or [MeasureChange(0, 4, 4, 0)]
        self.beats = beats
        song_end_tick = measure_ticks[-1]

        # Rebuild gem ms/duration_ms, bars (respecting custom_bars), and solo button counts
        for diff in self.difficulties:
            if len(diff.custom_bars) < 4:
                diff.custom_bars = list(diff.custom_bars) + [False] * (4 - len(diff.custom_bars))

            for t in range(4):
                gems = sorted(diff.gems[t], key=lambda g: g.tick)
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
                    long_note = int(g.duration_ticks) >= 240
                    dt = max(240, min(65000, int(g.duration_ticks))) if long_note else SHORT_TICKS
                    g.duration_ticks = dt
                    g.duration_ms = max(
                        1, min(65000, int(round(self.tick_to_ms(g.tick + dt) - g.ms)))
                    )
                diff.gems[t] = merged

                # Build BarInfo: preserve custom cuts if user edited bars, else follow measures
                if diff.custom_bars[t] and diff.bars[t]:
                    bounds = {0, song_end_tick}
                    for b in diff.bars[t]:
                        st = b.start_tick if b.start_tick >= 0 else self.ms_to_tick(b.start_ms)
                        et = b.end_tick if b.end_tick >= 0 else self.ms_to_tick(b.end_ms)
                        if 0 <= st <= song_end_tick:
                            bounds.add(st)
                        if 0 <= et <= song_end_tick:
                            bounds.add(et)
                    sorted_bounds = sorted(bounds)
                    diff.bars[t] = self._build_bars_from_ticks(merged, sorted_bounds)
                else:
                    diff.bars[t] = self._build_bars_from_ticks(merged, measure_ticks)

                # Refresh solo timestamps & official button counts (chords count per button!)
                valid_solos: List[Solo] = []
                for s in sorted(diff.solos[t], key=lambda x: x.tick):
                    if s.tick_duration <= 0:
                        continue
                    s.ms = self.tick_to_ms(s.tick)
                    s.ms_duration = max(1.0, self.tick_to_ms(s.tick + s.tick_duration) - s.ms)
                    s_end = s.tick + s.tick_duration
                    s.num_solo_gems = sum(
                        bin(g.lane & 0xF).count("1") for g in merged if s.tick <= g.tick <= s_end
                    )
                    if s.num_solo_gems > 0:
                        valid_solos.append(s)
                diff.solos[t] = valid_solos[:4]  # RBU UI supports up to 4 solo phrases per track

        # Normalize screen effects
        clean_fx: List[ScreenEffect] = []
        for ef in sorted(self.effects, key=lambda x: (x.start_tick, x.end_tick)):
            if ef.fx_id in VALID_EFFECT_IDS and ef.end_tick > ef.start_tick:
                clean_fx.append(
                    ScreenEffect(
                        start_tick=max(0, int(ef.start_tick)),
                        end_tick=max(1, int(ef.end_tick)),
                        fx_id=int(ef.fx_id),
                    )
                )
        self.effects = clean_fx[:256]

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
                    "custom_bars": list(d.custom_bars),
                }
                for d in self.difficulties
            ],
            "effects": [e.to_dict() for e in self.effects],
            "clear_template_fx": bool(self.clear_template_fx),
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
            clear_template_fx=bool(data.get("clear_template_fx", True)),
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
        chart.effects = [
            ScreenEffect.from_dict(e)
            for e in data.get("effects", [])
            if isinstance(e, dict) and "start_tick" in e and "end_tick" in e and "fx_id" in e
        ]

        diffs_raw = data.get("difficulties", [])
        chart.difficulties = []
        for d_idx in range(4):
            dc = DifficultyChart()
            if d_idx < len(diffs_raw):
                dr = diffs_raw[d_idx]
                cb_raw = dr.get("custom_bars", [False, False, False, False])
                for t in range(4):
                    if t < len(dr.get("gems", [])):
                        dc.gems[t] = [Gem.from_dict(g) for g in dr["gems"][t]]
                    if t < len(dr.get("solos", [])):
                        dc.solos[t] = [Solo.from_dict(s) for s in dr["solos"][t]]
                    is_custom = bool(cb_raw[t]) if t < len(cb_raw) else False
                    if is_custom and t < len(dr.get("bars", [])) and dr["bars"][t]:
                        dc.bars[t] = [Bar.from_dict(b) for b in dr["bars"][t]]
                        dc.custom_bars[t] = True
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

    measure_downbeats = [b.tick for b in chart.beats if b.level == 1]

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
                ms, tick, u08_dms, u0a, u0c, lane_byte, _fbyte, flags = struct.unpack_from("<fIHHHBBI", data, pos)
                pos += 20
                # Official/new format stores dur_ticks at +0x0C (and dur_ms+94 at +0x0A);
                # legacy mid2rbu / old RBU Studio stored dur_ticks at +0x0A and 0 or 0x7FFF at +0x0C.
                dtk = u0a if (u0c == 0 or u0c == 0x7FFF) else u0c
                od_bits = flags & 0x06000000
                od = 2 if od_bits == 0x06000000 else (1 if od_bits == 0x02000000 else 0)
                gems.append(
                    Gem(
                        ms=ms,
                        tick=int(tick),
                        duration_ms=int(u08_dms),
                        duration_ticks=int(dtk),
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
                st = chart.ms_to_tick(sms)
                et = chart.ms_to_tick(ems)
                bars.append(Bar(start_gem_id=sg, end_gem_id=eg, start_ms=sms, end_ms=ems, start_tick=st, end_tick=et))
            dc.bars[t] = bars
            # Detect if loaded bars differ from standard 1-per-measure grid
            if bars and measure_downbeats:
                if len(bars) != len(measure_downbeats) or any(
                    abs(bars[i].start_tick - measure_downbeats[i]) > 20 for i in range(len(bars))
                ):
                    dc.custom_bars[t] = True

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

    # Read optional trailing RBFX screen-effects block (backwards-compatible)
    if pos + 12 <= len(data) and data[pos : pos + 4] == RBFX_MAGIC:
        _magic, fx_flags, fx_count = struct.unpack_from("<4sII", data, pos)
        pos += 12
        chart.clear_template_fx = bool(fx_flags & 1)
        fx_count = min(fx_count, 256)
        chart.effects = []
        for _ in range(fx_count):
            if pos + 12 > len(data):
                break
            st, et, fx_id = struct.unpack_from("<iii", data, pos)
            pos += 12
            if fx_id in VALID_EFFECT_IDS and et > st:
                chart.effects.append(ScreenEffect(start_tick=st, end_tick=et, fx_id=fx_id))

    return chart


def write_rbu(chart: RBUChart, path: Path | str, rebuild: bool = True) -> bytes:
    if rebuild:
        chart.rebuild_derived_structures()

    out = bytearray()
    title_b = chart.title.encode("latin1", "replace")[: MAX_CUSTOM_LEN - 1].ljust(MAX_CUSTOM_LEN, b"\x00")
    artist_b = chart.artist.encode("latin1", "replace")[: MAX_CUSTOM_LEN - 1].ljust(MAX_CUSTOM_LEN, b"\x00")
    header = struct.pack(
        "<i48s48siiiiI124s",
        2,  # Always write v2 (supports solos + optional RBFX trailer)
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
            solos = dc.solos[t]

            # Build per-gem flags including Overdrive & official Solo markers
            gem_flags = [
                (0x06000000 if g.overdrive == 2 else (0x02000000 if g.overdrive == 1 else 0))
                for g in gems
            ]
            for s in solos:
                s_end = s.tick + s.tick_duration
                idx = [k for k, g in enumerate(gems) if s.tick <= g.tick <= s_end]
                if not idx:
                    continue
                buttons = sum(bin(gems[k].lane & 0xF).count("1") for k in idx)
                for k in idx:
                    gem_flags[k] |= 0x08000000
                gem_flags[idx[0]] |= 0x10000000 | (buttons & 0xFFFF)
                gem_flags[idx[-1]] |= 0x20000000

            sec.extend(struct.pack("<i", len(gems)))
            prev_g: Optional[Gem] = None
            for k, g in enumerate(gems):
                long_note = int(g.duration_ticks) >= 240
                dur_t = min(65535, int(g.duration_ticks)) if long_note else SHORT_TICKS
                dur_ms = max(1, min(65000, int(g.duration_ms)))
                dur_ms_plus = min(65535, dur_ms + 94)
                fbyte = 0x08 | (0 if long_note else 0x02)
                if (
                    prev_g is not None
                    and (g.lane & 0xF) != (prev_g.lane & 0xF)
                    and (g.tick - prev_g.tick) <= HOPO_TICKS
                ):
                    fbyte |= 0x01
                sec.extend(
                    struct.pack(
                        "<fIHHHBBI",
                        float(g.ms),
                        int(g.tick),
                        dur_ms,
                        dur_ms_plus,
                        dur_t,
                        int(g.lane) & 0xF,
                        fbyte,
                        gem_flags[k],
                    )
                )
                prev_g = g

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

    # Optional trailing RBFX screen-effects block (100% backwards-compatible)
    if chart.effects or chart.clear_template_fx:
        fx_flags = 1 if chart.clear_template_fx else 0
        out.extend(struct.pack("<4sII", RBFX_MAGIC, fx_flags, len(chart.effects)))
        for ef in chart.effects:
            out.extend(struct.pack("<iii", int(ef.start_tick), int(ef.end_tick), int(ef.fx_id)))

    raw = bytes(out)
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(raw)
    return raw
