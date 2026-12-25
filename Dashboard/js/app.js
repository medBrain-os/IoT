// MQTT connection and screen status
const link = document.getElementById("link"), ecgState = document.getElementById("ecgState");
let lastVitals = 0, lastEcg = 0;

function showLink(text, ok = false) { link.textContent = text; link.className = ok ? "link ok" : "link"; }

const client = mqtt.connect(CONFIG.url, { username: CONFIG.username, password: CONFIG.password });
client.on("connect", () => { showLink("Broker connected", true); client.subscribe(`icu/${CONFIG.bed}/#`); });
client.on("reconnect", () => showLink("Reconnecting"));
client.on("offline", () => showLink("Offline"));
client.on("error", err => showLink(err.message));

client.on("message", (topic, payload) => {
  let data;
  try { data = JSON.parse(payload); } catch { return; }
  if (topic.endsWith("/ecg") && Array.isArray(data.samples)) {
    lastEcg = Date.now();
    Ecg.push(data.samples);
  } else if (topic.endsWith("/vitals")) {
    lastVitals = Date.now();
    Vitals.update(data);
    if (data.status?.ecgLeadsOff) { Ecg.clear(); lastEcg = 0; ecgState.textContent = "Leads off"; }
    else if (Date.now() - lastEcg > 3000) ecgState.textContent = "Waiting for signal";
    else ecgState.textContent = "Receiving";
  }
});

setInterval(() => {
  document.getElementById("clock").textContent = new Date().toLocaleTimeString("en-GB");
  if (Date.now() - lastVitals > 5000) { Vitals.stale(); ecgState.textContent = "No data from device"; }
}, 1000);
