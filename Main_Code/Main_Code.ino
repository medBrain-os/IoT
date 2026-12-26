/*
  MedBrain OS - IoT Stage 1: sensor acquisition (ESP32 + MAX30102 + AD8232)
  Library: "SparkFun MAX3010x Pulse and Proximity Sensor Library"
  Serial Monitor: 115200 baud

  Sources: MEASURED = from sensor, DERIVED = computed from a signal,
           SIMULATED = generated, NOT a patient reading.
  Prototype only. Not a medical device; SpO2 is not calibrated.
*/
#include <Wire.h>
#include "MAX30105.h"
#include "spo2_algorithm.h"   // Maxim algorithm, ships with the SparkFun library
#include "mqtt_link.h"

// ---------- Pins ----------
const int PIN_SDA = 21, PIN_SCL = 22;
const int PIN_ECG = 34, PIN_LO_PLUS = 26, PIN_LO_MINUS = 27;

// ---------- Settings ----------
const bool PLOT_ECG = false;               // true = raw ECG for Serial Plotter
const unsigned long ECG_PERIOD_US = 4000;  // 250 Hz
const float PPG_FS = 100.0;                // 400 sps / 4 averaging
const long FINGER_THRESHOLD = 50000;
const int BEATS = 100;                     // beats kept for respiration

// Keeps the last 8 beat intervals and returns BPM from their median
struct BeatTracker {
  float ibi[8];
  int count = 0, next = 0;
  unsigned long lastBeat = 0;

  void reset() { count = 0; next = 0; lastBeat = 0; }

  void addBeat(unsigned long nowMs) {
    if (lastBeat) {
      float d = nowMs - lastBeat;
      if (d >= 300 && d <= 2000) {
        ibi[next] = d;
        next = (next + 1) % 8;
        if (count < 8) count++;
      }
    }
    lastBeat = nowMs;
  }

  int bpm(unsigned long nowMs) {
    if (count < 4 || nowMs - lastBeat > 3000) return -1;
    float s[8];
    memcpy(s, ibi, sizeof(float) * count);
    for (int i = 1; i < count; i++)
      for (int j = i; j > 0 && s[j] < s[j - 1]; j--) {
        float t = s[j]; s[j] = s[j - 1]; s[j - 1] = t;
      }
    return round(60000.0 / s[count / 2]);
  }
};

MAX30105 ppg;
BeatTracker ppgBeats, ecgBeats;

int sbp = 118, dbp = 76;   // SIMULATED blood pressure

// PPG state
bool finger = false, ppgOnline = true;
unsigned long lastPpgSample = 0;
int ecgTotal = 0, ecgClipped = 0;
unsigned long ppgSamples = 0;
float dcIr, dcRed, acSmooth, envelope, prev1, prev2;
float perfusion = 0;

// SpO2 buffers: 100 samples at 25 Hz, as the Maxim algorithm expects
uint32_t irBuf[100], redBuf[100], irAcc = 0, redAcc = 0;
int accN = 0, bufN = 0, spo2 = -1;

// Respiration: one entry per heart beat
float bT[BEATS], bBW[BEATS], bAM[BEATS], bFM[BEATS];
float irMin, irMax;
int nBeats = 0, rr = -1;
unsigned long lastRrBeat = 0, lastRrCalc = 0;

// ECG state
bool leadsOff = true, qrsActive = false;
float ecgPrev = 0, mwi[30], mwiSum = 0, ecgEnv = 0;
int mwiIdx = 0, ecgRaw = 0;

void resetPpg(float ir, float red) {
  ppgBeats.reset();
  ppgSamples = 0;
  dcIr = ir; dcRed = red;
  acSmooth = envelope = prev1 = prev2 = 0;
  perfusion = 0;
  irAcc = redAcc = 0;
  accN = bufN = 0; spo2 = -1;
  irMin = irMax = ir;
  nBeats = 0; rr = -1;
  lastRrBeat = lastRrCalc = 0;
}

