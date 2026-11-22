#include <Arduino.h>   // needed for PlatformIO
#if defined(ESP32) && defined(BLE_PIN_CODE)
  #include <esp_bt.h>    // for esp_bt_controller_mem_release (web reader WiFi)
#endif
#if defined(ESP32) && defined(MECK_OTA_UPDATE)
  #include <esp_ota_ops.h>
#endif
#ifdef ESP32
  #include <esp_partition.h>
#endif
#include <Mesh.h>
#include "MyMesh.h"
#include "variant.h"   // Board-specific defines (HAS_GPS, etc.)
#include "target.h"    // For sensors, board, etc.
#include "CPUPowerManager.h"

// The ESP32 WiFi driver requires a CPU clock of 80 MHz or more. While the
// File Manager access point is up, every path that could set a lower clock
// (idle return, lock-screen low power, the 40 MHz standalone boost) must
// stand down, or the AP drops clients within seconds. wfmStop() restores
// the normal idle clock when the manager is switched off.
#if defined(MECK_TWATCH)
  #ifdef MECK_OTA_UPDATE
  bool otaIsActive();   // defined beside the OTA radio-pause helpers below
  #define MECK_CPU_CLAMP_OK (!wfmActive() && !otaIsActive())
  #else
  #define MECK_CPU_CLAMP_OK (!wfmActive())
  #endif
#else
  #define MECK_CPU_CLAMP_OK true
#endif

// T-Deck Pro Keyboard support

// =============================================================================
// Touch Input — unified across T5S3 (GT911) and T-Deck Pro (CST328)
// =============================================================================

// Define MECK_TOUCH_ENABLED for any platform with touch support
#if defined(MECK_TWATCH)
  #define MECK_TOUCH_ENABLED 1
#endif

// --- T-Watch S3 Plus: screen headers for the touch UI ---
// The watch needs the same concrete screen types as the gesture machine casts
// to, but none of the T5S3/T-Deck hardware baggage (GT911, SD, TCA8418 keyboard).
#if defined(MECK_TWATCH)
  #include "TextReaderScreen.h"
  #include "NotesScreen.h"
  #include "ContactsScreen.h"
  #include "ChannelScreen.h"
  #include "ChannelPickerScreen.h"
  #include "MeckExport.h"
  #include "MeckImport.h"
  #include "SettingsScreen.h"
  #include "RepeaterAdminScreen.h"
  #include "DiscoveryScreen.h"
  #include "LastHeardScreen.h"
  #include "PathEditorScreen.h"
  #include "Tracescreen.h"
  #include "GamesMenuScreen.h"
  #include "WatchFileManager.h"
  #include "SnakeScreen.h"
  #include "MinesweeperScreen.h"
  #include "WatchGBCScreen.h"
#endif

// --- T5S3: GT911 capacitive touch driver ---

// --- Shared touch state machine variables ---
#ifdef MECK_TOUCH_ENABLED
  static bool touchDown = false;
  static unsigned long touchDownTime = 0;
  static int16_t touchDownX = 0;
  static int16_t touchDownY = 0;
  static int16_t touchLastX = 0;
  static int16_t touchLastY = 0;
  static unsigned long lastTouchSeenMs = 0;
  #define TOUCH_LONG_PRESS_MS  750
  #if   defined(MECK_TWATCH)
    #define TOUCH_SWIPE_THRESHOLD 16   // Watch: getTouch() returns 0..119 (240px/UI_ZOOM); 16 is ~13% of width
  #else
    #define TOUCH_SWIPE_THRESHOLD 30   // T-Deck Pro: 240×320 — 30px ≈ 12.5% of width
  #endif
  #define TOUCH_LIFT_DEBOUNCE_MS 150
  #define TOUCH_MIN_INTERVAL_MS 300
  static bool longPressHandled = false;
  static bool swipeHandled = false;
  static bool touchCooldown = false;
  // Ghost-touch guard. A swipe or long press dispatches while the finger is
  // still down and may change screen. TOUCH_LIFT_DEBOUNCE_MS (150ms) is short
  // enough that a run of empty readTouch() polls during a sustained hold can
  // clear the cooldown early, after which the next real sample is taken as a
  // fresh touch-down on the newly opened screen -- the source of the stray
  // keypress and the off-by-one picker row. While this latch is set the
  // cooldown only releases after a genuinely sustained absence of touch.
  static bool gestureLatch = false;
  // Consecutive readTouch() calls that returned nothing. Lift is judged on this
  // rather than on elapsed time: opening the keyboard renders a full QWERTY
  // inside UITask::loop(), during which no polling happens at all, so any
  // wall-clock test would see a "lift" that never occurred and release the
  // latch with the finger still down.
  static uint8_t emptyPolls = 0;
  #define TOUCH_GESTURE_LIFT_POLLS 5
  static unsigned long lastTouchEventMs = 0;
#ifdef MECK_TOUCH_DIAG
  // Temporary ghost-touch diagnostic (enabled with -D MECK_TOUCH_DIAG).
  // Tracks sampling gaps within a single press so a false lift mid-hold --
  // the suspected FT6336 gap exceeding TOUCH_LIFT_DEBOUNCE_MS -- shows up
  // in the serial log as lift/press/longpress transitions with timings.
  static unsigned long diagPressStartMs = 0;
  static unsigned long diagLastPointMs = 0;
  static unsigned long diagMaxGapMs = 0;
  static uint8_t diagMaxEmpty = 0;
#endif


  // Unified touch reader — returns physical screen coordinates
  static bool readTouch(int16_t* outX, int16_t* outY) {
  #if   defined(MECK_TWATCH)
    {
      // FT6336U is read through the LovyanGFX panel backing the display.
      // display.getTouch() returns coordinates already divided by UI_ZOOM.
      int tx, ty;
      if (display.getTouch(&tx, &ty)) {
        *outX = (int16_t)tx;
        *outY = (int16_t)ty;
        return true;
      }
      return false;
    }
  #else
    return false;
  #endif
  }

  // Convert physical touch coords to virtual 128×128 coordinate space
  static void touchToVirtual(int16_t px, int16_t py, int& vx, int& vy) {
  #if   defined(MECK_TWATCH)
    // display.getTouch() already divides by UI_ZOOM, so px/py span the
    // 240/UI_ZOOM logical canvas (0..119 at UI_ZOOM=2). Scale to 128 virtual.
    float sx = (240.0f / UI_ZOOM) / 128.0f;
    float sy = (240.0f / UI_ZOOM) / 128.0f;
  #endif
    vx = (int)(px / sx);
    vy = (int)(py / sy);
  }
#endif

// Board-agnostic: CPU frequency scaling and AGC reset
CPUPowerManager cpuPower;
#define AGC_RESET_INTERVAL_MS 500
static unsigned long lastAGCReset = 0;

// Believe it or not, this std C function is busted on some platforms!
static uint32_t _atoi(const char* sp) {
  uint32_t n = 0;
  while (*sp && *sp >= '0' && *sp <= '9') {
    n *= 10;
    n += (*sp++ - '0');
  }
  return n;
}

#if   defined(ESP32)
  #include <SPIFFS.h>
  #if defined(MECK_TWATCH)
    #include <LittleFS.h>   // watch: dedicated 'maps' tiles partition
  #endif
  DataStore store(SPIFFS, rtc_clock);
#endif

#ifdef ESP32
  #ifdef WIFI_SSID
    #include <helpers/esp32/SerialWifiInterface.h>
    SerialWifiInterface serial_interface;
    #ifndef TCP_PORT
      #define TCP_PORT 5000
    #endif
  #elif defined(MECK_WIFI_COMPANION)
    #include <WiFi.h>
    #include <helpers/esp32/SerialWifiInterface.h>
    SerialWifiInterface serial_interface;
    #ifndef TCP_PORT
      #define TCP_PORT 5000
    #endif
  #elif defined(BLE_PIN_CODE)
    #include <helpers/esp32/SerialBLEInterface.h>
    SerialBLEInterface serial_interface;
  #elif defined(SERIAL_RX)
    #include <helpers/ArduinoSerialInterface.h>
    ArduinoSerialInterface serial_interface;
    HardwareSerial companion_serial(1);
  #else
    #include <helpers/ArduinoSerialInterface.h>
    ArduinoSerialInterface serial_interface;
  #endif
#else
  #error "need to define a serial interface"
#endif

/* GLOBAL OBJECTS */
#ifdef DISPLAY_CLASS
  #include "UITask.h"
  #if defined(MECK_TWATCH)
    #include "WatchNotesScreen.h"  // After UITask.h -- needs NodePrefs
    #include "WatchChannelConfigScreen.h"  // After UITask.h -- needs NodePrefs, the_mesh
  #endif
  #if defined(MECK_WATCH_VOICE)
    #include <algorithm>           // std::sort for the voice send-to list
    #include "WatchVoiceScreen.h"  // After UITask.h -- needs NodePrefs
  #endif
  #if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
    #include "WatchMapScreen.h"  // After BLE -- PNGdec headers conflict with BLE if included earlier
  #endif
  UITask ui_task(&board, &serial_interface);
#endif

StdRNG fast_rng;
SimpleMeshTables tables;
MyMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables, store
   #ifdef DISPLAY_CLASS
      , &ui_task
   #endif
);

/* END GLOBAL OBJECTS */

// ---------------------------------------------------------------------------
// Voice-over-LoRa: incoming raw packet handler (dz0ny VE3 protocol)
// Registered with the_mesh.setVoiceHandler() when voice screen is created.
// Called from onRawDataRecv for magic 0x56 (voice data) and 0x72 (fetch req).
// ---------------------------------------------------------------------------
#if defined(MECK_WATCH_VOICE)
// Same handling as Meck's voiceRawCallback / voiceEnvelopeCallback (T-Deck),
// against the watch's WatchVoiceScreen, which is created at boot.
static void voiceRawCallback(uint8_t magic, const uint8_t* payload, uint8_t len) {
  WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
  if (!vs) return;

  if (magic == WV_FETCH_MAGIC && len >= 6) {
    // Fetch request: [0x72][sessionId:4B][flags:1B][requesterKey6:6B][missingCount:1B][indices...]
    uint32_t sessionId;
    memcpy(&sessionId, &payload[1], 4);
    Serial.printf("Voice: fetch request for session 0x%08lX\n", (unsigned long)sessionId);
    if (vs->hasOutSession(sessionId)) {
      if (len >= 12) {
        ContactInfo* requester = the_mesh.lookupContactByPubKey(&payload[6], 6);
        if (requester && requester->out_path_len != OUT_PATH_UNKNOWN) {
          uint8_t pktBuf[184];
          int totalPkts = vs->outPacketCount();
          for (int p = 0; p < totalPkts; p++) {
            int pktLen = vs->buildVoicePacket(pktBuf, sizeof(pktBuf), sessionId, p);
            if (pktLen > 0) {
              mesh::Packet* raw = the_mesh.createRawData(pktBuf, pktLen);
              if (raw) the_mesh.sendDirect(raw, requester->out_path, requester->out_path_len, p * 100);
            }
          }
          Serial.printf("Voice: served %d packets to %s\n", totalPkts, requester->name);
        } else {
          Serial.println("Voice: fetch requester not found or no direct path");
        }
      }
    } else {
      Serial.printf("Voice: no cached session 0x%08lX for fetch\n", (unsigned long)sessionId);
    }
  } else if (magic == WV_PKT_MAGIC && len > 6) {
    vs->onVoicePacketReceived(payload, len);
  }
}

// Called from MyMesh::onMessageRecv when a "VE3:" DM arrives.
static void voiceEnvelopeCallback(const char* senderName, const char* ve3Text) {
  WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
  if (!vs) return;
  vs->onVE3Received(senderName, ve3Text);
  // Hold contact saves while the voice packets arrive (as Meck does);
  // released when the note completes, or after 15 s in loop().
  the_mesh.setDeferSaves(true);
}

// Flood modes: a voice-channel message (header or data packet).
static void voiceChannelCallback(const uint8_t* data, uint8_t len) {
  WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
  if (!vs) return;
  if (vs->onChannelVoice(data, len)) the_mesh.setDeferSaves(true);
}

// Flood modes: a voice request from a contact (data packet or status
// request). The returned reply (a report) goes back to them as a response.
static uint8_t voiceRequestCallback(const ContactInfo& from, const uint8_t* data, uint8_t len, uint8_t* reply) {
  WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
  if (!vs) return 0;
  bool started = false;
  uint8_t n = vs->onContactVoice(from.name, data, len, reply, started);
  if (started) the_mesh.setDeferSaves(true);
  return n;
}

// Outgoing note to a contact, direct or by private flood (see the loop below).
static struct {
  bool     active;
  int      contactIdx;
  char     name[32];
  uint8_t  total;
  uint16_t confirmed;          // packets the contact reported receiving
  uint8_t  resends;            // resend rounds done
  bool     statusAsked;
  bool     gotReport;
  unsigned long waitUntil;     // report deadline
} voiceTx;

// Flood modes: a contact's report on a note we sent.
static bool voiceResponseCallback(const ContactInfo& from, uint32_t tag, const uint8_t* data, uint8_t len) {
  (void)tag;
  WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
  if (!vs || !voiceTx.active) return false;
  uint16_t bitmap = 0;
  uint8_t total = 0;
  if (!vs->parseReport(data, len, bitmap, total)) return false;
  voiceTx.confirmed |= bitmap;
  voiceTx.gotReport = true;
  Serial.printf("Voice: report from %s: bitmap 0x%04X of %d packets\n", from.name, bitmap, total);
  return true;
}

// Sending to a contact (E's choice, Nov 2026): along the direct path first if
// the contact has one, otherwise by private flood. Anything the contact
// doesn't confirm is then resent by private flood, scoped to MECK_VOICE_REGION.
#define VOICE_PACKET_GAP_MS   3000    // between packets, as Meck's direct sends
#define VOICE_REPORT_WAIT_MS  20000   // after the last packet is due out
#define VOICE_MAX_RESENDS     2       // flood resend rounds after the first send

static ContactInfo* voiceTxContact() {
  ContactInfo ci;
  if (!the_mesh.getContactByIdx(voiceTx.contactIdx, ci)) return nullptr;
  return the_mesh.lookupContactByPubKey(ci.id.pub_key, PUB_KEY_SIZE);
}

