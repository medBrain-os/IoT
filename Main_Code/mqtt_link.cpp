// Network work runs in its own task on core 0, so it never stops sensor sampling.
#include "mqtt_link.h"
#include "secrets.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <time.h>

struct VitalsMsg { Vitals v; uint32_t seq; time_t ts; };
struct EcgMsg    { uint32_t seq; time_t ts; uint16_t s[250]; };

static WiFiClientSecure net;
static PubSubClient client(net);
static QueueHandle_t vitalsQ, ecgQ;
static volatile const char* state = "starting";

static bool timeReady() { return time(nullptr) > 1700000000; }

static String isoTime(time_t t) {
  char b[25];
  struct tm u;
  gmtime_r(&t, &u);
  strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &u);
  return b;
}

static String header(uint32_t seq, time_t ts) {
  return String("{\"deviceId\":\"" DEVICE_ID "\",\"bedId\":\"" BED_ID "\",\"timestamp\":\"")
         + isoTime(ts) + "\",\"seq\":" + seq;
}

static String field(const char* name, int value, const char* unit, const char* source) {
  return String(",\"") + name + "\":{\"value\":" + (value < 0 ? String("null") : String(value))
         + ",\"unit\":\"" + unit + "\",\"source\":\"" + source + "\"}";
}

static void publishVitals(const VitalsMsg& m) {
  const Vitals& v = m.v;
  String j = header(m.seq, m.ts);
  j += field("hr", v.hrEcg >= 0 ? v.hrEcg : v.hrPpg, "bpm", "measured");
  j += String(",\"hrMethod\":\"") + (v.hrEcg >= 0 ? "ecg" : v.hrPpg >= 0 ? "ppg" : "none") + "\"";
  j += field("spo2", v.spo2, "%", "estimated");
  j += field("rr", v.rr, "breaths/min", "derived");
  j += field("sbp", v.sbp, "mmHg", "simulated");
  j += field("dbp", v.dbp, "mmHg", "simulated");
  j += String(",\"status\":{\"fingerDetected\":") + (v.finger ? "true" : "false")
       + ",\"ecgLeadsOff\":" + (v.leadsOff ? "true" : "false") + "}}";
  client.publish("icu/" BED_ID "/vitals", j.c_str());
}

static void publishEcg(const EcgMsg& m) {
  String j;
  j.reserve(1700);
  j = header(m.seq, m.ts) + ",\"samplingRateHz\":250,\"unit\":\"adc_filtered\",\"samples\":[";
  for (int i = 0; i < 250; i++) {
    if (i) j += ',';
    j += m.s[i];
  }
  j += "]}";
  client.publish("icu/" BED_ID "/ecg", j.c_str());
}

static void networkTask(void*) {
  static VitalsMsg v;
  static EcgMsg e;
  unsigned long lastTry = 0;

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  configTime(0, 0, "pool.ntp.org", "time.google.com");   // UTC, also needed for TLS
  net.setCACert(CA_CERT);
  client.setServer(MQTT_HOST, MQTT_PORT);
  client.setBufferSize(2048);

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      state = "connecting to WiFi";
      if (millis() - lastTry > 10000) { lastTry = millis(); WiFi.reconnect(); }
    } else if (!timeReady()) {
      state = "waiting for internet time";
    } else if (!client.connected()) {
      state = "connecting to broker";
      if (millis() - lastTry > 5000) {
        lastTry = millis();
        if (!client.connect(DEVICE_ID, MQTT_USER, MQTT_PASSWORD))
          Serial.printf("MQTT failed, state=%d\n", client.state());
      }
    } else {
      state = "connected";
      client.loop();
      if (xQueueReceive(vitalsQ, &v, 0)) publishVitals(v);
      if (xQueueReceive(ecgQ, &e, 0)) publishEcg(e);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void mqttBegin() {
  vitalsQ = xQueueCreate(5, sizeof(VitalsMsg));
  ecgQ = xQueueCreate(5, sizeof(EcgMsg));
  xTaskCreatePinnedToCore(networkTask, "network", 12000, nullptr, 1, nullptr, 0);
}

// If a queue is full (offline), new messages are dropped.
void mqttSendVitals(const Vitals& v) {
  static uint32_t seq = 0;
  if (!timeReady()) return;
  VitalsMsg m = {v, seq++, time(nullptr)};
  xQueueSend(vitalsQ, &m, 0);
}

void mqttAddEcg(int raw, bool leadsOff) {
  static EcgMsg m;
  static int n = 0;
  static uint32_t seq = 0;
  if (leadsOff || !timeReady()) { n = 0; return; }
  if (n == 0) m.ts = time(nullptr);      // time of the first sample
  m.s[n++] = raw;
  if (n == 250) {
    m.seq = seq++;
    xQueueSend(ecgQ, &m, 0);
    n = 0;
  }
}

const char* mqttStatus() { return (const char*)state; }