// One respiratory signal (32 s of beats) -> breaths/min by Fourier transform
float rateFrom(const float* v, float tEnd) {
  float x[128], sx = 0, sy = 0, sxy = 0, sxx = 0;
  int j = 0;
  for (int k = 0; k < 128; k++) {             // resample to 4 Hz
    float t = tEnd - 32000 + k * 250;
    while (j < nBeats - 2 && bT[j + 1] < t) j++;
    float f = constrain((t - bT[j]) / (bT[j + 1] - bT[j]), 0.0f, 1.0f);
    x[k] = v[j] + f * (v[j + 1] - v[j]);
    sx += k; sy += x[k]; sxy += k * x[k]; sxx += (float)k * k;
  }
  float slope = (128 * sxy - sx * sy) / (128 * sxx - sx * sx);
  float offset = (sy - slope * sx) / 128;
  for (int k = 0; k < 128; k++) x[k] -= offset + slope * k;

  float best = 0, bestPower = 0;
  for (float bpm = 6; bpm <= 30; bpm += 0.5) {
    float re = 0, im = 0, w = TWO_PI * (bpm / 60.0) / 4.0;
    for (int k = 0; k < 128; k++) { re += x[k] * cos(w * k); im += x[k] * sin(w * k); }
    if (re * re + im * im > bestPower) { bestPower = re * re + im * im; best = bpm; }
  }
  return (best <= 6 || best >= 30) ? -1 : best;   // edge of band = unreliable
}

// Smart Fusion (Karlen et al. 2013): accept the mean only if the three agree
int estimateRR() {
  if (nBeats < 20 || bT[nBeats - 1] - bT[0] < 32000) return -1;
  float end = bT[nBeats - 1];
  float a = rateFrom(bBW, end), b = rateFrom(bAM, end), c = rateFrom(bFM, end);
  if (a < 0 || b < 0 || c < 0) return -1;
  float m = (a + b + c) / 3;
  float sd = sqrt((sq(a - m) + sq(b - m) + sq(c - m)) / 2);
  return sd <= 4 ? round(m) : -1;
}

void addRrBeat(unsigned long t) {
  float ibi = t - lastRrBeat;
  lastRrBeat = t;
  if (ibi > 3000) nBeats = 0;                 // gap: start again
  else if (ibi >= 300 && ibi <= 2000) {
    if (nBeats == BEATS) {
      float* a[4] = {bT, bBW, bAM, bFM};
      for (auto p : a) memmove(p, p + 1, sizeof(float) * (BEATS - 1));
      nBeats--;
    }
    bT[nBeats] = t;
    bBW[nBeats] = (irMax + irMin) / 2;        // baseline variation
    bAM[nBeats] = irMax - irMin;              // amplitude variation
    bFM[nBeats] = ibi;                        // beat interval variation
    nBeats++;
  }
}