static uint16_t voiceTxAll() {
  return (voiceTx.total >= 16) ? 0xFFFF : (uint16_t)((1u << voiceTx.total) - 1);
}

// Queues the packets in 'which' as voice requests to the contact, the last
// one asking for a report. Returns how many were queued.
static int voiceTxQueue(WatchVoiceScreen* vs, const ContactInfo& to, uint16_t which, bool direct) {
  int last = -1;
  for (int p = 0; p < voiceTx.total; p++) if (which & (1 << p)) last = p;
  uint8_t buf[184];
  int queued = 0;
  for (int p = 0; p < voiceTx.total; p++) {
    if (!(which & (1 << p))) continue;
    int n = vs->buildFloodData(buf, sizeof(buf), p, p == last);
    uint32_t tag = 0;
    uint32_t delayMs = (uint32_t)queued * VOICE_PACKET_GAP_MS;
    if (n > 0 && the_mesh.voiceSendRequest(to, buf, n, delayMs, direct, tag)) queued++;
  }
  voiceTx.gotReport = false;
  voiceTx.statusAsked = false;
  voiceTx.waitUntil = millis() + (queued > 0 ? (queued - 1) : 0) * VOICE_PACKET_GAP_MS + VOICE_REPORT_WAIT_MS;
  Serial.printf("Voice: queued %d packets to %s (%s)\n", queued, to.name,
                direct ? "direct" : "flood " MECK_VOICE_REGION);
  return queued;
}

static void voiceTxFinish(const char* msg) {
  voiceTx.active = false;
  Serial.printf("Voice: %s\n", msg);
  ui_task.showAlert(msg, 2500);
  ui_task.forceRefresh();
}

// Runs every loop while a note to a contact is waiting on its report.
static void voiceTxService(WatchVoiceScreen* vs) {
  if (!voiceTx.active) return;
  ContactInfo* to = voiceTxContact();
  if (!to) { voiceTxFinish("Contact gone"); return; }
  uint16_t all = voiceTxAll();
  uint16_t missing = all & ~voiceTx.confirmed;
  if (missing == 0) { voiceTxFinish("Voice delivered"); return; }

  bool timedOut = (long)(millis() - voiceTx.waitUntil) > 0;
  if (!voiceTx.gotReport && !timedOut) return;        // still waiting

  if (!voiceTx.gotReport && !voiceTx.statusAsked) {
    // No report: ask what arrived (by flood) before resending anything.
    uint8_t buf[16];
    int n = vs->buildStatusRequest(buf, sizeof(buf));
    uint32_t tag = 0;
    if (n > 0) the_mesh.voiceSendRequest(*to, buf, n, 0, false, tag);
    voiceTx.statusAsked = true;
    voiceTx.waitUntil = millis() + VOICE_REPORT_WAIT_MS;
    Serial.printf("Voice: no report from %s, asking by flood\n", to->name);
    return;
  }

  if (voiceTx.resends < VOICE_MAX_RESENDS) {
    voiceTx.resends++;
    Serial.printf("Voice: resend round %d, missing 0x%04X\n", voiceTx.resends, missing);
    voiceTxQueue(vs, *to, missing, false);
    return;
  }

  int got = 0;
  for (int p = 0; p < voiceTx.total; p++) if (voiceTx.confirmed & (1 << p)) got++;
  char msg[40];
  if (got == 0) snprintf(msg, sizeof(msg), "No reply from %s", voiceTx.name);
  else snprintf(msg, sizeof(msg), "Delivered %d/%d", got, voiceTx.total);
  voiceTxFinish(msg);
}
#endif

// Last Heard: add/remove contact for selected entry.
// Called from both touch double-tap (mapTouchTap) and keyboard Enter handler.
#ifdef DISPLAY_CLASS
static void lastHeardToggleContact() {
  LastHeardScreen* lh = (LastHeardScreen*)ui_task.getLastHeardScreen();
  if (!lh) return;
  const AdvertPath* entry = lh->getSelectedEntry();
  if (!entry) return;

  ContactInfo* existing = the_mesh.lookupContactByPubKey(entry->pubkey_prefix, 8);
  if (existing) {
    // Double-confirm for favourites (bit 0 of flags)
    static unsigned long lastRemoveAttempt = 0;
    static uint8_t lastRemovePrefix[8] = {0};
    bool isFav = (existing->flags & 0x01) != 0;

    if (isFav) {
      if (millis() - lastRemoveAttempt < 3000 &&
          memcmp(lastRemovePrefix, entry->pubkey_prefix, 8) == 0) {
        // Second press within 3s — confirmed
      } else {
        // First press on favourite — warn and wait
        lastRemoveAttempt = millis();
        memcpy(lastRemovePrefix, entry->pubkey_prefix, 8);
        ui_task.showAlert("Favourite! Press again", 2500);
        return;
      }
    }

    the_mesh.removeContact(*existing);
    the_mesh.scheduleLazyContactSave();
    char alertBuf[40];
    snprintf(alertBuf, sizeof(alertBuf), "Removed: %s", entry->name);
    ui_task.showAlert(alertBuf, 1500);
    Serial.printf("[LastHeard] Removed: %s\n", entry->name);
  } else {
    uint8_t blob[256];
    int blobLen = the_mesh.getContactBlob(entry->pubkey_prefix, 8, blob);
    if (blobLen > 0) {
      the_mesh.forceImportContact(blob, blobLen);
      the_mesh.scheduleLazyContactSave();
      char alertBuf[40];
      snprintf(alertBuf, sizeof(alertBuf), "Added: %s", entry->name);
      ui_task.showAlert(alertBuf, 1500);
      Serial.printf("[LastHeard] Added: %s\n", entry->name);
    } else {
      // Blob store is limited to 100 entries — with many contacts, blobs
      // from non-contact nodes get evicted quickly. User needs to wait
      // for the node to re-broadcast its advert.
      ui_task.showAlert("Advert expired, try later", 2000);
      Serial.printf("[LastHeard] Blob evicted for %s (store full)\n", entry->name);
    }
  }
  ui_task.forceRefresh();
}
#endif

// Touch mapping — must be after ui_task declaration
#ifdef MECK_TOUCH_ENABLED

  // Map a single tap based on current screen context
  static char mapTouchTap(int16_t x, int16_t y) {
    // Convert physical screen coords to virtual (128×128)
    int vx, vy;
    touchToVirtual(x, y, vx, vy);

    // While a Game Boy game is running, the game reads touch itself in its
    // render() (joypad + on-screen EXIT); a tap must not synthesise a UI key
    // or the top-strip "home".
    if (ui_task.isOnGBCScreen() &&
        ((WatchGBCScreen*)ui_task.getGBCScreen())->isInGame()) return 0;

    // Dismiss boot navigation hint on any tap
    if (ui_task.isHintActive()) {
      ui_task.dismissBootHint();
      return 0;
    }

    // --- Status bar tap (top ~18 virtual units) → go home from any non-home screen ---
    // Exception: text reader reading mode uses full screen for content (no header)
    if (vy < 18 && !ui_task.isOnHomeScreen()) {
#if !defined(MECK_TWATCH)
      // T-Deck/T5S3: reading mode repurposes the top strip as next-page.
      // The watch keeps the universal rule -- the top strip goes home --
      // since paging has the left/right tap zones and the swipes.
      if (ui_task.isOnTextReader()) {
        TextReaderScreen* reader = (TextReaderScreen*)ui_task.getTextReaderScreen();
        if (reader && reader->isReading()) {
          return 'd';  // reading mode: treat as next page
        }
      }
#endif
#if defined(MECK_TWATCH)
      // Repeater admin: unwind one level rather than leaving the screen, so
      // the admin session (and password) is kept -- response/error -> command
      // menu -> category menu, via the screen's own KEY_ADMIN_EXIT routing.
      // The top-level category menu and the password prompt have no level to
      // go back to, so those fall through to the home UI below.
      if (ui_task.isOnRepeaterAdmin()) {
        RepeaterAdminScreen* admin = (RepeaterAdminScreen*)ui_task.getRepeaterAdminScreen();
        if (admin) {
          RepeaterAdminScreen::AdminState astate = admin->getState();
          if (astate != RepeaterAdminScreen::STATE_CATEGORY_MENU &&
              astate != RepeaterAdminScreen::STATE_PASSWORD_ENTRY) {
            admin->handleInput(KEY_ADMIN_EXIT);
            ui_task.forceRefresh();
            return 0;
          }
        }
      }
#endif
      ui_task.gotoHomeScreen();
      return 0;
    }

    // Games menu: tap to select game entry
    if (ui_task.isOnGamesMenu()) {
      GamesMenuScreen* gm = (GamesMenuScreen*)ui_task.getGamesMenuScreen();
      if (gm) {
        int result = gm->selectRowAtVY(vy);
        if (result == 2) return '\r';  // Tapped current selection -- launch
      }
      return 0;  // Cursor moved or miss -- just refresh
    }

#ifdef MECK_WIFI_COMPANION
    // WiFi network picker: tap only moves the highlight. Long-press (Hold)
    // confirms the selection; the physical button rescans (see the SELECT
    // handler and mapTouchLongPress).
    if (ui_task.isOnSettingsScreen()) {
      SettingsScreen* ss = (SettingsScreen*)ui_task.getSettingsScreen();
      if (ss && ss->isInWifiNetworkSelect()) {
        ss->selectWifiSSIDAtVY(vy);
        return 0;  // moved highlight or miss -- just refresh, never confirm
      }
    }
#endif

    // Snake screen: tap = Enter (start / restart)
    if (ui_task.isOnSnakeScreen()) {
#if defined(MECK_TWATCH)
      // Watch: tap starts/restarts, or steers by tapping the up/down/left/right
      // zone relative to the board centre while playing.
      SnakeScreen* sk = (SnakeScreen*)ui_task.getSnakeScreen();
      if (sk) sk->handleTap(x, y);
      return 0;
#else
      return '\r';
#endif
    }

    // Minesweeper screen: tap = Enter (reveal cell / start / restart)
    if (ui_task.isOnMinesweeperScreen()) {
      return '\r';
    }

    // Game Boy screen: file list = tap-to-select / tap-to-open; placeholder = ignore
    if (ui_task.isOnGBCScreen()) {
      WatchGBCScreen* gb = (WatchGBCScreen*)ui_task.getGBCScreen();
      if (gb && gb->isInFileList()) {
        int result = gb->selectRowAtVY(vy);
        if (result == 1) { ui_task.forceRefresh(); return 0; }  // moved selection
        if (result == 2) return KEY_ENTER;                       // same row -- open
      }
      return 0;
    }

#if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
    // Map screen: footer +/- buttons zoom; a tap in the map area recenters on
    // GPS. (A top-strip tap is already handled above -> home.)
    if (ui_task.isOnMapScreen()) {
      WatchMapScreen* wms = (WatchMapScreen*)ui_task.getMapScreen();
      if (wms) wms->handleTap(x, y);
      return 0;
    }
#endif
#if defined(MECK_TWATCH)
    // Notes screen: list rows, view scroll zones and the footer are all tap
    // targets, in the same logical coords as the alarm screen.
    if (ui_task.isOnWatchNotesScreen()) {
      WatchNotesScreen* wn = (WatchNotesScreen*)ui_task.getWatchNotesScreen();
      if (wn) wn->handleTap(x, y);
      return 0;
    }
    // Channel config screen: list rows, detail action rows and the footer are
    // all tap targets, in the same logical coords as the alarm/notes screens.
    if (ui_task.isOnWatchChannelConfigScreen()) {
      WatchChannelConfigScreen* wc = (WatchChannelConfigScreen*)ui_task.getWatchChannelConfigScreen();
      if (wc) wc->handleTap(x, y);
      return 0;
    }
#endif
#if defined(MECK_WATCH_VOICE)
    // Voice screen: list rows, the open note's play area and footer, and the
    // send-to list are all tap targets, in the same logical coords as notes.
    if (ui_task.isOnWatchVoiceScreen()) {
      WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
      if (vs) vs->handleTap(x, y);
      return 0;
    }
#endif
#ifdef TWATCH_COMPOSE_ENABLED
    // TWatch channel screen: touch is handled entirely in the screen's own
    // poll() (ticker select, hop-overlay dismiss, compose bar). Do not
    // synthesise keys here -- the hop-path overlay must open only on the
    // physical button (PWR on the S3 / boot on the Plus), whose KEY_ENTER /
    // KEY_NEXT arrive via a separate inject path.
    if (ui_task.isOnTWatchChannelScreen()) {
      return 0;
    }
    // TWatch keyboard screen: same rule -- the keyboard's own poll() handles
    // every key, and the canned-messages overlay must open only on the
    // physical button. Without this gate the fallthrough KEY_ENTER at the
    // bottom of this map fires ~150ms after every key tap and toggles the
    // overlay mid-compose.
    if (ui_task.isOnTWatchKeyboardScreen()) {
      return 0;
    }
#endif
#if defined(MECK_TWATCH)
    // Watch: tiles open on long-press and pages change on swipe, so a plain tap
    // on any home page does nothing -- skip the T5S3 tile hit-test below (wrong
    // geometry for the 2-column watch grid) and the left/right page cycling.
    // Exception: while a world clock row's offset picker is open, an upper-half
    // tap increments and a lower-half tap decrements, matching the settings
    // screen's number-row convention.
    if (ui_task.isOnHomeScreen()) {
      if (ui_task.isEditingClockSlot()) {
        return (vy < 64) ? 'w' : 's';
      }
      return 0;
    }
#endif
    // Home screen FIRST page: tile taps (virtual coordinate hit test)
    if (ui_task.isOnHomeScreen() && ui_task.isHomeShowingTiles()) {
      const int tileW = 40, tileH = 22, gapX = 1, gapY = 1;
      const int gridW = tileW * 3 + gapX * 2;
      const int gridX = (128 - gridW) / 2;  // =3
      int gridY = ui_task.getTileGridVY();

      // Check if tap is within the tile grid area
      if (vx >= gridX && vx < gridX + gridW &&
          vy >= gridY && vy < gridY + 3 * (tileH + gapY)) {
        int col = (vx - gridX) / (tileW + gapX);
        if (col > 2) col = 2;
        int row = (vy - gridY) / (tileH + gapY);
        if (row > 2) row = 2;

        if (row == 0 && col == 0) { ui_task.gotoChannelPickerScreen(); return 0; }
        if (row == 0 && col == 1) { ui_task.gotoContactsScreen(); return 0; }
        if (row == 0 && col == 2) { ui_task.gotoSettingsScreen(); return 0; }
        if (row == 1 && col == 0) { ui_task.gotoTextReader(); return 0; }
        if (row == 1 && col == 1) { ui_task.gotoNotesScreen(); return 0; }
#ifdef MECK_WEB_READER
        if (row == 1 && col == 2) { ui_task.gotoWebReader(); return 0; }
#else
        if (row == 1 && col == 2) { ui_task.gotoDiscoveryScreen(); return 0; }
#endif
        // Third row: Trace (col 0) + Games (col 1)
        if (row == 2 && col == 0) { ui_task.gotoTraceScreen(); return 0; }
        if (row == 2 && col == 1) { ui_task.gotoGamesMenu(); return 0; }
      }
      // Tap outside tiles — left half backward, right half forward
      return (vx < 64) ? (char)KEY_PREV : (char)KEY_NEXT;
    }

    // Home screen (non-tile pages): left half taps backward, right half forward
    // Exception: on Recent Adverts page, bottom area tap opens Last Heard
    if (ui_task.isOnHomeScreen()) {
      if (ui_task.isHomeOnRecentPage() && vy >= 100) {
        ui_task.gotoLastHeardScreen();
        return 0;
      }
      return (vx < 64) ? (char)KEY_PREV : (char)KEY_NEXT;
    }

    // Reader: tap in reading mode; in file list = select row
    if (ui_task.isOnTextReader()) {
      TextReaderScreen* reader = (TextReaderScreen*)ui_task.getTextReaderScreen();
      if (reader && reader->isReading()) {
#if defined(MECK_TWATCH)
        return (vx < 60) ? 'a' : 'd';  // left half = previous page, right = next
#else
        return 'd';  // Tap anywhere else = next page
#endif
      }
      // File list: tap-to-select, double-tap to open
      if (reader && reader->isInFileList()) {
        int result = reader->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;  // Moved selection
        }
        if (result == 2) return KEY_ENTER;  // Same row — open
      }
      return 0;
    }

    // Notes screen: mode-dependent touch
    if (ui_task.isOnNotesScreen()) {
      NotesScreen* notes = (NotesScreen*)ui_task.getNotesScreen();
      if (notes) {
        if (notes->isInFileList()) {
          int result = notes->selectRowAtVY(vy);
          if (result == 1) { ui_task.forceRefresh(); return 0; }  // Moved selection
          if (result == 2) return KEY_ENTER;  // Same row — open
          return 0;
        }
        if (notes->isEditing()) {
          return 0;  // T-Deck Pro: keyboard handles typing directly
        }
        // READING, RENAMING, CONFIRM_DELETE: tap = confirm/enter
        return KEY_ENTER;
      }
    }

