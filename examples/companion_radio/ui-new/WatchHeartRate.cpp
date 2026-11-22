// WatchHeartRate -- see WatchHeartRate.h. Compiled to nothing unless
// MECK_HR_MONITOR is defined (this folder is built by every watch env).
#if defined(MECK_HR_MONITOR) && defined(ESP32)

#include "WatchHeartRate.h"
#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEClient.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>

#define HR_SERVICE_UUID16      ((uint16_t)0x180D)   // Heart Rate service
#define HR_MEASUREMENT_UUID16  ((uint16_t)0x2A37)   // Heart Rate Measurement (notify)
#define HR_SCAN_SECONDS        5
#define HR_STALE_MS            10000UL
#define HR_TASK_STACK          8192

namespace {

volatile WatchHR::State s_state = WatchHR::HR_OFF;
volatile int            s_bpm = 0;
volatile unsigned long  s_lastReadingMs = 0;
volatile bool           s_started = false;
volatile bool           s_stopReq = false;   // set by stop(), cleared by resume()
char                    s_name[20] = "";   // 19 characters fit the status line
BLEAdvertisedDevice*    s_found = nullptr;   // set by the scan callback
BLEClient*              s_client = nullptr;  // created once, reused for every connection

// Heart Rate Measurement: byte 0 = flags; bit 0 clear -> 8-bit value in byte 1,
// bit 0 set -> 16-bit little-endian value in bytes 1-2 (Heart Rate Service 1.0).
void onHrNotify(BLERemoteCharacteristic* ch, uint8_t* data, size_t len, bool isNotify) {
  if (len < 2) return;
  int v;
  if (data[0] & 0x01) {
    if (len < 3) return;
    v = (int)data[1] | ((int)data[2] << 8);
  } else {
    v = data[1];
  }
  if (v > 0) {
    s_bpm = v;
    s_lastReadingMs = millis();
  }
}

// Take the first device seen advertising the Heart Rate service and stop the scan.
class HrAdvCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    if (s_found || s_stopReq) return;
    if (dev.haveServiceUUID() && dev.isAdvertisingService(BLEUUID(HR_SERVICE_UUID16))) {
      BLEDevice::getScan()->stop();
      s_found = new BLEAdvertisedDevice(dev);
    }
  }
};

void hrTask(void* arg) {
  // The phone link (SerialBLEInterface) may already have powered Bluetooth.
  if (!BLEDevice::getInitialized()) {
    BLEDevice::init("");
  }

  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new HrAdvCallbacks());
  scan->setInterval(160);
  scan->setWindow(80);
  scan->setActiveScan(true);

  for (;;) {
    // Stopped from the Heart page: stay idle until resume().
    if (s_stopReq) {
      if (s_state != WatchHR::HR_STOPPED) {
        s_bpm = 0;
        s_state = WatchHR::HR_STOPPED;
        Serial.println("[HR] stopped");
      }
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }

    s_state = WatchHR::HR_SCANNING;
    if (s_found) { delete s_found; s_found = nullptr; }
    scan->start(HR_SCAN_SECONDS, false);   // blocks this task only; the callback stops it early
    scan->clearResults();
    if (s_stopReq) continue;   // stop requested during the search
    if (!s_found) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    s_state = WatchHR::HR_CONNECTING;
    std::string nm = s_found->getName();
    if (nm.length() > 0) {
      strncpy(s_name, nm.c_str(), sizeof(s_name) - 1);
      s_name[sizeof(s_name) - 1] = '\0';
    } else {
      strcpy(s_name, "HR monitor");
    }
    Serial.printf("[HR] found %s, connecting\n", s_name);

    if (!s_client) s_client = BLEDevice::createClient();
    BLERemoteCharacteristic* ch = nullptr;
    if (s_client->connect(s_found)) {
      BLERemoteService* svc = s_client->getService(BLEUUID(HR_SERVICE_UUID16));
      if (svc) ch = svc->getCharacteristic(BLEUUID(HR_MEASUREMENT_UUID16));
    }
    if (!ch || !ch->canNotify()) {
      Serial.println("[HR] connect or service lookup failed");
      if (s_client->isConnected()) s_client->disconnect();
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }

    ch->registerForNotify(onHrNotify);
    s_state = WatchHR::HR_CONNECTED;
    Serial.println("[HR] connected, subscribed");

    while (s_client->isConnected()) {
      if (s_stopReq) {
        s_client->disconnect();
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(500));
    }

    s_bpm = 0;
    if (s_stopReq) continue;   // stopped on purpose: no "lost", go idle at the top
    s_state = WatchHR::HR_LOST;
    Serial.println("[HR] connection lost");
    vTaskDelay(pdMS_TO_TICKS(3000));
  }
}

}  // namespace

namespace WatchHR {

void start() {
  if (s_started) return;
  s_started = true;
  s_state = HR_SCANNING;
  xTaskCreate(hrTask, "watch_hr", HR_TASK_STACK, nullptr, 1, nullptr);
}

void stop() {
  if (!s_started) return;
  s_stopReq = true;
}

void resume() {
  if (!s_started) { start(); return; }
  if (!s_stopReq) return;
  s_stopReq = false;
  s_state = HR_SCANNING;
  Serial.println("[HR] resumed");
}

bool isStopped() { return s_stopReq; }

State state() { return s_state; }

int bpm() {
  if (s_state != HR_CONNECTED) return 0;
  if (millis() - s_lastReadingMs > HR_STALE_MS) return 0;
  return s_bpm;
}

const char* deviceName() { return s_name; }

}  // namespace WatchHR

#endif  // MECK_HR_MONITOR && ESP32