void processPpg(float ir, float red) {
  if (ir < FINGER_THRESHOLD) {
    if (finger) resetPpg(ir, red);
    finger = false;
    return;
  }
  if (!finger) { finger = true; resetPpg(ir, red); }
  ppgSamples++;

  dcIr += 0.02 * (ir - dcIr);
  dcRed += 0.02 * (red - dcRed);
  irMin = min(irMin, ir);
  irMax = max(irMax, ir);
  if (ppgSamples < 200) return;               // 2 s settling time

  // Heart rate: blood pulse lowers the IR reading, so invert it
  acSmooth += 0.2 * ((dcIr - ir) - acSmooth);
  envelope = max(envelope * 0.99f, acSmooth);
  if (prev1 > prev2 && prev1 >= acSmooth && prev1 > 0.5 * envelope && prev1 > 20) {
    unsigned long t = ppgSamples * 1000.0 / PPG_FS;
    if (!ppgBeats.lastBeat || t - ppgBeats.lastBeat > 300) {
      ppgBeats.addBeat(t);
      addRrBeat(t);
      irMin = irMax = ir;
    }
  }
  prev2 = prev1;
  prev1 = acSmooth;

  if (ppgSamples % 500 == 0) rr = estimateRR();   // every 5 s

  // SpO2: average 4 samples (100 -> 25 Hz), then run the Maxim algorithm
  irAcc += ir;
  redAcc += red;
  if (++accN < 4) return;
  irBuf[bufN] = irAcc / 4;
  redBuf[bufN] = redAcc / 4;
  irAcc = redAcc = 0;
  accN = 0;
  if (++bufN < 100) return;

  int32_t value, hrUnused;
  int8_t valid, hrValid;
  maxim_heart_rate_and_oxygen_saturation(irBuf, 100, redBuf, &value, &valid, &hrUnused, &hrValid);
  spo2 = (valid && value >= 70 && value <= 100) ? value : -1;
  uint32_t lo = irBuf[0], hi = irBuf[0];
  for (int i = 1; i < 100; i++) { lo = min(lo, irBuf[i]); hi = max(hi, irBuf[i]); }
  perfusion = 100.0 * (hi - lo) / dcIr;
  memmove(irBuf, irBuf + 25, 75 * sizeof(uint32_t));
  memmove(redBuf, redBuf + 25, 75 * sizeof(uint32_t));
  bufN = 75;                                  // new result every 1 s
}

void processEcg() {
  leadsOff = digitalRead(PIN_LO_PLUS) || digitalRead(PIN_LO_MINUS);
  ecgRaw = analogRead(PIN_ECG);
  ecgTotal++;
  if (ecgRaw <= 5 || ecgRaw >= 4090) ecgClipped++;
  if (leadsOff) { ecgBeats.reset(); ecgEnv = 0; return; }

  // QRS detection: slope -> square -> 120 ms moving window
  float d = ecgRaw - ecgPrev;
  ecgPrev = ecgRaw;
  mwiSum += d * d - mwi[mwiIdx];
  mwi[mwiIdx] = d * d;
  mwiIdx = (mwiIdx + 1) % 30;
  float level = mwiSum / 30;
  ecgEnv = max(ecgEnv * 0.998f, level);

  if (!qrsActive && level > 0.5 * ecgEnv && level > 2000) {
    qrsActive = true;
    unsigned long t = millis();
    if (!ecgBeats.lastBeat || t - ecgBeats.lastBeat > 300) ecgBeats.addBeat(t);
  } else if (level < 0.25 * ecgEnv) {
    qrsActive = false;
  }
}

void printVital(const char* name, int value, const char* unit, 
                const char* source, int low, int high, const char* waiting) {
  Serial.printf("  %-18s ", name);
  if (value < 0) {
    Serial.printf("---   (%s)\n", waiting);
    return;
  }
  const char* note = value < low ? "below typical" :
                     value > high ? "above typical" : "typical";
  Serial.printf("%3d %-12s [%s] %s\n", value, unit, source, note);
}

void configurePpg() {
  // LED power, averaging, mode (red+IR), sample rate, pulse width, ADC range
  ppg.setup(0x1F, 4, 2, 400, 411, 4096);
}

// No samples for 1 s means the sensor lost power or I2C: clear old values and restart it
void watchPpg() {
  static unsigned long lastRetry = 0;
  if (millis() - lastPpgSample < 1000 || millis() - lastRetry < 2000) return;
  lastRetry = millis();
  ppgOnline = false;
  finger = false;
  resetPpg(0, 0);
  if (ppg.begin(Wire, I2C_SPEED_FAST)) configurePpg();
}