#ifdef MECK_WEB_READER
    // Web reader: context-dependent taps
    if (ui_task.isOnWebReader()) {
      WebReaderScreen* wr = (WebReaderScreen*)ui_task.getWebReaderScreen();
      if (wr) {
        if (wr->isReading()) {
          return 'd';  // Tap reading area → next page
        }

        if (wr->isHome()) {
          return KEY_ENTER;  // Select current item (keyboard handles text on T-Deck Pro)
        }

        if (wr->isWifiSetup()) {
          return KEY_ENTER;  // SSID list: select, failed: retry
        }
      }
      return KEY_ENTER;
    }
#endif

    // Channel screen: tap footer area → hop path, tap elsewhere → no action
    if (ui_task.isOnChannelScreen()) {
      ChannelScreen* chScr = (ChannelScreen*)ui_task.getChannelScreen();
      if (chScr && chScr->isShowingPathOverlay()) {
        return 'q';  // Dismiss overlay on any tap
      }
      // Footer zone: bottom ~15 virtual units (≈63 physical pixels)
      if (vy >= 113) {
        return 'v';  // Show path overlay
      }
      return 0;  // Tap on message area — consumed, no action
    }

    // Channel picker screen: tap to select (T5S3: direct open, T-Deck Pro: highlight/activate)
    if (ui_task.isOnChannelPickerScreen()) {
      ChannelPickerScreen* pick = (ChannelPickerScreen*)ui_task.getChannelPickerScreen();
      if (pick) {
        int result = pick->selectAtVxVy(vx, vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;  // Moved cursor
        }
        if (result == 2) return KEY_ENTER;  // Activate — wantsExit checked after injectKey
      }
      return 0;
    }

    // Contacts screen: tap to select row, tap same row to activate
    // In select mode: tap same row toggles checkbox instead
    if (ui_task.isOnContactsScreen()) {
      ContactsScreen* cs = (ContactsScreen*)ui_task.getContactsScreen();
      if (cs) {
#if defined(MECK_TWATCH)
        if (cs->isActionOverlayOpen()) {
          int btn = cs->actionOverlayButtonAtVY(vy);
          if (btn == 0) {
            // Open -- route by contact type (mirrors the pre-overlay long-press open)
            cs->closeActionOverlay();
            int idx = cs->getSelectedContactIdx();
            uint8_t ctype = cs->getSelectedContactType();
            if (idx >= 0 && ctype == ADV_TYPE_CHAT) {
              // Always open the conversation view (sent + received history);
              // compose is a long-press inside the conversation, mirroring
              // the Meck-P4 flow. Passing idx lets the reply compose resolve
              // the recipient without a name lookup.
              char cname[32];
              cs->getSelectedContactName(cname, sizeof(cname));
              ui_task.clearDMUnread(idx);
              ui_task.gotoDMConversation(cname, idx);
              return 0;
            } else if (idx >= 0 && ctype == ADV_TYPE_REPEATER) {
              ui_task.gotoRepeaterAdmin(idx);
              return 0;
            } else if (idx >= 0 && ctype == ADV_TYPE_ROOM) {
              ui_task.gotoRepeaterAdmin(idx);
              return 0;
            } else if (idx >= 0 && ui_task.hasDMUnread(idx)) {
              char cname[32];
              cs->getSelectedContactName(cname, sizeof(cname));
              ui_task.clearDMUnread(idx);
              ui_task.gotoDMConversation(cname);
              return 0;
            }
            ui_task.forceRefresh();
            return 0;
          } else if (btn == 1) {
            // Favourite -- flip flags bit 0 on the selected contact and persist
            int idx = cs->getSelectedContactIdx();
            if (idx >= 0) {
              ContactInfo tmp;
              if (the_mesh.getContactByIdx(idx, tmp)) {
                ContactInfo* cp = the_mesh.lookupContactByPubKey(tmp.id.pub_key, PUB_KEY_SIZE);
                if (cp) {
                  cp->flags ^= 0x01;
                  the_mesh.saveContacts();
                  ui_task.showAlert((cp->flags & 0x01) ? "Favourited" : "Unfavourited", 1500);
                }
              }
            }
            cs->closeActionOverlay();
            cs->invalidateCache();
            ui_task.forceRefresh();
            return 0;
          } else if (btn == 2) {
            // Delete -- remove the selected contact and persist
            int idx = cs->getSelectedContactIdx();
            if (idx >= 0) {
              ContactInfo c;
              if (the_mesh.getContactByIdx(idx, c)) {
                if (the_mesh.removeContact(c)) {
                  the_mesh.saveContacts();
                  ui_task.showAlert("Contact deleted", 1500);
                }
              }
            }
            cs->closeActionOverlay();
            cs->invalidateCache();
            ui_task.forceRefresh();
            return 0;
          } else {
            // Tap outside the buttons -- dismiss
            cs->closeActionOverlay();
            ui_task.forceRefresh();
            return 0;
          }
        }
#endif
        int result = cs->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;  // Moved cursor
        }
        if (result == 2) {
          if (cs->isInSelectMode()) {
            cs->toggleSelected();
            ui_task.forceRefresh();
            return 0;
          }
          return KEY_ENTER;  // Normal mode — activate
        }
      }
      return 0;
    }

    // Path editor screen: tap to select row, tap same to activate
    if (ui_task.isOnPathEditor()) {
      PathEditorScreen* pe = (PathEditorScreen*)ui_task.getPathEditorScreen();
#if defined(MECK_TWATCH)
      // Watch: while the mode row is in edit state, a tap cycles the value
      // (upper/lower halves both step it, matching the settings rows).
      if (pe && pe->isEditingMode()) {
        return (vy < 64) ? 'w' : 's';
      }
#endif
      if (pe) {
        int result = pe->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;
        }
#if defined(MECK_TWATCH)
        // Watch: the mode row is long-press-to-edit, so a tap on it does
        // nothing (settings-screen behaviour). Every other row keeps
        // tap-to-activate.
        if (result == 2) return pe->isOnModeRow() ? 0 : KEY_ENTER;
#else
        if (result == 2) return KEY_ENTER;
#endif
      }
      return 0;
    }

#if defined(MECK_TWATCH)
    // Trace screen (watch): tap to select row, tap same to activate. Mode row
    // toggles 1/2-byte; Type Path opens the keyboard (handleInput -> wantsKeyboard).
    // Guarded to the watch: selectRowAtVY uses the watch's 128-space coords, and
    // T5S3/T-Deck keep their existing boot-button/keyboard trace handling.
    if (ui_task.isOnTraceScreen()) {
      TraceScreen* ts = (TraceScreen*)ui_task.getTraceScreen();
      // While the mode row is in edit state, a tap cycles the value
      // (upper/lower halves both step it, matching the settings rows).
      if (ts && ts->isEditingMode()) {
        return (vy < 64) ? 'w' : 's';
      }
      if (ts) {
        int result = ts->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;
        }
        // The mode row is long-press-to-edit, so a tap on it does nothing
        // (settings-screen behaviour). Every other row keeps tap-to-activate,
        // including Type Path, which opens the on-screen keyboard.
        if (result == 2) return ts->isOnModeRow() ? 0 : KEY_ENTER;
      }
      return 0;
    }
#endif

    // Discovery screen: tap to select, tap same to add
    if (ui_task.isOnDiscoveryScreen()) {
      DiscoveryScreen* ds = (DiscoveryScreen*)ui_task.getDiscoveryScreen();
      if (ds) {
        int result = ds->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;
        }
        if (result == 2) return KEY_ENTER;  // Same row — add to contacts
      }
      return 0;
    }

    // Last Heard screen: tap to select, tap same to add/remove
    if (ui_task.isOnLastHeardScreen()) {
      LastHeardScreen* lh = (LastHeardScreen*)ui_task.getLastHeardScreen();
      if (lh) {
        int result = lh->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;
        }
        if (result == 2) {
          lastHeardToggleContact();
          return 0;
        }
      }
      return 0;
    }

    // Settings screen: tap to select row, tap same row to activate
    if (ui_task.isOnSettingsScreen()) {
      SettingsScreen* ss = (SettingsScreen*)ui_task.getSettingsScreen();
#if defined(MECK_TWATCH)
      // Watch: while editing a number row (UTC / path hash / SF / CR), tap the
      // upper half to increment and the lower half to decrement. Long-press saves.
      if (ss && ss->isEditing() &&
          (ss->getCurrentRowType() == ROW_UTC_OFFSET ||
           ss->getCurrentRowType() == ROW_PATH_HASH_SIZE ||
           ss->getCurrentRowType() == ROW_SF ||
           ss->getCurrentRowType() == ROW_CR)) {
        return (vy < 64) ? 'w' : 's';
      }
      // Watch: while choosing a radio preset, tap upper = next, lower = previous.
      if (ss && ss->isEditing() && ss->getCurrentRowType() == ROW_RADIO_PRESET) {
        return (vy < 64) ? 'd' : 'a';
      }
#endif
      if (ss && !ss->isEditing()) {
        int result = ss->selectRowAtVY(vy);
        if (result == 1) {
          ui_task.forceRefresh();
          return 0;  // Moved cursor — just refresh, don't activate
        }
        if (result == 2) {
#if defined(MECK_TWATCH)
          // Watch: a tap only selects/cycles rows; activation and edit happen
          // on long-press (see mapTouchLongPress), matching the "Hold:Edit
          // Tap:Cycle" footer and preventing accidental edits.
          return 0;
#else
          return KEY_ENTER;  // Tapped same row — activate
#endif
        }
#if defined(MECK_TWATCH)
        // Watch: a miss (header, footer, or empty space below the list) must
        // not activate either. Without this, the dispatcher's debounced
        // release after a touch-keyboard OK -- which lands here ~150ms after
        // the keyboard has already saved and returned to Settings -- fell
        // through to the KEY_ENTER below and re-activated the selected row,
        // instantly reopening the keyboard it had just closed.
        return 0;
#endif
      }
      return KEY_ENTER;  // Editing mode or header/footer tap
    }


#if defined(MECK_TWATCH)
    // Repeater admin (watch): tap selects a menu row (tap again = activate);
    // param entry opens the keyboard for the value.
    if (ui_task.isOnRepeaterAdmin()) {
      RepeaterAdminScreen* admin = (RepeaterAdminScreen*)ui_task.getRepeaterAdminScreen();
      if (admin) {
        RepeaterAdminScreen::AdminState astate = admin->getState();
        if (astate == RepeaterAdminScreen::STATE_CATEGORY_MENU ||
            astate == RepeaterAdminScreen::STATE_COMMAND_MENU ||
            astate == RepeaterAdminScreen::STATE_BOOL_SELECT) {
          int result = admin->selectRowAtVY(vy);
          if (result == 1) { ui_task.forceRefresh(); return 0; }
          if (result == 2) return KEY_ENTER;   // tapped current row -- activate
          return 0;
        }
        if (astate == RepeaterAdminScreen::STATE_PARAM_ENTRY) {
          ui_task.openTWatchKeyboard(3, 0);     // tap opens keyboard for the value
          return 0;
        }
      }
    }
