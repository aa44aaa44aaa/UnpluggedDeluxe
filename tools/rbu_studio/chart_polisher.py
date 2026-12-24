"""
PSP-oriented 4-lane chart polishing utilities for Rock Band Unplugged (pure Python stdlib).

Algorithms & Harmonix measurements adapted from mabifield/rbu-custom-songs
(alternar.py & humanizar.py, MIT License):
  - PSP hand-alternation (Viterbi DP) for fast runs (<= 150 ms) and awkward
    D-pad Red+Yellow (Left+Up) chord remapping to Red+Green.
  - Expert humanization to official p99 / The Trooper burst limits without
    shifting note rhythm.
  - Same-button repetition spreading & multi-level track simplification.
"""
from __future__ import annotations

from typing import Callable, Dict, List, Set, Tuple

from .rbu_format import Gem, RBUChart

GAP_MS = 150.0
RED, YELLOW, GREEN, BLUE = 1, 2, 4, 8
LANE_POS = {RED: 0, YELLOW: 1, GREEN: 2, BLUE: 3}  # Left hand: 0,1 | Right hand: 2,3
LANE_BIT = (RED, YELLOW, GREEN, BLUE)
INF = 1e9

# Viterbi weights calibrated against all 98 official RBU Expert charts (mabifield)
W_DIST = 1.0
W_DIR = 3.0
W_TRILL = 0.6
W_REPEAT_DRUMS = 2.5

# Official p99 / The Trooper burst limits: (gap_ms, max_consecutive_notes)
BURST_LIMITS = {
    0: [(80.0, 5), (100.0, 15)],   # Drums
    1: [(80.0, 4), (100.0, 12)],   # Bass
    2: [(80.0, 8), (100.0, 27)],   # Guitar
    3: [(80.0, 4), (100.0, 8)],    # Vocals
}
FAST_CHORD_MS = 100.0


def _hand(pos: int) -> int:
    return pos // 2  # 0 = Left (Red/Yellow), 1 = Right (Green/Blue)


def _sign(x: int) -> int:
    return (1 if x > 0 else (-1 if x < 0 else 0))


def _metric_level(tick: int) -> int:
    """0 = beat, 1 = 8th, 2 = 16th, 3 = 32nd, 4 = off-grid/triplet (480 PPQ)."""
    for lvl, mod in enumerate((480, 240, 120, 60)):
        if tick % mod == 0:
            return lvl
    return 4


def _viterbi_recolor(orig: List[int], is_drums: bool = False) -> List[int]:
    n = len(orig)
    cost = [[abs(p - orig[0]) * W_DIST for p in range(4)]]
    back = [[0] * 4]
    for i in range(1, n):
        row = [INF] * 4
        ptr = [0] * 4
        for p in range(4):
            local = abs(p - orig[i]) * W_DIST
            for q in range(4):
                if cost[i - 1][q] >= INF:
                    continue
                if p == q:
                    if not is_drums:
                        continue
                    c = W_REPEAT_DRUMS
                elif _hand(p) == _hand(q):
                    continue
                else:
                    c = 0.0
                d = _sign(orig[i] - orig[i - 1])
                if d and _sign(p - q) != d:
                    c += W_DIR
                tot = cost[i - 1][q] + local + c
                if tot < row[p]:
                    row[p] = tot
                    ptr[p] = q
        cost.append(row)
        back.append(ptr)

    p = min(range(4), key=lambda k: cost[-1][k])
    out = [p]
    for i in range(n - 1, 0, -1):
        p = back[i][p]
        out.append(p)
    out.reverse()

    # Trill preservation pass: restore A-B-A patterns where hand rules allow
    for i in range(2, len(out)):
        if orig[i] == orig[i - 2] and out[i] != out[i - 2]:
            c = out[i - 2]
            ok = (c != out[i - 1] or is_drums) and (_hand(c) != _hand(out[i - 1]) or c == out[i - 1])
            if i + 1 < len(out):
                ok = ok and (c != out[i + 1] or is_drums) and (_hand(c) != _hand(out[i + 1]) or c == out[i + 1])
            if ok and abs(c - orig[i]) * W_DIST <= abs(out[i] - orig[i]) * W_DIST + W_TRILL:
                out[i] = c
    return out


