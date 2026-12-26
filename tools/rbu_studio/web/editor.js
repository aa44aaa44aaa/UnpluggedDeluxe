/* RBU Studio — Visual 4-Lane Rock Band Unplugged Chart Editor */
(() => {
  const PPQ = 480;
  const LANE_BITS = [1, 2, 4, 8];
  const LANE_COLORS = ["#ef4444", "#eab308", "#22c55e", "#3b82f6"];
  const LANE_LABELS = ["← Rojo", "↑ Amar.", "△ Verde", "○ Azul"];
  const TRACK_NAMES = ["Drums", "Bass", "Guitar", "Vocals"];
  const STEM_NAMES = ["Drums", "Bass", "Guitar", "Vocals", "Backing"];
  const STEM_WAVE_COLORS = [
    "rgba(239, 68, 68, 0.22)",
    "rgba(234, 179, 8, 0.22)",
    "rgba(34, 197, 94, 0.22)",
    "rgba(59, 130, 246, 0.22)",
    "rgba(168, 85, 247, 0.18)",
  ];

  let state = {
    chart: null,
    songId: "MYCUSTOM",
    track: 2,   // Guitar default
    diff: 3,    // Expert default
    tool: "note",
    snap: 120,  // 1/16 note
    pxPerSec: 120,
    scrollSec: 0,
    playing: false,
    playSec: 0,
    playStartCtxTime: 0,
    playStartOffsetSec: 0,
    lastFrameTs: 0,
    hasAudio: false,
    stemsMeta: {},          // { "0": "drums.ogg", ... }
    stemBuffers: {},        // { 0: AudioBuffer, ... }
    stemWaveforms: {},      // { 0: Float32Array, ... }
    stemSources: {},        // active AudioBufferSourceNodes while playing
    stemGains: {},          // active GainNodes while playing
    stemVol: [1, 1, 1, 1, 1],
    stemMute: [false, false, false, false, false],
    isolateActive: false,
    pendingStemSlot: 0,
    audioDurSec: 0,
    audioOffsetMs: 0,
    dragAction: null,
    lastMetroBeat: -1,
    effectsCatalog: [],
    undoStack: [],
    redoStack: [],
    selection: null,       // { startTick, endTick }
    clipboard: null,       // [{ relTick, duration_ticks, lane, overdrive }]
  };

  let audioCtx = null;
  const canvas = document.getElementById("highwayCanvas");
  const ctx = canvas.getContext("2d");

  // --- Utilities ---
  function fmtTime(sec) {
    sec = Math.max(0, sec || 0);
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    const cs = Math.floor((sec - Math.floor(sec)) * 100);
    return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}.${String(cs).padStart(2, "0")}`;
  }

  function tickToSec(tick) {
    const tempos = state.chart?.tempos || [{ ms: 0, tick: 0, tempo_us: 500000 }];
    let tp = tempos[0];
    for (const t of tempos) {
      if (t.tick <= tick) tp = t;
      else break;
    }
    return (tp.ms + (tick - tp.tick) * (tp.tempo_us / (PPQ * 1000.0))) / 1000.0;
  }

  function secToTick(sec) {
    const ms = Math.max(0, sec * 1000.0);
    const tempos = state.chart?.tempos || [{ ms: 0, tick: 0, tempo_us: 500000 }];
    let tp = tempos[0];
    for (const t of tempos) {
      if (t.ms <= ms) tp = t;
      else break;
    }
    const msPerTick = tp.tempo_us / (PPQ * 1000.0);
    return Math.max(0, Math.round(tp.tick + (ms - tp.ms) / msPerTick));
  }

  function snapTick(tick) {
    return Math.max(0, Math.round(tick / state.snap) * state.snap);
  }

  function getActiveGems() {
    return state.chart.difficulties[state.diff].gems[state.track];
  }

  function getActiveSolos() {
    return state.chart.difficulties[state.diff].solos[state.track];
  }

  function getActiveBars() {
    return state.chart.difficulties[state.diff].bars[state.track] || [];
  }

  function getEffects() {
    if (!state.chart.effects) state.chart.effects = [];
    return state.chart.effects;
  }

  function fxById(id) {
    return state.effectsCatalog.find((e) => e.id === id) || { id, name: `FX ${id}`, color: "#38bdf8" };
  }

  function popcount4(mask) {
    let n = 0, m = mask & 0xF;
    while (m) { n += m & 1; m >>= 1; }
    return n;
  }

  // --- Undo / Redo History ---
  function cloneChart(c) {
    return JSON.parse(JSON.stringify(c));
  }

  function updateUndoButtons() {
    const u = document.getElementById("btnUndo");
    const r = document.getElementById("btnRedo");
    if (u) u.disabled = state.undoStack.length === 0;
    if (r) r.disabled = state.redoStack.length === 0;
  }

  function pushUndo() {
    if (!state.chart) return;
    state.undoStack.push(cloneChart(state.chart));
    if (state.undoStack.length > 50) state.undoStack.shift();
    state.redoStack = [];
    updateUndoButtons();
  }

  function doUndo() {
    if (!state.undoStack.length) return;
    state.redoStack.push(cloneChart(state.chart));
    state.chart = state.undoStack.pop();
    updateUndoButtons();
    refreshHeaderAndCounts();
    draw();
  }

  function doRedo() {
    if (!state.redoStack.length) return;
    state.undoStack.push(cloneChart(state.chart));
    state.chart = state.redoStack.pop();
    updateUndoButtons();
    refreshHeaderAndCounts();
    draw();
  }

  function copySelection() {
    if (!state.selection || !state.chart) return 0;
    const { startTick, endTick } = state.selection;
    const picked = getActiveGems().filter((g) => g.tick >= startTick && g.tick <= endTick);
    if (!picked.length) return 0;
    state.clipboard = picked.map((g) => ({
      relTick: g.tick - startTick,
      duration_ticks: g.duration_ticks || 58,
      lane: g.lane,
      overdrive: g.overdrive || 0,
    }));
    updateSubHints();
    return state.clipboard.length;
  }

  function pasteClipboard() {
    if (!state.clipboard || !state.clipboard.length || !state.chart) return 0;
    pushUndo();
    const baseTick = snapTick(secToTick(state.playSec));
    const gems = getActiveGems();
    for (const item of state.clipboard) {
      const tk = baseTick + item.relTick;
      const ms = tickToSec(tk) * 1000.0;
      const durMs = Math.max(1, Math.round((tickToSec(tk + item.duration_ticks) - tickToSec(tk)) * 1000.0));
      const existing = gems.find((g) => Math.abs(g.tick - tk) <= 10);
      if (existing) {
        existing.lane = item.lane;
        existing.duration_ticks = item.duration_ticks;
        existing.duration_ms = durMs;
        existing.overdrive = item.overdrive;
      } else {
        gems.push({ ms, tick: tk, duration_ms: durMs, duration_ticks: item.duration_ticks, lane: item.lane, overdrive: item.overdrive });
      }
    }
    gems.sort((a, b) => a.tick - b.tick);
    refreshHeaderAndCounts();
    draw();
    return state.clipboard.length;
  }

  function deleteSelection() {
    if (!state.selection || !state.chart) return 0;
    const { startTick, endTick } = state.selection;
    const gems = getActiveGems();
    const before = gems.length;
    const kept = gems.filter((g) => g.tick < startTick || g.tick > endTick);
    if (kept.length === before) return 0;
    pushUndo();
    state.chart.difficulties[state.diff].gems[state.track] = kept;
    refreshHeaderAndCounts();
    draw();
    return before - kept.length;
  }

  function countSoloButtons(s) {
    const endT = s.tick + s.tick_duration;
    let btns = 0;
    for (const g of getActiveGems()) {
      if (g.tick >= s.tick && g.tick <= endT) btns += popcount4(g.lane);
    }
    return btns;
  }

  async function syncChartWithServer() {
    try {
      const res = await api("/api/save-chart", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ chart: state.chart, song_id: state.songId }),
      });
      state.chart = res.chart;
      refreshHeaderAndCounts();
      draw();
    } catch (err) {
      console.error("Sync failed:", err);
    }
  }

  function updateSubToolbar() {
    const bar = document.getElementById("subToolbar");
    const groups = bar.querySelectorAll(".sub-group");
    let anyActive = false;
    groups.forEach((g) => {
      const match = g.dataset.for === state.tool;
      g.classList.toggle("active", match);
      if (match) anyActive = true;
    });
    bar.classList.toggle("visible", anyActive);
    updateSubHints();
  }

  function updateSubHints() {
    if (!state.chart) return;
    const bars = getActiveBars();
    const maxSec = parseFloat(document.getElementById("inpMaxBarSec")?.value) || 3.2;
    const longCnt = bars.filter((b) => (b.end_ms - b.start_ms) > maxSec * 1000).length;
    const isCustom = !!(state.chart.difficulties[state.diff].custom_bars || [])[state.track];
    const ph = document.getElementById("phraseStatsHint");
    if (ph) {
      ph.textContent = `${bars.length} frases${longCnt ? ` (${longCnt} >${maxSec.toFixed(1)}s)` : ""} • ${isCustom ? "Editado" : "Auto (compases)"} • Clic izq: cortar | Clic der: unir`;
    }
    const fxs = getEffects();
    const uniq = new Set(fxs.map((e) => e.fx_id)).size;
    const fh = document.getElementById("fxStatsHint");
    if (fh) {
      fh.textContent = `${fxs.length} efectos • ${uniq}/8 tipos distintos (plantilla AQUALUNG) • Arrastra para pintar | Clic der: borrar`;
    }
    const chkClear = document.getElementById("chkClearTemplateFx");
    if (chkClear) {
      chkClear.checked = state.chart.clear_template_fx !== false;
    }
    const sh = document.getElementById("selStatsHint");
    if (sh) {
      if (state.selection) {
        const cnt = getActiveGems().filter(
          (g) => g.tick >= state.selection.startTick && g.tick <= state.selection.endTick
        ).length;
        const clipTxt = state.clipboard ? ` • Portapapeles: ${state.clipboard.length} notas` : "";
        sh.textContent = `Seleccionadas: ${cnt} notas${clipTxt}`;
      } else {
        const clipTxt = state.clipboard ? `Portapapeles listo (${state.clipboard.length} notas) • ` : "";
        sh.textContent = `${clipTxt}Arrastra sobre la autopista para seleccionar un tramo`;
      }
    }
  }

  function getSongDurationSec() {
    const chartDur = (state.chart?.duration_ms || 120000) / 1000.0;
    const audDur = (state.audioDurSec || 0) + Math.max(0, (state.audioOffsetMs || 0) / 1000.0);
    return Math.max(chartDur, audDur, 30);
  }

  function playBeep(accent = false) {
    try {
      if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
      const osc = audioCtx.createOscillator();
      const gain = audioCtx.createGain();
      osc.type = "triangle";
      osc.frequency.value = accent ? 1040 : 660;
      gain.gain.setValueAtTime(accent ? 0.16 : 0.09, audioCtx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.001, audioCtx.currentTime + 0.055);
      osc.connect(gain);
      gain.connect(audioCtx.destination);
      osc.start();
      osc.stop(audioCtx.currentTime + 0.06);
    } catch (_) {}
  }

  async function api(url, opts = {}) {
    const res = await fetch(url, opts);
    const data = await res.json();
    if (!res.ok || data.ok === false) {
      throw new Error(data.error || `HTTP ${res.status}`);
    }
    return data;
  }

  function setStatus(id, msg, cls = "") {
    const el = document.getElementById(id);
    el.textContent = msg;
    el.className = "status-box" + (cls ? " " + cls : "");
  }

  // --- Multi-Stem Web Audio & Per-Track Waveforms ---
  function ensureAudioCtx() {
    if (!audioCtx) {
      audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    }
    if (audioCtx.state === "suspended") {
      audioCtx.resume().catch(() => {});
    }
    return audioCtx;
  }

  function computePeaks(audioBuffer) {
    const ch = audioBuffer.getChannelData(0);
    const peaksPerSec = 50;
    const totalPeaks = Math.ceil(audioBuffer.duration * peaksPerSec);
    const step = Math.max(1, Math.floor(ch.length / totalPeaks));
    const peaks = new Float32Array(totalPeaks);
    for (let i = 0; i < totalPeaks; i++) {
      let mx = 0;
      const base = i * step;
      const end = Math.min(ch.length, base + step);
      for (let j = base; j < end; j += 4) {
        const a = Math.abs(ch[j]);
        if (a > mx) mx = a;
      }
      peaks[i] = mx;
    }
    return peaks;
  }

  function effectiveStemGain(slot) {
    if (state.stemMute[slot]) return 0;
    if (state.isolateActive) {
      // If active instrument has its own stem loaded, solo it; otherwise keep backing audible
      const hasOwn = !!state.stemBuffers[state.track];
      if (hasOwn) {
        return slot === state.track ? state.stemVol[slot] : 0;
      }
      return slot === 4 ? state.stemVol[slot] : 0;
    }
    return state.stemVol[slot];
  }

  function applyMixerGains() {
    for (let s = 0; s < 5; s++) {
      if (state.stemGains[s]) {
        state.stemGains[s].gain.value = effectiveStemGain(s);
      }
    }
  }

  function renderStemsUI() {
    let loadedCount = 0;
    for (let s = 0; s < 5; s++) {
      const el = document.getElementById(`stemFile${s}`);
      const fname = state.stemsMeta[String(s)];
      if (fname) {
        el.textContent = fname;
        el.className = "stem-file loaded";
        loadedCount++;
      } else {
        el.textContent = "Vacío (silencio)";
        el.className = "stem-file";
      }
    }

    const wrap = document.getElementById("mixerChannels");
    wrap.innerHTML = "";
    for (let s = 0; s < 5; s++) {
      const has = !!state.stemsMeta[String(s)];
      const div = document.createElement("div");
      div.className = "mix-ch" + (has ? "" : " empty") + (s === state.track ? " active-track" : "");

      const lbl = document.createElement("span");
      lbl.textContent = STEM_NAMES[s];
      lbl.style.fontWeight = "600";

      const mBtn = document.createElement("button");
      mBtn.type = "button";
      mBtn.className = "mix-mute" + (state.stemMute[s] ? " muted" : "");
      mBtn.textContent = "M";
      mBtn.disabled = !has;
      mBtn.addEventListener("click", () => {
        state.stemMute[s] = !state.stemMute[s];
        applyMixerGains();
        renderStemsUI();
      });

      const vol = document.createElement("input");
      vol.type = "range";
      vol.min = "0";
      vol.max = "100";
      vol.value = String(Math.round(state.stemVol[s] * 100));
      vol.disabled = !has;
      vol.addEventListener("input", () => {
        state.stemVol[s] = parseFloat(vol.value) / 100.0;
        applyMixerGains();
      });

      div.append(lbl, mBtn, vol);
      wrap.appendChild(div);
    }

    document.getElementById("audioBadge").textContent =
      loadedCount > 0
        ? `Stems cargados: ${loadedCount}/5 (Web Audio sincronizado)`
        : "Sin audio (usando reloj interno)";
  }

  async function syncStemsFromMeta(stemsMeta) {
    stopPlay(false);
    state.stemsMeta = stemsMeta || {};
    state.stemBuffers = {};
    state.stemWaveforms = {};
    state.audioDurSec = 0;
    renderStemsUI();

    const slots = Object.keys(state.stemsMeta).map((k) => parseInt(k, 10)).filter((n) => n >= 0 && n <= 4);
    state.hasAudio = slots.length > 0;
    if (!slots.length) {
      draw();
      return;
    }

    const ac = ensureAudioCtx();
    await Promise.all(slots.map(async (slot) => {
      try {
        const resp = await fetch(`/api/stem-audio/${slot}?t=${Date.now()}`);
        if (!resp.ok) return;
        const ab = await resp.arrayBuffer();
        const decoded = await ac.decodeAudioData(ab);
        state.stemBuffers[slot] = decoded;
        state.stemWaveforms[slot] = computePeaks(decoded);
        if (decoded.duration > state.audioDurSec) {
          state.audioDurSec = decoded.duration;
        }
      } catch (err) {
        console.warn(`Stem ${slot} decode failed:`, err);
      }
    }));

    state.hasAudio = Object.keys(state.stemBuffers).length > 0;
    renderStemsUI();
    updateScrollRange();
    draw();
  }

  // --- UI Sync ---
  function refreshHeaderAndCounts() {
    if (!state.chart) return;
    document.getElementById("hdrTitle").textContent = state.chart.title || "Untitled";
    document.getElementById("hdrArtist").textContent = state.chart.artist || "Unknown";

    const diffGems = state.chart.difficulties[state.diff].gems;
    let total = 0;
    for (let t = 0; t < 4; t++) {
      document.getElementById(`cnt-t${t}`).textContent = diffGems[t].length;
      total += diffGems[t].length;
    }
    document.getElementById("hdrStats").textContent =
      `${fmtTime(getSongDurationSec())} • ${total} notas (${["Easy", "Med", "Hard", "Expert"][state.diff]})`;

    // Sync Metadata form
    document.getElementById("metaTitle").value = state.chart.title || "";
    document.getElementById("metaArtist").value = state.chart.artist || "";
    document.getElementById("metaSongId").value = state.songId || "MYCUSTOM";
    document.getElementById("metaInitTrack").value = String(state.chart.initial_track ?? 2);
    document.getElementById("metaDiff").value = String(state.chart.difficulty ?? 2);
    document.getElementById("metaGenre").value = String(state.chart.genre ?? 16);
    document.getElementById("metaEra").value = String(state.chart.era ?? 4);
    for (let i = 0; i < 5; i++) {
      document.getElementById(`tier${i}`).value = String((state.chart.track_diffs || [2, 2, 2, 2, 2])[i] ?? 2);
    }
    updateSubHints();
    updateScrollRange();
  }

  function updateScrollRange() {
    const dur = getSongDurationSec();
    const sc = document.getElementById("timelineScroll");
    sc.max = String(Math.ceil(dur * 10));
    sc.value = String(Math.round(state.scrollSec * 10));
  }

  function renderToolBadges(tools) {
    const wrap = document.getElementById("toolBadges");
    wrap.innerHTML = "";
    const items = [
      ["HC-128 .ATM", true],
      ["ffmpeg", !!tools.ffmpeg],
      ["at3tool", !!(tools.at3tool || tools.atracdenc)],
    ];
    for (const [label, ok] of items) {
      const span = document.createElement("span");
      span.className = "badge " + (ok ? "ok" : "warn");
      span.textContent = ok ? `${label} ✓` : `${label} (falta)`;
      wrap.appendChild(span);
    }
  }

  function showAtmInfo(info, atmPath) {
    if (!info) return;
    const box = document.getElementById("atmInspectBox");
    if (info.ok) {
      box.className = "status-box ok";
      box.textContent = `✓ ATM VÁLIDO (${atmPath || ""})\nCodec: ${info.codec} (${info.format_tag}) | ${info.channels}ch | ${info.sample_rate} Hz | ${info.kbps} kbps`;
    } else {
      box.className = "status-box err";
      box.textContent = `✗ ATM INVÁLIDO (${atmPath || ""})\n${info.error || `Codec: ${info.codec} (${info.format_tag}) | ${info.kbps} kbps — RBU exige ATRAC3 (0x0270) a 66 kbps`}`;
    }
  }

  // --- Canvas Rendering ---
  const LEFT_MARGIN = 76;
  const TOP_RULER = 38;
  const PHRASE_Y = TOP_RULER;
  const PHRASE_H = 26;
  const LANES_TOP = PHRASE_Y + PHRASE_H; // 64
  const LANE_H = 88;                     // 64..416
  const SOLO_Y = LANES_TOP + LANE_H * 4 + 4; // 420
  const SOLO_H = 38;                     // 420..458
  const FX_Y = SOLO_Y + SOLO_H + 4;      // 462
  const FX_H = 44;                       // 462..506
  const CANVAS_H = 516;

  function resizeCanvas() {
    const dpr = window.devicePixelRatio || 1;
    const w = canvas.parentElement.clientWidth;
    const h = CANVAS_H;
    if (canvas.width !== Math.floor(w * dpr) || canvas.height !== Math.floor(h * dpr)) {
      canvas.width = Math.floor(w * dpr);
      canvas.height = Math.floor(h * dpr);
    }
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    return { w, h };
  }

  function secToX(sec) {
    return LEFT_MARGIN + (sec - state.scrollSec) * state.pxPerSec;
  }

  function xToSec(x) {
    return state.scrollSec + (x - LEFT_MARGIN) / state.pxPerSec;
  }

  function draw() {
    const { w, h } = resizeCanvas();
    ctx.fillStyle = "#0b0e14";
    ctx.fillRect(0, 0, w, h);
    if (!state.chart) return;

    const visStartSec = Math.max(0, state.scrollSec - 1);
    const visEndSec = state.scrollSec + (w - LEFT_MARGIN) / state.pxPerSec + 1;

    // 1. Lane backgrounds
    for (let l = 0; l < 4; l++) {
      const y = LANES_TOP + l * LANE_H;
      ctx.fillStyle = l % 2 === 0 ? "#111622" : "#0e131d";
      ctx.fillRect(LEFT_MARGIN, y, w - LEFT_MARGIN, LANE_H);
      ctx.strokeStyle = "#1f2738";
      ctx.beginPath();
      ctx.moveTo(LEFT_MARGIN, y + LANE_H);
      ctx.lineTo(w, y + LANE_H);
      ctx.stroke();
    }

    // 2. Smart per-track waveform (shows the active instrument's stem, or Backing fallback!)
    const activeWaveSlot = state.stemWaveforms[state.track]
      ? state.track
      : (state.stemWaveforms[4] ? 4 : Object.keys(state.stemWaveforms).map(Number)[0]);
    const activeWave = activeWaveSlot !== undefined ? state.stemWaveforms[activeWaveSlot] : null;
    if (activeWave) {
      const midY = LANES_TOP + LANE_H * 2;
      const amp = LANE_H * 1.75;
      const offSec = (state.audioOffsetMs || 0) / 1000.0;
      ctx.fillStyle = STEM_WAVE_COLORS[activeWaveSlot] || "rgba(96, 165, 250, 0.16)";
      const pps = 50;
      const i0 = Math.max(0, Math.floor((visStartSec - offSec) * pps));
      const i1 = Math.min(activeWave.length - 1, Math.ceil((visEndSec - offSec) * pps));
      for (let i = i0; i <= i1; i++) {
        const x = secToX(i / pps + offSec);
        if (x < LEFT_MARGIN || x > w) continue;
        const barH = activeWave[i] * amp;
        ctx.fillRect(x, midY - barH, Math.max(1.5, state.pxPerSec / pps), barH * 2);
      }
    }

    // 3. Beat & Measure grid lines
    const beats = state.chart.beats || [];
    let measureNum = 0;
    ctx.font = "11px ui-monospace, monospace";
    for (let i = 0; i < beats.length; i++) {
      const b = beats[i];
      if (b.level === 1) measureNum++;
      const s = tickToSec(b.tick);
      if (s < visStartSec) continue;
      if (s > visEndSec) break;
      const x = secToX(s);
      if (x < LEFT_MARGIN) continue;

      if (b.level === 1) {
        ctx.strokeStyle = "rgba(148, 163, 184, 0.40)";
        ctx.lineWidth = 1.3;
        ctx.beginPath();
        ctx.moveTo(x, TOP_RULER - 14);
        ctx.lineTo(x, LANES_TOP + LANE_H * 4);
        ctx.stroke();
        ctx.fillStyle = "#94a3b8";
        ctx.fillText(`M${measureNum}`, x + 3, 14);
      } else {
        ctx.strokeStyle = "rgba(148, 163, 184, 0.12)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.moveTo(x, LANES_TOP);
        ctx.lineTo(x, LANES_TOP + LANE_H * 4);
        ctx.stroke();
      }
    }

    // 3b. Tempo & TimeSig badges on TOP_RULER
    const tempos = state.chart.tempos || [];
    for (const tp of tempos) {
      const s = tp.ms / 1000.0;
      if (s < visStartSec || s > visEndSec) continue;
      const x = secToX(s);
      if (x < LEFT_MARGIN) continue;
      const bpmTxt = `${Math.round((tp.bpm || (60000000 / tp.tempo_us)) * 10) / 10}`;
      ctx.fillStyle = "rgba(245, 158, 11, 0.25)";
      ctx.fillRect(x + 1, 18, 42, 16);
      ctx.fillStyle = "#fbbf24";
      ctx.fillText(`${bpmTxt}`, x + 4, 30);
    }
    const measures = state.chart.measures || [];
    for (const mc of measures) {
      const s = tickToSec(mc.tick);
      if (s < visStartSec || s > visEndSec) continue;
      const x = secToX(s);
      if (x < LEFT_MARGIN) continue;
      const tsTxt = `${mc.numerator}/${mc.denominator}`;
      ctx.fillStyle = "rgba(6, 182, 212, 0.28)";
      ctx.fillRect(x + 45, 18, 28, 16);
      ctx.fillStyle = "#22d3ee";
      ctx.fillText(tsTxt, x + 48, 30);
    }

    // 3c. Phrase / BarInfo strip (PHRASE_Y..LANES_TOP)
    ctx.fillStyle = "#101724";
    ctx.fillRect(LEFT_MARGIN, PHRASE_Y, w - LEFT_MARGIN, PHRASE_H);
    const bars = getActiveBars();
    const maxBarSec = parseFloat(document.getElementById("inpMaxBarSec")?.value) || 3.2;
    const isCustomBars = !!(state.chart.difficulties[state.diff].custom_bars || [])[state.track];
    for (let bi = 0; bi < bars.length; bi++) {
      const b = bars[bi];
      const s0 = b.start_ms / 1000.0;
      const s1 = b.end_ms / 1000.0;
      if (s1 < visStartSec || s0 > visEndSec) continue;
      const x0 = Math.max(LEFT_MARGIN, secToX(s0));
      const x1 = Math.min(w, secToX(s1));
      if (x1 <= x0 + 1) continue;
      const durSec = (b.end_ms - b.start_ms) / 1000.0;
      const ng = Math.max(0, (b.end_gem_id || 0) - (b.start_gem_id || 0));
      const isLong = durSec > maxBarSec;

      ctx.fillStyle = isLong
        ? "rgba(239, 68, 68, 0.30)"
        : (bi % 2 === 0 ? "rgba(56, 189, 248, 0.16)" : "rgba(56, 189, 248, 0.08)");
      ctx.fillRect(x0 + 1, PHRASE_Y + 2, Math.max(1, x1 - x0 - 2), PHRASE_H - 4);

      // Phrase boundary vertical marker
      const bx0 = secToX(s0);
      if (bx0 >= LEFT_MARGIN && bx0 <= w) {
        ctx.strokeStyle = isLong ? "#f87171" : (isCustomBars ? "#22d3ee" : "rgba(56, 189, 248, 0.55)");
        ctx.lineWidth = state.tool === "phrase" ? 1.8 : 1.0;
        ctx.beginPath();
        ctx.moveTo(bx0, PHRASE_Y);
        ctx.lineTo(bx0, PHRASE_Y + PHRASE_H);
        ctx.stroke();

        if (state.tool === "phrase" || isCustomBars) {
          ctx.save();
          ctx.setLineDash([4, 4]);
          ctx.strokeStyle = isLong ? "rgba(248, 113, 113, 0.5)" : "rgba(34, 211, 238, 0.38)";
          ctx.beginPath();
          ctx.moveTo(bx0, LANES_TOP);
          ctx.lineTo(bx0, LANES_TOP + LANE_H * 4);
          ctx.stroke();
          ctx.restore();
        }
      }

      if (x1 - x0 >= 38) {
        ctx.fillStyle = isLong ? "#fca5a5" : "#bae6fd";
        ctx.fillText(`${durSec.toFixed(1)}s (${ng})`, x0 + 4, PHRASE_Y + 17);
      }
    }

    // 4. Solo zones (SOLO_Y strip + translucent highlight)
    ctx.fillStyle = "#121521";
    ctx.fillRect(LEFT_MARGIN, SOLO_Y, w - LEFT_MARGIN, SOLO_H);
    for (const s of getActiveSolos()) {
      const x0 = secToX(s.ms / 1000.0);
      const x1 = secToX((s.ms + s.ms_duration) / 1000.0);
      if (x1 < LEFT_MARGIN || x0 > w) continue;
      const sx0 = Math.max(LEFT_MARGIN, x0);
      const sw = Math.max(4, x1 - sx0);
      ctx.fillStyle = "rgba(168, 85, 247, 0.14)";
      ctx.fillRect(sx0, LANES_TOP, sw, LANE_H * 4);
      ctx.fillStyle = "#9333ea";
      ctx.fillRect(sx0, SOLO_Y + 6, sw, SOLO_H - 12);
      ctx.fillStyle = "#fff";
      const btns = countSoloButtons(s);
      ctx.fillText(`SOLO (${btns}b)`, sx0 + 6, SOLO_Y + 23);
    }

    // 4b. Screen Effects strip (FX_Y)
    ctx.fillStyle = "#10141f";
    ctx.fillRect(LEFT_MARGIN, FX_Y, w - LEFT_MARGIN, FX_H);
    for (const ef of getEffects()) {
      const x0 = secToX(tickToSec(ef.start_tick));
      const x1 = secToX(tickToSec(ef.end_tick));
      if (x1 < LEFT_MARGIN || x0 > w) continue;
      const info = fxById(ef.fx_id);
      const ex0 = Math.max(LEFT_MARGIN, x0);
      const ew = Math.max(4, x1 - ex0);
      ctx.fillStyle = info.color + "22";
      ctx.fillRect(ex0, LANES_TOP, ew, LANE_H * 4);
      ctx.fillStyle = info.color;
      ctx.fillRect(ex0, FX_Y + 6, ew, FX_H - 12);
      ctx.fillStyle = "#0b0e14";
      ctx.font = "bold 11px sans-serif";
      if (ew > 28) {
        ctx.fillText(info.name, ex0 + 6, FX_Y + 26, Math.max(20, ew - 10));
      }
      ctx.font = "11px ui-monospace, monospace";
    }

    // 5. Gems & Sustains
    const gems = getActiveGems();
    for (const g of gems) {
      const s0 = tickToSec(g.tick);
      const s1 = tickToSec(g.tick + (g.duration_ticks || 60));
      if (s1 < visStartSec || s0 > visEndSec) continue;
      const x0 = secToX(s0);
      const x1 = secToX(s1);

      for (let l = 0; l < 4; l++) {
        if (!(g.lane & LANE_BITS[l])) continue;
        const cy = LANES_TOP + l * LANE_H + LANE_H / 2;

        // Sustain tail
        if (g.duration_ticks >= 240 && x1 > x0 + 8) {
          ctx.fillStyle = g.overdrive > 0 ? "rgba(250, 204, 21, 0.55)" : LANE_COLORS[l] + "88";
          ctx.fillRect(x0, cy - 7, x1 - x0, 14);
        }

        // Gem head
        ctx.beginPath();
        ctx.roundRect(x0 - 8, cy - 16, 16, 32, 5);
        ctx.fillStyle = g.overdrive > 0 ? "#fde047" : LANE_COLORS[l];
        ctx.fill();
        ctx.lineWidth = g.overdrive === 2 ? 2.8 : 1.5;
        ctx.strokeStyle = g.overdrive > 0 ? "#ffffff" : "#0b0e14";
        ctx.stroke();
      }
    }

    // 6. Active Selection & Drag preview (Select / Solo / OD / FX)
    if (state.selection) {
      const sx0 = secToX(tickToSec(state.selection.startTick));
      const sx1 = secToX(tickToSec(state.selection.endTick));
      if (sx1 >= LEFT_MARGIN && sx0 <= w) {
        const x0 = Math.max(LEFT_MARGIN, sx0);
        const x1 = Math.min(w, sx1);
        ctx.fillStyle = "rgba(56, 189, 248, 0.18)";
        ctx.fillRect(x0, LANES_TOP, Math.max(2, x1 - x0), LANE_H * 4);
        ctx.strokeStyle = "#38bdf8";
        ctx.lineWidth = 1.5;
        ctx.strokeRect(x0, LANES_TOP, Math.max(2, x1 - x0), LANE_H * 4);
      }
    }
    if (state.dragAction && (state.dragAction.type === "solo" || state.dragAction.type === "fx" || state.dragAction.type === "od" || state.dragAction.type === "select")) {
      const a = Math.min(state.dragAction.startTick, state.dragAction.curTick);
      const b = Math.max(state.dragAction.startTick, state.dragAction.curTick);
      const x0 = secToX(tickToSec(a));
      const x1 = secToX(tickToSec(b));
      if (state.dragAction.type === "solo") {
        ctx.fillStyle = "rgba(192, 132, 252, 0.35)";
        ctx.fillRect(x0, LANES_TOP, x1 - x0, LANE_H * 4 + SOLO_H + 4);
      } else if (state.dragAction.type === "fx") {
        const fxId = parseInt(document.getElementById("selFxType").value, 10) || 42;
        ctx.fillStyle = fxById(fxId).color + "55";
        ctx.fillRect(x0, LANES_TOP, x1 - x0, FX_Y + FX_H - LANES_TOP);
      } else if (state.dragAction.type === "select") {
        ctx.fillStyle = "rgba(56, 189, 248, 0.25)";
        ctx.fillRect(x0, LANES_TOP, x1 - x0, LANE_H * 4);
      } else {
        ctx.fillStyle = "rgba(250, 204, 21, 0.25)";
        ctx.fillRect(x0, LANES_TOP, x1 - x0, LANE_H * 4);
      }
    }

    // 7. Playhead
    const px = secToX(state.playSec);
    if (px >= LEFT_MARGIN && px <= w) {
      ctx.strokeStyle = "#f8fafc";
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.moveTo(px, 0);
      ctx.lineTo(px, h);
      ctx.stroke();
    }

    // 8. Left lane headers
    ctx.fillStyle = "#171c26";
    ctx.fillRect(0, 0, LEFT_MARGIN, h);
    ctx.strokeStyle = "#2c364b";
    ctx.beginPath();
    ctx.moveTo(LEFT_MARGIN, 0);
    ctx.lineTo(LEFT_MARGIN, h);
    ctx.stroke();

    ctx.font = "bold 10px sans-serif";
    ctx.fillStyle = "#fbbf24";
    ctx.fillText("BPM / TS", 10, 26);
    ctx.fillStyle = "#38bdf8";
    ctx.fillText("FRASES", 10, PHRASE_Y + 17);

    ctx.font = "bold 11px sans-serif";
    for (let l = 0; l < 4; l++) {
      const y = LANES_TOP + l * LANE_H;
      ctx.fillStyle = LANE_COLORS[l];
      ctx.fillRect(0, y + 2, 5, LANE_H - 4);
      ctx.fillStyle = "#e8edf7";
      ctx.fillText(LANE_LABELS[l], 12, y + LANE_H / 2 + 4);
    }
    ctx.fillStyle = "#c084fc";
    ctx.fillText(`SOLOS ${getActiveSolos().length}/4`, 8, SOLO_Y + 23);
    ctx.fillStyle = "#22d3ee";
    ctx.fillText("EFECTOS", 8, FX_Y + 26);

    document.getElementById("timecode").textContent =
      `${fmtTime(state.playSec)} / ${fmtTime(getSongDurationSec())}`;
  }

  // --- Multi-Stem Synchronized Playback Loop ---
  function stopStemNodes() {
    for (const k of Object.keys(state.stemSources)) {
      try { state.stemSources[k].stop(); } catch (_) {}
      try { state.stemSources[k].disconnect(); } catch (_) {}
    }
    state.stemSources = {};
    state.stemGains = {};
  }

  function startStemNodes(offsetSec, speed) {
    stopStemNodes();
    const slots = Object.keys(state.stemBuffers).map(Number);
    if (!slots.length) return;
    const ac = ensureAudioCtx();
    const startAt = ac.currentTime + 0.03;
    state.playStartCtxTime = startAt;
    state.playStartOffsetSec = offsetSec;

    const offSec = (state.audioOffsetMs || 0) / 1000.0;
    const audioPos = offsetSec - offSec;
    for (const s of slots) {
      const buf = state.stemBuffers[s];
      if (!buf || audioPos >= buf.duration) continue;
      const src = ac.createBufferSource();
      const gain = ac.createGain();
      src.buffer = buf;
      src.playbackRate.value = speed;
      gain.gain.value = effectiveStemGain(s);
      src.connect(gain);
      gain.connect(ac.destination);
      if (audioPos >= 0) {
        src.start(startAt, audioPos);
      } else {
        // Positive audio offset: wait silently until timeline reaches offSec
        src.start(startAt + (-audioPos) / speed, 0);
      }
      state.stemSources[s] = src;
      state.stemGains[s] = gain;
    }
  }

  function startPlay() {
    if (state.playing) return;
    state.playing = true;
    state.lastFrameTs = performance.now();
    state.lastMetroBeat = -1;
    document.getElementById("btnPlay").innerHTML = "&#10074;&#10074; Pausa (Space)";
    const speed = parseFloat(document.getElementById("speedSelect").value) || 1;
    if (state.hasAudio) {
      startStemNodes(state.playSec, speed);
    }
    requestAnimationFrame(tickPlayback);
  }

  function stopPlay(resetToZero = false) {
    state.playing = false;
    document.getElementById("btnPlay").innerHTML = "&#9654; Play (Space)";
    stopStemNodes();
    if (resetToZero) {
      state.playSec = 0;
      state.scrollSec = 0;
      updateScrollRange();
    }
    draw();
  }

  function tickPlayback(now) {
    if (!state.playing) return;
    const speed = parseFloat(document.getElementById("speedSelect").value) || 1;
    if (state.hasAudio && audioCtx && Object.keys(state.stemSources).length > 0) {
      const elapsed = Math.max(0, audioCtx.currentTime - state.playStartCtxTime);
      state.playSec = state.playStartOffsetSec + elapsed * speed;
    } else {
      const dt = (now - state.lastFrameTs) / 1000.0;
      state.playSec += dt * speed;
    }
    state.lastFrameTs = now;

    // Metronome click on beat crossings
    if (document.getElementById("chkMetro").checked && state.chart) {
      const curTick = secToTick(state.playSec);
      const beatIdx = Math.floor(curTick / PPQ);
      if (beatIdx !== state.lastMetroBeat && beatIdx >= 0) {
        state.lastMetroBeat = beatIdx;
        playBeep(beatIdx % 4 === 0);
      }
    }

    // Auto-scroll timeline ahead of playhead
    const visWidthSec = (canvas.parentElement.clientWidth - LEFT_MARGIN) / state.pxPerSec;
    if (state.playSec > state.scrollSec + visWidthSec * 0.78 || state.playSec < state.scrollSec) {
      state.scrollSec = Math.max(0, state.playSec - visWidthSec * 0.2);
      updateScrollRange();
    }

    if (state.playSec >= getSongDurationSec()) {
      stopPlay(false);
      return;
    }
    draw();
    requestAnimationFrame(tickPlayback);
  }

  // --- Note Editing ---
  function toggleOrAddGem(tick, laneIdx, deleteOnly = false) {
    const gems = getActiveGems();
    const bit = LANE_BITS[laneIdx];
    const tol = Math.max(20, Math.floor(state.snap / 3));
    const idx = gems.findIndex((g) => Math.abs(g.tick - tick) <= tol);

    if (idx >= 0) {
      const g = gems[idx];
      if (g.lane & bit) {
        pushUndo();
        g.lane &= ~bit;
        if (g.lane === 0) gems.splice(idx, 1);
        refreshHeaderAndCounts();
        draw();
        return null;
      } else if (!deleteOnly) {
        pushUndo();
        g.lane |= bit;
        refreshHeaderAndCounts();
        draw();
        return g;
      }
      return null;
    }

    if (deleteOnly) return null;
    pushUndo();
    const ms = tickToSec(tick) * 1000.0;
    const newGem = { ms, tick, duration_ms: 60, duration_ticks: 58, lane: bit, overdrive: 0 };
    gems.push(newGem);
    gems.sort((a, b) => a.tick - b.tick);
    refreshHeaderAndCounts();
    draw();
    return newGem;
  }

  function applyOverdrivePaint(tickA, tickB) {
    const lo = Math.min(tickA, tickB);
    const hi = Math.max(tickA, tickB);
    const gems = getActiveGems().filter((g) => g.tick >= lo && g.tick <= hi);
    if (!gems.length) return;
    pushUndo();
    const turnOff = gems.every((g) => g.overdrive > 0);
    if (turnOff) {
      gems.forEach((g) => (g.overdrive = 0));
    } else {
      gems.forEach((g, i) => (g.overdrive = i === gems.length - 1 ? 2 : 1));
    }
    draw();
  }

  // --- Phrase (BarInfo), Tempo/TimeSig & Screen Effects Editing ---
  function splitPhraseAtTick(cutTick) {
    const syncAll = document.getElementById("chkBarsAllDiffs")?.checked;
    const diffs = syncAll ? [0, 1, 2, 3] : [state.diff];
    pushUndo();
    let changed = false;
    for (const d of diffs) {
      const dc = state.chart.difficulties[d];
      const bars = dc.bars[state.track] || [];
      for (let i = 0; i < bars.length; i++) {
        const b = bars[i];
        const st = b.start_tick !== undefined ? b.start_tick : secToTick(b.start_ms / 1000.0);
        const et = b.end_tick !== undefined ? b.end_tick : secToTick(b.end_ms / 1000.0);
        if (cutTick > st + 120 && cutTick < et - 120) {
          const cutMs = tickToSec(cutTick) * 1000.0;
          bars.splice(
            i,
            1,
            { start_gem_id: 0, end_gem_id: 0, start_ms: b.start_ms, end_ms: cutMs, start_tick: st, end_tick: cutTick },
            { start_gem_id: 0, end_gem_id: 0, start_ms: cutMs, end_ms: b.end_ms, start_tick: cutTick, end_tick: et }
          );
          if (!dc.custom_bars) dc.custom_bars = [false, false, false, false];
          dc.custom_bars[state.track] = true;
          changed = true;
          break;
        }
      }
    }
    if (changed) syncChartWithServer();
  }

  function mergePhraseNearX(clickX) {
    const bars = getActiveBars();
    if (bars.length < 2) return;
    let bestIdx = -1;
    let bestDist = 18;
    for (let i = 1; i < bars.length; i++) {
      const bx = secToX(bars[i].start_ms / 1000.0);
      const dist = Math.abs(bx - clickX);
      if (dist < bestDist) {
        bestDist = dist;
        bestIdx = i;
      }
    }
    if (bestIdx < 1) return;
    const targetTick = bars[bestIdx].start_tick !== undefined
      ? bars[bestIdx].start_tick
      : secToTick(bars[bestIdx].start_ms / 1000.0);
    const syncAll = document.getElementById("chkBarsAllDiffs")?.checked;
    const diffs = syncAll ? [0, 1, 2, 3] : [state.diff];
    let changed = false;
    for (const d of diffs) {
      const dc = state.chart.difficulties[d];
      const list = dc.bars[state.track] || [];
      const idx = list.findIndex((b, k) => {
        if (k === 0) return false;
        const st = b.start_tick !== undefined ? b.start_tick : secToTick(b.start_ms / 1000.0);
        return Math.abs(st - targetTick) <= 120;
      });
      if (idx >= 1) {
        const prev = list[idx - 1];
        const cur = list[idx];
        prev.end_ms = cur.end_ms;
        if (cur.end_tick !== undefined) prev.end_tick = cur.end_tick;
        list.splice(idx, 1);
        if (!dc.custom_bars) dc.custom_bars = [false, false, false, false];
        dc.custom_bars[state.track] = true;
        changed = true;
      }
    }
    if (changed) syncChartWithServer();
  }

  function addOrUpdateTempo(tick, bpm) {
    bpm = Math.max(30, Math.min(320, bpm || 120));
    const tempo_us = Math.round(60000000 / bpm);
    const tempos = state.chart.tempos || [];
    const idx = tempos.findIndex((t) => Math.abs(t.tick - tick) <= 60);
    if (idx >= 0) {
      tempos[idx].tempo_us = tempo_us;
      tempos[idx].bpm = bpm;
    } else {
      tempos.push({ ms: 0, tick, tempo_us, bpm });
    }
    state.chart.tempos = tempos;
    syncChartWithServer();
  }

  function addOrUpdateTimeSig(tick, num, den) {
    const measures = state.chart.measures || [];
    const idx = measures.findIndex((m) => Math.abs(m.tick - tick) <= 120);
    if (idx >= 0) {
      measures[idx].numerator = num;
      measures[idx].denominator = den;
    } else {
      measures.push({ measure: 0, numerator: num, denominator: den, tick });
    }
    state.chart.measures = measures;
    syncChartWithServer();
  }

  function deleteTempoOrTsNearX(clickX) {
    const tempos = state.chart.tempos || [];
    for (let i = 1; i < tempos.length; i++) {
      if (Math.abs(secToX(tempos[i].ms / 1000.0) - clickX) <= 28) {
        tempos.splice(i, 1);
        syncChartWithServer();
        return;
      }
    }
    const measures = state.chart.measures || [];
    for (let i = 1; i < measures.length; i++) {
      if (Math.abs(secToX(tickToSec(measures[i].tick)) - clickX) <= 32) {
        measures.splice(i, 1);
        syncChartWithServer();
        return;
      }
    }
  }

  function deleteEffectAtTick(tick) {
    const fxs = getEffects();
    const idx = fxs.findIndex((e) => tick >= e.start_tick && tick <= e.end_tick);
    if (idx >= 0) {
      fxs.splice(idx, 1);
      updateSubHints();
      draw();
    }
  }

  canvas.addEventListener("contextmenu", (e) => e.preventDefault());

  canvas.addEventListener("mousedown", (e) => {
    if (!state.chart) return;
    const rect = canvas.getBoundingClientRect();
    const x = e.clientX - rect.left;
    const y = e.clientY - rect.top;
    if (x < LEFT_MARGIN) return;

    const clickSec = xToSec(x);
    const rawTick = secToTick(clickSec);
    const tick = snapTick(rawTick);

    // 1. TOP_RULER click -> seek playhead (right-click removes Tempo/TS marker)
    if (y < TOP_RULER) {
      if (e.button === 2) {
        deleteTempoOrTsNearX(x);
        return;
      }
      state.playSec = Math.max(0, clickSec);
      if (state.playing && state.hasAudio) {
        const speed = parseFloat(document.getElementById("speedSelect").value) || 1;
        startStemNodes(state.playSec, speed);
      }
      draw();
      return;
    }

    // 2. PHRASE_STRIP direct click -> split (left) / merge (right)
    if (y >= PHRASE_Y && y < LANES_TOP) {
      if (e.button === 2) {
        mergePhraseNearX(x);
      } else {
        splitPhraseAtTick(tick);
      }
      return;
    }

    // 3. FX_STRIP direct click -> paint or delete screen effect
    if (y >= FX_Y && y <= FX_Y + FX_H) {
      if (e.button === 2) {
        deleteEffectAtTick(rawTick);
      } else {
        state.dragAction = { type: "fx", startTick: tick, curTick: tick };
      }
      return;
    }

    // 4. SOLO_STRIP direct click -> delete solo on right-click or drag to create solo
    if (y >= SOLO_Y && y < FX_Y) {
      const solos = getActiveSolos();
      if (e.button === 2) {
        const ms = clickSec * 1000.0;
        const si = solos.findIndex((s) => ms >= s.ms && ms <= s.ms + s.ms_duration);
        if (si >= 0) {
          solos.splice(si, 1);
          draw();
        }
      } else {
        state.dragAction = { type: "solo", startTick: tick, curTick: tick };
      }
      return;
    }

    // 5. Highway lanes click (depends on active tool)
    const laneIdx = Math.floor((y - LANES_TOP) / LANE_H);
    if (laneIdx < 0 || laneIdx > 3) return;

    if (state.tool === "note") {
      if (e.button === 2) {
        toggleOrAddGem(tick, laneIdx, true);
      } else {
        const g = toggleOrAddGem(tick, laneIdx, false);
        if (g) state.dragAction = { type: "sustain", gem: g };
      }
    } else if (state.tool === "select") {
      if (e.button === 2) {
        state.selection = null;
        updateSubHints();
        draw();
      } else {
        state.dragAction = { type: "select", startTick: tick, curTick: tick };
      }
    } else if (state.tool === "od") {
      state.dragAction = { type: "od", startTick: tick, curTick: tick };
    } else if (state.tool === "solo") {
      if (e.button === 2) {
        const solos = getActiveSolos();
        const ms = clickSec * 1000.0;
        const si = solos.findIndex((s) => ms >= s.ms && ms <= s.ms + s.ms_duration);
        if (si >= 0) { solos.splice(si, 1); draw(); }
      } else {
        state.dragAction = { type: "solo", startTick: tick, curTick: tick };
      }
    } else if (state.tool === "phrase") {
      if (e.button === 2) {
        mergePhraseNearX(x);
      } else {
        splitPhraseAtTick(tick);
      }
    } else if (state.tool === "tempo") {
      if (e.button === 2) {
        deleteTempoOrTsNearX(x);
      } else if (e.shiftKey) {
        const num = parseInt(document.getElementById("selTsNum").value, 10) || 4;
        const den = parseInt(document.getElementById("selTsDen").value, 10) || 4;
        addOrUpdateTimeSig(tick, num, den);
      } else {
        const bpm = parseFloat(document.getElementById("inpTempoBpm").value) || 120;
        addOrUpdateTempo(tick, bpm);
      }
    } else if (state.tool === "fx") {
      if (e.button === 2) {
        deleteEffectAtTick(rawTick);
      } else {
        state.dragAction = { type: "fx", startTick: tick, curTick: tick };
      }
    }
  });

  window.addEventListener("mousemove", (e) => {
    if (!state.dragAction) return;
    const rect = canvas.getBoundingClientRect();
    const x = e.clientX - rect.left;
    const tick = snapTick(secToTick(xToSec(x)));

    if (state.dragAction.type === "sustain") {
      const g = state.dragAction.gem;
      const dt = Math.max(60, tick - g.tick);
      g.duration_ticks = dt >= 240 ? dt : 58;
      g.duration_ms = Math.round((tickToSec(g.tick + g.duration_ticks) - tickToSec(g.tick)) * 1000.0);
      draw();
    } else {
      state.dragAction.curTick = tick;
      draw();
    }
  });

  window.addEventListener("mouseup", () => {
    if (!state.dragAction) return;
    const act = state.dragAction;
    state.dragAction = null;
    if (act.type === "select") {
      const lo = Math.min(act.startTick, act.curTick);
      const hi = Math.max(act.startTick, act.curTick);
      state.selection = (hi - lo >= 60) ? { startTick: lo, endTick: hi } : null;
      updateSubHints();
      draw();
    } else if (act.type === "od") {
      applyOverdrivePaint(act.startTick, act.curTick);
    } else if (act.type === "solo") {
      const lo = Math.min(act.startTick, act.curTick);
      const hi = Math.max(act.startTick, act.curTick);
      if (hi - lo >= PPQ) {
        const solos = getActiveSolos();
        if (solos.length < 4) {
          pushUndo();
          const ms0 = tickToSec(lo) * 1000.0;
          const ms1 = tickToSec(hi) * 1000.0;
          solos.push({ ms: ms0, ms_duration: ms1 - ms0, tick: lo, tick_duration: hi - lo, num_solo_gems: 0 });
          solos.sort((a, b) => a.tick - b.tick);
        }
      }
      draw();
    } else if (act.type === "fx") {
      const lo = Math.min(act.startTick, act.curTick);
      const hi = Math.max(act.startTick, act.curTick);
      if (hi - lo >= 240) {
        const fxId = parseInt(document.getElementById("selFxType").value, 10) || 42;
        const fxs = getEffects();
        const uniq = new Set(fxs.map((e) => e.fx_id));
        if (!uniq.has(fxId) && uniq.size >= 8) {
          alert("La plantilla AQUALUNG soporta hasta 8 tipos de efecto distintos por canción (puedes reutilizar cualquiera de los ya usados).");
        } else {
          pushUndo();
          fxs.push({ start_tick: lo, end_tick: hi, fx_id: fxId });
          fxs.sort((a, b) => a.start_tick - b.start_tick);
          updateSubHints();
        }
      }
      draw();
    }
  });

  canvas.addEventListener("wheel", (e) => {
    e.preventDefault();
    if (e.ctrlKey) {
      state.pxPerSec = Math.max(40, Math.min(280, state.pxPerSec - e.deltaY * 0.15));
      document.getElementById("zoomSlider").value = String(Math.round(state.pxPerSec));
    } else {
      const delta = (e.deltaY || e.deltaX) / state.pxPerSec;
      state.scrollSec = Math.max(0, Math.min(getSongDurationSec(), state.scrollSec + delta));
      updateScrollRange();
    }
    draw();
  }, { passive: false });

  // Keyboard shortcuts (Undo/Redo, Copy/Paste/Delete, Space, Live Tap-to-Chart)
  window.addEventListener("keydown", (e) => {
    if (["INPUT", "TEXTAREA", "SELECT"].includes(document.activeElement.tagName)) return;
    if ((e.ctrlKey || e.metaKey) && !e.altKey) {
      const k = e.key.toLowerCase();
      if (k === "z" && !e.shiftKey) { e.preventDefault(); doUndo(); return; }
      if (k === "y" || (k === "z" && e.shiftKey)) { e.preventDefault(); doRedo(); return; }
      if (k === "c") { if (copySelection() > 0) e.preventDefault(); return; }
      if (k === "v") { if (pasteClipboard() > 0) e.preventDefault(); return; }
    }
    if ((e.code === "Delete" || e.code === "Backspace") && state.selection) {
      e.preventDefault();
      deleteSelection();
      return;
    }
    if (e.code === "Escape" && state.selection) {
      state.selection = null;
      updateSubHints();
      draw();
      return;
    }
    if (e.code === "Space") {
      e.preventDefault();
      state.playing ? stopPlay(false) : startPlay();
      return;
    }
    if (document.getElementById("chkLiveRec").checked && state.playing) {
      const keyMap = { KeyA: 0, Digit1: 0, KeyS: 1, Digit2: 1, KeyD: 2, Digit3: 2, KeyF: 3, Digit4: 3 };
      if (e.code in keyMap) {
        e.preventDefault();
        const tk = snapTick(secToTick(state.playSec));
        toggleOrAddGem(tk, keyMap[e.code], false);
      }
    }
  });

  // --- Tabs & Controls Wiring ---
  document.querySelectorAll(".tab").forEach((btn) => {
    btn.addEventListener("click", () => {
      document.querySelectorAll(".tab").forEach((b) => b.classList.remove("active"));
      document.querySelectorAll(".panel").forEach((p) => p.classList.remove("active"));
      btn.classList.add("active");
      document.getElementById(`tab-${btn.dataset.tab}`).classList.add("active");
      if (btn.dataset.tab === "editor") draw();
    });
  });

  document.getElementById("btnGoExport").addEventListener("click", () => {
    document.querySelector('.tab[data-tab="export"]').click();
  });

  document.querySelectorAll("#trackSelector .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#trackSelector .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      state.track = parseInt(b.dataset.track, 10);
      applyMixerGains();
      renderStemsUI();
      draw();
    });
  });

  document.getElementById("chkIsolateActive").addEventListener("change", (e) => {
    state.isolateActive = e.target.checked;
    applyMixerGains();
  });

  document.querySelectorAll("#diffSelector .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#diffSelector .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      state.diff = parseInt(b.dataset.diff, 10);
      refreshHeaderAndCounts();
      draw();
    });
  });

  document.querySelectorAll("#toolSelector .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#toolSelector .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      state.tool = b.dataset.tool;
      updateSubToolbar();
      draw();
    });
  });

  // Contextual sub-toolbar actions
  document.getElementById("inpMaxBarSec").addEventListener("input", (e) => {
    document.getElementById("lblMaxBarSec").textContent = e.target.value;
    updateSubHints();
    draw();
  });

  async function runAutoSplit(scope) {
    const maxSec = parseFloat(document.getElementById("inpMaxBarSec").value) || 3.2;
    const res = await api("/api/auto-split-bars", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        chart: state.chart,
        max_bar_ms: maxSec * 1000,
        scope,
        diff: state.diff,
        track: state.track,
      }),
    });
    state.chart = res.chart;
    refreshHeaderAndCounts();
    draw();
  }

  document.getElementById("btnAutoSplitBars").addEventListener("click", () => {
    const syncAll = document.getElementById("chkBarsAllDiffs").checked;
    runAutoSplit(syncAll ? "all_diffs" : "track");
  });
  document.getElementById("btnAutoSplitAll").addEventListener("click", () => runAutoSplit("all"));

  document.getElementById("btnResetBars").addEventListener("click", async () => {
    const syncAll = document.getElementById("chkBarsAllDiffs").checked;
    const res = await api("/api/reset-bars", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        chart: state.chart,
        scope: syncAll ? "all_diffs" : "track",
        diff: state.diff,
        track: state.track,
      }),
    });
    state.chart = res.chart;
    refreshHeaderAndCounts();
    draw();
  });

  document.getElementById("btnApplyTempoPlayhead").addEventListener("click", () => {
    const bpm = parseFloat(document.getElementById("inpTempoBpm").value) || 120;
    addOrUpdateTempo(snapTick(secToTick(state.playSec)), bpm);
  });

  document.getElementById("btnApplyTsPlayhead").addEventListener("click", () => {
    const num = parseInt(document.getElementById("selTsNum").value, 10) || 4;
    const den = parseInt(document.getElementById("selTsDen").value, 10) || 4;
    addOrUpdateTimeSig(snapTick(secToTick(state.playSec)), num, den);
  });

  document.getElementById("chkClearTemplateFx").addEventListener("change", (e) => {
    state.chart.clear_template_fx = e.target.checked;
    updateSubHints();
  });

  document.getElementById("btnClearFx").addEventListener("click", () => {
    if (!confirm("¿Borrar todos los efectos de pantalla de esta canción?")) return;
    pushUndo();
    state.chart.effects = [];
    updateSubHints();
    draw();
  });

  // Undo / Redo & Selection Copy/Paste/Delete buttons
  document.getElementById("btnUndo").addEventListener("click", doUndo);
  document.getElementById("btnRedo").addEventListener("click", doRedo);
  document.getElementById("btnCopySel").addEventListener("click", () => copySelection());
  document.getElementById("btnPasteSel").addEventListener("click", () => pasteClipboard());
  document.getElementById("btnDelSel").addEventListener("click", () => deleteSelection());

  // Polish PSP (Humanize / Alternate hands / Spread repetitions / Simplify)
  async function runPolish(action, scope = "track") {
    const hint = document.getElementById("polishStatsHint");
    hint.textContent = "Puliendo...";
    try {
      pushUndo();
      const level = parseInt(document.getElementById("selSimplifyLvl").value, 10) || 2;
      const res = await api("/api/polish-chart", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          chart: state.chart,
          action,
          scope,
          diff: state.diff,
          track: state.track,
          level,
        }),
      });
      state.chart = res.chart;
      refreshHeaderAndCounts();
      draw();
      const s = res.stats || {};
      hint.textContent = `✓ Listo: -${s.removed || 0} notas • ${s.chords_reduced || 0} acordes simplif. • ${s.colors_changed || 0} colores alternados`;
    } catch (err) {
      hint.textContent = `Error: ${err.message}`;
    }
  }
  document.getElementById("btnPolishHumanize").addEventListener("click", () => runPolish("humanize", "track"));
  document.getElementById("btnPolishHumanizeAll").addEventListener("click", () => runPolish("humanize", "all"));
  document.getElementById("btnPolishAlternate").addEventListener("click", () => runPolish("alternate", "track"));
  document.getElementById("btnPolishSpread").addEventListener("click", () => runPolish("spread", "track"));
  document.getElementById("btnPolishSimplify").addEventListener("click", () => runPolish("simplify", "track"));

  document.getElementById("exportVolumeDb").addEventListener("input", (e) => {
    const v = parseFloat(e.target.value) || 0;
    document.getElementById("lblExportVol").textContent = `${v > 0 ? "+" : ""}${v.toFixed(1)} dB`;
  });

  // Live Audio Offset (ms) controls
  function setAudioOffsetMs(ms) {
    state.audioOffsetMs = Math.max(-30000, Math.min(30000, Math.round(ms || 0)));
    const inp = document.getElementById("inpAudioOffsetMs");
    if (inp) inp.value = String(state.audioOffsetMs);
    if (state.playing && state.hasAudio) {
      const speed = parseFloat(document.getElementById("speedSelect").value) || 1;
      startStemNodes(state.playSec, speed);
    }
    updateScrollRange();
    draw();
  }

  document.getElementById("inpAudioOffsetMs").addEventListener("change", (e) => {
    setAudioOffsetMs(parseFloat(e.target.value) || 0);
  });
  document.getElementById("btnOffM50").addEventListener("click", () => setAudioOffsetMs(state.audioOffsetMs - 50));
  document.getElementById("btnOffM10").addEventListener("click", () => setAudioOffsetMs(state.audioOffsetMs - 10));
  document.getElementById("btnOffP10").addEventListener("click", () => setAudioOffsetMs(state.audioOffsetMs + 10));
  document.getElementById("btnOffP50").addEventListener("click", () => setAudioOffsetMs(state.audioOffsetMs + 50));

  document.getElementById("btnAlignFirstNote").addEventListener("click", () => {
    if (!state.chart) return;
    // Find earliest note across active track (or all 4 tracks if active is empty)
    let firstTick = Infinity;
    const active = getActiveGems();
    if (active.length) {
      firstTick = active[0].tick;
    } else {
      for (let t = 0; t < 4; t++) {
        const gs = state.chart.difficulties[state.diff].gems[t];
        if (gs.length && gs[0].tick < firstTick) firstTick = gs[0].tick;
      }
    }
    if (!isFinite(firstTick)) {
      alert("No hay notas en el mapa para alinear.");
      return;
    }
    const firstNoteSec = tickToSec(firstTick);
    // Shift audio so whatever is currently at the playhead lands on firstNoteSec
    const deltaMs = Math.round((firstNoteSec - state.playSec) * 1000.0);
    setAudioOffsetMs(state.audioOffsetMs + deltaMs);
  });

  document.getElementById("snapSelect").addEventListener("change", (e) => {
    state.snap = parseInt(e.target.value, 10);
  });
  document.getElementById("zoomSlider").addEventListener("input", (e) => {
    state.pxPerSec = parseFloat(e.target.value);
    draw();
  });
  document.getElementById("timelineScroll").addEventListener("input", (e) => {
    state.scrollSec = parseFloat(e.target.value) / 10.0;
    draw();
  });
  document.getElementById("btnPlay").addEventListener("click", () => (state.playing ? stopPlay(false) : startPlay()));
  document.getElementById("btnStop").addEventListener("click", () => stopPlay(true));
  document.getElementById("speedSelect").addEventListener("change", (e) => {
    const speed = parseFloat(e.target.value) || 1;
    if (state.playing && state.hasAudio) {
      startStemNodes(state.playSec, speed);
    }
  });

  document.getElementById("btnClearTrack").addEventListener("click", () => {
    if (!confirm(`¿Borrar todas las notas de ${TRACK_NAMES[state.track]} en esta dificultad?`)) return;
    state.chart.difficulties[state.diff].gems[state.track] = [];
    state.chart.difficulties[state.diff].solos[state.track] = [];
    refreshHeaderAndCounts();
    draw();
  });

  // --- API Actions ---
  document.getElementById("btnImportPath").addEventListener("click", async () => {
    const p = document.getElementById("importPathInput").value.trim();
    if (!p) return;
    setStatus("importStatus", "Importando...");
    try {
      const res = await api("/api/import-path", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ path: p }),
      });
      state.chart = res.chart;
      state.songId = res.song_id;
      await syncStemsFromMeta(res.stems || {});
      if (res.atm_info) showAtmInfo(res.atm_info, res.existing_atm);
      refreshHeaderAndCounts();
      const eg = res.chart.difficulties[3].gems.map((t) => t.length).join(", ");
      const warnTxt = (res.warnings && res.warnings.length) ? ("\nAvisos:\n  ! " + res.warnings.join("\n  ! ")) : "";
      setStatus("importStatus", `✓ Importado: ${res.chart.title} - ${res.chart.artist}\nNotas Expert [D,B,G,V]: [${eg}] | Stems: ${(res.stems_found || []).join(", ") || "ninguno"}${warnTxt}`, warnTxt ? "warn" : "ok");
      draw();
    } catch (err) {
      setStatus("importStatus", `Error: ${err.message}`, "err");
    }
  });

  async function handleFiles(fileList) {
    for (const file of fileList) {
      setStatus("importStatus", `Subiendo ${file.name} (${(file.size / 1048576).toFixed(1)} MB)...`);
      try {
        const res = await api("/api/upload", {
          method: "POST",
          headers: {
            "Content-Type": "application/octet-stream",
            "X-Filename": encodeURIComponent(file.name),
          },
          body: file,
        });
        if (res.kind === "rb3con") {
          state.chart = res.chart;
          state.songId = res.song_id;
          await syncStemsFromMeta(res.stems || {});
          refreshHeaderAndCounts();
          const warnTxt = (res.warnings && res.warnings.length) ? ("\nAvisos:\n  ! " + res.warnings.join("\n  ! ")) : "";
          setStatus("importStatus", `✓ Paquete RB3 CON importado: ${res.chart.title} - ${res.chart.artist} (stems: ${Object.keys(res.stems || {}).length})${warnTxt}`, warnTxt ? "warn" : "ok");
        } else if (res.kind === "chart" || res.kind === "ini") {
          state.chart = res.chart;
          state.songId = res.song_id;
          refreshHeaderAndCounts();
          setStatus("importStatus", `✓ Cargado ${file.name} (${res.chart.title} - ${res.chart.artist})`, "ok");
        } else if (res.kind === "audio") {
          await syncStemsFromMeta(res.stems || {});
          setStatus("importStatus", `✓ Stem [${STEM_NAMES[res.slot]}] cargado: ${res.audio_name}`, "ok");
        } else if (res.kind === "atm") {
          showAtmInfo(res.atm_info, file.name);
          setStatus("importStatus", `✓ ATM inspeccionado: ${file.name}`, res.atm_info.ok ? "ok" : "warn");
        }
        draw();
      } catch (err) {
        setStatus("importStatus", `Error con ${file.name}: ${err.message}`, "err");
      }
    }
  }

  const dz = document.getElementById("dropzone");
  const fi = document.getElementById("fileInput");
  dz.addEventListener("click", () => fi.click());
  dz.addEventListener("dragover", (e) => { e.preventDefault(); dz.classList.add("dragover"); });
  dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
  dz.addEventListener("drop", (e) => {
    e.preventDefault();
    dz.classList.remove("dragover");
    handleFiles(e.dataTransfer.files);
  });
  fi.addEventListener("change", () => handleFiles(fi.files));

  // Per-slot 5-stem uploader (click OR drag & drop directly onto each instrument row)
  async function uploadStemFile(slot, file) {
    setStatus("importStatus", `Cargando stem ${STEM_NAMES[slot]}: ${file.name} (${(file.size / 1048576).toFixed(1)} MB)...`);
    try {
      const res = await api("/api/upload-stem", {
        method: "POST",
        headers: {
          "Content-Type": "application/octet-stream",
          "X-Slot": String(slot),
          "X-Filename": encodeURIComponent(file.name),
        },
        body: file,
      });
      await syncStemsFromMeta(res.stems || {});
      setStatus("importStatus", `✓ Stem ${STEM_NAMES[slot]} cargado (${file.name}). Ya puedes escucharlo aislado en el Editor.`, "ok");
    } catch (err) {
      setStatus("importStatus", `Error cargando stem: ${err.message}`, "err");
    }
  }

  const stemFileInput = document.getElementById("stemFileInput");
  document.querySelectorAll(".stem-pick").forEach((btn) => {
    btn.addEventListener("click", () => {
      state.pendingStemSlot = parseInt(btn.dataset.slot, 10);
      stemFileInput.value = "";
      stemFileInput.click();
    });
  });
  stemFileInput.addEventListener("change", () => {
    if (stemFileInput.files && stemFileInput.files[0]) {
      uploadStemFile(state.pendingStemSlot, stemFileInput.files[0]);
    }
  });
  document.querySelectorAll(".stem-clear").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const slot = parseInt(btn.dataset.slot, 10);
      const res = await api("/api/clear-stem", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ slot }),
      });
      await syncStemsFromMeta(res.stems || {});
    });
  });
  document.querySelectorAll(".stem-row").forEach((row) => {
    row.addEventListener("dragover", (e) => { e.preventDefault(); row.classList.add("dragover"); });
    row.addEventListener("dragleave", () => row.classList.remove("dragover"));
    row.addEventListener("drop", (e) => {
      e.preventDefault();
      row.classList.remove("dragover");
      const slot = parseInt(row.dataset.slot, 10);
      if (e.dataTransfer.files && e.dataTransfer.files[0]) {
        uploadStemFile(slot, e.dataTransfer.files[0]);
      }
    });
  });

  document.getElementById("btnExtractAtm").addEventListener("click", async () => {
    setStatus("importStatus", "Desencriptando .ATM en 5 stems reproducibles (puede tardar unos segundos)...");
    try {
      const res = await api("/api/extract-atm-stems", { method: "POST", body: "{}" });
      await syncStemsFromMeta(res.stems || {});
      setStatus("importStatus", "✓ 5 stems extraídos del .ATM y cargados en el Editor (Drums, Bass, Guitar, Vocals, Backing).", "ok");
    } catch (err) {
      setStatus("importStatus", `Error extrayendo stems del .ATM: ${err.message}`, "err");
    }
  });

  document.getElementById("btnCreateNew").addEventListener("click", async () => {
    try {
      const res = await api("/api/new", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          title: document.getElementById("newTitle").value,
          artist: document.getElementById("newArtist").value,
          bpm: parseFloat(document.getElementById("newBpm").value) || 120,
          duration_sec: parseFloat(document.getElementById("newDur").value) || 180,
          keep_audio: state.hasAudio,
        }),
      });
      state.chart = res.chart;
      state.songId = res.song_id;
      refreshHeaderAndCounts();
      document.querySelector('.tab[data-tab="editor"]').click();
      draw();
    } catch (err) {
      setStatus("importStatus", `Error: ${err.message}`, "err");
    }
  });

  function readMetaFromForm() {
    state.chart.title = document.getElementById("metaTitle").value.trim() || "Untitled";
    state.chart.artist = document.getElementById("metaArtist").value.trim() || "Unknown";
    state.songId = document.getElementById("metaSongId").value.trim() || "MYCUSTOM";
    state.chart.initial_track = parseInt(document.getElementById("metaInitTrack").value, 10);
    state.chart.difficulty = parseInt(document.getElementById("metaDiff").value, 10);
    state.chart.genre = parseInt(document.getElementById("metaGenre").value, 10);
    state.chart.era = parseInt(document.getElementById("metaEra").value, 10);
    state.chart.track_diffs = [0, 1, 2, 3, 4].map((i) => parseInt(document.getElementById(`tier${i}`).value, 10) || 0);
  }

  document.getElementById("btnSaveMeta").addEventListener("click", async () => {
    readMetaFromForm();
    const res = await api("/api/save-chart", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ chart: state.chart, song_id: state.songId }),
    });
    state.chart = res.chart;
    state.songId = res.song_id;
    refreshHeaderAndCounts();
    setStatus("exportStatus", "✓ Metadatos y estructuras (.RBU) actualizadas.", "ok");
  });

  document.getElementById("btnAutoDiff").addEventListener("click", async () => {
    readMetaFromForm();
    const res = await api("/api/auto-diff", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ chart: state.chart }),
    });
    state.chart = res.chart;
    refreshHeaderAndCounts();
    draw();
    alert("¡Listo! Easy, Medium, Hard y frases de Overdrive generados automáticamente desde Expert.");
  });

  async function downloadRbu() {
    readMetaFromForm();
    await api("/api/save-chart", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ chart: state.chart, song_id: state.songId }),
    });
    window.location.href = "/api/download-rbu";
  }
  document.getElementById("btnDownloadRbu").addEventListener("click", downloadRbu);
  document.getElementById("btnDownloadRbu2").addEventListener("click", downloadRbu);

  document.getElementById("btnExportPsp").addEventListener("click", async () => {
    readMetaFromForm();
    setStatus("exportStatus", "Exportando carpeta para PSP...");
    try {
      const res = await api("/api/export", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          chart: state.chart,
          song_id: state.songId,
          out_dir: document.getElementById("exportOutDir").value.trim(),
          build_audio: document.getElementById("chkBuildAudio").checked,
          build_preview: document.getElementById("chkBuildPreview").checked,
          volume_db: parseFloat(document.getElementById("exportVolumeDb").value) || 0.0,
          audio_offset_ms: state.audioOffsetMs || 0,
        }),
      });
      let lines = [`✓ Carpeta creada: ${res.folder}`, `  • RBU: ${res.rbu}`];
      if (res.atm) lines.push(`  • ATM: ${res.atm}`);
      if (res.preview) lines.push(`  • Preview: ${res.preview}`);
      if (res.warnings?.length) lines.push("", "Avisos:", ...res.warnings.map((w) => `  ! ${w}`));
      setStatus("exportStatus", lines.join("\n"), res.warnings?.length ? "warn" : "ok");
    } catch (err) {
      setStatus("exportStatus", `Error exportando: ${err.message}`, "err");
    }
  });

  // --- Bootstrap ---
  async function init() {
    const data = await api("/api/status");
    renderToolBadges(data.tools);

    const fillSel = (id, arr) => {
      const el = document.getElementById(id);
      el.innerHTML = arr.map((v, i) => `<option value="${i}">${i} — ${v}</option>`).join("");
    };
    fillSel("metaDiff", data.difficulties);
    fillSel("metaGenre", data.genres);
    fillSel("metaEra", data.eras);

    state.effectsCatalog = data.effects_catalog || [];
    const selFx = document.getElementById("selFxType");
    if (selFx && state.effectsCatalog.length) {
      selFx.innerHTML = state.effectsCatalog
        .map((fx) => `<option value="${fx.id}">${fx.name} (fx${fx.id})</option>`)
        .join("");
    }

    const chips = document.getElementById("pspChips");
    chips.innerHTML = "";
    for (const dir of data.psp_dirs) {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "chip";
      btn.textContent = dir;
      btn.addEventListener("click", () => {
        document.getElementById("exportOutDir").value = dir;
      });
      chips.appendChild(btn);
    }
    if (data.psp_dirs.length) {
      document.getElementById("exportOutDir").value = data.psp_dirs[0];
    }

    state.chart = data.chart;
    state.songId = data.song_id;
    state.audioOffsetMs = data.audio_offset_ms || 0;
    const offInp = document.getElementById("inpAudioOffsetMs");
    if (offInp) offInp.value = String(state.audioOffsetMs);
    refreshHeaderAndCounts();
    await syncStemsFromMeta(data.stems || {});
    const reqTab = new URLSearchParams(window.location.search).get("tab");
    if (reqTab) {
      const tabBtn = document.querySelector(`.tab[data-tab="${reqTab}"]`);
      if (tabBtn) tabBtn.click();
    }
    const reqMs = parseFloat(new URLSearchParams(window.location.search).get("t") || "");
    if (!Number.isNaN(reqMs) && reqMs >= 0) {
      state.playheadMs = reqMs;
      state.viewStartMs = Math.max(0, reqMs - 1000);
    }
    draw();
  }

  window.addEventListener("resize", draw);
  init();
})();