#endif

    // All other screens: tap = select
    return KEY_ENTER;
  }

  // Map a swipe direction to a key
  static char mapTouchSwipe(int16_t dx, int16_t dy) {
    bool horizontal = abs(dx) > abs(dy);

    // SMS screen: dedicated touch handler covers all interaction

#if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
    // Map screen: swipe pans the viewport (logical-pixel delta)
    if (ui_task.isOnMapScreen()) {
      WatchMapScreen* wms = (WatchMapScreen*)ui_task.getMapScreen();
      if (wms) wms->panByPixels(dx, dy);
      return 0;
    }
#endif

    // Snake screen: swipes control direction
    if (ui_task.isOnSnakeScreen()) {
      if (horizontal) {
        return (dx < 0) ? 'a' : 'd';
      } else {
        return (dy < 0) ? 'w' : 's';
      }
    }

    // Minesweeper screen: swipes move cursor
    if (ui_task.isOnMinesweeperScreen()) {
      if (horizontal) {
        return (dx < 0) ? 'a' : 'd';
      } else {
        return (dy < 0) ? 'w' : 's';
      }
    }

#if defined(MECK_TWATCH)
    // Home tile page: swipe down reveals the hidden fifth tile row (Reader),
    // swipe up tucks it away again. Horizontal swipes fall through to the
    // normal home page turning.
    if (ui_task.isOnHomeScreen() && ui_task.isHomeShowingTiles() && !horizontal) {
      ui_task.setTileScroll(ui_task.getTileScroll() + ((dy > 0) ? 1 : -1));
#ifdef MECK_TOUCH_DIAG
      Serial.printf("[TouchDiag] tileScroll set -> %d\n", (int)ui_task.getTileScroll());
#endif
      ui_task.forceRefresh();
      return 0;
    }
#endif

    // Games menu: vertical swipe scrolls list
    if (ui_task.isOnGamesMenu()) {
      if (!horizontal) {
        return (dy > 0) ? 's' : 'w';
      }
      return 0;
    }

    // Reader (reading mode): swipe left/right for page turn
    if (ui_task.isOnTextReader()) {
      TextReaderScreen* reader = (TextReaderScreen*)ui_task.getTextReaderScreen();
      if (reader && reader->isReading()) {
        if (horizontal) {
          return (dx < 0) ? 'd' : 'a';  // swipe left=next, right=prev
        }
        // Vertical swipe in reader: also page turn (natural scroll)
        return (dy > 0) ? 'd' : 'a';  // swipe down=next, up=prev
      }
    }

#ifdef MECK_WEB_READER
    // Web reader: page turn in reading mode, list scroll elsewhere
    if (ui_task.isOnWebReader()) {
      WebReaderScreen* wr = (WebReaderScreen*)ui_task.getWebReaderScreen();
      if (wr && wr->isReading()) {
        if (horizontal) {
          return (dx < 0) ? 'd' : 'a';  // swipe left=next page, right=prev
        }
        return (dy > 0) ? 'd' : 'a';  // swipe down=next, up=prev
      }
      // HOME / WIFI_SETUP / other: vertical swipe = scroll list
      if (!horizontal) {
        return (dy > 0) ? 's' : 'w';
      }
      return 0;  // Ignore horizontal swipes on non-reading modes
    }
#endif

    // Home screen: swipe left = next page, swipe right = previous page
    if (ui_task.isOnHomeScreen()) {
      if (horizontal) {
        return (dx < 0) ? (char)KEY_NEXT : (char)KEY_PREV;
      }
      // Shutdown page: vertical swipe toggles hibernate/power off
      if (ui_task.isHomeOnShutdownPage()) {
        return 'w';  // toggle (direction doesn't matter)
      }
      return (char)KEY_NEXT;  // vertical swipe = next page (default)
    }

    // Settings: horizontal swipe → a/d for picker/number editing
    if (ui_task.isOnSettingsScreen() && horizontal) {
      return (dx < 0) ? 'd' : 'a';  // swipe left=next option, right=prev
    }

    // Channel screen: horizontal swipe → a/d to open channel picker
    if (ui_task.isOnChannelScreen() && horizontal) {
      return (dx < 0) ? 'd' : 'a';  // swipe left/right opens channel picker
    }

    // Contacts screen: horizontal swipe → a/d to change filter
    if (ui_task.isOnContactsScreen() && horizontal) {
      return (dx < 0) ? 'd' : 'a';  // swipe left=next filter, right=prev
    }

    // All other screens: vertical swipe scrolls
    if (!horizontal) {
      return (dy > 0) ? 's' : 'w';  // swipe down=scroll down, up=scroll up
    }

    return 0;  // ignore horizontal swipes on non-applicable screens
  }

  // Map a long press to a key
  static char mapTouchLongPress(int16_t x, int16_t y) {
    // SMS screen: dedicated touch handler covers all interaction

#ifdef TWATCH_COMPOSE_ENABLED
    // TWatch channel screen: no synthesised keys (see mapTouchTap) -- a long
    // press on the header/messages must not open the hop-path overlay.
    if (ui_task.isOnTWatchChannelScreen()) return 0;
    // TWatch keyboard screen: same rule -- holding a key must not synthesise
    // the fallthrough KEY_ENTER, which would toggle the canned-messages
    // overlay mid-compose.
    if (ui_task.isOnTWatchKeyboardScreen()) return 0;
#endif
#if defined(MECK_WATCH_VOICE)
    // Voice screen: a long press does nothing. Without this the fallthrough
    // KEY_ENTER at the bottom of this map would start/stop a recording, which
    // is reserved for the PWR key.
    if (ui_task.isOnWatchVoiceScreen()) return 0;
#endif

    // Snake screen: long press exits to games menu
    if (ui_task.isOnSnakeScreen()) {
      return 'q';
    }

    // Minesweeper screen: long press toggles flag on cursor cell
    if (ui_task.isOnMinesweeperScreen()) {
      return 'f';
    }

    // Games menu: long press exits to home
    if (ui_task.isOnGamesMenu()) {
      return 'q';
    }

    // Game Boy screen: long press = back one level (placeholder -> list -> menu)
    if (ui_task.isOnGBCScreen()) {
      return 'q';
    }

#if defined(MECK_TWATCH)
    // Watch FIRST page: long-press on a coloured tile opens its screen.
    // The grid renders in the logical (display.width()) space; touchToVirtual
    // yields 128-space coords, so scale them back to render space to hit-test.
    if (ui_task.isOnHomeScreen() && ui_task.isHomeShowingTiles()) {
      int vx, vy;
      touchToVirtual(x, y, vx, vy);
      const int W = display.width();                       // logical width (120)
      int rvx = vx * W / 128;
      int rvy = vy * W / 128;
      const int cols = 2, rows = WATCH_TILE_ROWS;   // includes the hidden rows
      const int tileW = 56, tileH = 24, gapX = 4, gapY = 2;
      const int gridW = tileW * cols + gapX * (cols - 1);  // 116
      const int gridX = (W - gridW) / 2;                   // 2
      int gridY = ui_task.getTileGridVY();
      if (rvx >= gridX && rvx < gridX + gridW &&
          rvy >= gridY && rvy < gridY + rows * (tileH + gapY)) {
        int col = (rvx - gridX) / (tileW + gapX);  if (col > 1) col = 1;
        // Scrolled: the first getTileScroll() rows sit above the visible grid;
        // ignore taps there.
        if (rvy < gridY + ui_task.getTileScroll() * (tileH + gapY)) return 0;
        int row = (rvy - gridY) / (tileH + gapY);  if (row > rows - 1) row = rows - 1;
        if (row == 0 && col == 0) { ui_task.openTWatchPicker(); return 0; }
        if (row == 0 && col == 1) { ui_task.gotoContactsScreen();      return 0; }
        if (row == 1 && col == 0) { ui_task.gotoSettingsScreen();      return 0; }
        if (row == 1 && col == 1) { ui_task.gotoDiscoveryScreen();     return 0; }
        if (row == 2 && col == 0) { ui_task.gotoTraceScreen();         return 0; }
#if defined(LILYGO_TWATCH_S3) || defined(MECK_NO_MAPS)
        // No GNSS on the plain S3, so this slot is the games launcher.
        if (row == 2 && col == 1) { ui_task.gotoGamesMenu(); return 0; }
#elif HAS_GPS
        if (row == 2 && col == 1) {
          // Maps: mark the tile FS ready (detectZoomRange in enter() needs it)
          // before opening; GPS centre + markers are populated in the main loop.
          WatchMapScreen* wms = (WatchMapScreen*)ui_task.getMapScreen();
          if (wms) wms->setMapsReady(LittleFS.exists("/tiles"));
          ui_task.gotoMapScreen();
          return 0;
        }
#endif
        if (row == 3 && col == 0) { ui_task.gotoNotesScreen();         return 0; }
        if (row == 3 && col == 1) { ui_task.gotoStepsScreen();         return 0; }
        // Hidden fifth row -- only reachable while scrolled down; when the
        // grid is in its home position this region is below the tiles and
        // taps there are consumed without action.
        if (row == 4) {
          if (ui_task.getTileScroll() && col == 0) { ui_task.gotoTextReader(); }
#if defined(MECK_WATCH_VOICE)
          if (ui_task.getTileScroll() && col == 1) { ui_task.gotoVoiceScreen(); }
#elif defined(MECK_HR_MONITOR)
          if (ui_task.getTileScroll() && col == 1) { ui_task.gotoHeartScreen(); }
#endif
          return 0;
        }
#if defined(MECK_HR_MONITOR) && defined(MECK_WATCH_VOICE)
        // Hidden sixth row (Heart) -- only reachable after a second swipe down.
        if (row == 5) {
          if (ui_task.getTileScroll() >= 2 && col == 0) { ui_task.gotoHeartScreen(); }
          return 0;
        }
#endif
      }
      return 0;  // consume long-press on the tile page
    }
#endif
#if defined(MECK_HR_MONITOR)
    // Heart screen: long press stops heart rate, or starts it again once
    // stopped. Its own key, so taps and the PWR key (both KEY_ENTER) still
    // just go home.
    if (ui_task.isOnHeartScreen()) {
      return 'h';
    }
#endif
#if defined(MECK_TWATCH)
    // Steps screen: long press opens the 7-day history subscreen.
    // (On the S3 the PWR key's short press also delivers KEY_ENTER here.)
    if (ui_task.isOnStepsScreen()) {
      return (char)KEY_ENTER;
    }
#endif

#if defined(MECK_TWATCH)
    // World clock page: a long press on a row opens that row's offset picker
    // (Home edits the device UTC offset); while a picker is open, a long press
    // saves and closes it. Taps are otherwise swallowed on home pages, so the
    // row is identified here, where the touch coordinates are available.
    if (ui_task.isOnHomeScreen() && ui_task.isHomeOnClocksPage()) {
      if (ui_task.isEditingClockSlot()) return (char)KEY_ENTER;
      int cvx, cvy;
      touchToVirtual(x, y, cvx, cvy);
      ui_task.beginHomeClockEdit(cvy * display.width() / 128);
      return 0;
    }
#endif

    // Home screen: long press = activate current page action
    // (BLE toggle, send advert, hibernate, GPS toggle, etc.)
    if (ui_task.isOnHomeScreen()) {
      return (char)KEY_ENTER;
    }

    // Reader reading: long press = close book
    if (ui_task.isOnTextReader()) {
      TextReaderScreen* reader = (TextReaderScreen*)ui_task.getTextReaderScreen();
      if (reader && reader->isReading()) {
        return 'q';
      }
      return KEY_ENTER;  // file list: open
    }

#ifdef MECK_WEB_READER
    // Web reader: long press for back navigation
    if (ui_task.isOnWebReader()) {
      WebReaderScreen* wr = (WebReaderScreen*)ui_task.getWebReaderScreen();
      if (wr) {
        if (wr->isReading()) {
          return 'b';  // Back to previous page, or HOME if no history
        }
        if (wr->isHome()) {
          int sel = wr->getHomeSelected();
          int bmEnd = 3 + wr->getBookmarkCount();
          if (sel >= 3 && sel < bmEnd) {
            return '\b';  // Long press on bookmark → delete
          }
          return 'q';  // All others: exit web reader
        }
        if (wr->isWifiSetup()) {
          return 'q';  // Back from WiFi setup
        }
        if (wr->isIRCMode()) {
          return 'q';  // Back from IRC
        }
      }
      return 'q';  // Default: back out
    }
#endif

    // Channel screen: long press → compose to current channel (or DM actions on DM tab)
    if (ui_task.isOnChannelScreen()) {
      uint8_t chIdx = ui_task.getChannelScreenViewIdx();
      if (chIdx == 0xFF) {
        ChannelScreen* chScr = (ChannelScreen*)ui_task.getChannelScreen();
        if (chScr->isDMInboxMode()) {
          // Inbox mode: long press = open selected conversation (same as Enter)
          return '\r';
        }
#if defined(MECK_TWATCH)
        // Watch conversation mode: long press = compose reply on the touch
        // keyboard. ChannelScreen does not consume KEY_ENTER here and the
        // watch has no physical keyboard, so open TWKB_DM directly.
        int dmIdx = chScr->getDMContactIdx();
        if (dmIdx >= 0) {
          ui_task.openTWatchKeyboard(1, dmIdx);   // TWKB_DM
        }
        return 0;
#else
        // Conversation mode: long press = compose reply
        return KEY_ENTER;
#endif
      }
      return KEY_ENTER;  // T-Deck Pro: keyboard handles compose mode
    }

    // Contacts screen: long press
    //   T-Deck Pro: toggle select mode (DM/admin handled by keyboard Enter)
    //   T5S3: DM for chat contacts, admin for repeaters/rooms (no physical keyboard)
    //         If in select mode, long press exits it on both platforms.
    if (ui_task.isOnContactsScreen()) {
      ContactsScreen* cs = (ContactsScreen*)ui_task.getContactsScreen();
      if (cs) {
        if (cs->isInSelectMode()) {
          // Both platforms: long press exits select mode
          cs->exitSelectMode();
          ui_task.forceRefresh();
          Serial.println("Contacts: exited select mode (touch long press)");
          return 0;
        }
#if   defined(MECK_TWATCH)
        // Watch: long press raises the contact action overlay
        // ([Open] [Favourite] [Delete]). The tap handler dispatches the choice;
        // "Open" reproduces the type-aware DM/admin routing this branch used to do.
        cs->openActionOverlay();
        ui_task.forceRefresh();
        return 0;
#else
        // T-Deck Pro: long press enters select mode
        cs->enterSelectMode();
        ui_task.forceRefresh();
        Serial.println("Contacts: entered select mode (touch long press)");
        return 0;
#endif
      }
      return KEY_ENTER;
    }

    // Discovery screen: long press = rescan
    if (ui_task.isOnDiscoveryScreen()) {
      return 'f';
    }

    // Path editor: long press = Enter (select item). On the watch, aim the
    // activation at the row under the finger first, as the settings screen
    // does, so one long-press selects and edits the pressed row.
    if (ui_task.isOnPathEditor()) {
#if defined(MECK_TWATCH)
      PathEditorScreen* pe = (PathEditorScreen*)ui_task.getPathEditorScreen();
      if (pe && !pe->isEditingMode()) {
        int vx, vy; touchToVirtual(x, y, vx, vy);
        pe->selectRowAtVY(vy);
      }
#endif
      return KEY_ENTER;
    }

    // Trace screen: long press = Enter on most rows; on T5S3 the Type Path row
    // opens the virtual keyboard instead so users can enter a comma-separated
    // hash list without a physical keyboard.
    if (ui_task.isOnTraceScreen()) {
#if defined(MECK_TWATCH)
      TraceScreen* ts = (TraceScreen*)ui_task.getTraceScreen();
      if (ts && !ts->isEditingMode()) {
        int vx, vy; touchToVirtual(x, y, vx, vy);
        ts->selectRowAtVY(vy);
      }
#endif
      return KEY_ENTER;
    }

    // Repeater admin: long press → open keyboard for password or CLI
    if (ui_task.isOnRepeaterAdmin()) {
      RepeaterAdminScreen* admin = (RepeaterAdminScreen*)ui_task.getRepeaterAdminScreen();
      if (admin) {
        RepeaterAdminScreen::AdminState astate = admin->getState();
        if (astate == RepeaterAdminScreen::STATE_PASSWORD_ENTRY) {
#if   defined(MECK_TWATCH)
          ui_task.openTWatchKeyboard(2, 0);   // TWKB_ADMIN_PASSWORD
          return 0;
#else
          return KEY_ENTER;  // T-Deck Pro: keyboard handles password entry
#endif
        }
#if defined(MECK_TWATCH)
        // Watch: keyboard only for param entry; menu/other states activate the
        // highlighted item (no raw CLI keyboard).
        if (astate == RepeaterAdminScreen::STATE_PARAM_ENTRY) {
          ui_task.openTWatchKeyboard(3, 0);   // param value entry
          return 0;
        }
        return KEY_ENTER;
#endif
      }
    }

    // Notes screen: long press in editor → save and exit
    if (ui_task.isOnNotesScreen()) {
      NotesScreen* notes = (NotesScreen*)ui_task.getNotesScreen();
      if (notes && notes->isEditing()) {
        notes->triggerSaveAndExit();
        return 0;
      }
    }

    // Settings screen: context-dependent long press
    if (ui_task.isOnSettingsScreen()) {
      SettingsScreen* ss = (SettingsScreen*)ui_task.getSettingsScreen();
      if (ss) {
#if defined(MECK_TWATCH) && defined(MECK_WIFI_COMPANION)
        // WiFi picker: long-press confirms the highlighted network. Return a
        // code distinct from the physical button's KEY_ENTER/KEY_NEXT (which
        // rescan), so Hold and Button stay separable on the S3 where the button
        // is KEY_ENTER.
        if (ss->isInWifiNetworkSelect()) {
          return (char)KEY_SELECT;
        }
#endif
#if defined(MECK_TWATCH)
        // Watch: long-press while editing a number row or the preset picker
        // saves the value.
        if (ss->isEditing() &&
            (ss->getCurrentRowType() == ROW_UTC_OFFSET ||
             ss->getCurrentRowType() == ROW_PATH_HASH_SIZE ||
             ss->getCurrentRowType() == ROW_SF ||
             ss->getCurrentRowType() == ROW_CR ||
             ss->getCurrentRowType() == ROW_RADIO_PRESET)) {
          return '\r';
        }
#endif
        if (ss->isEditing()) {
          return 0;  // Consume — don't interfere with active edit mode
        }
#if defined(MECK_TWATCH)
        // Aim activation at the row under the finger, not just the current
        // cursor, so a single long-press opens/edits the pressed row.
        { int vx, vy; touchToVirtual(x, y, vx, vy); ss->selectRowForLongPress(vy); }
#endif
        if (ss->isOnDeletableChannel()) {
          return 'x';  // Long press on channel row → delete
        }
      }
      return KEY_ENTER;  // Not editing: toggle/edit selected row
    }

    // Channel picker: long press = delete message history for highlighted channel
    if (ui_task.isOnChannelPickerScreen()) {
      return 'x';
    }

    // Default: enter/select
    return KEY_ENTER;
  }