def alternate_hands(
    gems: List[Gem],
    tick_to_ms: Callable[[int], float],
    gap_ms: float = GAP_MS,
    is_drums: bool = False,
) -> int:
    """
    Re-color fast single-note runs (<= gap_ms) to alternate Left/Right hands on PSP,
    and convert awkward Red+Yellow D-pad chords to Red+Green. Rhythm never changes.
    Returns count of modified gems.
    """
    if not gems:
        return 0
    changed = 0

    # Fix Red+Yellow (Left+Up on PSP D-pad) chords -> Red+Green
    for g in gems:
        if (g.lane & 0xF) == (RED | YELLOW):
            g.lane = RED | GREEN
            changed += 1

    # Collect contiguous single-note runs with gaps <= gap_ms
    runs: List[List[int]] = []
    cur: List[int] = []
    for i, g in enumerate(gems):
        is_single = (g.lane & 0xF) in LANE_POS
        if cur and (not is_single or tick_to_ms(g.tick) - tick_to_ms(gems[cur[-1]].tick) > gap_ms):
            if len(cur) >= 2:
                runs.append(cur)
            cur = []
        if is_single:
            cur.append(i)
    if len(cur) >= 2:
        runs.append(cur)

    for idx_run in runs:
        orig = [LANE_POS[gems[i].lane & 0xF] for i in idx_run]
        new_pos = _viterbi_recolor(orig, is_drums=is_drums)
        for i, p in zip(idx_run, new_pos):
            nb = LANE_BIT[p]
            if (gems[i].lane & 0xF) != nb:
                gems[i].lane = nb
                changed += 1

    return changed


def _pick_single_lane(mask: int, neighbor_mask: int) -> int:
    bits = [b for b in LANE_BIT if mask & b]
    if not bits:
        return RED
    if (neighbor_mask & 0xF) in LANE_POS:
        n_hand = _hand(LANE_POS[neighbor_mask & 0xF])
        other = [b for b in bits if _hand(LANE_POS[b]) != n_hand]
        if other:
            return other[-1]
    return bits[-1]


def _burst_spans(ms_list: List[float], limit_ms: float) -> List[Tuple[int, int]]:
    out: List[Tuple[int, int]] = []
    start = 0
    n = len(ms_list)
    for i in range(1, n + 1):
        if i == n or (ms_list[i] - ms_list[i - 1]) >= limit_ms:
            if i - 1 > start:
                out.append((start, i - 1))
            start = i
    return out


def humanize_track(
    gems: List[Gem],
    guide_ticks: Set[int],
    tick_to_ms: Callable[[int], float],
    track_idx: int,
) -> Dict[str, int]:
    """
    Humanize an Expert track to playable PSP limits (The Trooper / Harmonix p99):
      1. Reduce chords inside fast bursts (< 100 ms) to single alternating notes.
      2. Thin overly long extreme speed bursts, dropping weakest off-beat notes
         absent from Hard first (never dropping burst endpoints or OD end markers).
      3. Run PSP hand-alternation Viterbi pass.
    Modifies `gems` in-place and returns summary stats.
    """
    stats = {"chords_reduced": 0, "removed": 0, "colors_changed": 0}
    if not gems:
        return stats

    gems.sort(key=lambda g: g.tick)
    ms = [tick_to_ms(g.tick) for g in gems]

    # 1. Chords inside fast bursts (< 100 ms) -> single note
    for i, g in enumerate(gems):
        if (g.lane & 0xF) in LANE_POS:
            continue
        near = [j for j in (i - 1, i + 1) if 0 <= j < len(gems) and abs(ms[j] - ms[i]) < FAST_CHORD_MS]
        if near:
            g.lane = _pick_single_lane(g.lane, gems[near[0]].lane)
            stats["chords_reduced"] += 1

    # 2. Overly long speed bursts
    for lim_ms, max_len in BURST_LIMITS.get(track_idx, [(80.0, 6), (100.0, 18)]):
        while True:
            bad = [(a, b) for a, b in _burst_spans(ms, lim_ms) if (b - a + 1) > max_len]
            if not bad:
                break
            to_del: Set[int] = set()
            for a, b in bad:
                cut = a + max_len
                cand = [k for k in range(a + 1, b)]
                if not cand:
                    continue
                weakest = max(
                    cand,
                    key=lambda k: (
                        gems[k].overdrive != 2,
                        gems[k].tick not in guide_ticks,
                        _metric_level(gems[k].tick),
                        gems[k].duration_ticks < 240,
                        -abs(k - cut),
                    ),
                )
                to_del.add(weakest)
            if not to_del:
                break
            for idx in sorted(to_del, reverse=True):
                del gems[idx]
                del ms[idx]
                stats["removed"] += 1

    # 3. Hand alternation + D-pad chord fix
    stats["colors_changed"] = alternate_hands(
        gems, tick_to_ms, gap_ms=GAP_MS, is_drums=(track_idx == 0)
    )
    return stats


def spread_repetitions(
    gems: List[Gem],
    tick_to_ms: Callable[[int], float],
    gap_ms: float = 260.0,
) -> int:
    """
    Break up monotonous streaks of 3+ identical single-lane notes (<= gap_ms apart)
    by alternating every second note to a comfortable opposite-hand lane.
    """
    if len(gems) < 3:
        return 0
    changed = 0
    # Preferred natural PSP opposite-hand trill pairs (R<->G, Y<->B)
    partner = {RED: GREEN, YELLOW: BLUE, GREEN: RED, BLUE: YELLOW}

    i = 0
    n = len(gems)
    while i < n:
        lane = gems[i].lane & 0xF
        if lane not in LANE_POS:
            i += 1
            continue
        j = i + 1
        while (
            j < n
            and (gems[j].lane & 0xF) == lane
            and (tick_to_ms(gems[j].tick) - tick_to_ms(gems[j - 1].tick)) <= gap_ms
        ):
            j += 1
        streak_len = j - i
        if streak_len >= 3:
            alt = partner[lane]
            for k in range(i + 1, j, 2):
                gems[k].lane = alt
                changed += 1
        i = j
    return changed


