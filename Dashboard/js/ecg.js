// Sweep-style ECG trace, like a bedside monitor. 250 samples per second.
const Ecg = (() => {
  const canvas = document.getElementById("ecg"), ctx = canvas.getContext("2d");
  const SIZE = 1500, GAP = 40;
  const trace = new Array(SIZE).fill(null);
  // Display-only high-pass (about 0.5 Hz) to remove baseline wander
  const ALPHA = 2 * Math.PI * 0.5 / 250;
  let base = null;
  let queue = [], pos = 0, last = performance.now();

  function push(samples) {
    for (const v of samples) {
      if (base === null) base = v;
      base += ALPHA * (v - base);
      queue.push(v - base);
    }
    if (queue.length > 750) queue = queue.slice(-500);   // do not fall behind
  }
  function clear() { base = null; queue = []; trace.fill(null); }

  function draw(now) {
    let n = Math.min(queue.length, Math.floor((now - last) / 4));
    if (n || !queue.length) last = now;
    while (n-- > 0) { trace[pos] = queue.shift(); pos = (pos + 1) % SIZE; }
    for (let i = 0; i < GAP; i++) trace[(pos + i) % SIZE] = null;

    const w = canvas.width = canvas.clientWidth, h = canvas.height = canvas.clientHeight;
    ctx.strokeStyle = "#10251a";
    ctx.beginPath();
    for (let x = 0; x < w; x += w / 30) { ctx.moveTo(x, 0); ctx.lineTo(x, h); }
    for (let y = 0; y < h; y += w / 30) { ctx.moveTo(0, y); ctx.lineTo(w, y); }
    ctx.stroke();

    const real = trace.filter(v => v !== null);
    const lo = Math.min(...real), range = Math.max(Math.max(...real) - lo, 300);
    ctx.strokeStyle = "#3ee66a";
    ctx.lineWidth = 2;
    ctx.beginPath();
    let pen = false;
    trace.forEach((v, i) => {
      if (v === null) { pen = false; return; }
      const x = i / SIZE * w, y = h * 0.92 - (v - lo) / range * h * 0.84;
      pen ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
      pen = true;
    });
    ctx.stroke();
    requestAnimationFrame(draw);
  }
  requestAnimationFrame(draw);
  return { push, clear };
})();