#endif

void halt() {
  while (1) ;
}

void setup() {
  Serial.begin(115200);
  delay(100);  // Give serial time to initialize
  MESH_DEBUG_PRINTLN("=== setup() - STARTING ===");

  board.begin();
  MESH_DEBUG_PRINTLN("setup() - board.begin() done");

#if defined(MECK_OTA_UPDATE) && defined(MECK_TWATCH)
  // Boot escape hatch (E, Aug 2026): a FRESH crown press within the first
  // 800 ms after board.begin() switches boot to the other OTA slot and
  // restarts -- reachable even when a bad build dies later in setup. The
  // power-on hold itself cannot trigger it: latched edges are cleared
  // first, so only a release-and-re-press counts. Reads the same AXP2101
  // IRQ registers PMUButton polls.
  {
    auto* hatch_pmu = board.getPMU();
    if (hatch_pmu) {
#if defined(LILYGO_TWATCH_S3_PLUS) && !defined(MECK_NO_MAPS)
      // S3 Plus maps builds: power_init() leaves the PWR key IRQs masked (no
      // PMUButton there), and XPowersLib reports an edge only while its IRQ
      // is enabled. Unmask press/release for this window only.
      hatch_pmu->enableIRQ(XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ |
                           XPOWERS_AXP2101_PKEY_POSITIVE_IRQ);
#endif
      hatch_pmu->getIrqStatus();
      hatch_pmu->clearIrqStatus();       // discard the power-on press
      bool hatch_held = false;
      unsigned long hatch_t0 = millis();
      while (millis() - hatch_t0 < 800) {
        delay(30);
        hatch_pmu->getIrqStatus();
        if (hatch_pmu->isPekeyNegativeIrq()) hatch_held = true;   // fresh press
        if (hatch_pmu->isPekeyPositiveIrq()) hatch_held = false;  // released
        hatch_pmu->clearIrqStatus();
      }
      if (hatch_held) {
        const esp_partition_t* hatch_next = esp_ota_get_next_update_partition(NULL);
        if (hatch_next && esp_ota_set_boot_partition(hatch_next) == ESP_OK) {
          Serial.printf("Hatch: crown held, rebooting into %s\n", hatch_next->label);
          esp_restart();
        }
      }
#if defined(LILYGO_TWATCH_S3_PLUS) && !defined(MECK_NO_MAPS)
      // Back to power_init()'s state: PWR key IRQs masked, status cleared.
      hatch_pmu->disableIRQ(XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ |
                            XPOWERS_AXP2101_PKEY_POSITIVE_IRQ);
      hatch_pmu->clearIrqStatus();
#endif
    }
  }
#endif

  // Initialize touch input (CST328) HERE, immediately after board.begin(),
  // while the I2C bus is freshly initialised and quiet -- mirroring LilyGo's
  // working example, which calls touch.begin() first thing. Running it later
  // (after display/radio/filesystem init) left the bus in a state where the
  // CST328 firmware-info read failed.

#ifdef DISPLAY_CLASS
  DisplayDriver* disp = NULL;
  MESH_DEBUG_PRINTLN("setup() - about to call display.begin()");
  
  // =========================================================================
  // T-Deck Pro V1.1: Initialize E-Ink reset pin BEFORE display.begin()
  // This is critical - the display won't work without proper reset sequence
  // =========================================================================
  // =========================================================================
  
  if (display.begin()) {
    MESH_DEBUG_PRINTLN("setup() - display.begin() returned true");
    disp = &display;
    disp->startFrame();
  #ifdef ST7789
    disp->setTextSize(2);
  #endif
    disp->drawTextCentered(disp->width() / 2, 28, "Loading...");
    disp->endFrame();
    MESH_DEBUG_PRINTLN("setup() - Loading screen drawn");
  } else {
    MESH_DEBUG_PRINTLN("setup() - display.begin() returned false!");
  }
#endif

  MESH_DEBUG_PRINTLN("setup() - about to call radio_init()");
  if (!radio_init()) { 
    MESH_DEBUG_PRINTLN("setup() - radio_init() FAILED! Halting.");
    halt(); 
  }
  MESH_DEBUG_PRINTLN("setup() - radio_init() done");

  MESH_DEBUG_PRINTLN("setup() - about to call fast_rng.begin()");
  fast_rng.begin(radio_get_rng_seed());
  MESH_DEBUG_PRINTLN("setup() - fast_rng.begin() done");

#if   defined(ESP32)
  MESH_DEBUG_PRINTLN("setup() - ESP32 filesystem init - calling SPIFFS.begin()");
  if (!SPIFFS.begin(false)) {
    // First boot or corrupted partition -- format required (can take 1-2 minutes)
    Serial.println("SPIFFS mount failed - formatting (this may take 1-2 minutes)...");
    if (disp) {
      disp->startFrame();
      disp->drawTextCentered(disp->width() / 2, 28, "Loading...");
      disp->setTextSize(1);
      disp->setColor(DisplayDriver::YELLOW);
      disp->drawTextCentered(disp->width() / 2, 52, "Formatting storage...");
      disp->drawTextCentered(disp->width() / 2, 65, "First boot - please wait - may take 1-2 mins");
      disp->endFrame();
    }
    if (!SPIFFS.begin(true)) {
      // Auto-format failed -- partition likely contains non-SPIFFS data from
      // a previous firmware. Erase the entire partition and retry.
      Serial.println("SPIFFS auto-format failed -- erasing partition and retrying...");
      const esp_partition_t* spiffsPart = esp_partition_find_first(
          ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
      if (spiffsPart) {
        Serial.printf("SPIFFS partition: offset=0x%x size=0x%x -- erasing...\n",
                       spiffsPart->address, spiffsPart->size);
        esp_partition_erase_range(spiffsPart, 0, spiffsPart->size);
      }
      bool spiffsMounted = false;
      for (int attempt = 0; attempt < 3 && !spiffsMounted; attempt++) {
        if (attempt > 0) { Serial.printf("SPIFFS retry %d/3...\n", attempt + 1); delay(500); }
        SPIFFS.format();
        spiffsMounted = SPIFFS.begin(false);
      }
      if (spiffsMounted) {
        Serial.println("SPIFFS mounted after explicit format");
      } else {
        Serial.println("ERROR: SPIFFS mount failed after all retries");
      }
    } else {
      Serial.println("SPIFFS format complete");
    }
  }
  MESH_DEBUG_PRINTLN("setup() - SPIFFS.begin() done");

#if defined(MECK_TWATCH)
  // Mount the dedicated 'maps' partition as LittleFS (map tiles live here,
  // kept separate from the SPIFFS DataStore that holds identity/contacts).
  // formatOnFail=true so a freshly flashed (raw) maps partition is formatted
  // and immediately usable for ESPConnect tile uploads.
  bool mapsFsReady = LittleFS.begin(true, "/maps", 10, "maps");
  if (mapsFsReady) {
    Serial.printf("maps: LittleFS mounted (%u KB total, %u KB used)\n",
                  (unsigned)(LittleFS.totalBytes() / 1024),
                  (unsigned)(LittleFS.usedBytes() / 1024));
  } else {
    Serial.println("maps: LittleFS mount FAILED");
  }
#endif

  // ---------------------------------------------------------------------------
  // Early SD card init -- needed BEFORE the_mesh.begin() so we can restore
  // settings from a previous firmware flash.  The display SPI bus is already
  // up (display.begin() ran earlier), so SD can share it now.
  // ---------------------------------------------------------------------------

  // Copy bundled notification sounds to SD card (audio variant only).
  // Skips files that already exist so user customisations are preserved.

  // Initialise per-channel notification sound config (audio + 4G variants).

  MESH_DEBUG_PRINTLN("setup() - about to call store.begin()");
  store.begin();
  MESH_DEBUG_PRINTLN("setup() - store.begin() done");
  
  MESH_DEBUG_PRINTLN("setup() - about to call the_mesh.begin()");
  the_mesh.begin(
    #ifdef DISPLAY_CLASS
        disp != NULL
    #else
        false
    #endif
  );
  MESH_DEBUG_PRINTLN("setup() - the_mesh.begin() done");

  // CPU frequency scaling -- drop to the idle clock for mesh listening.
  // Late in setup on purpose: the first-boot filesystem format cannot run at
  // the standalone builds' reduced clocks (TG1 watchdog mid-format, permanent
  // reboot loop), so the cap must only engage after storage is up. Separately,
  // the SX1280 builds must not cap below 80 at all: verified 23 Aug 2026, a
  // 40 MHz clock kills that build with a TG1 watchdog within moments of the
  // transition, in setup and in steady state alike (source of the stall
  // unidentified; empirically absolute). Their envs therefore carry no
  // CPU_FREQ_IDLE/BOOST override. The SX1262 builds run 40 fine.
  cpuPower.begin();


  // Boot-time config import: check for /meshcore/import.json on SD
  #ifdef HAS_SDCARD
  if (sdCardReady) {
    int importResult = meckImportConfig(the_mesh,
                                        sensors.node_lat, sensors.node_lon,
                                        sdCardReady);
    if (importResult > 0) {
      MESH_DEBUG_PRINTLN("setup() - config imported from SD");
    }
    // importResult == 0 means no file found (normal), -1 means error (logged inside)
    // If identity was changed, meckImportConfig already rebooted before returning.
  }
  #endif

  // Apply the persisted RX duty-cycle preference now that prefs are final
  // (after any SD config import). Takes effect once the duty machine is
  // compiled in (MECK_RX_DUTY_CYCLE); otherwise the flag is simply recorded.
  radio_driver.setDutyCycleEnabled(the_mesh.getNodePrefs()->rx_duty_cycle != 0);
  radio_driver.setDutyLevel(the_mesh.getNodePrefs()->rx_duty_level);

#if defined(MECK_TWATCH) && defined(MECK_WIFI_COMPANION)
  {
    // Watch: prefer an on-device saved network (LittleFS), else fall back to
    // the compile-time WIFI_SSID/WIFI_PWD default. TCP server starts regardless.
    MESH_DEBUG_PRINTLN("setup() - WiFi companion mode (watch)");
    WiFi.mode(WIFI_STA);
    bool connecting = false;
    File f = LittleFS.open("/wifi.cfg", "r");
    if (f) {
      String ssid = f.readStringUntil('\n'); ssid.trim();
      String pass = f.readStringUntil('\n'); pass.trim();
      f.close();
      if (ssid.length() > 0) {
        MESH_DEBUG_PRINTLN("setup() - WiFi: connecting to saved '%s'", ssid.c_str());
        WiFi.begin(ssid.c_str(), pass.c_str());
        connecting = true;
      }
    }
  #ifdef WIFI_SSID
    if (!connecting) {
      MESH_DEBUG_PRINTLN("setup() - WiFi: connecting to default '%s'", WIFI_SSID);
      WiFi.begin(WIFI_SSID, WIFI_PWD);
      connecting = true;
    }
  #endif
    if (connecting) {
      unsigned long timeout = millis() + 3000;  // non-critical; Settings can retry
      while (WiFi.status() != WL_CONNECTED && millis() < timeout) {
        yield();
        delay(50);
      }
      if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("WiFi companion: connected, IP: %s\n",
                      WiFi.localIP().toString().c_str());
      } else {
        Serial.println("WiFi companion: auto-connect failed (configure in Settings)");
      }
    } else {
      Serial.println("WiFi companion: no saved network (configure in Settings)");
    }
    serial_interface.begin(TCP_PORT);
    MESH_DEBUG_PRINTLN("setup() - WiFi TCP server started on port %d", TCP_PORT);
  }
#elif defined(WIFI_SSID)
  MESH_DEBUG_PRINTLN("setup() - WiFi mode (compile-time credentials)");
  WiFi.begin(WIFI_SSID, WIFI_PWD);
  serial_interface.begin(TCP_PORT);
#elif defined(MECK_WIFI_COMPANION)
  {
    // WiFi companion: load credentials from SD at runtime.
    // TCP server starts regardless — companion connects when WiFi comes up.
    MESH_DEBUG_PRINTLN("setup() - WiFi companion mode (runtime credentials)");
    WiFi.mode(WIFI_STA);
    if (sdCardReady) {
      File f = SD.open("/web/wifi.cfg", FILE_READ);
      if (f) {
        String ssid = f.readStringUntil('\n'); ssid.trim();
        String pass = f.readStringUntil('\n'); pass.trim();
        f.close();
        digitalWrite(SDCARD_CS, HIGH);
        if (ssid.length() > 0) {
          MESH_DEBUG_PRINTLN("setup() - WiFi: connecting to '%s'", ssid.c_str());
          WiFi.begin(ssid.c_str(), pass.c_str());
          unsigned long timeout = millis() + 3000;  // 3s max — non-critical, Settings can retry
          while (WiFi.status() != WL_CONNECTED && millis() < timeout) {
            yield();  // Feed WDT during wait
            delay(50);
          }
          if (WiFi.status() == WL_CONNECTED) {
            Serial.printf("WiFi companion: connected to %s, IP: %s\n",
                          ssid.c_str(), WiFi.localIP().toString().c_str());
          } else {
            Serial.println("WiFi companion: auto-connect failed (configure in Settings)");
          }
        }
      } else {
        digitalWrite(SDCARD_CS, HIGH);
        Serial.println("WiFi companion: no /web/wifi.cfg found (configure in Settings)");
      }
    }
    serial_interface.begin(TCP_PORT);
    MESH_DEBUG_PRINTLN("setup() - WiFi TCP server started on port %d", TCP_PORT);
  }
#elif defined(BLE_PIN_CODE)
  MESH_DEBUG_PRINTLN("setup() - about to call serial_interface.begin() with BLE");
  serial_interface.begin(BLE_NAME_PREFIX, the_mesh.getNodePrefs()->node_name, the_mesh.getBLEPin());
  MESH_DEBUG_PRINTLN("setup() - serial_interface.begin() done");
#elif defined(SERIAL_RX)
  companion_serial.setPins(SERIAL_RX, SERIAL_TX);
  companion_serial.begin(115200);
  serial_interface.begin(companion_serial);
#else
  serial_interface.begin(Serial);
#endif
  MESH_DEBUG_PRINTLN("setup() - about to call the_mesh.startInterface()");
  the_mesh.startInterface(serial_interface);
  MESH_DEBUG_PRINTLN("setup() - the_mesh.startInterface() done");

#else
  #error "need to define filesystem"
#endif

  MESH_DEBUG_PRINTLN("setup() - about to call sensors.begin()");
  sensors.begin();
  MESH_DEBUG_PRINTLN("setup() - sensors.begin() done");

  // IMPORTANT: sensors.begin() calls initBasicGPS() which steals the GPS pins for Serial1.
  // We must end Serial1 first, then reclaim the pins for Serial2 (which feeds gpsStream).
  // This is ESP32-specific — on nRF52, GPS Serial1 is initialised in radio_init().
  #if HAS_GPS && defined(ESP32)
    Serial1.end();   // Release GPS pins from Serial1's UART + ISR
    Serial2.end();   // Close any existing Serial2
    {
      uint32_t gps_baud = the_mesh.getNodePrefs()->gps_baudrate;
      Serial.printf("GPS: prefs gps_baudrate=%lu (0=use default)\n", (unsigned long)gps_baud);
      if (gps_baud == 0) gps_baud = GPS_BAUDRATE;
      Serial2.begin(gps_baud, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
      Serial.printf("GPS: Serial2 started at %lu baud (RX=%d TX=%d)\n",
                     (unsigned long)gps_baud, GPS_RX_PIN, GPS_TX_PIN);
    }
  #endif

#ifdef DISPLAY_CLASS
  MESH_DEBUG_PRINTLN("setup() - about to call ui_task.begin()");
  ui_task.begin(disp, &sensors, the_mesh.getNodePrefs());
  MESH_DEBUG_PRINTLN("setup() - ui_task.begin() done");

#if defined(MECK_TWATCH)
  // The reader's readiness gate: on the watch its "SD" is the maps LittleFS
  // partition, mounted above. Without this call _sdReady stays false and the
  // reader shows "SD card not found" forever.
  {
    TextReaderScreen* rdr = (TextReaderScreen*)ui_task.getTextReaderScreen();
    if (rdr) rdr->setSDReady(mapsFsReady);
  }
#endif

  // T-Echo Card: replace the generic HomeScreen with the 72x40 OLED home screen
#endif

  // ---------------------------------------------------------------------------
  // OTA boot validation — confirm new firmware is working after an OTA update.
  // If we reach this point, display + radio + SD + mesh all initialised OK.
  // Without this call (when CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE is set),
  // the bootloader will roll back to the previous partition on next reboot.
  // ---------------------------------------------------------------------------
  #ifdef MECK_OTA_UPDATE
  {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
      if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
          Serial.println("OTA: New firmware validated, rollback cancelled");
        } else {
          Serial.println("OTA: WARNING - failed to cancel rollback");
        }
      }
    }
  }
  #endif

  // Initialize T-Deck Pro keyboard

  // Touch input (CST328) is initialised earlier, right after board.begin(),
  // on a freshly-initialised quiet I2C bus (see setup() near board.begin()).

  // Initialize GT911 touch (T5S3 E-Paper Pro)
  // Wire is already initialized by T5S3Board::begin(). The 4-arg begin() re-calls
  // Wire.begin() which logs "bus already initialized" — cosmetic only, not harmful.

  // Initialize CardKB external keyboard (if connected via QWIIC)

  // RTC diagnostic + boot-time serial clock sync
  // Works on all Meck builds — T-Deck Pro has no hardware RTC and GPS may
  // not fix immediately; T5S3 has hardware RTC but it needs initial setting.
  // Now set up SD-dependent features: message history + text reader.
  // ---------------------------------------------------------------------------

  // T5S3 SD-dependent features