def simplify_track(
    gems: List[Gem],
    tick_to_ms: Callable[[int], float],
    level: int = 2,
) -> Dict[str, int]:
    """
    Simplify a track by removing weak off-beat notes below a level-dependent gap
    and reducing fast chords. Rhythm of remaining notes is never altered.
      level 1 = Suave (130 ms)
      level 2 = Moderado (180 ms)
      level 3 = Alto (240 ms)
      level 4 = Muy alto (320 ms)
      level 5 = Extremo (420 ms)
    """
    level = max(1, min(5, int(level)))
    min_gaps = {1: 130.0, 2: 180.0, 3: 240.0, 4: 320.0, 5: 420.0}
    chord_gaps = {1: 150.0, 2: 240.0, 3: 400.0, 4: 10000.0, 5: 10000.0}
    min_gap = min_gaps[level]
    chord_gap = chord_gaps[level]

    stats = {"removed": 0, "chords_reduced": 0}
    if not gems:
        return stats

    gems.sort(key=lambda g: g.tick)

    # First reduce chords in dense regions (or all chords on levels 4-5)
    ms = [tick_to_ms(g.tick) for g in gems]
    for i, g in enumerate(gems):
        if (g.lane & 0xF) in LANE_POS:
            continue
        near = [j for j in (i - 1, i + 1) if 0 <= j < len(gems) and abs(ms[j] - ms[i]) < chord_gap]
        if near or level >= 4:
            nb = gems[near[0]].lane if near else RED
            g.lane = _pick_single_lane(g.lane, nb)
            stats["chords_reduced"] += 1

    # Greedy thinning keeping stronger metric positions when two notes are < min_gap apart
    kept: List[Gem] = []
    kept_ms: List[float] = []
    for g, m in zip(gems, ms):
        if not kept:
            kept.append(g)
            kept_ms.append(m)
            continue
        if (m - kept_ms[-1]) >= min_gap or g.overdrive == 2:
            kept.append(g)
            kept_ms.append(m)
        else:
            # Prefer keeping the rhythmically stronger beat (lower metric_level)
            prev = kept[-1]
            if prev.overdrive != 2 and _metric_level(g.tick) < _metric_level(prev.tick):
                kept[-1] = g
                kept_ms[-1] = m
            stats["removed"] += 1

    gems[:] = kept
    return stats


def polish_chart(
    chart: RBUChart,
    action: str,
    diff_idx: int = 3,
    track_idx: int = 2,
    scope: str = "track",
    level: int = 2,
) -> Dict[str, int]:
    """
    Apply a polishing action ("humanize", "alternate", "spread", "simplify")
    to either the active track or all tracks/difficulties in `chart`.
    """
    totals = {"removed": 0, "chords_reduced": 0, "colors_changed": 0}
    tracks = range(4) if scope == "all" else [track_idx]

    if action == "humanize":
        # Humanize applies to Expert (using Hard as guide) + hand alternation on lower diffs if scope=="all"
        for t in tracks:
            guide = {g.tick for g in chart.difficulties[2].gems[t]}
            r = humanize_track(chart.difficulties[3].gems[t], guide, chart.tick_to_ms, t)
            for k in totals:
                totals[k] += r[k]
            if scope == "all":
                for d in (0, 1, 2):
                    totals["colors_changed"] += alternate_hands(
                        chart.difficulties[d].gems[t], chart.tick_to_ms, is_drums=(t == 0)
                    )
    elif action == "alternate":
        diffs = range(4) if scope == "all" else [diff_idx]
        for d in diffs:
            for t in tracks:
                totals["colors_changed"] += alternate_hands(
                    chart.difficulties[d].gems[t], chart.tick_to_ms, is_drums=(t == 0)
                )
    elif action == "spread":
        diffs = range(4) if scope == "all" else [diff_idx]
        for d in diffs:
            for t in tracks:
                totals["colors_changed"] += spread_repetitions(
                    chart.difficulties[d].gems[t], chart.tick_to_ms
                )
    elif action == "simplify":
        diffs = [diff_idx] if scope != "all" else range(4)
        for d in diffs:
            for t in tracks:
                r = simplify_track(chart.difficulties[d].gems[t], chart.tick_to_ms, level=level)
                totals["removed"] += r["removed"]
                totals["chords_reduced"] += r["chords_reduced"]
                totals["colors_changed"] += alternate_hands(
                    chart.difficulties[d].gems[t], chart.tick_to_ms, is_drums=(t == 0)
                )

    chart.rebuild_derived_structures()
    return totals
