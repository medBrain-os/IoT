// Copy to secrets.h and fill in. Never commit secrets.h.
#pragma once

#define WIFI_SSID     "YOUR_WIFI_NAME"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

#define MQTT_HOST     "xxxxxxxx.emqxsl.com"
#define MQTT_PORT     8883
#define MQTT_USER     "esp32-01"
#define MQTT_PASSWORD "YOUR_DEVICE_PASSWORD"

#define DEVICE_ID     "esp32-01"
#define BED_ID        "bed01"

static const char CA_CERT[] = R"PEM(
-----BEGIN CERTIFICATE-----
PASTE_HERE
-----END CERTIFICATE-----
)PEM";