#if defined(MECK_TWATCH)
  // Watch: load persisted channel-message history from LittleFS (no SD).
  {
    ChannelScreen* chanScr = (ChannelScreen*)ui_task.getChannelScreen();
    if (chanScr && chanScr->loadFromLittleFS()) {
      MESH_DEBUG_PRINTLN("setup() - Message history loaded from LittleFS");
    }
  }
#endif
  // Check if node name is still the default hex prefix (first 4 bytes of pub key)
  // If so, launch onboarding wizard to set name and radio preset
  // ---------------------------------------------------------------------------

  // GPS power — honour saved pref, default to enabled on first boot.
  // GPS is critical for timesync on standalone variants without 4G.
  #if HAS_GPS
  {
    bool gps_wanted = the_mesh.getNodePrefs()->gps_enabled;
    Serial.printf("GPS: pref gps_enabled=%d\n", (int)gps_wanted);
    if (gps_wanted) {
      #ifdef PIN_GPS_EN
        digitalWrite(PIN_GPS_EN, GPS_EN_ACTIVE);
      #endif
      #if defined(MECK_TWATCH)
        board.gpsPowerOn();   // GPS power is the AXP2101 BLDO1 rail
      #endif
      sensors.setSettingValue("gps", "1");
    } else {
      #ifdef PIN_GPS_EN
        digitalWrite(PIN_GPS_EN, !GPS_EN_ACTIVE);
      #endif
      #if defined(MECK_TWATCH)
        board.gpsPowerOff();  // GPS power is the AXP2101 BLDO1 rail
      #endif
      sensors.setSettingValue("gps", "0");
    }
    Serial.printf("GPS: power %s\n", gps_wanted ? "ON" : "OFF");
  }
  #endif

  // BLE starts disabled for standalone-first operation
  // User can toggle it from the Bluetooth home page (Enter or long-press)

  // Alarm clock: create at boot so config is loaded, background alarm check
  // works from first loop(), and the bell indicator is visible immediately.
  // Audio object is NOT created here — lazy-init when alarm fires or user opens player.

  // Register voice-over-LoRa callbacks early so incoming VE3 envelopes and
  // raw voice packets are handled even before user opens the voice screen.
  // The callbacks null-check the voice screen pointer, so they're safe at boot.
#if defined(MECK_WATCH_VOICE)
  the_mesh.setVoiceHandler(voiceRawCallback);
  the_mesh.setVoiceEnvelopeHandler(voiceEnvelopeCallback);
  the_mesh.setVoiceChannelHandler(voiceChannelCallback);
  the_mesh.setVoiceRequestHandler(voiceRequestCallback);
  the_mesh.setVoiceResponseHandler(voiceResponseCallback);
#endif

#ifdef ESP32
  Serial.printf("setup() complete - free heap: %d, largest block: %d\n",
                 ESP.getFreeHeap(), ESP.getMaxAllocHeap());
#endif
  {
    void* p25 = malloc(25000); void* p10 = malloc(10000); void* p4 = malloc(4000);
    Serial.printf("setup() heap probe: 25K=%s 10K=%s 4K=%s\n",
                  p25?"yes":"no", p10?"yes":"no", p4?"yes":"no");
    if (p4) free(p4); if (p10) free(p10); if (p25) free(p25);
  }
  MESH_DEBUG_PRINTLN("=== setup() - COMPLETE ===");
}

// ---------------------------------------------------------------------------
// OTA radio control — pause LoRa during firmware updates to prevent SPI
// bus contention (SD and LoRa share the same SPI bus on both platforms).
// Also pauses the mesh loop to prevent radio state confusion while standby.
// ---------------------------------------------------------------------------
#ifdef MECK_OTA_UPDATE
extern RADIO_CLASS radio;  // Defined in target.cpp

static bool otaRadioPaused = false;

void otaPauseRadio() {
  otaRadioPaused = true;
  radio.standby();
  Serial.println("OTA: Radio standby, mesh loop paused");
}

void otaResumeRadio() {
  radio.startReceive();
  otaRadioPaused = false;
  Serial.println("OTA: Radio receive resumed, mesh loop active");
}

// True while the OTA AP session is running (pause at AP start, resume at
// stop). Keys the CPU clamp: WiFi needs >= 80 MHz on the watch.
bool otaIsActive() { return otaRadioPaused; }
#endif

