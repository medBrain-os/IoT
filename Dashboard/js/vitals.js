// Numeric tiles. Limits only highlight a value; they are not a diagnosis.
const Vitals = (() => {
  const DEFS = [
    { key: "hr",   name: "Heart rate",       unit: "bpm",         color: "#3ee66a", low: 60, high: 100 },
    { key: "spo2", name: "SpO2",             unit: "%",           color: "#3fd8ff", low: 95, high: 100 },
    { key: "rr",   name: "Respiratory rate", unit: "breaths/min", color: "#ffe14d", low: 12, high: 20 },
    { key: "bp",   name: "Blood pressure",   unit: "mmHg",        color: "#ff6b6b" }
  ];
  const tiles = {};
  for (const d of DEFS) {
    const el = document.createElement("div");
    el.className = "vital stale";
    el.style.setProperty("--c", d.color);
    el.innerHTML = `<h2>${d.name} <small>${d.unit}</small></h2><div class="value">--</div>
      <small class="source">no data</small><canvas width="130" height="28"></canvas>`;
    document.getElementById("vitals").append(el);
    tiles[d.key] = { el, def: d, history: [] };
  }

  function set(key, text, number, source) {
    const t = tiles[key], { low, high } = t.def;
    t.el.classList.toggle("stale", number === null);
    t.el.classList.toggle("alert", number !== null && low !== undefined && (number < low || number > high));
    t.el.querySelector(".value").textContent = text;
    t.el.querySelector(".source").textContent = source;
    if (number === null) return;
    t.history = [...t.history, number].slice(-120);       // last 2 minutes
    const c = t.el.querySelector("canvas").getContext("2d");
    const min = Math.min(...t.history), range = Math.max(Math.max(...t.history) - min, 5);
    c.clearRect(0, 0, 130, 28);
    c.strokeStyle = t.def.color;
    c.beginPath();
    t.history.forEach((v, i) => c.lineTo(i * 130 / 119, 26 - (v - min) / range * 24));
    c.stroke();
  }

  function update(d) {
    for (const key of ["hr", "spo2", "rr"]) {
      const v = d[key]?.value ?? null;
      set(key, v ?? "--", v, v === null ? "not available" : d[key].source);
    }
    const s = d.sbp?.value ?? null, di = d.dbp?.value ?? null;
    const ok = s !== null && di !== null;
    set("bp", ok ? `${s}/${di}` : "--", ok ? s : null, ok ? d.sbp.source : "not available");
  }
  function stale() { DEFS.forEach(d => set(d.key, "--", null, "no data")); }
  return { update, stale };
})();
