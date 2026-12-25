// Everything about WiFi + MQTT. The sensor code only uses these functions.
#pragma once
#include <Arduino.h>

struct Vitals {
  int hrEcg, hrPpg, spo2, rr, sbp, dbp;   // -1 = not available
  bool finger, leadsOff;
};

void mqttBegin();                          // call once in setup()
void mqttAddEcg(int raw, bool leadsOff);   // call for every ECG sample
void mqttSendVitals(const Vitals& v);      // call once per second
const char* mqttStatus();