void loop() {
#if defined(MECK_TWATCH)
  // Watch: flush pending channel-message history to LittleFS on a 30s debounce
  // (saveToSD marks it dirty on each message; at most one ~57 KB write / 30s).
  {
    ChannelScreen* chanScr = (ChannelScreen*)ui_task.getChannelScreen();
    if (chanScr) chanScr->flushMessagesIfDue(30000UL);
  }
  wfmLoop();   // File Manager web server (no-op when inactive)
  if (wfmTakeIdleStopped()) ui_task.showAlert("File Manager off (idle)", 1500);
  // Config export/import requests from Settings. On the watch these read and
  // write /meshcore/ on the internal LittleFS; the File Manager moves the
  // files on and off the device.
  {
    SettingsScreen* xss = (SettingsScreen*)ui_task.getSettingsScreen();
    if (xss && xss->isExportRequested()) {
      xss->clearExportRequest();
      int r = meckExportConfig(the_mesh, xss->getExportFlags(),
                               sensors.node_lat, sensors.node_lon,
                               rtc_clock, true);
      ui_task.showAlert(r >= 0 ? "Config exported" : "Export failed", 1200);
    }
    if (xss && xss->isImportRequested()) {
      xss->clearImportRequest();
      int r = meckImportConfig(the_mesh, sensors.node_lat, sensors.node_lon, true);
      if (r > 0) ui_task.showAlert("Config imported", 1200);
      else if (r == 0) ui_task.showAlert("No import.json found", 1500);
      else ui_task.showAlert("Import failed", 1200);
    }
  }
#endif
#if defined(MECK_OTA_UPDATE) && defined(MECK_TWATCH)
  // Dual-firmware slot switch (E, Aug 2026): flush everything pending to the
  // shared data partitions so the other firmware wakes with current state --
  // identity, prefs (name/frequency/timezone), channels + region scopes,
  // contacts, steps, channel-message history -- then flip the boot slot.
  {
    SettingsScreen* bss = (SettingsScreen*)ui_task.getSettingsScreen();
    if (bss && bss->isBootOtherSlotRequested()) {
      bss->clearBootOtherSlotRequest();
      // Staged toasts (E, Aug 2026): the saves below block the loop for tens
      // of seconds on a large contact store, so each stage draws its own
      // frame synchronously -- the first appears within ~100 ms of the tap.
      ui_task.showBlockingToast("Saving Contacts...");
      the_mesh.saveMainIdentity();
      the_mesh.savePrefs();
      the_mesh.saveContacts();
      {
        char cbuf[40];
        int nc = the_mesh.getNumContacts();
        snprintf(cbuf, sizeof(cbuf), "%d/%d contacts saved!", nc, nc);
        ui_task.showBlockingToast(cbuf);
      }
      delay(500);
      ui_task.showBlockingToast("Saving Channels...");
      the_mesh.saveChannels();
      ui_task.saveSteps();
      {
        ChannelScreen* bssChan = (ChannelScreen*)ui_task.getChannelScreen();
        if (bssChan) bssChan->flushMessagesIfDue(0);
      }
      ui_task.showBlockingToast("Channels saved!");
      delay(500);
      const esp_partition_t* bssNext = esp_ota_get_next_update_partition(NULL);
      if (bssNext && esp_ota_set_boot_partition(bssNext) == ESP_OK) {
        Serial.printf("Slot switch: state flushed, rebooting into %s\n", bssNext->label);
        ui_task.showBlockingToast("Rebooting -", "Please Wait...");
        delay(400);
        ESP.restart();
      } else {
        Serial.println("Slot switch: esp_ota_set_boot_partition failed");
        ui_task.showAlert("Slot switch failed", 1500);
      }
    }
  }
#endif
  // T-Echo Card: lazy Codec2 init from shallow stack context.
  // codec2_create needs ~3KB stack for FFT/trig init. The loop task
  // has only 4KB total. Calling from render() (deep call chain) overflows.
  // Calling from here (top of loop) works because stack depth is minimal.

  #ifdef MECK_OTA_UPDATE
  if (!otaRadioPaused) {
  #endif


  the_mesh.loop();

  #ifdef MECK_OTA_UPDATE
  } else {
    // OTA/File Manager active — poll the web server from the main loop for fast response.
    // The render cycle on T5S3 (960×540 FastEPD) can block for 500ms+ during
    // e-ink refresh, causing the browser to timeout before handleClient() runs.
    // Polling here gives us ~1-5ms response time instead.
    if (ui_task.isOnSettingsScreen()) {
      SettingsScreen* ss = (SettingsScreen*)ui_task.getSettingsScreen();
      if (ss) {
        ss->pollOTAServer();
        // Detect upload completion and trigger verify → flash → reboot.
        // Must happen here (not in render) because T5S3 e-ink refresh blocks
        // for 500ms+ and the render-based check never fires reliably.
        ss->checkOTAComplete(display);
      }
    }
  }
  #endif


  sensors.loop();

  // Satellite-count diagnostic (MAX): every 10s while GPS is on, print the
  // reported satellite count, fix state and NMEA rate so the multi-constellation
  // change can be watched climbing. Remove once confirmed if you don't want it.

  // GPS diagnostic — disabled to reduce serial noise (uncomment for debugging)
  // #if HAS_GPS
  // {
  //   static unsigned long lastGpsDiag = 0;
  //   if (millis() - lastGpsDiag >= 30000) {
  //     lastGpsDiag = millis();
  //     uint32_t sentences = gpsStream.getSentenceCount();
  //     uint16_t perSec = gpsStream.getSentencesPerSec();
  //     Serial.printf("GPS diag: %lu sentences total, %u/sec, Serial2.available=%d, lat=%.6f lon=%.6f\n",
  //                   (unsigned long)sentences, perSec, Serial2.available(),
  //                   sensors.node_lat, sensors.node_lon);
  //   }
  // }
  // #endif

  // Map screen: periodically update own GPS position and contact markers
  #ifdef DISPLAY_CLASS
  #endif

#if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
  // Watch map screen: on open, centre on GPS and populate contact markers; then
  // refresh own position + markers periodically while it stays open.
  {
    static bool mapWasOpen = false;
    static unsigned long lastMapUpdate = 0;
    if (ui_task.isOnMapScreen()) {
      WatchMapScreen* wms = (WatchMapScreen*)ui_task.getMapScreen();
      if (wms) {
        bool justOpened = !mapWasOpen;
        mapWasOpen = true;
        if (justOpened || (millis() - lastMapUpdate > 30000)) {
          lastMapUpdate = millis();
          if (justOpened) {
            wms->setGPSPosition(sensors.node_lat, sensors.node_lon);
          } else {
            wms->updateGPSPosition(sensors.node_lat, sensors.node_lon);
          }
          wms->clearMarkers();
          ContactsIterator it = the_mesh.startContactsIterator();
          ContactInfo ci;
          while (it.hasNext(&the_mesh, ci)) {
            if (ci.gps_lat != 0 || ci.gps_lon != 0) {
              double lat = ((double)ci.gps_lat) / 1000000.0;
              double lon = ((double)ci.gps_lon) / 1000000.0;
              wms->addMarker(lat, lon, ci.name, ci.type);
            }
          }
        }
      }
    } else {
      mapWasOpen = false;
    }
  }
#endif

  // CPU frequency auto-timeout back to idle
  if (MECK_CPU_CLAMP_OK) cpuPower.loop();

  // Low-power mode — drop CPU to 40 MHz and throttle loop when lock screen
  // is active.  The mesh radio has its own FIFO so packets are buffered;
  // 50 ms yield means the loop still runs 20×/sec which is more than enough
  // to drain the radio FIFO before overflow.
#if defined(MECK_TWATCH)
  {
    static bool wasLocked = false;
    bool nowLocked = ui_task.isLocked();
    if (nowLocked && !wasLocked) {
      if (MECK_CPU_CLAMP_OK) cpuPower.setLowPower();
      Serial.printf("[Power] Low-power mode: CPU %d MHz, loop throttled\n",
                    cpuPower.getFrequencyMHz());
    } else if (!nowLocked && wasLocked) {
      if (MECK_CPU_CLAMP_OK) cpuPower.clearLowPower();
      Serial.printf("[Power] Normal mode: CPU %d MHz\n",
                    cpuPower.getFrequencyMHz());
    }
    wasLocked = nowLocked;
  }
#endif

  // Audiobook: service audio decode regardless of which screen is active

  // Alarm clock: background alarm check + audio tick

  // Notification tone: play custom MP3 for per-channel notification sounds.
  // Polls the notifSounds pending request, lazy-inits Audio*, plays the file,
  // and disables DAC when playback finishes.

  // Voice message: service mic DMA capture + playback audio decode
#if defined(MECK_WATCH_VOICE)
  {
    WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
    if (vs) {
      // Recording / encoding / playback only run while the screen is open
      // (they are serviced from its poll()); leaving it stops them and frees
      // the audio buffers. While busy, keep the display on so the loop is not
      // throttled and the note is not cut short.
      if (!ui_task.isOnWatchVoiceScreen()) {
        vs->leave();
      } else if (vs->isBusy()) {
        ui_task.keepAlive();
      }

      // Send-to list: the voice channel first, then chat contacts, those
      // with a direct path first, then alphabetical within each group.
      if (ui_task.isOnWatchVoiceScreen() && vs->needsPickContacts()) {
        static WatchVoiceScreen::PickContact pickBuf[40];
        int pickCount = 0;
        pickBuf[0].meshIdx = WatchVoiceScreen::PICK_CHANNEL;
        strncpy(pickBuf[0].name, MECK_VOICE_CHANNEL, 31);
        pickBuf[0].name[31] = '\0';
        pickBuf[0].hasDirect = false;
        pickCount = 1;
        ContactInfo ci;
        for (int pass = 0; pass < 2 && pickCount < 40; pass++) {
          bool wantDirect = (pass == 0);
          for (int idx = 0; idx < the_mesh.getNumContacts() && pickCount < 40; idx++) {
            if (!the_mesh.getContactByIdx(idx, ci)) continue;
            if (ci.type != ADV_TYPE_CHAT || ci.name[0] == '\0') continue;
            bool hasDirect = (ci.out_path_len != OUT_PATH_UNKNOWN);
            if (hasDirect != wantDirect) continue;
            pickBuf[pickCount].meshIdx = idx;
            strncpy(pickBuf[pickCount].name, ci.name, 31);
            pickBuf[pickCount].name[31] = '\0';
            pickBuf[pickCount].hasDirect = hasDirect;
            pickCount++;
          }
        }
        std::sort(pickBuf + 1, pickBuf + pickCount,
          [](const WatchVoiceScreen::PickContact& a, const WatchVoiceScreen::PickContact& b) {
            if (a.hasDirect != b.hasDirect) return a.hasDirect > b.hasDirect;
            return strcasecmp(a.name, b.name) < 0;
          });
        vs->loadPickContacts(pickBuf, pickCount);
        ui_task.forceRefresh();
      }

      // Confirmed send: to the voice channel, or to a contact.
      int sendIdx = vs->consumePendingSend();
      if (sendIdx == WatchVoiceScreen::PICK_CHANNEL) {
        // Voice channel: a header (sender name, packet count), then the data
        // packets, as channel data flood-scoped to MECK_VOICE_REGION. Same
        // 3 s pacing as the direct sends. No confirmation comes back.
        int vidx = the_mesh.findVoiceChannel();
        uint32_t sessionId = (uint32_t)(millis() & 0xFFFFFFFF);
        int totalPkts = 0, sentPkts = 0;
        if (vidx < 0) {
          Serial.println("Voice: no " MECK_VOICE_CHANNEL " channel");
          vs->onSendFailed();
          ui_task.showAlert("Add " MECK_VOICE_CHANNEL " first", 2500);
        } else if (vs->prepareOut(sessionId)) {
          uint8_t buf[184];
          int n = vs->buildFloodHeader(buf, sizeof(buf), the_mesh.getNodePrefs()->node_name);
          bool hdrOk = n > 0 && the_mesh.voiceSendChannel(vidx, buf, n, 0);
          totalPkts = vs->outPacketCount();
          for (int p = 0; p < totalPkts; p++) {
            n = vs->buildFloodData(buf, sizeof(buf), p, false);
            uint32_t delayMs = 3000 + (uint32_t)p * 3000;
            if (n > 0 && the_mesh.voiceSendChannel(vidx, buf, n, delayMs)) sentPkts++;
          }
          Serial.printf("Voice: channel header %s, queued %d/%d packets on %s (%s)\n",
                        hdrOk ? "OK" : "FAIL", sentPkts, totalPkts, MECK_VOICE_CHANNEL, MECK_VOICE_REGION);
          if (hdrOk && sentPkts == totalPkts && totalPkts > 0) {
            vs->onSent(MECK_VOICE_CHANNEL);
            ui_task.showAlert("Voice sent to channel", 2000);
          } else {
            vs->onSendFailed();
            ui_task.showAlert("Send failed!", 1500);
          }
        } else {
          vs->onSendFailed();
          ui_task.showAlert("Send failed!", 1500);
        }
        ui_task.forceRefresh();
      } else if (sendIdx >= 0) {
        // Contact: voice requests along the direct path if there is one,
        // otherwise by private flood; voiceTxService() then waits for the
        // contact's report and resends anything missing by flood.
        uint32_t sessionId = (uint32_t)(millis() & 0xFFFFFFFF);
        ContactInfo ci;
        ContactInfo* to = nullptr;
        if (the_mesh.getContactByIdx(sendIdx, ci)) {
          to = the_mesh.lookupContactByPubKey(ci.id.pub_key, PUB_KEY_SIZE);
        }
        int queued = 0;
        if (to && vs->prepareOut(sessionId)) {
          memset(&voiceTx, 0, sizeof(voiceTx));
          voiceTx.active = true;
          voiceTx.contactIdx = sendIdx;
          strncpy(voiceTx.name, to->name, 31);
          voiceTx.total = vs->outPacketCount();
          bool direct = (to->out_path_len != OUT_PATH_UNKNOWN);
          queued = voiceTxQueue(vs, *to, voiceTxAll(), direct);
        }
        if (to && queued > 0 && queued == voiceTx.total) {
          vs->onSent(vs->pendingSendName());
          ui_task.showAlert("Voice sending...", 2000);
        } else {
          voiceTx.active = false;
          vs->onSendFailed();
          ui_task.showAlert("Send failed!", 1500);
        }
        ui_task.forceRefresh();
      }

      // Note to a contact: wait for its report, resend what's missing.
      voiceTxService(vs);

      // Incoming note complete: save it as a new list entry and show a toast.
      // It is not played until opened.
      if (vs->isIncomingReady()) {
        the_mesh.setDeferSaves(false);
        char msg[48];
        if (vs->saveIncoming()) {
          snprintf(msg, sizeof(msg), "Voice note from %s", vs->incomingSender());
        } else {
          snprintf(msg, sizeof(msg), "Voice note save failed");
        }
        ui_task.showAlert(msg, 2500);
        ui_task.forceRefresh();
      }

      // Safety timeout: if saves have been held for more than 15 s (packets
      // never arrived or the note was abandoned), resume them.
      static unsigned long deferStarted = 0;
      if (the_mesh.isDeferSaves()) {
        if (deferStarted == 0) deferStarted = millis();
        if (millis() - deferStarted > 15000) {
          the_mesh.setDeferSaves(false);
          deferStarted = 0;
          Serial.println("Voice: save defer timeout, resuming saves");
        }
      } else {
        deferStarted = 0;
      }
    }
  }
#endif

  // SMS: poll for incoming messages from modem
#ifdef DISPLAY_CLASS
  // Skip UITask rendering when in compose mode to prevent flickering
  ui_task.loop();
#endif
  rtc_clock.tick();
  // Periodic AGC reset - re-assert boosted RX gain to prevent sensitivity drift
  #ifdef MECK_OTA_UPDATE
  if (!otaRadioPaused)
  #endif
  if ((millis() - lastAGCReset) >= AGC_RESET_INTERVAL_MS) {
    // The saved RX gain choice (app CLI "set radio.rxgain"): boosted when on,
    // otherwise radio_reset_agc(), the watch's power-saving default.
    if (the_mesh.getNodePrefs()->rx_boosted_gain) {
      radio_driver.setRxBoostedGainMode(true);
    } else {
      radio_reset_agc();
    }
    lastAGCReset = millis();
  }
  // Handle T-Deck Pro keyboard input

  // ---------------------------------------------------------------------------
  // Touch Input — tap/swipe/long-press state machine (T5S3 + T-Deck Pro)
  // Gestures:
  //   Tap = finger down + up with minimal movement → select/open
  //   Swipe = finger drag > threshold → scroll/page turn
  //   Long press = finger held > 750ms without moving → edit/enter
  // After processing an event, cooldown waits for finger lift before next event.
  // Touch is disabled while lock screen is active.
  // When virtual keyboard is active (T5S3), taps route to keyboard.
  // ---------------------------------------------------------------------------
  #ifdef MECK_TOUCH_ENABLED
  {
    // Guard: skip touch when locked or VKB active
    bool touchBlocked = ui_task.isLocked();

    if (!touchBlocked)
    {
      int16_t tx, ty;
      bool gotPoint = readTouch(&tx, &ty);
      unsigned long now = millis();

      if (gotPoint) {
        lastTouchSeenMs = now;
        emptyPolls = 0;
      } else if (emptyPolls < 255) {
        emptyPolls++;
      }


      bool fingerPresent = (now - lastTouchSeenMs) < TOUCH_LIFT_DEBOUNCE_MS;

      if (touchCooldown) {
        bool lifted = gestureLatch
                        ? (emptyPolls >= TOUCH_GESTURE_LIFT_POLLS && !fingerPresent)
                        : !fingerPresent;
        if (lifted && (now - lastTouchEventMs) >= TOUCH_MIN_INTERVAL_MS) {
          touchCooldown = false;
          touchDown = false;
          gestureLatch = false;
#ifdef MECK_TOUCH_DIAG
          Serial.printf("[TouchDiag] cooldown-lift t=%lu emptyPolls=%u\n", now, (unsigned)emptyPolls);
#endif
        }
      }
      else if (gotPoint && !touchDown) {
#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
        // Display off: this touch is a wake gesture only. Show the clock face
        // and swallow the rest of the gesture (cooldown clears once the
        // finger lifts).
        if (!ui_task.isDisplayOn()) {
          ui_task.gotoClockScreen();
          lastTouchEventMs = now;
          touchCooldown = true;
          gestureLatch = true;   // finger is still down; see the latch note
          emptyPolls = 0;
        } else
#endif
        {
          touchDown = true;
          touchDownTime = now;
          touchDownX = tx;
          touchDownY = ty;
          touchLastX = tx;
          touchLastY = ty;
          longPressHandled = false;
          swipeHandled = false;
#ifdef MECK_TOUCH_DIAG
          diagPressStartMs = now;
          diagLastPointMs = now;
          diagMaxGapMs = 0;
          diagMaxEmpty = 0;
          Serial.printf("[TouchDiag] press (%d,%d) t=%lu\n", (int)tx, (int)ty, now);
#endif
        }
      }
      else if (touchDown && fingerPresent) {
        if (gotPoint) {
          touchLastX = tx;
          touchLastY = ty;
#ifdef MECK_TOUCH_DIAG
          unsigned long diagGap = now - diagLastPointMs;
          if (diagGap > diagMaxGapMs) diagMaxGapMs = diagGap;
          diagLastPointMs = now;
#endif
        }
#ifdef MECK_TOUCH_DIAG
        if (emptyPolls > diagMaxEmpty) diagMaxEmpty = emptyPolls;
#endif

        int16_t dx = touchLastX - touchDownX;
        int16_t dy = touchLastY - touchDownY;
        int16_t dist = abs(dx) > abs(dy) ? abs(dx) : abs(dy);

        if (!swipeHandled && !longPressHandled && dist >= TOUCH_SWIPE_THRESHOLD) {
          swipeHandled = true;
          char c = mapTouchSwipe(dx, dy);
#ifdef MECK_TOUCH_DIAG
          Serial.printf("[TouchDiag] swipe dx=%d dy=%d horiz=%d -> c=0x%02x home=%d tiles=%d scroll=%d\n",
                        (int)dx, (int)dy, (int)(abs(dx) > abs(dy)), (unsigned)(uint8_t)c,
                        (int)ui_task.isOnHomeScreen(), (int)ui_task.isHomeShowingTiles(),
                        (int)ui_task.getTileScroll());
#endif
          if (c) {
            // Channel screen: horizontal swipe opens picker instead of cycling
            if (ui_task.isOnChannelScreen() && (c == 'a' || c == 'd')) {
              ui_task.gotoChannelPickerScreen();
#if defined(MECK_TWATCH)
            } else if (ui_task.isOnChannelScreen() && (c == 'w' || c == 's')) {
              // Watch: a vertical swipe pages the message view (one page/swipe).
              ChannelScreen* cs = (ChannelScreen*)ui_task.getChannelScreen();
              if (cs) { cs->pageScroll(c == 'w'); ui_task.forceRefresh(); }
            } else if (ui_task.isOnWatchNotesScreen() && (c == 'w' || c == 's')) {
              // Watch: a vertical swipe pages the notes list (one page/swipe).
              WatchNotesScreen* wn = (WatchNotesScreen*)ui_task.getWatchNotesScreen();
              if (wn) { wn->pageScroll(c == 'w'); ui_task.forceRefresh(); }
#if defined(MECK_WATCH_VOICE)
            } else if (ui_task.isOnWatchVoiceScreen() && (c == 'w' || c == 's')) {
              // Watch: a vertical swipe pages the voice list / send-to list.
              WatchVoiceScreen* vs = (WatchVoiceScreen*)ui_task.getWatchVoiceScreen();
              if (vs) { vs->pageScroll(c == 'w'); ui_task.forceRefresh(); }
#endif
            } else if (ui_task.isOnSettingsScreen() && (c == 'w' || c == 's')) {
              // Watch: a vertical swipe pages the settings list (one page/swipe);
              // while editing a value, keep w/s for adjust.
              SettingsScreen* ss = (SettingsScreen*)ui_task.getSettingsScreen();
              if (ss && !ss->isEditing()) { ss->pageScroll(c == 'w'); ui_task.forceRefresh(); }
              else ui_task.injectKey(c);
#endif
            } else {
              ui_task.injectKey(c);
            }
            if (MECK_CPU_CLAMP_OK) cpuPower.setBoost();
          }
          lastTouchEventMs = now;
          touchCooldown = true;
          gestureLatch = true;   // finger may still be down; see the latch note
          emptyPolls = 0;
        }
        else if (!longPressHandled && !swipeHandled && dist < TOUCH_SWIPE_THRESHOLD &&
                 (now - touchDownTime) >= TOUCH_LONG_PRESS_MS) {
          longPressHandled = true;
#ifdef MECK_TOUCH_DIAG
          Serial.printf("[TouchDiag] longpress at (%d,%d) heldMs=%lu maxGap=%lums maxEmpty=%u\n",
                        (int)touchDownX, (int)touchDownY, now - diagPressStartMs,
                        diagMaxGapMs, (unsigned)diagMaxEmpty);
#endif
          char c = mapTouchLongPress(touchDownX, touchDownY);
          if (c) {
            ui_task.injectKey(c);
            // Path editor: check if Save & Exit was triggered
            if (ui_task.isOnPathEditor()) {
              PathEditorScreen* pe = (PathEditorScreen*)ui_task.getPathEditorScreen();
              if (pe && pe->wantsExit()) {
                ui_task.gotoContactsScreen();
              }
            }
            // Trace screen: check if Exit was triggered
            if (ui_task.isOnTraceScreen()) {
              TraceScreen* ts = (TraceScreen*)ui_task.getTraceScreen();
              if (ts && ts->wantsExit()) {
                ui_task.gotoHomeScreen();
              }
            }
            // Snake screen: check if Exit was triggered
            if (ui_task.isOnSnakeScreen()) {
              SnakeScreen* ss = (SnakeScreen*)ui_task.getSnakeScreen();
              if (ss && ss->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Minesweeper screen: check if Exit was triggered
            if (ui_task.isOnMinesweeperScreen()) {
              MinesweeperScreen* ms = (MinesweeperScreen*)ui_task.getMinesweeperScreen();
              if (ms && ms->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Game Boy screen: check if Exit was triggered
            if (ui_task.isOnGBCScreen()) {
              WatchGBCScreen* gb = (WatchGBCScreen*)ui_task.getGBCScreen();
              if (gb && gb->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Games menu: check if game launch was triggered
            if (ui_task.isOnGamesMenu()) {
              GamesMenuScreen* gm = (GamesMenuScreen*)ui_task.getGamesMenuScreen();
              if (gm && gm->wantsLaunch()) {
                GameID sel = gm->selectedGame();
                gm->clearFlags();
                switch (sel) {
                  case GAME_SNAKE: ui_task.gotoSnakeScreen(); break;
                  case GAME_MINESWEEPER: ui_task.gotoMinesweeperScreen(); break;
                  case GAME_GBC: ui_task.gotoGBCScreen(); break;
                  default: break;
                }
              }
            }
            // Channel picker: check if long-press Enter was handled (wantsExit)
            if (ui_task.isOnChannelPickerScreen()) {
              ChannelPickerScreen* pick = (ChannelPickerScreen*)ui_task.getChannelPickerScreen();
              if (pick && pick->wantsExit()) {
                ui_task.gotoChannelScreen(false);
              }
            }
            if (MECK_CPU_CLAMP_OK) cpuPower.setBoost();
          }
          lastTouchEventMs = now;
          touchCooldown = true;
          gestureLatch = true;   // finger may still be down; see the latch note
          emptyPolls = 0;
        }
      }
      else if (touchDown && !fingerPresent) {
        touchDown = false;
#ifdef MECK_TOUCH_DIAG
        Serial.printf("[TouchDiag] lift t=%lu heldMs=%lu maxGap=%lums maxEmpty=%u last=(%d,%d)\n",
                      now, now - diagPressStartMs, diagMaxGapMs, (unsigned)diagMaxEmpty,
                      (int)touchLastX, (int)touchLastY);
#endif
        if (!longPressHandled && !swipeHandled) {
          char c = mapTouchTap(touchDownX, touchDownY);
          ui_task.keepAlive();   // a tap keeps the display awake even if it produces no key
          if (c) {
            ui_task.injectKey(c);
            // Path editor: check if Save & Exit was triggered
            if (ui_task.isOnPathEditor()) {
              PathEditorScreen* pe = (PathEditorScreen*)ui_task.getPathEditorScreen();
              if (pe && pe->wantsExit()) {
                ui_task.gotoContactsScreen();
              }
            }
            // Trace screen: check if Exit was triggered
            if (ui_task.isOnTraceScreen()) {
              TraceScreen* ts = (TraceScreen*)ui_task.getTraceScreen();
              if (ts && ts->wantsExit()) {
                ui_task.gotoHomeScreen();
              }
            }
            // Snake screen: check if Exit was triggered
            if (ui_task.isOnSnakeScreen()) {
              SnakeScreen* ss = (SnakeScreen*)ui_task.getSnakeScreen();
              if (ss && ss->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Minesweeper screen: check if Exit was triggered
            if (ui_task.isOnMinesweeperScreen()) {
              MinesweeperScreen* ms = (MinesweeperScreen*)ui_task.getMinesweeperScreen();
              if (ms && ms->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Game Boy screen: check if Exit was triggered
            if (ui_task.isOnGBCScreen()) {
              WatchGBCScreen* gb = (WatchGBCScreen*)ui_task.getGBCScreen();
              if (gb && gb->wantsExit()) {
                ui_task.gotoGamesMenu();
              }
            }
            // Games menu: check if game launch was triggered
            if (ui_task.isOnGamesMenu()) {
              GamesMenuScreen* gm = (GamesMenuScreen*)ui_task.getGamesMenuScreen();
              if (gm && gm->wantsLaunch()) {
                GameID sel = gm->selectedGame();
                gm->clearFlags();
                switch (sel) {
                  case GAME_SNAKE: ui_task.gotoSnakeScreen(); break;
                  case GAME_MINESWEEPER: ui_task.gotoMinesweeperScreen(); break;
                  case GAME_GBC: ui_task.gotoGBCScreen(); break;
                  default: break;
                }
              }
            }
            // Channel picker: check if Enter/Shift+Del was handled (wantsExit)
            if (ui_task.isOnChannelPickerScreen()) {
              ChannelPickerScreen* pick = (ChannelPickerScreen*)ui_task.getChannelPickerScreen();
              if (pick && pick->wantsExit()) {
                ui_task.gotoChannelScreen(false);
              }
            }
          }
          if (MECK_CPU_CLAMP_OK) cpuPower.setBoost();
          lastTouchEventMs = now;
          touchCooldown = true;
        }
      }
    }
  }

  // Virtual keyboard touch routing (T5S3 only — T-Deck Pro uses physical keyboard)
  #endif // MECK_TOUCH_ENABLED

  // ---------------------------------------------------------------------------
  // CardKB external keyboard polling (via QWIIC)
  // When VKB is active: typed characters feed into the VKB text buffer.
  // When VKB is not active: navigation keys route through injectKey().
  // ESC key maps to 'q' (back) when no VKB is active.
  // ---------------------------------------------------------------------------

  // Poll touch input for phone dialer numpad
  // Hybrid debounce: finger-up detection + 150ms minimum between accepted taps.
  // The CST328 INT pin is pulse-based (not level), so getPoint() can return
  // false intermittently during a hold. Time guard prevents that from
  // causing repeat fires.

  // Low-power loop throttle -- yield CPU when the display is off (the watch
  // spends nearly all its life in this state). The RTOS idle task executes
  // WFI (wait-for-interrupt) during delay(), dramatically reducing CPU power
  // draw.  50 ms gives 20 loop cycles/sec which is ample for LoRa packet
  // reception (radio has hardware FIFO).
  // Previously keyed to ui_task.isLocked(), which nothing on the watch ever
  // sets (lockScreen()/unlockScreen() were never ported from the T5S3), so
  // the throttle had never actually run.
#if defined(MECK_TWATCH)
  {
    bool throttle = !display.isOn();
#ifdef BLE_PIN_CODE
    if (serial_interface.isEnabled()) {
      throttle = false;   // keep BLE frame servicing snappy while Bluetooth is on
    }
#endif
    if (throttle) {
      delay(50);
    }
  }
#endif
}