void printReport() {
  Serial.printf("\n========== MedBrain OS | t = %lu s ==========\n", millis() / 1000);
  bool clipping = ecgTotal && ecgClipped * 20 > ecgTotal;   // more than 5%
  ecgTotal = ecgClipped = 0;
  if (clipping) ecgBeats.reset();

  Serial.printf("  Network / MQTT: %s\n", mqttStatus());
  Serial.printf("  Finger sensor : %s\n", !ppgOnline ? "DISCONNECTED - check wiring" :
                finger ? "finger detected" : "NO FINGER");
  Serial.printf("  ECG electrodes: %s (LO+=%d LO-=%d)\n", leadsOff ? "LEADS OFF" : "connected",
                digitalRead(PIN_LO_PLUS), digitalRead(PIN_LO_MINUS));
  if (clipping) Serial.println("  ECG signal    : CLIPPING at 0 or 4095");
  Serial.println("  ---------------------------------------");

  const char* noFinger = ppgOnline ? "place finger" : "sensor disconnected";
  printVital("Heart rate (PPG)", finger ? ppgBeats.bpm(ppgSamples * 10) : -1,
             "bpm", "MEASURED", 60, 100, finger ? "collecting, stay still" : noFinger);
  printVital("Heart rate (ECG)", leadsOff ? -1 : ecgBeats.bpm(millis()),
             "bpm", "MEASURED", 60, 100, leadsOff ? "check electrodes" : "collecting");
  printVital("SpO2", spo2, "%", "ESTIMATED", 95, 100,
             finger ? "collecting or weak signal" : noFinger);
  printVital("Respiratory rate", rr, "breaths/min", "DERIVED", 12, 20,
             !finger ? noFinger : "needs 40 s, or signals disagree");
  Serial.printf("  %-18s %d/%d mmHg   [SIMULATED - not a reading]\n",
                "Blood pressure", sbp, dbp);
  Serial.printf("  Perfusion index: %.2f %%   ECG raw: %d\n", perfusion, ecgRaw);
}

void sendVitals() {
  sbp = constrain(sbp + (int)random(-2, 3), 105, 130);
  dbp = constrain(dbp + (int)random(-1, 2), 65, 85);
  Vitals v = {leadsOff ? -1 : ecgBeats.bpm(millis()),
              finger ? ppgBeats.bpm(ppgSamples * 10) : -1,
              spo2, rr, sbp, dbp, finger, leadsOff};
  mqttSendVitals(v);
}

void setup() {
  Serial.setTxBufferSize(2048);   // printing must not stall sampling
  Serial.begin(115200);
  pinMode(PIN_LO_PLUS, INPUT);
  pinMode(PIN_LO_MINUS, INPUT);
  analogReadResolution(12);

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setTimeOut(50);
  while (!ppg.begin(Wire, I2C_SPEED_FAST)) {
    Serial.println("ERROR: MAX30102 not found. Check VCC, GND, SDA=21, SCL=22.");
    delay(2000);
  }
  configurePpg();
  lastPpgSample = millis();
  Serial.println("Sensors ready. Keep your finger still with light pressure.");
  mqttBegin();
}

void loop() {
  static unsigned long nextEcg = micros(), lastReport = 0;

  if ((long)(micros() - nextEcg) >= 0) {
    nextEcg += ECG_PERIOD_US;
    if ((long)(micros() - nextEcg) > 0) nextEcg = micros() + ECG_PERIOD_US;
    processEcg();
    static int h[5], hi = 0;
    h[hi] = ecgRaw;
    hi = (hi + 1) % 5;
    mqttAddEcg((h[0] + h[1] + h[2] + h[3] + h[4]) / 5, leadsOff);
    if (PLOT_ECG) Serial.println(leadsOff ? 0 : (h[0] + h[1] + h[2] + h[3] + h[4]) / 5);
  }

  ppg.check();                    // read new samples without blocking
  while (ppg.available()) {
    lastPpgSample = millis();
    ppgOnline = true;
    processPpg(ppg.getFIFOIR(), ppg.getFIFORed());
    ppg.nextSample();
  }
  watchPpg();

  static unsigned long lastSend = 0;
  if (millis() - lastSend >= 1000) {
    lastSend = millis();
    sendVitals();
  }

  if (!PLOT_ECG && millis() - lastReport >= 2000) {
    lastReport = millis();
    printReport();
  }
}
