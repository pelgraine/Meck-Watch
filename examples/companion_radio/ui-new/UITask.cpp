#include "UITask.h"
#include <helpers/TxtDataHelpers.h>
#include "../MyMesh.h"
#include "NotesScreen.h"
#include "RepeaterAdminScreen.h"
#include "PathEditorScreen.h"
#include "DiscoveryScreen.h"
#include "LastHeardScreen.h"
#include "RxLogScreen.h"
#include "Tracescreen.h"
#include "GamesMenuScreen.h"
#include "SnakeScreen.h"
#include "MinesweeperScreen.h"
#include "WatchGBCScreen.h"
#ifdef MECK_WEB_READER
  #include "WebReaderScreen.h"
#endif
#if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
  #include "WatchMapScreen.h"
#endif
#include "target.h"
#if defined(MECK_TWATCH)
  #include "HomeIcons.h"
#endif
#if defined(WIFI_SSID) || defined(MECK_WIFI_COMPANION)
  #include <WiFi.h>
#endif

#ifndef AUTO_OFF_MILLIS
  #define AUTO_OFF_MILLIS     15000   // 15 seconds
#endif
// Right-aligned values on the dense home pages compensate for the e-ink X
// origin offset so they are not clipped at the right edge. Default 0 for
// boards that do not define EINK_X_OFFSET (no change to their layout).
#ifndef EINK_X_OFFSET
  #define EINK_X_OFFSET 0
#endif
#define BOOT_SCREEN_MILLIS   3000   // 3 seconds

#ifdef PIN_STATUS_LED
#define LED_ON_MILLIS     20
#define LED_ON_MSG_MILLIS 200
#define LED_CYCLE_MILLIS  4000
#endif

#define LONG_PRESS_MILLIS   1200

#ifndef UI_RECENT_LIST_SIZE
    #define UI_RECENT_LIST_SIZE 4
#endif

#define PRESS_LABEL "long press"

#include "icons.h"
#include "ChannelScreen.h"
#include "ChannelPickerScreen.h"
#include "ContactsScreen.h"
#include "TextReaderScreen.h"
#include "SettingsScreen.h"
#if defined(MECK_TWATCH)
#include <LittleFS.h>          // step history persistence (the "maps" partition)
#endif
#if defined(MECK_TWATCH)
#include "WatchNotesScreen.h"   // After UITask.h -- needs NodePrefs
#include "WatchChannelConfigScreen.h"   // After UITask.h -- needs NodePrefs, the_mesh
#endif
#if defined(MECK_WATCH_VOICE)
#include "WatchVoiceScreen.h"   // After UITask.h -- needs NodePrefs
#endif
#if defined(MECK_HR_MONITOR)
#include "WatchHeartRate.h"     // BLE heart rate receiver (HR builds only)
#endif
#ifdef TWATCH_COMPOSE_ENABLED
#include "TWatchComposeScreens.h"
#endif

// Per-channel notification suppression flag.
// Set by newMsg() based on channel_notif preference, checked by notify()
// to suppress buzzer/vibration.  Safe because both are called sequentially
// from the same mesh callback on the same thread.
static bool s_lastMsgSuppressed = false;

#ifdef KB_BL_PIN
// Drive the keyboard-backlight pin for the message/ring flash. On the T-Deck
// Pro MAX the manual (both-shifts) keyboard-backlight toggle drives this pin
// via LEDC (analogWrite); once LEDC is bound to a pin a later digitalWrite is
// swallowed, so the flash must use analogWrite too or it silently does nothing
// after the manual toggle has been used. Other boards keep the plain GPIO write.
static inline void kbBacklightFlashWrite(bool on) {
    digitalWrite(KB_BL_PIN, on ? HIGH : LOW);
}
#endif

class SplashScreen : public UIScreen {
  UITask* _task;
  unsigned long dismiss_after;
  char _version_info[24];

public:
  SplashScreen(UITask* task) : _task(task) {
    // strip off dash and commit hash by changing dash to null terminator
    // e.g: v1.2.3-abcdef -> v1.2.3
    const char *ver = FIRMWARE_VERSION;
    const char *dash = strchr(ver, '-');

    int len = dash ? dash - ver : strlen(ver);
    if (len >= sizeof(_version_info)) len = sizeof(_version_info) - 1;
    memcpy(_version_info, ver, len);
    _version_info[len] = 0;

    dismiss_after = millis() + BOOT_SCREEN_MILLIS;
  }

  int render(DisplayDriver& display) override {
    // meshcore logo
    display.setColor(DisplayDriver::BLUE);
    int logoWidth = 128;
    display.drawXbm((display.width() - logoWidth) / 2, 3, meshcore_logo, logoWidth, 13);

    // version info
    display.setColor(DisplayDriver::LIGHT);
#if defined(MECK_TWATCH)
    display.setTextSize(1);  // 240x240: size 2 overflows the 120px virtual width and wraps
    // If the version string is too wide, split at the last space so the
    // version number lands cleanly on its own line instead of wrapping
    // mid-token, e.g. "Meck TWatch S3 BLE" / "v0.3"
    const char* sp = strrchr(_version_info, ' ');
    if (sp && display.getTextWidth(_version_info) > display.width()) {
      char name_part[24];
      int name_len = sp - _version_info;
      if (name_len >= (int)sizeof(name_part)) name_len = sizeof(name_part) - 1;
      memcpy(name_part, _version_info, name_len);
      name_part[name_len] = 0;
      display.drawTextCentered(display.width()/2, 22, name_part);
      display.drawTextCentered(display.width()/2, 32, sp + 1);
    } else {
      display.drawTextCentered(display.width()/2, 22, _version_info);
    }
#else
    display.setTextSize(2);
    display.drawTextCentered(display.width()/2, 22, _version_info);
#endif

    display.setTextSize(1);
    display.drawTextCentered(display.width()/2, 42, FIRMWARE_BUILD_DATE);

    return 1000;
  }

void poll() override {
  if (millis() >= dismiss_after) {
    Serial.println(">>> SplashScreen calling gotoHomeScreen() <<<");
    _task->gotoHomeScreen();
  }
}
};

class HomeScreen : public UIScreen {
  enum HomePage {
    FIRST,
    RECENT,
    RADIO,
#ifdef BLE_PIN_CODE
    BLUETOOTH,
#elif defined(MECK_WIFI_COMPANION)
    WIFI_STATUS,
#endif
    ADVERT,
#if ENV_INCLUDE_GPS == 1
    GPS,
#endif
#if defined(MECK_TWATCH)
    CLOCKS,
#endif
#if UI_SENSORS_PAGE == 1
    SENSORS,
#endif
#if !defined(MECK_TWATCH)
    SHUTDOWN,
#endif
    Count    // keep as last
  };

  UITask* _task;
  mesh::RTCClock* _rtc;
  SensorManager* _sensors;
  NodePrefs* _node_prefs;
  uint8_t _page;
  bool _shutdown_init;
  unsigned long _shutdown_at;   // earliest time to proceed with shutdown (after e-ink refresh)
  bool _poweroff_selected;     // true = "power off" highlighted, false = "hibernate"
  bool _poweroff_confirm;      // true = showing confirmation prompt for power off
  bool _poweroff_msg_shown;    // true = "powering off..." already displayed once
  bool _editing_utc;
  int8_t _saved_utc_offset;  // for cancel/undo
#if defined(MECK_TWATCH)
  // Declared after _saved_utc_offset to match the constructor's init order
  // (a mismatch trips -Wreorder).
  int _clock_edit_row;        // -1 = not editing, else 0..2 (world clock page)
  int8_t _clock_saved_offset; // pre-edit value, restored on cancel
#endif

  AdvertPath recent[UI_RECENT_LIST_SIZE];


void renderBatteryIndicator(DisplayDriver& display, uint16_t batteryMilliVolts, int* outIconX = nullptr) {
    // Use BQ27220 fuel gauge State of Charge when available — it tracks
    // the real LiPo discharge curve, impedance, and temperature. The old
    // linear voltage mapping (3.0–4.2V) over-reports while charging
    // (voltage inflated by charger current) and is non-linear across the
    // flat middle of the discharge curve.
    uint8_t batteryPercentage = 0;
    // Fallback for boards without a fuel gauge
    if (batteryMilliVolts > 0) {
      const int minMilliVolts = 3000;
      const int maxMilliVolts = 4200;
      int pct = ((batteryMilliVolts - minMilliVolts) * 100) / (maxMilliVolts - minMilliVolts);
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      batteryPercentage = (uint8_t)pct;
    }

    display.setColor(DisplayDriver::GREEN);
    display.setTextSize(_node_prefs->smallTextSize());

    // T-Deck Pro: icon + percentage text (icon hidden in large font)
    int iconWidth = 16;
    int iconHeight = 6;
    int iconY = 0;
    int textY = iconY - 3;

    // measure percentage text width to position icon + text together at right edge
    char pctStr[5];
    sprintf(pctStr, "%d%%", batteryPercentage);
    uint16_t textWidth = display.getTextWidth(pctStr);

    if (_node_prefs->large_font || display.getFontStyle() > 0) {
      // Large font or custom proportional font: text only — icon doesn't align
      int textX = display.width() - textWidth - 2;
      if (outIconX) *outIconX = textX;
      display.setCursor(textX, textY);
      display.print(pctStr);
    } else {
      // Classic tiny font (monospaced): icon + text
      // layout: [icon][cap 2px][gap 2px][text][margin 2px]
      int totalWidth = iconWidth + 2 + 2 + textWidth + 2;
      int iconX = display.width() - totalWidth;

      if (outIconX) *outIconX = iconX;

      // battery outline
      display.drawRect(iconX, iconY, iconWidth, iconHeight);

      // battery "cap"
      display.fillRect(iconX + iconWidth, iconY + (iconHeight / 4), 2, iconHeight / 2);

      // fill the battery based on the percentage
      int fillWidth = (batteryPercentage * (iconWidth - 4)) / 100;
      display.fillRect(iconX + 2, iconY + 2, fillWidth, iconHeight - 4);

      // draw percentage text after the battery cap
      int textX = iconX + iconWidth + 2 + 2;  // after cap + gap
      display.setCursor(textX, textY);
      display.print(pctStr);
    }
    display.setTextSize(1);  // restore default text size
  }


  CayenneLPP sensors_lpp;
  int sensors_nb = 0;
  bool sensors_scroll = false;
  int sensors_scroll_offset = 0;
  int next_sensors_refresh = 0;
  
  void refresh_sensors() {
    if (millis() > next_sensors_refresh) {
      sensors_lpp.reset();
      sensors_nb = 0;
      sensors_lpp.addVoltage(TELEM_CHANNEL_SELF, (float)board.getBattMilliVolts() / 1000.0f);
      sensors.querySensors(0xFF, sensors_lpp);
      LPPReader reader (sensors_lpp.getBuffer(), sensors_lpp.getSize());
      uint8_t channel, type;
      while(reader.readHeader(channel, type)) {
        reader.skipData(type);
        sensors_nb ++;
      }
      sensors_scroll = sensors_nb > UI_RECENT_LIST_SIZE;
#if AUTO_OFF_MILLIS > 0
      next_sensors_refresh = millis() + 5000; // refresh sensor values every 5 sec
#else
      next_sensors_refresh = millis() + 60000; // refresh sensor values every 1 min
#endif
    }
  }

public:
  HomeScreen(UITask* task, mesh::RTCClock* rtc, SensorManager* sensors, NodePrefs* node_prefs)
     : _task(task), _rtc(rtc), _sensors(sensors), _node_prefs(node_prefs), _page(0), 
       _shutdown_init(false), _shutdown_at(0), _poweroff_selected(false), _poweroff_confirm(false),
       _poweroff_msg_shown(false), _editing_utc(false), _saved_utc_offset(0),
#if defined(MECK_TWATCH)
       _clock_edit_row(-1), _clock_saved_offset(0),
#endif
       sensors_lpp(200) {  }

  bool isEditingUTC() const { return _editing_utc; }

#if defined(MECK_TWATCH)
  // --- World clock page -------------------------------------------------
  // Row 0 = Home (device utc_offset_hours), rows 1/2 = the two saved slots.
  // Each row is CLOCK_ROW_H tall starting at CLOCK_TOP.
  static const int CLOCK_TOP = 20;
  static const int CLOCK_ROW_H = 32;

  bool isOnClocksPage() const { return _page == HomePage::CLOCKS; }
  bool isEditingClock() const { return _clock_edit_row >= 0; }

  int8_t clockRowOffset(int r) const {
    if (r == 1) return _node_prefs->clock_slot_a;
    if (r == 2) return _node_prefs->clock_slot_b;
    return _node_prefs->utc_offset_hours;
  }
  void setClockRowOffset(int r, int8_t v) {
    if (r == 1)      _node_prefs->clock_slot_a = v;
    else if (r == 2) _node_prefs->clock_slot_b = v;
    else             _node_prefs->utc_offset_hours = v;
  }
  static const char* clockRowLabel(int r) {
    return (r == 1) ? "Zone 1" : (r == 2) ? "Zone 2" : "Home";
  }
  // Three cities per offset, indexed [utc + 12] over -12..+14. Chosen to
  // avoid DST where a well-known non-DST city exists, so the label stays
  // correct year-round; offsets with no such city use recognisable ones.
  static const char* clockCities(int8_t off) {
    static const char* const CITIES[27] = {
      "BIT/HWL",      /* -12 */  "PPG/NIU/MDY",  /* -11 */  "HNL/PPT/RAR",  /* -10 */
      "ANC/JNU",      /*  -9 */  "LAX/VAN/SEA",  /*  -8 */  "PHX/HMO/MZT",  /*  -7 */
      "MEX/REG/GUA",  /*  -6 */  "BOG/LIM/PTY",  /*  -5 */  "CCS/LPB/SDQ",  /*  -4 */
      "BUE/SAO/MVD",  /*  -3 */  "FEN/SGS",      /*  -2 */  "RAI/PDL",      /*  -1 */
      "REY/ACC/DKR",  /*   0 */  "LOS/ALG/TUN",  /*  +1 */  "JNB/KRT/HRE",  /*  +2 */
      "NBO/MOW/ADD",  /*  +3 */  "DXB/BAK/TBS",  /*  +4 */  "KHI/TAS/SVX",  /*  +5 */
      "DAC/ALA/OMS",  /*  +6 */  "BKK/JKT/HAN",  /*  +7 */  "PER/BEI/HKG",  /*  +8 */
      "TYO/SEL/YKS",  /*  +9 */  "BNE/POM/VLA",  /* +10 */  "NOU/HIR/VLI",  /* +11 */
      "SUV/TRW/MAJ",  /* +12 */  "TBU/APW",      /* +13 */  "CXI"           /* +14 */
    };
    int i = (int)off + 12;
    if (i < 0 || i > 26) return "";
    return CITIES[i];
  }
  // Long press hit-test: pick the row under the given virtual Y and open its
  // offset picker. Called from mapTouchLongPress (main.cpp).
  void beginClockEditAtVY(int vy) {
    int r = (vy - CLOCK_TOP) / CLOCK_ROW_H;
    if (r < 0) r = 0;
    if (r > 2) r = 2;
    _clock_edit_row = r;
    _clock_saved_offset = clockRowOffset(r);
  }
#endif
  bool isFirstPage() const { return _page == HomePage::FIRST; }
  bool isOnRecentPage() const { return _page == HomePage::RECENT; }
#if defined(MECK_TWATCH)
  bool isOnShutdownPage() const { return false; }
#else
  bool isOnShutdownPage() const { return _page == HomePage::SHUTDOWN; }
#endif
  void cancelEditing() { 
    if (_editing_utc) {
      _node_prefs->utc_offset_hours = _saved_utc_offset;
      _editing_utc = false;
    }
  }

  void poll() override {
    if (_shutdown_init && millis() >= _shutdown_at && !_task->isButtonPressed()) {
      if (_poweroff_selected) _task->setFullPowerOff(true);
      _task->shutdown();
    }
  }

  int render(DisplayDriver& display) override {
    char tmp[80];
#if defined(MECK_TWATCH)
    _task->setHomeShowingTiles(false);  // Reset — only set true on FIRST page
    // The tile-row scroll must NOT be cleared here: this reset runs at the top
    // of every render, and wiping the scroll with it erases a swipe before the
    // grid ever draws (the v1.5 hidden-row bug). Clear it only when the home
    // view has actually moved off the tile page.
    if (_page != HomePage::FIRST) _task->setTileScroll(0);
#endif

    // Power off: full-screen message, no header
    // First render: "powering off..." + wake instruction
    // Second render onward: wake instruction only (persists on e-ink)
    if (_shutdown_init && _poweroff_selected) {
      display.setColor(DisplayDriver::GREEN);
      display.setTextSize(1);
      if (!_poweroff_msg_shown) {
        _poweroff_msg_shown = true;
        display.drawTextCentered(display.width() / 2, 30, "powering off...");
        display.drawTextCentered(display.width() / 2, 46, "plug in USB-C to turn on");
        return 1500;
      } else {
        display.drawTextCentered(display.width() / 2, 38, "plug in USB-C to turn on");
        return 5000;
      }
    }

    // node name (tinyfont to avoid overlapping clock)
    display.setTextSize(_node_prefs->smallTextSize());
    display.setColor(DisplayDriver::GREEN);
    char filtered_name[sizeof(_node_prefs->node_name)];
    display.translateUTF8ToBlocks(filtered_name, _node_prefs->node_name, sizeof(filtered_name));
#if   defined(MECK_TWATCH)
    #define HOME_HDR_Y 1
#else
    #define HOME_HDR_Y -3
#endif
    display.setCursor(0, HOME_HDR_Y);
#if defined(MECK_TWATCH)
    // Watch: render the name in a very small font so long names fit beside the
    // centred clock instead of overrunning it. Colour was set above (GREEN).
    ((LGFXDisplay*)&display)->printSmallFont(0, HOME_HDR_Y, filtered_name);
#else
    display.print(filtered_name);
#endif
    // battery voltage + status icons
#if   !defined(MECK_TWATCH)
    renderBatteryIndicator(display, _task->getBattMilliVolts());
#endif

    // centered clock — only show when time is valid
#if defined(MECK_TWATCH)
    // Watch: right-aligned header cluster, right to left -- battery %, unread
    // count, then clock, all in the tiny node-name font. Battery % is
    // colour-coded by charge level.
    {
      LGFXDisplay* lcd = (LGFXDisplay*)&display;

      // Battery % from the AXP2101 fuel gauge, rightmost.
      int pct = (int)_task->getBatteryPercent();
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      char battbuf[6];
      sprintf(battbuf, "%d%%", pct);
      int battX = display.width() - lcd->smallTextWidth(battbuf) - 2;
      uint16_t battColor = (pct >= 50) ? 0x07E0     // green  50-100%
                         : (pct >= 25) ? 0xFFE0     // yellow 25-50%
                         : (pct >= 10) ? 0xFD20     // orange 10-25%
                                       : 0xF800;    // red    0-10%
      lcd->setRawColor(battColor);
      lcd->printSmallFont(battX, HOME_HDR_Y, battbuf);

      // Unread count (blue), to the left of the battery %.
      char numbuf[6];
      sprintf(numbuf, "%d", _task->getUnreadMsgCount());
      int numX = battX - lcd->smallTextWidth(numbuf) - 3;
      display.setColor(DisplayDriver::BLUE);
      lcd->printSmallFont(numX, HOME_HDR_Y, numbuf);

      // Left edge of whatever sits to the right of the clock.
      int clockLimitX = numX;
#if defined(MECK_HR_MONITOR)
      // Heart rate (red), to the left of the unread count, only while a
      // monitor is connected and sending readings.
      {
        int bpm = WatchHR::bpm();
        if (bpm > 0) {
          char hrbuf[6];
          sprintf(hrbuf, "%d", bpm);
          int hrX = numX - lcd->smallTextWidth(hrbuf) - 3;
          lcd->setRawColor(0xF800);
          lcd->printSmallFont(hrX, HOME_HDR_Y, hrbuf);
          clockLimitX = hrX;
        }
      }
#endif

      // Clock (white), to the left of the unread count, when time is valid.
      uint32_t now = _rtc->getCurrentTime();
      if (now > 1700000000) {  // valid timestamp (after ~Nov 2023)
        int32_t local = (int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600);
        int hrs = (local / 3600) % 24;
        if (hrs < 0) hrs += 24;
        int mins = (local / 60) % 60;
        if (mins < 0) mins += 60;
        char timeBuf[6];
        sprintf(timeBuf, "%02d:%02d", hrs, mins);
        int clockX = (display.width() - lcd->smallTextWidth(timeBuf)) / 2;
        // Long node names: keep the clock centred when there is room,
        // otherwise push it right so it starts just past the name. When even
        // that would run into the unread count, hide the clock instead.
        int nameEndX = lcd->smallTextWidth(filtered_name) + 3;
        if (clockX < nameEndX) clockX = nameEndX;
#if defined(MECK_HR_MONITOR)
        // Heart rate showing: nudge the clock left to clear it when there is
        // room after the name.
        {
          int clockW = lcd->smallTextWidth(timeBuf);
          if (clockX + clockW + 3 > clockLimitX && clockLimitX - clockW - 3 >= nameEndX) {
            clockX = clockLimitX - clockW - 3;
          }
        }
#endif
        if (clockX + lcd->smallTextWidth(timeBuf) + 3 <= clockLimitX) {
          display.setColor(DisplayDriver::LIGHT);
          lcd->printSmallFont(clockX, HOME_HDR_Y, timeBuf);
        }
      }
    }
#else
    {
      uint32_t now = _rtc->getCurrentTime();
      if (now > 1700000000) {  // valid timestamp (after ~Nov 2023)
        // Apply UTC offset from prefs
        int32_t local = (int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600);
        int hrs = (local / 3600) % 24;
        if (hrs < 0) hrs += 24;
        int mins = (local / 60) % 60;
        if (mins < 0) mins += 60;

        char timeBuf[6];
        sprintf(timeBuf, "%02d:%02d", hrs, mins);

        display.setTextSize(_node_prefs->smallTextSize());
        display.setColor(DisplayDriver::LIGHT);
        uint16_t tw = display.getTextWidth(timeBuf);
        int clockX = (display.width() - tw) / 2;
        // Ensure clock doesn't overlap the node name
        int nameRight = display.getTextWidth(filtered_name) + 4;
        if (clockX < nameRight) clockX = nameRight;
        display.setCursor(clockX, HOME_HDR_Y);
        display.print(timeBuf);
        display.setTextSize(1);  // restore
      }
    }
#endif
    // curr page indicator
#if   defined(MECK_TWATCH)
    int y = (_page == HomePage::FIRST) ? 9 : 18;  // first page: tuck up under the header
#else
    int y = 14;
#endif
    int x = display.width() / 2 - 5 * (HomePage::Count-1);
    for (uint8_t i = 0; i < HomePage::Count; i++, x += 10) {
      if (i == _page) {
        display.fillRect(x-1, y-1, 3, 3);
      } else {
        display.fillRect(x, y, 1, 1);
      }
    }

    if (_page == HomePage::FIRST) {
#if defined(MECK_TWATCH)
      _task->setHomeShowingTiles(true);
#endif
#if   defined(MECK_TWATCH)
      int y = 12;  // 4-row grid starts just below the dots
#else
      int y = 20;
#endif
#if !defined(MECK_TWATCH)
      display.setColor(DisplayDriver::YELLOW);
      display.setTextSize(2);
      sprintf(tmp, "MSG: %d", _task->getUnreadMsgCount());
      display.drawTextCentered(display.width() / 2, y, tmp);
#endif
#if   defined(MECK_TWATCH)
      // watch: no MSG banner gap -- the 4-row grid sits just under the dots
#else
      y += 14;  // Reduced from 18
#endif

      #if defined(BLE_PIN_CODE) || defined(WIFI_SSID) || defined(MECK_WIFI_COMPANION)
      if (_task->hasConnection()) {
        display.setColor(DisplayDriver::GREEN);
        display.setTextSize(_node_prefs->smallTextSize());  // Tiny font for Connected
        display.drawTextCentered(display.width() / 2, y, "< Connected >");
        y += _node_prefs->smallLineH() - 1;
#ifdef BLE_PIN_CODE
      } else if (_task->isSerialEnabled() && the_mesh.getBLEPin() != 0) {
        display.setColor(DisplayDriver::RED);
        display.setTextSize(2);
        sprintf(tmp, "Pin:%d", the_mesh.getBLEPin());
        display.drawTextCentered(display.width() / 2, y, tmp);
        y += 18;
#endif
      }
      #endif

      // ----- T5S3: Tappable tile grid (touch-friendly home screen) -----
#if   defined(MECK_TWATCH)
      // ----- T-Watch S3 Plus: P4-style coloured tile grid (3x2) -----
      // Border colours approximate the Meck P4 home palette (RGB565): a white
      // icon + label on a dark navy fill, each tile a distinct bright border.
      // setRawColor() pushes exact RGB565 past the Color enum + watch grey remap.
      {
        struct Tile { const uint8_t* icon; const char* label; uint16_t color; };
        const Tile tiles[WATCH_TILE_ROWS][2] = {   // rows 4+ hidden until swiped down
          { {icon_envelope, "Messages", 0x0CB1}, {icon_people,  "Contacts", 0xCAA0} },
          { {icon_gear,     "Settings", 0x0560}, {icon_search,  "Discover", 0xF81F} },
#if defined(LILYGO_TWATCH_S3) || defined(MECK_NO_MAPS)
          { {icon_trace,    "Trace",    0xF800}, {icon_gamepad, "Games",    0x231D} },
#else
          { {icon_trace,    "Trace",    0xF800}, {icon_map,     "Maps",     0x231D} },
#endif
          { {icon_notepad,  "Notes",    0x07FF}, {icon_star,    "Steps",    0xFFE0} },
          // Hidden fifth row: swipe down on the tile page to reveal. The
          // second cell is an empty expansion slot (icon == nullptr -> not
          // drawn, taps ignored) except on the SX1280 builds, where it is
          // the Voice tile.
#if defined(MECK_WATCH_VOICE)
          { {icon_book,     "Reader",   0x780F}, {icon_mic,     "Voice",    0xFD20} },
#elif defined(MECK_HR_MONITOR)
          { {icon_book,     "Reader",   0x780F}, {icon_heart,   "Heart",    0xFAD1} },
#else
          { {icon_book,     "Reader",   0x780F}, {nullptr,      "",         0x0000} },
#endif
#if defined(MECK_HR_MONITOR) && defined(MECK_WATCH_VOICE)
          // Hidden sixth row (HR + Voice builds): a second swipe down reveals it.
          { {icon_heart,    "Heart",    0xFAD1}, {nullptr,      "",         0x0000} },
#endif
        };
        const uint16_t TILE_FILL = 0x18C5;   // dark navy

        const int cols = 2, rows = WATCH_TILE_ROWS;   // rows 4+ hidden until swiped down
        const int tileW = 56, tileH = 24, gapX = 4, gapY = 2;
        const int gridW = tileW * cols + gapX * (cols - 1);
        const int gridX = (display.width() - gridW) / 2;
        // Swipe-down scroll: shift the whole grid up one row so the hidden
        // fifth row enters at the bottom; rows that would land above the
        // grid's home position are skipped (the header stays clean). The
        // recorded VY keeps main.cpp's tap dispatch aligned automatically.
        const int gridTop = y + 2;
        const int gridY = gridTop - _task->getTileScroll() * (tileH + gapY);
        _task->setTileGridVY(gridY);
#ifdef MECK_TOUCH_DIAG
        Serial.printf("[TouchDiag] tiles render scroll=%d gridTop=%d gridY=%d rows=%d\n",
                      (int)_task->getTileScroll(), gridTop, gridY, rows);
#endif

        LGFXDisplay* lcd = (LGFXDisplay*)&display;  // watch display is always LGFXDisplay
        for (int row = 0; row < rows; row++) {
          for (int col = 0; col < cols; col++) {
            if (tiles[row][col].icon == nullptr) continue;   // empty slot
            int tx = gridX + col * (tileW + gapX);
            int ty = gridY + row * (tileH + gapY);
            if (ty < gridTop) continue;   // scrolled off the top
            lcd->setRawColor(TILE_FILL);
            lcd->fillRoundRect(tx, ty, tileW, tileH, 4);
            lcd->setRawColor(tiles[row][col].color);
            lcd->drawRoundRect(tx, ty, tileW, tileH, 4);
            display.setColor(DisplayDriver::LIGHT);
            int iconX = tx + (tileW - HOME_ICON_W) / 2;
            int iconY = ty + 3;
            display.drawXbm(iconX, iconY, tiles[row][col].icon, HOME_ICON_W, HOME_ICON_H);
            display.setTextSize(_node_prefs->smallTextSize());
            display.drawTextCentered(tx + tileW / 2, ty + 16, tiles[row][col].label);
          }
        }
        display.setTextSize(1);
      }

#else
      // Non-T5S3: keyboard shortcut menu
      // ----- T-Deck Pro: Keyboard shortcut text menu -----
      display.setColor(DisplayDriver::LIGHT);
      display.setTextSize(_node_prefs->smallTextSize());
      int menuLH = _node_prefs->smallLineH();

      if (_node_prefs->large_font || display.getFontStyle() > 0) {
        // Proportional font: two-column layout with fixed X positions
        y += 2;
        int col1, col2;
        if (_node_prefs->large_font) {
          col1 = 2;
          int leftW = display.getTextWidth("[M] Messages");
          col2 = col1 + leftW + 3;
        } else {
          col1 = display.width() / 10;
          col2 = display.width() * 11 / 20;
        }

        display.setCursor(col1, y); display.print("[M] Messages");
        display.setCursor(col2, y); display.print("[C] Contacts");
        y += menuLH;
        display.setCursor(col1, y); display.print("[N] Notes");
        display.setCursor(col2, y); display.print("[S] Settings");
        y += menuLH;
#if HAS_GPS
        display.setCursor(col1, y); display.print("[E] Reader");
        display.setCursor(col2, y); display.print("[G] Maps");
#else
        display.setCursor(col1, y); display.print("[E] Reader");
#endif
        y += menuLH;
#if   defined(MECK_WEB_READER)
        display.setCursor(col1, y); display.print("[B] Browser");
#else
        display.setCursor(col1, y); display.print("[F] Discover");
#endif
        y += menuLH;
        display.setColor(DisplayDriver::YELLOW);
        display.setCursor(col1, y); display.print("[R] Trace");
        display.setCursor(col2, y); display.print("[J] Games");
        display.setColor(DisplayDriver::LIGHT);
        y += menuLH;
        y += 2;
      } else {
        // Monospaced built-in font (Classic): centered space-padded strings
        y += 6;
        display.drawTextCentered(display.width() / 2, y, "Press:");
        y += 12;
        display.drawTextCentered(display.width() / 2, y, "[M] Messages    [C] Contacts  ");
        y += 10;
        display.drawTextCentered(display.width() / 2, y, "[N] Notes       [S] Settings  ");
        y += 10;
#if HAS_GPS
        display.drawTextCentered(display.width() / 2, y, "[E] Reader      [G] Maps      ");
#else
        display.drawTextCentered(display.width() / 2, y, "[E] Reader                    ");
#endif
        y += 10;
#if   defined(MECK_WEB_READER)
        display.drawTextCentered(display.width() / 2, y, "[B] Browser                   ");
#else
        display.drawTextCentered(display.width() / 2, y, "[F] Discover                  ");
#endif
        y += 10;
        display.setColor(DisplayDriver::YELLOW);
        display.drawTextCentered(display.width() / 2, y, "[R] Trace       [J] Games     ");
        display.setColor(DisplayDriver::LIGHT);
        y += 10;
      }

      // Nav hint (only if room)
      if (y < display.height() - 14) {
        display.setColor(DisplayDriver::GREEN);
        display.drawTextCentered(display.width() / 2, y,
          (_node_prefs->large_font || display.getFontStyle() > 0) ? "A/D: cycle views" : "Press A/D to cycle home views");
      }
      display.setTextSize(1);  // restore
#endif
    } else if (_page == HomePage::RECENT) {
      the_mesh.getRecentlyHeard(recent, UI_RECENT_LIST_SIZE);
      display.setColor(DisplayDriver::GREEN);
      int y = 20;
      for (int i = 0; i < UI_RECENT_LIST_SIZE; i++, y += 11) {
        auto a = &recent[i];
        if (a->name[0] == 0) continue;  // empty slot
        int secs = _rtc->getCurrentTime() - a->recv_timestamp;
        if (secs < 60) {
          sprintf(tmp, "%ds", secs);
        } else if (secs < 60*60) {
          sprintf(tmp, "%dm", secs / 60);
        } else {
          sprintf(tmp, "%dh", secs / (60*60));
        }
        
        int timestamp_width = display.getTextWidth(tmp);
        int max_name_width = display.width() - timestamp_width - 1 - EINK_X_OFFSET;
        
#if defined(MECK_TWATCH)
        // Watch: raw name so known emoji render inline as 10x10 colour images;
        // unknown non-ASCII is skipped, matching translateUTF8ToBlocks().
        watchEmojiDrawName((LGFXDisplay&)display, 0, y, max_name_width, a->name);
#else
        char filtered_recent_name[sizeof(a->name)];
        display.translateUTF8ToBlocks(filtered_recent_name, a->name, sizeof(filtered_recent_name));
        display.drawTextEllipsized(0, y, max_name_width, filtered_recent_name);
#endif
        display.setCursor(display.width() - timestamp_width - 1 - EINK_X_OFFSET, y);
        display.print(tmp);
      }
      // Hint for full Last Heard screen
      display.setColor(DisplayDriver::LIGHT);
      display.setTextSize(_node_prefs->smallTextSize());
#if   defined(MECK_TWATCH)
      display.drawTextCentered(display.width() / 2, display.height() - 24,
                               "Long Press: Full Last Heard List");
#else
      display.drawTextCentered(display.width() / 2, display.height() - 24,
                               "H: Full Last Heard list");
#endif
    } else if (_page == HomePage::RADIO) {
      display.setColor(DisplayDriver::YELLOW);
      display.setTextSize(1);
      // freq / sf
      display.setCursor(0, 20);
      sprintf(tmp, "FQ: %06.3f   SF: %d", _node_prefs->freq, _node_prefs->sf);
      display.print(tmp);

      display.setCursor(0, 31);
      sprintf(tmp, "BW: %03.2f     CR: %d", _node_prefs->bw, _node_prefs->cr);
      display.print(tmp);

      // tx power,  noise floor
      display.setCursor(0, 42);
      sprintf(tmp, "TX: %ddBm", _node_prefs->tx_power_dbm);
      display.print(tmp);
      display.setCursor(0, 53);
      // While RX duty cycle is on the radio sleeps between listen windows, so
      // the noise-floor sampler is skipped and getNoiseFloor() reads a stale 0.
      // Show the last received packet's RSSI instead -- a real measurement
      // taken with the receiver awake -- and restore the noise floor row when
      // duty cycle is off.
      if (radio_driver.isDutyCycleActive()) {
        sprintf(tmp, "Last Pkt RSSI: %d", (int)radio_driver.getLastRSSI());
      } else {
        sprintf(tmp, "Noise floor: %d", radio_driver.getNoiseFloor());
      }
      display.print(tmp);
      display.setCursor(0, 64);
      sprintf(tmp, "RX packets: %u", (unsigned)the_mesh.getRxPacketCount());
      display.print(tmp);
#ifdef BLE_PIN_CODE
    } else if (_page == HomePage::BLUETOOTH) {
      display.setColor(DisplayDriver::GREEN);
      display.drawXbm((display.width() - 32) / 2, 18,
          _task->isSerialEnabled() ? bluetooth_on : bluetooth_off,
          32, 32);
      if (_task->hasConnection()) {
        display.setColor(DisplayDriver::GREEN);
        display.setTextSize(1);
        display.drawTextCentered(display.width() / 2, 53, "< Connected >");
      } else if (_task->isSerialEnabled() && the_mesh.getBLEPin() != 0) {
        display.setColor(DisplayDriver::RED);
        display.setTextSize(2);
        sprintf(tmp, "Pin:%d", the_mesh.getBLEPin());
        display.drawTextCentered(display.width() / 2, 53, tmp);
      }
      display.setColor(DisplayDriver::GREEN);
      display.setTextSize(1);
#if   defined(MECK_TWATCH)
      display.drawTextCentered(display.width() / 2, 68, "toggle: " PRESS_LABEL);
#else
      display.drawTextCentered(display.width() / 2, 68, "toggle: " PRESS_LABEL);
      display.drawTextCentered(display.width() / 2, 78, "or press Enter key");
#endif
#endif
#ifdef MECK_WIFI_COMPANION
    } else if (_page == HomePage::WIFI_STATUS) {
      display.setColor(DisplayDriver::GREEN);
      display.setTextSize(1);
      display.drawTextCentered(display.width() / 2, 18, "WiFi Companion");

      int wy = 36;
      display.setTextSize(_node_prefs->smallTextSize());
      int wLH = _node_prefs->smallLineH() + 1;
      if (WiFi.status() == WL_CONNECTED) {
        display.setColor(DisplayDriver::GREEN);
        snprintf(tmp, sizeof(tmp), "SSID: %s", WiFi.SSID().c_str());
        display.drawTextCentered(display.width() / 2, wy, tmp);
        wy += wLH;
        IPAddress ip = WiFi.localIP();
        snprintf(tmp, sizeof(tmp), "IP: %d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
        display.drawTextCentered(display.width() / 2, wy, tmp);
        wy += wLH;
        snprintf(tmp, sizeof(tmp), "Port: %d", TCP_PORT);
        display.drawTextCentered(display.width() / 2, wy, tmp);
        wy += wLH + 2;
        if (_task->hasConnection()) {
          display.setColor(DisplayDriver::GREEN);
          display.setTextSize(1);
          display.drawTextCentered(display.width() / 2, wy, "< App Connected >");
        } else {
          display.setColor(DisplayDriver::YELLOW);
          display.setTextSize(1);
          display.drawTextCentered(display.width() / 2, wy, "Waiting for app...");
        }
      } else {
        display.setColor(DisplayDriver::RED);
        display.drawTextCentered(display.width() / 2, wy, "Not connected");
        wy += wLH + 2;
        display.setColor(DisplayDriver::LIGHT);
        display.drawTextCentered(display.width() / 2, wy, "Toggle in Settings");
      }
      display.setTextSize(1);
#endif
    } else if (_page == HomePage::ADVERT) {
      display.setColor(DisplayDriver::GREEN);
      display.drawXbm((display.width() - 32) / 2, 18, advert_icon, 32, 32);
#if   defined(MECK_TWATCH)
      display.drawTextCentered(display.width() / 2, 57, "advert: " PRESS_LABEL);
#else
      display.drawTextCentered(display.width() / 2, 57, "advert: " PRESS_LABEL);
      display.drawTextCentered(display.width() / 2, 67, "or press Enter key");
#endif
#if ENV_INCLUDE_GPS == 1
    } else if (_page == HomePage::GPS) {
      extern GPSStreamCounter gpsStream;
      LocationProvider* nmea = sensors.getLocationProvider();
      char buf[50];
      int y = 18;

      // GPS state line
      if (!_node_prefs->gps_enabled) {
        strcpy(buf, "gps off");
      } else {
        strcpy(buf, "gps on");
      }
      display.drawTextLeftAlign(0, y, buf);

      if (nmea == NULL) {
        y = y + 12;
        display.drawTextLeftAlign(0, y, "Can't access GPS");
      } else {
        strcpy(buf, nmea->isValid()?"fix":"no fix");
        display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        y = y + 12;
        display.drawTextLeftAlign(0, y, "sat");
        sprintf(buf, "%d", nmea->satellitesCount());
        display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        y = y + 12;

        // NMEA sentence counter — confirms baud rate and data flow
        display.drawTextLeftAlign(0, y, "sentences");
        if (_node_prefs->gps_enabled) {
          uint16_t sps = gpsStream.getSentencesPerSec();
          uint32_t total = gpsStream.getSentenceCount();
          sprintf(buf, "%u/s (%lu)", sps, (unsigned long)total);
        } else {
          strcpy(buf, "hw off");
        }
        display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        y = y + 12;

        display.drawTextLeftAlign(0, y, "pos");
        sprintf(buf, "%.4f %.4f", 
          nmea->getLatitude()/1000000., nmea->getLongitude()/1000000.);
        display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        y = y + 12;
        display.drawTextLeftAlign(0, y, "alt");
        sprintf(buf, "%.2f", nmea->getAltitude()/1000.);
        display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        y = y + 12;
      }
      // Show RTC time and UTC offset on GPS page
      {
        uint32_t now = _rtc->getCurrentTime();
        if (now > 1700000000) {
          int32_t local = (int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600);
          int hrs = (local / 3600) % 24;
          if (hrs < 0) hrs += 24;
          int mins = (local / 60) % 60;
          if (mins < 0) mins += 60;
          display.drawTextLeftAlign(0, y, "time(U)");
          sprintf(buf, "%02d:%02d UTC%+d", hrs, mins, _node_prefs->utc_offset_hours);
          display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, buf);
        } else {
          display.drawTextLeftAlign(0, y, "time(U)");
          display.drawTextRightAlign(display.width()-1-EINK_X_OFFSET, y, "no sync");
        }
        y = y + 12;
      }

      // UTC offset editor overlay
      if (_editing_utc) {
        // Draw background box
        int bx = 4, by = 20, bw = display.width() - 8, bh = 40;
        display.setColor(DisplayDriver::DARK);
        display.fillRect(bx, by, bw, bh);
        display.setColor(DisplayDriver::LIGHT);
        display.drawRect(bx, by, bw, bh);

        // Show current offset value
        display.setTextSize(2);
        sprintf(buf, "UTC%+d", _node_prefs->utc_offset_hours);
        display.drawTextCentered(display.width() / 2, by + 4, buf);

        // Show controls hint
        display.setTextSize(_node_prefs->smallTextSize());
        display.drawTextCentered(display.width() / 2, by + bh - 10, "W/S:adj Enter:ok Q:cancel");
        display.setTextSize(1);
      }

#endif
#if defined(MECK_TWATCH)
    } else if (_page == HomePage::CLOCKS) {
      LGFXDisplay* d = (LGFXDisplay*)&display;
      uint32_t now = _rtc->getCurrentTime();
      if (now <= 1700000000) {           // same validity test as the other pages
        display.setColor(DisplayDriver::LIGHT);
        display.setTextSize(1);
        display.drawTextCentered(display.width() / 2, 50, "Clock not set");
      } else if (_clock_edit_row >= 0) {
        // Offset picker for the long-pressed row.
        char pbuf[24];
        display.setColor(DisplayDriver::LIGHT);
        display.setTextSize(1);
        display.drawTextCentered(display.width() / 2, 22, clockRowLabel(_clock_edit_row));
        display.setTextSize(2);
        snprintf(pbuf, sizeof(pbuf), "UTC%+d", clockRowOffset(_clock_edit_row));
        display.drawTextCentered(display.width() / 2, 46, pbuf);
        display.setTextSize(1);
        // City line and hint at the Zone label's size (Font0 size 1) rather
        // than the tiny font. "Tap:+/-" (42) + "Hold:Save" (54) leaves 24 of
        // the 120 units clear between them, and matches the wording the
        // settings screen already uses while editing a number row.
        display.setTextSize(1);
        display.drawTextLeftAlign(4, 74, clockCities(clockRowOffset(_clock_edit_row)));
        display.setColor(DisplayDriver::YELLOW);
        display.drawTextLeftAlign(4, 96, "Tap:+/-");
        display.drawTextRightAlign(display.width() - 4, 96, "Hold:Save");
        display.setColor(DisplayDriver::LIGHT);
      } else {
        int32_t home_local = (int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600);
        for (int r = 0; r < 3; r++) {
          int y = CLOCK_TOP + r * CLOCK_ROW_H;
          int8_t off = clockRowOffset(r);
          int32_t local = (int32_t)now + ((int32_t)off * 3600);
          int hrs = (local / 3600) % 24;  if (hrs < 0) hrs += 24;
          int mins = (local / 60) % 60;   if (mins < 0) mins += 60;

          char hdr[24];
          snprintf(hdr, sizeof(hdr), "%s  UTC%+d", clockRowLabel(r), off);
          display.setColor(DisplayDriver::LIGHT);
          // y+1 rather than y+4: the row header is ~5 units tall and the clock
          // starts at y+8, so y+4 overlapped it. Also brings row 0 up under the
          // page indicator dots, which end at y=19 on non-first pages.
          d->printSmallFont(4, y + 1, hdr);

          // Day marker relative to Home, e.g. a -5 slot reading yesterday.
          int dayDiff = (int)((local / 86400) - (home_local / 86400));
          char tbuf[8];
          snprintf(tbuf, sizeof(tbuf), "%02d:%02d", hrs, mins);
          int cx = display.width() / 2;
          int cw = d->printBoldFont(cx, y + 8, tbuf);
          if (dayDiff != 0) {
            char dm[6];
            snprintf(dm, sizeof(dm), "%+dD", dayDiff);
            // The clock stays centred on every row whether or not a marker is
            // present; the marker uses the empty space to its right. HH:MM is
            // always five characters, so this lands at the same x on each row.
            d->printSmallFont(cx + cw / 2 + 3, y + 18, dm);
          }
          const char* cities = clockCities(off);
          d->printSmallFont(display.width() - d->smallTextWidth(cities) - 2,
                            y + 26, cities);
        }
      }
#endif
#if UI_SENSORS_PAGE == 1
    } else if (_page == HomePage::SENSORS) {
      int y = 18;
      refresh_sensors();
      char buf[30];
      char name[30];
      LPPReader r(sensors_lpp.getBuffer(), sensors_lpp.getSize());

      for (int i = 0; i < sensors_scroll_offset; i++) {
        uint8_t channel, type;
        r.readHeader(channel, type);
        r.skipData(type);
      }

      for (int i = 0; i < (sensors_scroll?UI_RECENT_LIST_SIZE:sensors_nb); i++) {
        uint8_t channel, type;
        if (!r.readHeader(channel, type)) { // reached end, reset
          r.reset();
          r.readHeader(channel, type);
        }

        display.setCursor(0, y);
        float v;
        switch (type) {
          case LPP_GPS: // GPS
            float lat, lon, alt;
            r.readGPS(lat, lon, alt);
            strcpy(name, "gps"); sprintf(buf, "%.4f %.4f", lat, lon);
            break;
          case LPP_VOLTAGE:
            r.readVoltage(v);
            strcpy(name, "voltage"); sprintf(buf, "%6.2f", v);
            break;
          case LPP_CURRENT:
            r.readCurrent(v);
            strcpy(name, "current"); sprintf(buf, "%.3f", v);
            break;
          case LPP_TEMPERATURE:
            r.readTemperature(v);
            strcpy(name, "temperature"); sprintf(buf, "%.2f", v);
            break;
          case LPP_RELATIVE_HUMIDITY:
            r.readRelativeHumidity(v);
            strcpy(name, "humidity"); sprintf(buf, "%.2f", v);
            break;
          case LPP_BAROMETRIC_PRESSURE:
            r.readPressure(v);
            strcpy(name, "pressure"); sprintf(buf, "%.2f", v);
            break;
          case LPP_ALTITUDE:
            r.readAltitude(v);
            strcpy(name, "altitude"); sprintf(buf, "%.0f", v);
            break;
          case LPP_POWER:
            r.readPower(v);
            strcpy(name, "power"); sprintf(buf, "%6.2f", v);
            break;
          default:
            r.skipData(type);
            strcpy(name, "unk"); sprintf(buf, "");
        }
        display.setCursor(0, y);
        display.print(name);
        display.setCursor(
          display.width()-display.getTextWidth(buf)-1, y
        );
        display.print(buf);
        y = y + 12;
      }
      if (sensors_scroll) sensors_scroll_offset = (sensors_scroll_offset+1)%sensors_nb;
      else sensors_scroll_offset = 0;
#endif
    }
#if !defined(MECK_TWATCH)
    else if (_page == HomePage::SHUTDOWN) {
      display.setColor(DisplayDriver::GREEN);
      display.setTextSize(1);
      if (_shutdown_init) {
        display.drawTextCentered(display.width() / 2, 34, "hibernating...");
      } else if (_poweroff_confirm) {
        // Confirmation prompt for power off
        display.drawXbm((display.width() - 32) / 2, 20, power_icon, 32, 32);
        display.drawTextCentered(display.width() / 2, 56, "power off device?");
        display.drawTextCentered(display.width() / 2, 66, "usb-c to wake");
        display.drawTextCentered(display.width() / 2, 82, "Enter:yes  q:no");
      } else {
        // Menu: hibernate / power off
        display.drawXbm((display.width() - 32) / 2, 20, power_icon, 32, 32);
        const int y1 = 56, y2 = 68;
        char line1[48], line2[48];
        snprintf(line1, sizeof(line1), "%shibernate: " PRESS_LABEL, _poweroff_selected ? " " : ">");
        snprintf(line2, sizeof(line2), "%spower off: " PRESS_LABEL, _poweroff_selected ? ">" : " ");
        display.drawTextCentered(display.width() / 2, y1, line1);
        display.drawTextCentered(display.width() / 2, y2, line2);
      }
    }
#endif
#if defined(MECK_TWATCH)
    if (_clock_edit_row >= 0) return 700;
    if (_page == HomePage::CLOCKS) return 2000;   // keep the clocks current
#endif
    return _editing_utc ? 700 : 5000;
  }

  bool handleInput(char c) override {
    // UTC offset editing mode - intercept all keys
    if (_editing_utc) {
      if (c == 'w' || c == KEY_PREV) {
        // Increment offset
        if (_node_prefs->utc_offset_hours < 14) {
          _node_prefs->utc_offset_hours++;
        }
        return true;
      }
      if (c == 's' || c == KEY_NEXT) {
        // Decrement offset
        if (_node_prefs->utc_offset_hours > -12) {
          _node_prefs->utc_offset_hours--;
        }
        return true;
      }
      if (c == KEY_ENTER) {
        // Save and exit
        Serial.printf("UTC offset saving: %d\n", _node_prefs->utc_offset_hours);
        the_mesh.savePrefs();
        _editing_utc = false;
        _task->showAlert("UTC offset saved", 800);
        Serial.println("UTC offset save complete");
        return true;
      }
      if (c == 'q' || c == 'u') {
        // Cancel - restore original value
        _node_prefs->utc_offset_hours = _saved_utc_offset;
        _editing_utc = false;
        return true;
      }
      return true;  // Consume all other keys while editing
    }

#if defined(MECK_TWATCH)
    // World clock offset picker -- intercept all keys while a row is open.
    if (_clock_edit_row >= 0) {
      if (c == 'w' || c == KEY_PREV) {
        int8_t v = clockRowOffset(_clock_edit_row);
        if (v < 14) setClockRowOffset(_clock_edit_row, v + 1);
        return true;
      }
      if (c == 's' || c == KEY_NEXT) {
        int8_t v = clockRowOffset(_clock_edit_row);
        if (v > -12) setClockRowOffset(_clock_edit_row, v - 1);
        return true;
      }
      if (c == KEY_ENTER) {
        the_mesh.savePrefs();
        _clock_edit_row = -1;
        _task->showAlert("Saved", 800);
        return true;
      }
      if (c == 'q') {                      // cancel -- restore the pre-edit value
        setClockRowOffset(_clock_edit_row, _clock_saved_offset);
        _clock_edit_row = -1;
        return true;
      }
      return true;
    }
#endif

#if !defined(MECK_TWATCH)
    // SHUTDOWN page -- intercept up/down and Enter before page cycling
    if (_page == HomePage::SHUTDOWN) {
      if (_poweroff_confirm) {
        // Confirmation mode for power off
        if (c == KEY_ENTER) {
          _shutdown_init = true;
          _shutdown_at = millis() + 2500;  // extra time for two-phase e-ink update
          return true;
        }
        // Cancel: q, left, prev
        if (c == 'q' || c == KEY_LEFT || c == KEY_PREV) {
          _poweroff_confirm = false;
          return true;
        }
        return true;  // eat all other keys while confirming
      }
      // Up/down toggles between hibernate and power off
      // Only 'w'/'s' (keyboard) — KEY_NEXT/KEY_PREV fall through to page cycling
      // so touch swipes and taps can still navigate away from this page.
      if (c == 'w' || c == 's') {
        _poweroff_selected = !_poweroff_selected;
        return true;
      }
      if (c == KEY_ENTER) {
        if (_poweroff_selected) {
          _poweroff_confirm = true;
        } else {
          _shutdown_init = true;
          _shutdown_at = millis() + 900;
        }
        return true;
      }
      // Left/right fall through to page cycling below
    }
#endif

    if (c == KEY_LEFT || c == KEY_PREV || c == 'a') {
      _page = (_page + HomePage::Count - 1) % HomePage::Count;
      return true;
    }
    if (c == KEY_NEXT || c == KEY_RIGHT || c == 'd') {
      _page = (_page + 1) % HomePage::Count;
      if (_page == HomePage::RECENT) {
        _task->showAlert("Recent adverts", 800);
      }
      return true;
    }
#ifdef BLE_PIN_CODE
    if (c == KEY_ENTER && _page == HomePage::BLUETOOTH) {
      if (_task->isSerialEnabled()) {  // toggle Bluetooth on/off
        _task->disableSerial();
      } else {
        _task->enableSerial();
      }
      return true;
    }
#endif
    if (c == KEY_ENTER && _page == HomePage::ADVERT) {
      _task->notify(UIEventType::ack);
      if (the_mesh.advert()) {
        _task->showAlert("Advert sent!", 1000);
      } else {
        _task->showAlert("Advert failed..", 1000);
      }
      return true;
    }
    if (c == KEY_ENTER && _page == HomePage::RECENT) {
      // Recent Adverts page: open the full Last Heard list. On the watch this
      // is the long press promised by the page's footer hint; the bottom-area
      // tap route in main.cpp remains as well.
      _task->gotoLastHeardScreen();
      return true;
    }
#if ENV_INCLUDE_GPS == 1
    if (c == KEY_ENTER && _page == HomePage::GPS) {
      _task->toggleGPS();
      return true;
    }
    if (c == 'u' && _page == HomePage::GPS) {
      _editing_utc = true;
      _saved_utc_offset = _node_prefs->utc_offset_hours;
      return true;
    }
#endif
#if UI_SENSORS_PAGE == 1
    if (c == KEY_ENTER && _page == HomePage::SENSORS) {
      _task->toggleGPS();
      next_sensors_refresh=0;
      return true;
    }
#endif
    return false;
  }
};

// MsgPreviewScreen removed — all platforms now use toast alerts for new messages

// ==========================================================================
// Lock Screen — T5S3 and T-Deck Pro
// Big clock, battery %, unread message count.
// T5S3: Long press boot button to lock/unlock. Touch disabled while locked.
// T-Deck Pro: Double-press boot button to lock/unlock. Touch+keyboard disabled.
// ==========================================================================
#if defined(MECK_TWATCH)
// Watch lock/clock screen: big HH:MM plus a day+date line, shown when the
// display is woken (by raise-to-wake or a tap) after the idle timeout.
class ClockScreen : public UIScreen {
  UITask* _task;
  mesh::RTCClock* _rtc;
  NodePrefs* _node_prefs;
public:
  ClockScreen(UITask* task, mesh::RTCClock* rtc, NodePrefs* node_prefs)
    : _task(task), _rtc(rtc), _node_prefs(node_prefs) { }

  int render(DisplayDriver& display) override {
    uint32_t now = _rtc->getCurrentTime();
    char buf[24];
    display.setColor(DisplayDriver::LIGHT);

    // tiny daily step count, above the clock
    {
      char sbuf[20];
      snprintf(sbuf, sizeof(sbuf), "%u steps", (unsigned)_task->getTodaySteps());
      display.setColor(DisplayDriver::GREEN);   // muted grey on the watch palette
      display.setTextSize(1);
      display.drawTextCentered(display.width() / 2, 6, sbuf);
      display.setColor(DisplayDriver::LIGHT);   // restore for the clock
    }

    // big clock
    if (now > 1700000000) {  // valid timestamp (after ~Nov 2023)
      int32_t local = (int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600);
      int hrs = (local / 3600) % 24;
      if (hrs < 0) hrs += 24;
      int mins = (local / 60) % 60;
      if (mins < 0) mins += 60;
      sprintf(buf, "%02d:%02d", hrs, mins);
    } else {
      strcpy(buf, "--:--");
    }
    ((LGFXDisplay*)&display)->printClockFont(display.width() / 2, display.height() / 2 - 30, buf);

    // day + date line below the clock
    if (now > 1700000000) {
      time_t local = (time_t)now + (time_t)_node_prefs->utc_offset_hours * 3600;
      struct tm tmv;
      gmtime_r(&local, &tmv);
      static const char* const days[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
      static const char* const mons[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                         "Jul","Aug","Sep","Oct","Nov","Dec"};
      sprintf(buf, "%s %d %s", days[tmv.tm_wday], tmv.tm_mday, mons[tmv.tm_mon]);
      display.setTextSize(2);
      display.setColor(DisplayDriver::GREEN);  // light grey on the watch palette
      display.drawTextCentered(display.width() / 2, display.height() / 2 + 12, buf);
      display.setColor(DisplayDriver::LIGHT);  // restore for the battery line
    }

    // battery % and unread count
    int pct = (int)_task->getBatteryPercent();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    sprintf(buf, "%d%% | %d unread", pct, _task->getUnreadMsgCount());
    display.setTextSize(1);
    display.drawTextCentered(display.width() / 2, display.height() / 2 + 38, buf);

    return 1000;  // refresh about once a second
  }

  bool handleInput(char c) override {
#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
    // No-maps Plus: the clock face is the resting screen. Taps and the boot
    // button do not dismiss it; only the PWR key (polled in UITask::loop)
    // goes to the home UI.
    (void)c;
#else
    _task->gotoHomeScreen();  // any input dismisses the clock screen back to the tiles
#endif
    return true;
  }
};

// Steps screen: big daily step count in the clock font. Opened by long-pressing
// the Steps home tile; any tap dismisses back to the tiles.
class StepsScreen : public UIScreen {
  UITask* _task;
public:
  StepsScreen(UITask* task) : _task(task) { }

  int render(DisplayDriver& display) override {
    display.setColor(DisplayDriver::LIGHT);
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", (unsigned)_task->getTodaySteps());
    ((LGFXDisplay*)&display)->printClockFont(display.width() / 2, display.height() / 2 - 18, buf);
    return 1000;
  }

  bool handleInput(char c) override {
    if (c == KEY_ENTER) {              // touch long-press, or the S3's PWR key
      _task->gotoStepsHistoryScreen();
      return true;
    }
    _task->gotoHomeScreen();
    return true;
  }
};

#if defined(MECK_HR_MONITOR)
// Heart rate: the latest reading from a Bluetooth heart rate monitor as one
// big red number, with a status line underneath. A long-press (the 'h' key from
// main.cpp) stops the receiver, or starts it again once stopped. Any other input
// returns home; a running receiver keeps going, so the reading stays in the
// home header.
class HeartRateScreen : public UIScreen {
  UITask* _task;
public:
  HeartRateScreen(UITask* task) : _task(task) { }

  int render(DisplayDriver& display) override {
    LGFXDisplay* lcd = (LGFXDisplay*)&display;
    char buf[8];
    int bpm = WatchHR::bpm();
    if (bpm > 0) snprintf(buf, sizeof(buf), "%d", bpm);
    else         strcpy(buf, "--");
    lcd->setRawColor(0xF800);
    lcd->printClockFont(display.width() / 2, display.height() / 2 - 18, buf);

    display.setColor(DisplayDriver::LIGHT);
    display.setTextSize(1);
    if (WatchHR::isStopped()) {
      display.drawTextCentered(display.width() / 2, display.height() - 28, "Stopped");
      display.drawTextCentered(display.width() / 2, display.height() - 16, "Hold to start");
      return 1000;
    }
    const char* status = "";
    switch (WatchHR::state()) {
      case WatchHR::HR_OFF:        status = "Starting";   break;
      case WatchHR::HR_SCANNING:   status = "Searching";  break;
      case WatchHR::HR_CONNECTING: status = "Connecting"; break;
      case WatchHR::HR_CONNECTED:  status = WatchHR::deviceName(); break;
      case WatchHR::HR_LOST:       status = "Signal lost"; break;
      case WatchHR::HR_STOPPED:    status = "Stopped";    break;
    }
    display.drawTextCentered(display.width() / 2, display.height() - 28, "bpm");
    display.drawTextCentered(display.width() / 2, display.height() - 16, status);
    return 1000;
  }

  bool handleInput(char c) override {
    if (c == 'h') {   // long-press: stop, or start again once stopped
      if (WatchHR::isStopped()) WatchHR::resume();
      else                      WatchHR::stop();
      _task->forceRefresh();
      return true;
    }
    _task->gotoHomeScreen();
    return true;
  }
};
#endif

// Steps history: today plus the previous six days, as labelled bars. Reached by
// long-pressing the steps screen. Any input returns to the steps screen.
class StepsHistoryScreen : public UIScreen {
  UITask* _task;
  mesh::RTCClock* _rtc;
  NodePrefs* _node_prefs;

  static const char* dowShort(int dow) {
    static const char* names[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    return (dow >= 0 && dow < 7) ? names[dow] : "??";
  }

public:
  StepsHistoryScreen(UITask* task, mesh::RTCClock* rtc, NodePrefs* node_prefs)
    : _task(task), _rtc(rtc), _node_prefs(node_prefs) {}

  int render(DisplayDriver& display) override {
    LGFXDisplay* d = (LGFXDisplay*)&display;
    const int W = display.width();

    display.setColor(DisplayDriver::LIGHT);
    display.setTextSize(1);
    display.drawTextCentered(W / 2, 3, "Last 7 days");

    uint32_t vals[7];
    uint32_t maxv = 1;
    for (int i = 0; i < 7; i++) {
      vals[i] = _task->getStepHistory(i);
      if (vals[i] > maxv) maxv = vals[i];
    }

    // Weekday of today, from the local day-of-epoch (1970-01-01 was a Thursday).
    int todayDow = -1;
    uint32_t now = _rtc->getCurrentTime();
    if (now > 1700000000) {
      int32_t localDay = ((int32_t)now + ((int32_t)_node_prefs->utc_offset_hours * 3600)) / 86400;
      todayDow = (int)((localDay + 4) % 7);
    }

    char buf[12];
    for (int i = 0; i < 7; i++) {
      int y = 16 + i * 14;
      int barW = (int)(((uint64_t)(W - 6) * vals[i]) / maxv);
      if (barW < 2) barW = 2;

      // fillRoundRectRaw: the plain fillRoundRect forwards the stored int
      // colour, which LovyanGFX reads as RGB888 -- these RGB565 values then
      // land near-black and the bars vanish. Today in the tile blue.
      d->fillRoundRectRaw(3, y, barW, 12, 2, (i == 0) ? 0x231D : 0x18C5);

      const char* label = "-";
      if (i == 0) label = "Today";
      else if (todayDow >= 0) label = dowShort((todayDow - i + 14) % 7);

      d->setRawColor(0xFFFF);
      d->printSmallFont(6, y + 8, label);
      snprintf(buf, sizeof(buf), "%lu", (unsigned long)vals[i]);
      d->printSmallFont(W - 4 - d->smallTextWidth(buf), y + 8, buf);
    }
    return 1000;
  }

  bool handleInput(char c) override {
    _task->gotoStepsScreen();
    return true;
  }
};
#endif


void UITask::begin(DisplayDriver* display, SensorManager* sensors, NodePrefs* node_prefs) {
  _display = display;
  _sensors = sensors;
  _auto_off = millis() + AUTO_OFF_MILLIS;

#if (defined(PIN_USER_BTN) || defined(MECK_PMU_BUTTON))
  user_btn.begin();
#endif
#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
  pwr_btn.begin();
#endif
#if defined(PIN_USER_BTN_ANA)
  analog_btn.begin();
#endif

  _node_prefs = node_prefs;

  // Initialize message dedup ring buffer
  memset(_dedup, 0, sizeof(_dedup));
  _dedupIdx = 0;

  // Allocate per-contact DM unread tracking (PSRAM if available)
#if defined(ESP32) && defined(BOARD_HAS_PSRAM)
  _dmUnread = (uint8_t*)ps_calloc(MAX_CONTACTS, sizeof(uint8_t));
#else
  _dmUnread = new uint8_t[MAX_CONTACTS]();
#endif

#if ENV_INCLUDE_GPS == 1
  // Apply GPS preferences from stored prefs
  if (_sensors != NULL && _node_prefs != NULL) {
    _sensors->setSettingValue("gps", _node_prefs->gps_enabled ? "1" : "0");
    if (_node_prefs->gps_interval > 0) {
      char interval_str[12];  // Max: 24 hours = 86400 seconds (5 digits + null)
      sprintf(interval_str, "%u", _node_prefs->gps_interval);
      _sensors->setSettingValue("gps_interval", interval_str);
    }
  }
#endif

  if (_display != NULL) {
    _display->turnOn();
  }

#ifdef PIN_BUZZER
  buzzer.begin();
  buzzer.quiet(_node_prefs->buzzer_quiet);
#endif

#ifdef PIN_VIBRATION
  vibration.begin();
#endif

  // Keyboard backlight for message flash notifications
#ifdef KB_BL_PIN
  pinMode(KB_BL_PIN, OUTPUT);
  digitalWrite(KB_BL_PIN, LOW);
#endif


  ui_started_at = millis();
  _alert_expiry = 0;

  splash = new SplashScreen(this);
  home = new HomeScreen(this, &rtc_clock, sensors, node_prefs);
  channel_screen = new ChannelScreen(this, &rtc_clock);
  ((ChannelScreen*)channel_screen)->setDMUnreadPtr(_dmUnread);
  channel_picker_screen = new ChannelPickerScreen(this);
  ((ChannelPickerScreen*)channel_picker_screen)->setChannelScreen((ChannelScreen*)channel_screen);
  contacts_screen = new ContactsScreen(this, &rtc_clock);
  ((ContactsScreen*)contacts_screen)->setDMUnreadPtr(_dmUnread);
  text_reader = new TextReaderScreen(this, node_prefs);
  notes_screen = new NotesScreen(this, node_prefs);
  settings_screen = new SettingsScreen(this, &rtc_clock, node_prefs);
  repeater_admin = nullptr;  // Lazy-initialized on first use to preserve heap for audio
  path_editor = nullptr;     // Lazy-initialized on first use from contacts screen
  discovery_screen = new DiscoveryScreen(this, &rtc_clock);
  last_heard_screen = new LastHeardScreen(&rtc_clock);
  rxlog_screen = new RxLogScreen(this, &rtc_clock);
  trace_screen = new TraceScreen(this, &rtc_clock);
  games_menu_screen = new GamesMenuScreen(this);
  snake_screen = new SnakeScreen(this, &rtc_clock);
  minesweeper_screen = new MinesweeperScreen(this);
  gbc_screen = new WatchGBCScreen(this);
#if defined(MECK_TWATCH)
  lock_screen = new ClockScreen(this, &rtc_clock, node_prefs);
  steps_screen = new StepsScreen(this);
  steps_history_screen = new StepsHistoryScreen(this, &rtc_clock, node_prefs);
  // LittleFS ("/maps" partition) is mounted in setup() before UITask::begin().
  loadSteps();
#endif
#if defined(MECK_TWATCH)
  // LittleFS ("/maps" partition) is mounted in setup() before UITask::begin().
  watch_notes_screen = new WatchNotesScreen(this, &rtc_clock, node_prefs);
  watch_channel_cfg_screen = new WatchChannelConfigScreen(this, node_prefs);
#endif
#if defined(MECK_WATCH_VOICE)
  // Created at boot so incoming voice notes are received before the screen
  // is ever opened. Its notes live under /voice on the same LittleFS.
  watch_voice_screen = new WatchVoiceScreen(this, &rtc_clock, node_prefs);
#endif
#if defined(MECK_HR_MONITOR)
  // Screen only: Bluetooth stays off until the Heart tile is first opened.
  heart_screen = new HeartRateScreen(this);
#endif
#ifdef TWATCH_COMPOSE_ENABLED
  tw_picker   = new TWatchChannelPicker(_display);
  tw_channel  = new TWatchChannelScreen(_display);
  tw_keyboard = new TWatchKeyboardScreen(_display);
  ((TWatchChannelPicker*)tw_picker)->setStore((ChannelScreen*)channel_screen);
  ((TWatchChannelScreen*)tw_channel)->setStore((ChannelScreen*)channel_screen);
#endif
  audiobook_screen = nullptr;  // Created and assigned from main.cpp if audio hardware present
#if defined(MECK_TWATCH) && HAS_GPS && !defined(MECK_NO_MAPS)
  map_screen = new WatchMapScreen(this);
#else
  map_screen = nullptr;
#endif


  // Apply saved dark mode preference (both T-Deck Pro and T5S3)

  setCurrScreen(splash);
}

void UITask::showAlert(const char* text, int duration_millis) {
  strcpy(_alert, text);
  _alert_expiry = millis() + duration_millis;
  _next_refresh = millis() + 100;  // trigger re-render to show updated text
}

// Synchronous toast for long blocking operations (slot-switch saves): the
// normal alert renders on the next loop pass, which never comes while the
// caller is blocking, so this draws a complete frame immediately.
void UITask::showBlockingToast(const char* line1, const char* line2) {
  if (_display == NULL) return;
  _display->startFrame();
  int W = _display->width();
  int bh = (line2 != NULL) ? 44 : 30;
  int by = (_display->height() - bh) / 2;
  _display->setColor(DisplayDriver::DARK);
  _display->fillRect(4, by, W - 8, bh);
  _display->setColor(DisplayDriver::LIGHT);
  _display->drawRect(4, by, W - 8, bh);
  _display->setTextSize(1);
  _display->drawTextCentered(W / 2, by + 8, line1);
  if (line2 != NULL) _display->drawTextCentered(W / 2, by + 24, line2);
  _display->endFrame();
}

void UITask::showBootHint(bool immediate) {
  if (immediate) {
    // Activate now — used when hint should overlay the current screen (e.g. onboarding)
    _hintActive = true;
    _hintExpiry = millis() + 8000;  // 8 seconds auto-dismiss
    _pendingBootHint = false;
    _next_refresh = millis() + 100;
    Serial.println("[UI] Boot hint activated (immediate)");
  } else {
    // Defer until after splash screen — actual activation happens in gotoHomeScreen()
    _pendingBootHint = true;
    Serial.println("[UI] Boot hint pending (will show after splash)");
  }
}

void UITask::dismissBootHint() {
  if (!_hintActive) return;
  _hintActive = false;
  _hintExpiry = 0;
  // Persist so hint never shows again
  if (_node_prefs) {
    _node_prefs->hint_shown = 1;
    the_mesh.savePrefs();
  }
  _next_refresh = millis() + 100;
  Serial.println("[UI] Boot hint dismissed");
}

void UITask::notify(UIEventType t) {
  // Per-channel notification gating: if the last message was from a
  // muted channel (or mentions-only without an @mention), suppress
  // buzzer and vibration.  Ack events are never suppressed.
  if (s_lastMsgSuppressed && t != UIEventType::ack) {
    s_lastMsgSuppressed = false;  // Consume the flag
    return;
  }
  s_lastMsgSuppressed = false;

#if defined(PIN_BUZZER)
switch(t){
  case UIEventType::contactMessage:
    // gemini's pick
    buzzer.play("MsgRcv3:d=4,o=6,b=200:32e,32g,32b,16c7");
    break;
  case UIEventType::channelMessage:
    buzzer.play("kerplop:d=16,o=6,b=120:32g#,32c#");
    break;
  case UIEventType::ack:
    buzzer.play("ack:d=32,o=8,b=120:c");
    break;
  case UIEventType::roomMessage:
  case UIEventType::newContactMessage:
  case UIEventType::none:
  default:
    break;
}
#endif

#ifdef PIN_VIBRATION
  // Trigger vibration for all UI events except none
  if (t != UIEventType::none) {
    vibration.trigger();
  }
#endif
}


void UITask::msgRead(int msgcount) {
  _msgcount = msgcount;
}

void UITask::newMsg(uint8_t path_len, const char* from_name, const char* text, int msgcount,
                    const uint8_t* path, int8_t snr, uint8_t scope_idx) {
  _msgcount = msgcount;

  // --- Dedup: suppress retry spam (same sender + text within 60s) ---
  uint32_t nameH = simpleHash(from_name);
  uint32_t textH = simpleHash(text);
  unsigned long now = millis();
  for (int i = 0; i < MSG_DEDUP_SIZE; i++) {
    if (_dedup[i].name_hash == nameH && _dedup[i].text_hash == textH &&
        (now - _dedup[i].millis) < MSG_DEDUP_WINDOW_MS) {
      // Duplicate — suppress UI notification but still queued for BLE sync
      Serial.println("[Dedup] Suppressed duplicate");
      return;
    }
  }
  // Record this message in the dedup ring
  _dedup[_dedupIdx].name_hash = nameH;
  _dedup[_dedupIdx].text_hash = textH;
  _dedup[_dedupIdx].millis = now;
  _dedupIdx = (_dedupIdx + 1) % MSG_DEDUP_SIZE;

  // Determine channel index by looking up the channel name
  // For channel messages, from_name is the channel name
  // For contact messages, from_name is the contact name (channel_idx = 0xFF)
  uint8_t channel_idx = 0xFF;  // Default: unknown/contact message
  for (uint8_t i = 0; i < MAX_GROUP_CHANNELS; i++) {
    ChannelDetails ch;
    if (the_mesh.getChannel(i, ch) && strcmp(ch.name, from_name) == 0) {
      channel_idx = i;
      break;
    }
  }

  // --- Per-channel notification preference check ---
  // Determines whether to suppress toast, buzzer, keyboard flash, vibration,
  // display wake, and unread counter for this message.  Messages are ALWAYS
  // stored in history regardless -- only alerts and unread badges are gated.
  bool suppressNotif = false;
  {
    int notifSlot = (channel_idx == 0xFF) ? DM_NOTIF_SLOT : (int)channel_idx;
    if (notifSlot >= 0 && notifSlot < (int)sizeof(_node_prefs->channel_notif)) {
      uint8_t pref = _node_prefs->channel_notif[notifSlot];
      if (pref == NOTIF_NONE) {
        suppressNotif = true;
      } else if (pref == NOTIF_MENTIONS) {
        // Check for @nodename or @[nodename] in message text (case-insensitive).
        // MeshCore companion app sends mentions as @[node name] with brackets.
        suppressNotif = true;  // Suppress unless mention found
        if (_node_prefs->node_name[0] != '\0') {
          char tagPlain[36];
          char tagBracket[38];
          snprintf(tagPlain, sizeof(tagPlain), "@%s", _node_prefs->node_name);
          snprintf(tagBracket, sizeof(tagBracket), "@[%s]", _node_prefs->node_name);
          int lenPlain = strlen(tagPlain);
          int lenBracket = strlen(tagBracket);
          const char* p = text;
          while (*p) {
            if (strncasecmp(p, tagBracket, lenBracket) == 0 ||
                strncasecmp(p, tagPlain, lenPlain) == 0) {
              suppressNotif = false;  // Mentioned -- notify
              break;
            }
            p++;
          }
        }
      }
    }
  }
  // Set the flag for notify() which is called immediately after newMsg().
  // If a custom notification tone is assigned and notifications are active,
  // request MP3 playback and suppress the RTTTL buzzer so they don't overlap.
  {
  s_lastMsgSuppressed = suppressNotif;
  }

  // Add to channel history screen with channel index, path data, and SNR
  // For DMs (channel_idx == 0xFF):
  //   - Regular DMs: prefix text with sender name ("NodeName: hello")
  //   - Room server messages: text already contains "OriginalSender: message",
  //     don't double-prefix. Tag with room server name for conversation filtering.
  bool isRoomMsg = false;
  if (channel_idx == 0xFF) {
    // Check if sender is a room server
    uint32_t numContacts = the_mesh.getNumContacts();
    ContactInfo senderContact;
    for (uint32_t ci = 0; ci < numContacts; ci++) {
      if (the_mesh.getContactByIdx(ci, senderContact) && strcmp(senderContact.name, from_name) == 0) {
        if (senderContact.type == ADV_TYPE_ROOM) isRoomMsg = true;
        break;
      }
    }

    if (isRoomMsg) {
      // Room server: text already has "Poster: message" format — store as-is
      // Tag with room server name for conversation filtering
      ((ChannelScreen *) channel_screen)->addMessage(channel_idx, path_len, from_name, text, path, snr, from_name, suppressNotif);
    } else {
      // Regular DM: prefix with sender name
      char dmFormatted[CHANNEL_MSG_TEXT_LEN];
      snprintf(dmFormatted, sizeof(dmFormatted), "%s: %s", from_name, text);
      ((ChannelScreen *) channel_screen)->addMessage(channel_idx, path_len, from_name, dmFormatted, path, snr, nullptr, suppressNotif);
    }
  } else {
    ((ChannelScreen *) channel_screen)->addMessage(channel_idx, path_len, from_name, text, path, snr, nullptr, suppressNotif, scope_idx);
  }
  
  // If user is currently viewing this channel on the device, or companion
  // app is connected (they'll see it there), mark as read immediately
  if ((isOnChannelScreen() && 
      ((ChannelScreen *) channel_screen)->getViewChannelIdx() == channel_idx) ||
#ifdef TWATCH_COMPOSE_ENABLED
      (curr == tw_channel &&
      ((TWatchChannelScreen*)tw_channel)->getChannelIdx() == channel_idx) ||
#endif
      hasConnection()) {
    ((ChannelScreen *) channel_screen)->markChannelRead(channel_idx);
  }

  // Per-contact DM unread tracking: find contact index by name
  // Skip increment when companion app is connected (user sees DMs there)
  if (channel_idx == 0xFF && _dmUnread && !hasConnection()) {
    uint32_t numContacts = the_mesh.getNumContacts();
    ContactInfo contact;
    for (uint32_t ci = 0; ci < numContacts; ci++) {
      if (the_mesh.getContactByIdx(ci, contact) && strcmp(contact.name, from_name) == 0) {
        if (_dmUnread[ci] < 255) _dmUnread[ci]++;
        break;
      }
    }
  }

  // Don't interrupt user with popup - just show brief notification
  // Messages are stored in channel history, accessible via tile/key
  // Suppress toasts for room server messages (bulk sync would spam toasts)
  if (!isOnRepeaterAdmin() && !isRoomMsg && !suppressNotif) {
    char alertBuf[40];
    snprintf(alertBuf, sizeof(alertBuf), "New: %s", from_name);
    showAlert(alertBuf, 2000);
  }
  // Ensure picker badges update after toaster clears
  if (isOnChannelPickerScreen()) {
    forceRefresh();
  }

  if (_display != NULL && !suppressNotif) {
#if defined(MECK_TWATCH)
    // Watch: a new message must not wake the screen. The unread counter has
    // already been incremented above; leave the display asleep so the count
    // is only seen on the next tilt-wake to the clock screen. Only refresh
    // when the display is already on.
    if (_display->isOn()) {
      _auto_off = millis() + AUTO_OFF_MILLIS;  // extend the auto-off timer
      if (isRoomMsg) {
        unsigned long earliest = millis() + 3000;  // At most one refresh per 3s during sync
        if (_next_refresh < earliest) _next_refresh = earliest;
      } else {
        _next_refresh = 100;  // trigger refresh
      }
    }
#else
    if (!_display->isOn() && !hasConnection()) {
      _display->turnOn();
    }
    if (_display->isOn()) {
    _auto_off = millis() + AUTO_OFF_MILLIS;  // extend the auto-off timer
    // Throttle refresh during room sync — batch messages instead of 648ms render per msg
    if (isRoomMsg) {
      unsigned long earliest = millis() + 3000;  // At most one refresh per 3s during sync
      if (_next_refresh < earliest) _next_refresh = earliest;
    } else {
      _next_refresh = 100;  // trigger refresh
    }
    }
#endif
  }

  // Keyboard flash notification (suppress for room sync and muted channels)
#ifdef KB_BL_PIN
  if (_node_prefs->kb_flash_notify && !isRoomMsg && !suppressNotif) {
    kbBacklightFlashWrite(true);
    _kb_flash_off_at = millis() + 200;  // 200ms flash
  }
#endif
}

void UITask::userLedHandler() {
#ifdef PIN_STATUS_LED
  int cur_time = millis();
  if (cur_time > next_led_change) {
    if (led_state == 0) {
      led_state = 1;
      if (_msgcount > 0) {
        last_led_increment = LED_ON_MSG_MILLIS;
      } else {
        last_led_increment = LED_ON_MILLIS;
      }
      next_led_change = cur_time + last_led_increment;
    } else {
      led_state = 0;
      next_led_change = cur_time + LED_CYCLE_MILLIS - last_led_increment;
    }
    digitalWrite(PIN_STATUS_LED, led_state == LED_STATE_ON);
  }
#endif
}

void UITask::setCurrScreen(UIScreen* c) {
  curr = c;
  _alert_expiry = 0;  // Dismiss any active toast — prevents stale overlay from
                       // triggering extra 644ms e-ink refreshes on the new screen
  if (_hintActive) dismissBootHint();  // Dismiss hint when navigating away
  _next_refresh = 100;
}

/*
  hardware-agnostic pre-shutdown activity should be done here
*/
void UITask::shutdown(bool restart){

  #ifdef PIN_BUZZER
  /* note: we have a choice here -
     we can do a blocking buzzer.loop() with non-deterministic consequences
     or we can set a flag and delay the shutdown for a couple of seconds
     while a non-blocking buzzer.loop() plays out in UITask::loop()
  */
  buzzer.shutdown();
  uint32_t buzzer_timer = millis(); // fail-safe shutdown
  while (buzzer.isPlaying() && (millis() - 2500) < buzzer_timer)
    buzzer.loop();

  #endif // PIN_BUZZER

  if (restart) {
    _board->reboot();
  } else {
    // Disable BLE if active
    if (_serial != NULL && _serial->isEnabled()) {
      _serial->disable();
    }

    // Disable WiFi if active
    #if defined(WIFI_SSID) || defined(MECK_WIFI_COMPANION)
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
    #endif

    // Disable 4G modem if active

    // Disable GPS if active
    #if ENV_INCLUDE_GPS == 1
    {
      if (_sensors != NULL && _node_prefs != NULL && _node_prefs->gps_enabled) {
        _sensors->setSettingValue("gps", "0");
        #ifdef PIN_GPS_EN
          digitalWrite(PIN_GPS_EN, !GPS_EN_ACTIVE);
        #endif
      }
    }
    #endif

    // Power off LoRa radio, display, and board
    radio_driver.powerOff();
    _display->turnOff();

    // BQ25896 ship mode: disconnect battery from VSYS entirely.
    // Must happen BEFORE _board->powerOff() cuts PIN_PERF_POWERON
    // (I2C pull-ups need VDD3V3 to complete the transaction).
    // TI recommends: set BATFET_DLY=1 first, then BATFET_DIS=1 as
    // the last I2C write to avoid bricking the I2C state machine.
    // After tSM_DLY (~10-15s) the BATFET opens during deep sleep.
    // Wake: USB-C plug-in only (no reset button -- no power to ESP32).
    #if   defined(I2C_ADDR_BQ25896)
    if (_full_poweroff) {
      Wire.beginTransmission(I2C_ADDR_BQ25896);
      Wire.write(0x09);
      Wire.endTransmission(false);
      Wire.requestFrom((uint8_t)I2C_ADDR_BQ25896, (uint8_t)1);
      uint8_t reg09 = Wire.read();

      // Step 1: set BATFET_DLY=1 (bit 3) for safe I2C completion
      Wire.beginTransmission(I2C_ADDR_BQ25896);
      Wire.write(0x09);
      Wire.write(reg09 | 0x08);  // BATFET_DLY = bit 3
      Wire.endTransmission();

      // Step 2: set BATFET_DIS=1 (bit 5) -- MUST be the last I2C write
      Wire.beginTransmission(I2C_ADDR_BQ25896);
      Wire.write(0x09);
      Wire.write(reg09 | 0x28);  // BATFET_DIS (0x20) | BATFET_DLY (0x08)
      Wire.endTransmission();
    }
    #endif

    _board->powerOff();
  }
}

bool UITask::isButtonPressed() const {
#if (defined(PIN_USER_BTN) || defined(MECK_PMU_BUTTON))
  return user_btn.isPressed();
#else
  return false;
#endif
}

void UITask::loop() {
  char c = 0;
#if defined(MECK_TWATCH)
  // TEMP power-debug probe: every 60s, log display state + board power stats.
  {
    static unsigned long _pwr_dbg_next = 0;
    if (millis() >= _pwr_dbg_next) {
      _pwr_dbg_next = millis() + 60000;
      Serial.printf("[PWR] uptime=%lus display=%s auto_off_in=%ldms\n",
                    millis() / 1000,
                    (_display && _display->isOn()) ? "ON" : "off",
                    (long)(_auto_off - millis()));
      board.printPowerDebug();
    }
  }
#endif
#if (defined(PIN_USER_BTN) || defined(MECK_PMU_BUTTON))
  int ev = user_btn.check();
  if (ev == BUTTON_EVENT_CLICK) {
#if   defined(MECK_PMU_BUTTON)
    // T-Watch S3: the only key is the AXP2101 PWRON, so a short press is the
    // sole button gesture available. It acts as enter/select/confirm (in the
    // contacts screen, that opens the path editor). A >=6s hold is a hardware
    // power-off and never reaches here.
    c = checkDisplayOn(KEY_ENTER);
    if (c && isOnContactsScreen()) {
      ContactsScreen* cs = (ContactsScreen*)getContactsScreen();
      if (cs) {
        int idx = cs->getSelectedContactIdx();
        if (idx >= 0) gotoPathEditor(idx);
      }
      c = 0;   // handled here; do not also pass Enter through
    }
#elif defined(LILYGO_TWATCH_S3_PLUS)
    // T-Watch S3 Plus: on the contacts screen the boot button opens the path
    // editor for the selected contact; elsewhere it wakes the display / KEY_NEXT.
    c = checkDisplayOn(KEY_NEXT);
    if (c && isOnContactsScreen()) {
      ContactsScreen* cs = (ContactsScreen*)getContactsScreen();
      if (cs) {
        int idx = cs->getSelectedContactIdx();
        if (idx >= 0) gotoPathEditor(idx);
      }
      c = 0;
    }
#else
    c = checkDisplayOn(KEY_NEXT);
#endif
  } else if (ev == BUTTON_EVENT_LONG_PRESS) {
    c = handleLongPress(KEY_ENTER);
  } else if (ev == BUTTON_EVENT_DOUBLE_CLICK) {
    c = handleDoubleClick(KEY_PREV);
  } else if (ev == BUTTON_EVENT_TRIPLE_CLICK) {
    c = handleTripleClick(KEY_SELECT);
  }
#endif
#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
  // Side PWR key (AXP2101 PWRON, polled). The clock face is the resting
  // screen: display off -> wake to the clock (press consumed); on the clock
  // -> home UI; any other screen -> back to the clock.
  {
    int pev = pwr_btn.check();
    if (pev == BUTTON_EVENT_CLICK) {
      if (_display == NULL || !_display->isOn()) {
        gotoClockScreen();
      } else if (curr == lock_screen) {
        gotoHomeScreen();
      } else {
        gotoClockScreen();
      }
    }
  }
#endif
#if defined(PIN_USER_BTN_ANA)
  if (abs(millis() - _analogue_pin_read_millis) > 10) {
    ev = analog_btn.check();
    if (ev == BUTTON_EVENT_CLICK) {
      c = checkDisplayOn(KEY_NEXT);
    } else if (ev == BUTTON_EVENT_LONG_PRESS) {
      c = handleLongPress(KEY_ENTER);
    } else if (ev == BUTTON_EVENT_DOUBLE_CLICK) {
      c = handleDoubleClick(KEY_PREV);
    } else if (ev == BUTTON_EVENT_TRIPLE_CLICK) {
      c = handleTripleClick(KEY_SELECT);
    }
    _analogue_pin_read_millis = millis();
  }
#endif
#if defined(BACKLIGHT_BTN)
  if (millis() > next_backlight_btn_check) {
    bool touch_state = digitalRead(PIN_BUTTON2);
#if defined(DISP_BACKLIGHT)
    digitalWrite(DISP_BACKLIGHT, !touch_state);
#elif defined(EXP_PIN_BACKLIGHT)
    expander.digitalWrite(EXP_PIN_BACKLIGHT, !touch_state);
#endif
    next_backlight_btn_check = millis() + 300;
  }
#endif

  if (c != 0 && curr) {
    // Dismiss boot hint on any button input (boot button on T5S3)
    if (_hintActive) {
      dismissBootHint();
      c = 0;  // Consume the press
    }
  }

  if (c != 0 && curr) {
    curr->handleInput(c);
    _auto_off = millis() + AUTO_OFF_MILLIS;   // extend auto-off timer
    _next_refresh = 100;  // trigger refresh
  }

  userLedHandler();

  // Turn off keyboard flash after timeout
#ifdef KB_BL_PIN
  if (_kb_flash_off_at && millis() >= _kb_flash_off_at) {
    kbBacklightFlashWrite(false);
    _kb_flash_off_at = 0;
  }
#endif

  // Incoming call LED flash — rapid repeated pulse while ringing

#ifdef PIN_BUZZER
  if (buzzer.isPlaying())  buzzer.loop();
#endif


if (curr) curr->poll();

#ifdef TWATCH_COMPOSE_ENABLED
  // Channel picker -> channel screen (long-press select) / exit
  if (curr == tw_picker) {
    TWatchChannelPicker* picker = (TWatchChannelPicker*)tw_picker;
    if (picker->isConfirmed()) {
      if (picker->getSelectedChannelIdx() == 0xFF) {
        // DMs pseudo-row: open the DM inbox on the shared channel screen
        picker->acknowledgeConfirm();
        gotoDMTab();
      } else {
        ((TWatchChannelScreen*)tw_channel)->setSelfName(the_mesh.getNodePrefs()->node_name);
        ((TWatchChannelScreen*)tw_channel)->activate(picker->getSelectedChannelIdx(),
                                                     picker->getSelectedChannelName());
        setCurrScreen(tw_channel);
        picker->acknowledgeConfirm();
      }
    }
    if (picker->wantsExit()) {
      picker->acknowledgeExit();
      gotoHomeScreen();
    }
  }
  // Channel screen -> keyboard (compose bar tap) / exit
  else if (curr == tw_channel) {
    TWatchChannelScreen* cs = (TWatchChannelScreen*)tw_channel;
    if (cs->wantsCompose()) {
      cs->acknowledgeCompose();
      ((TWatchKeyboardScreen*)tw_keyboard)->activate(cs->getChannelIdx(), cs->getChannelName());
      if (cs->replyPrefill()[0]) {
        // Path-overlay Reply: prefill "@[sender] " (same setInitialText
        // mechanism as the settings keyboard; activate() cleared the buffer).
        ((TWatchKeyboardScreen*)tw_keyboard)->setInitialText(cs->replyPrefill());
        cs->clearReplyPrefill();
      }
      setCurrScreen(tw_keyboard);
    }
    int resendN;
    if (cs->consumeResendRequest(&resendN)) {
      // Path-overlay Send Again: retransmit the stored text as a new message
      // through the same send path as the composer.
      const char* rtext = cs->resendTextFor(resendN);
      ChannelDetails ch;
      if (rtext && rtext[0] && the_mesh.getChannel(cs->getChannelIdx(), ch)) {
        uint32_t ts = rtc_clock.getCurrentTime();
        the_mesh.sendGroupMessage(ts, ch.channel, the_mesh.getNodeName(),
                                  rtext, strlen(rtext));
        showAlert("Sent again", 800);
        addSentChannelMessage(cs->getChannelIdx(), the_mesh.getNodePrefs()->node_name, rtext);
      }
    }
    if (cs->wantsExit()) {
      cs->acknowledgeExit();
      gotoHomeScreen();
    }
  }
  // Keyboard -> send on channel (returns to channel screen) / exit
  else if (curr == tw_keyboard) {
    TWatchKeyboardScreen* kb = (TWatchKeyboardScreen*)tw_keyboard;
    if (kb->wantsExit()) {
      kb->acknowledgeExit();
      gotoHomeScreen();
    }
    if (kb->consumeCannedEmptyAlert()) {
      showAlert("No canned messages", 1200);
    }
    const char* sendText = nullptr;
    if (kb->consumeSendRequest(&sendText) && sendText) {
      TWatchKeyboardScreen::Purpose purpose = kb->getPurpose();
      int ctxIdx = kb->getContextIdx();
      if (purpose == TWatchKeyboardScreen::TWKB_CHANNEL) {
        ChannelDetails ch;
        if (the_mesh.getChannel(kb->getChannelIdx(), ch)) {
          uint32_t ts = rtc_clock.getCurrentTime();
          the_mesh.sendGroupMessage(ts, ch.channel, the_mesh.getNodeName(),
                                    sendText, strlen(sendText));
          showAlert("Sent!", 800);
          addSentChannelMessage(kb->getChannelIdx(), the_mesh.getNodePrefs()->node_name, sendText);
        }
        kb->clearOutBuf();
        setCurrScreen(tw_channel);
      } else if (purpose == TWatchKeyboardScreen::TWKB_DM) {
        bool dmSuccess = false;
        uint32_t sendRef = 0;
        uint8_t sendTotal = 0;
        if (strlen(sendText) > 0 &&
            the_mesh.uiSendDirectMessage((uint32_t)ctxIdx, sendText, &sendRef, &sendTotal)) {
          ContactInfo dmRecipient;
          if (the_mesh.getContactByIdx(ctxIdx, dmRecipient)) {
            addSentDM(dmRecipient.name, the_mesh.getNodePrefs()->node_name, sendText,
                      sendRef, sendTotal);
          }
          dmSuccess = true;
        }
        kb->clearOutBuf();
        ContactInfo dmContact;
        if (the_mesh.getContactByIdx(ctxIdx, dmContact)) {
          gotoDMConversation(dmContact.name, ctxIdx, 0);
        } else {
          gotoHomeScreen();
        }
        showAlert(dmSuccess ? "DM sent!" : "DM failed!", 1500);
      } else if (purpose == TWatchKeyboardScreen::TWKB_PATH) {
        PathEditorScreen* pe = (PathEditorScreen*)getPathEditorScreen();
        const char* perr = pe ? pe->applyComposedPath(sendText) : "No editor";
        kb->clearOutBuf();
        if (path_editor) setCurrScreen(path_editor);
        else gotoHomeScreen();
        if (perr) showAlert(perr, 1500);
      } else if (purpose == TWatchKeyboardScreen::TWKB_NOTE) {
        WatchNotesScreen* wn = (WatchNotesScreen*)watch_notes_screen;
        const char* nerr = wn ? wn->applyComposedNote(sendText) : "No notes";
        kb->clearOutBuf();
        if (watch_notes_screen) setCurrScreen(watch_notes_screen);
        else gotoHomeScreen();
        if (nerr) showAlert(nerr, 1200);
      } else if (purpose == TWatchKeyboardScreen::TWKB_SCOPE) {
        WatchChannelConfigScreen* wc = (WatchChannelConfigScreen*)watch_channel_cfg_screen;
        // The same keyboard purpose serves both the scope edit and the
        // "+ Add Channel" row; the screen flags which one is pending.
        const char* serr = !wc ? "No channel cfg"
                         : wc->wantsAddChannel() ? wc->applyComposedNewChannel(sendText)
                         : wc->applyComposedScope(sendText);
        kb->clearOutBuf();
        if (watch_channel_cfg_screen) setCurrScreen(watch_channel_cfg_screen);
        else gotoHomeScreen();
        if (serr) showAlert(serr, 1200);
      } else if (purpose == TWatchKeyboardScreen::TWKB_TRACE_PATH) {
        TraceScreen* ts = (TraceScreen*)getTraceScreen();
        if (ts) ts->setTypedPath(sendText);
        kb->clearOutBuf();
        if (trace_screen) setCurrScreen(trace_screen);
        else gotoHomeScreen();
      } else if (purpose == TWatchKeyboardScreen::TWKB_SETTING) {
        SettingsScreen* ss = (SettingsScreen*)settings_screen;
        bool applied = ss ? ss->applyComposedField(sendText) : false;
        kb->clearOutBuf();
        if (settings_screen) setCurrScreen(settings_screen);
        else gotoHomeScreen();
        if (!applied) showAlert("Not applied", 1200);
        else {
          // Typed value was adjusted (clamped/snapped) by the commit path --
          // tell the user what was actually stored.
          char clampMsg[28];
          if (ss && ss->consumeClampAlert(clampMsg, sizeof(clampMsg))) {
            showAlert(clampMsg, 1200);
          }
        }
#ifdef MECK_WIFI_COMPANION
      } else if (purpose == TWatchKeyboardScreen::TWKB_WIFI_PASSWORD) {
        SettingsScreen* ss = (SettingsScreen*)settings_screen;
        if (ss) ss->submitWifiPassword(sendText);
        kb->clearOutBuf();
        if (settings_screen) setCurrScreen(settings_screen);
        else gotoHomeScreen();
#endif
      } else {  // TWKB_ADMIN_PASSWORD or TWKB_ADMIN_CLI
        RepeaterAdminScreen* admin = (RepeaterAdminScreen*)getRepeaterAdminScreen();
        if (admin) {
          for (int i = 0; sendText[i]; i++) admin->handleInput(sendText[i]);
          admin->handleInput('\r');
        }
        kb->clearOutBuf();
        if (repeater_admin) setCurrScreen(repeater_admin);
        else gotoHomeScreen();
      }
    }
  }
  else if (curr == path_editor && path_editor != nullptr) {
    PathEditorScreen* pe = (PathEditorScreen*)path_editor;
    if (pe->wantsKeyboard()) {
      pe->clearWantKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_PATH, pe->getContactIdx());
    }
  }
  else if (curr == watch_notes_screen && watch_notes_screen != nullptr) {
    WatchNotesScreen* wn = (WatchNotesScreen*)watch_notes_screen;
    if (wn->wantsKeyboard()) {
      wn->clearWantKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_NOTE, 0);
      if (wn->editPending()) {
        ((TWatchKeyboardScreen*)tw_keyboard)->setInitialText(wn->getEditText());
      }
    }
  }
  else if (curr == watch_channel_cfg_screen && watch_channel_cfg_screen != nullptr) {
    WatchChannelConfigScreen* wc = (WatchChannelConfigScreen*)watch_channel_cfg_screen;
    if (wc->wantsKeyboard()) {
      wc->clearWantKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_SCOPE, 0);
      ((TWatchKeyboardScreen*)tw_keyboard)->setInitialText(wc->getEditText());
    } else if (wc->wantsExit()) {
      wc->clearWantExit();
      gotoSettingsScreen();
    }
  }
  else if (curr == trace_screen && trace_screen != nullptr) {
    TraceScreen* ts = (TraceScreen*)trace_screen;
    if (ts->wantsKeyboard()) {
      ts->clearWantKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_TRACE_PATH, 0);
      ((TWatchKeyboardScreen*)tw_keyboard)->setInitialText(ts->getCurrentPathAsText());
    }
  }
  else if (curr == settings_screen && settings_screen != nullptr) {
    SettingsScreen* ss = (SettingsScreen*)settings_screen;
    if (ss->wantsKeyboard()) {
      ss->clearWantKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_SETTING, 0);
      ((TWatchKeyboardScreen*)tw_keyboard)->setInitialText(ss->getKbInitialText());
      // Default Region: an empty entry clears the region (reverts to unscoped),
      // so allow OK with an empty buffer for this row only.
      if (ss->isOnDefaultRegionRow()) {
        ((TWatchKeyboardScreen*)tw_keyboard)->setAllowEmptySend(true);
      }
      // Canned message slots: an empty entry clears the slot, so allow OK
      // with an empty buffer for these rows too.
      if (ss->isOnCannedSlotRow()) {
        ((TWatchKeyboardScreen*)tw_keyboard)->setAllowEmptySend(true);
      }
    }
#ifdef MECK_WIFI_COMPANION
    if (ss->wantsWifiPwKeyboard()) {
      ss->clearWantsWifiPwKeyboard();
      openTWatchKeyboard(TWatchKeyboardScreen::TWKB_WIFI_PASSWORD, 0);
    }
#endif
    if (ss->wantsWatchChannels()) {
      ss->clearWantsWatchChannels();
      if (watch_channel_cfg_screen) {
        ((WatchChannelConfigScreen*)watch_channel_cfg_screen)->enter();
        setCurrScreen(watch_channel_cfg_screen);
      }
    }
    // Touch activates rows via injectKey->handleInput, which bypasses the
    // main.cpp key handler that consumes this flag. Consume it here too so a
    // watch long-press opens the Rx Log (mirrors wantsWatchChannels above).
    if (ss->isRxLogRequested()) {
      ss->clearRxLogRequest();
      gotoRxLogScreen();
    }
    if (ss->wantsApplyRxDuty()) {
      ss->clearApplyRxDuty();
      radio_driver.setDutyCycleEnabled(ss->getRxDutyCycleEnabled());
    }
    if (ss->wantsApplyRxLevel()) {
      ss->clearApplyRxLevel();
      radio_driver.setDutyLevel(ss->getRxDutyLevel());
    }
  }
#endif

  if (_display != NULL && _display->isOn()) {
    if (millis() >= _next_refresh && curr) {
      // Defer display refresh while BLE is actively transferring contacts.
      // E-ink partial update blocks for ~820ms, stalling the BLE send queue
      // and adding ~1.6s of dead time to a full contact sync.
      if (_notifAudioActive) {
        _next_refresh = millis() + 200;  // Defer e-ink refresh during notif tone (SPI bus contention)
      } else if (_serial != NULL && _serial->hasPendingData()) {
        _next_refresh = millis() + 500;  // Re-check in 500ms
      } else if (isOnGBCScreen() && ((WatchGBCScreen*)gbc_screen)->isInGame()) {
        // A Game Boy game owns the panel: WatchGBCScreen::render() pushes the
        // emulator frame straight to the panel, so skip the sprite frame and
        // the 2x push that would otherwise overwrite it every cycle. Keep the
        // screen awake while a game is running.
        int delay_millis = curr->render(*_display);
        _auto_off = millis() + AUTO_OFF_MILLIS;
        _next_refresh = millis() + delay_millis;
      } else {
      // Sync dark mode with prefs (settings toggle takes effect here)
      // Sync font style with prefs (settings toggle takes effect here)
      _display->startFrame();
      int delay_millis = curr->render(*_display);
      if (_hintActive && millis() < _hintExpiry) {
        // Boot navigation hint overlay — multi-line, larger box
        _display->setTextSize(1);
        int w = _display->width();
        int h = _display->height();
        int boxX = w / 8;
        int boxY = h / 5;
        int boxW = w - boxX * 2;
        int boxH = h * 3 / 5;
        _display->setColor(DisplayDriver::DARK);
        _display->fillRect(boxX, boxY, boxW, boxH);
        _display->setColor(DisplayDriver::LIGHT);
        _display->drawRect(boxX, boxY, boxW, boxH);
        int cx = w / 2;
        int lineH = 11;
        int startY = boxY + 6;
        _display->drawTextCentered(cx, startY, "M:Msgs  C:Contacts");
        _display->drawTextCentered(cx, startY + lineH, "S:Settings  E:Reader");
        _display->drawTextCentered(cx, startY + lineH * 2, "N:Notes  W/S:Scroll");
        _display->drawTextCentered(cx, startY + lineH * 3, "A/D:Cycle Left/Right");
        _display->drawTextCentered(cx, startY + lineH * 4 + 4, "[X to dismiss]");
        _next_refresh = _hintExpiry;
      } else if (_hintActive) {
        // Hint expired — auto-dismiss
        dismissBootHint();
        _next_refresh = millis() + 200;
      } else if (millis() < _alert_expiry) {  // render alert popup
        _display->setTextSize(1);
        int y = _display->height() / 3;
        int p = _display->height() / 32;
        _display->setColor(DisplayDriver::DARK);
        _display->fillRect(p, y, _display->width() - p*2, y);
        _display->setColor(DisplayDriver::LIGHT);  // draw box border
        _display->drawRect(p, y, _display->width() - p*2, y);
        _display->drawTextCentered(_display->width() / 2, y + p*3, _alert);
        _next_refresh = _alert_expiry;   // will need refresh when alert is dismissed
      } else {
        _next_refresh = millis() + delay_millis;
      }
      _display->endFrame();

      // E-ink render throttle: enforce minimum interval between renders.
      // Partial update blocks for ~644ms; full refresh blocks for ~3000ms.
      // Without this floor, changing readings (battery, uptime) trigger
      // back-to-back renders that cause continuous flashing.
#ifdef EINK_FULL_REFRESH_ONLY
      unsigned long minNext = millis() + 300000;  // Full refresh: 5 min idle
#else
      unsigned long minNext = millis() + 800;   // Partial refresh: 800ms floor
#endif
      if (_next_refresh < minNext) _next_refresh = minNext;

      // Toast dismissal must not be starved by the e-ink render throttle:
      // any render inside the alert window (e.g. a DM status push) re-draws
      // the overlay and the floor above can push the scheduled clearing
      // render well past _alert_expiry, leaving the toast on screen. If an
      // alert is still active and due to lapse before the next scheduled
      // render, wake at expiry so the clearing frame lands on time.
      if (_alert_expiry != 0 && millis() < _alert_expiry && _next_refresh > _alert_expiry) {
        _next_refresh = _alert_expiry;
      }
      }  // end else (not bulk syncing)
    }
#if AUTO_OFF_MILLIS > 0
    if (millis() > _auto_off) {
      _display->turnOff();
    }
#endif
  }
#if defined(MECK_TWATCH)
#if !(defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS))
  // Raise-to-wake: a wrist-raise (BMA423 tilt) while the display is off turns
  // it back on showing the clock screen and restarts the idle timer.
  // Excluded on the no-maps Plus builds: there the clock face is woken by a
  // touch tap only, and dismissed/redisplayed by the PWR key only.
  if (_display != NULL && !_display->isOn() && board.tiltFired()) {
    _display->turnOn();
    setCurrScreen(lock_screen);
    _auto_off = millis() + AUTO_OFF_MILLIS;
  }
#endif

  // Accumulate steps, roll the day over at local midnight, persist periodically.
  updateSteps();
#endif

  // Auto-lock idle timer — runs regardless of display on/off state

  // ── T5S3 standalone powersaving ──────────────────────────────────────────
  // When locked with display off, enter ESP32 light sleep (~8 mA total).
  // Radio stays in continuous RX — DIO1 going HIGH wakes the CPU instantly.
  // Boot button (GPIO0 LOW) and a 30-min safety timer also wake.
  // First sleep starts 60s after lock; subsequent cycles wake for 5s to let
  // the mesh stack process/relay any received packet, then sleep again.

#ifdef PIN_VIBRATION
  vibration.loop();
#endif

#ifdef AUTO_SHUTDOWN_MILLIVOLTS
  if (millis() > next_batt_chck) {
    uint16_t milliVolts = getBattMilliVolts();
    if (milliVolts > 0 && milliVolts < AUTO_SHUTDOWN_MILLIVOLTS) {
      _low_batt_count++;
      if (_low_batt_count >= 3) {  // 3 consecutive low readings (~24s) to avoid transient sags

      // show low battery shutdown alert on e-ink (persists after power loss)

      // Flush contacts before the battery dies -- the chunked lazy save may not
      // have run for hours. Blocking save (tmp-then-rename, brownout-safe).
      the_mesh.saveContacts();

      shutdown();
      }
    } else {
      _low_batt_count = 0;
    }
    next_batt_chck = millis() + 8000;
  }
#endif
}

char UITask::checkDisplayOn(char c) {
  if (_display != NULL) {
    if (!_display->isOn()) {
      _display->turnOn();   // turn display on and consume event
      c = 0;
    }
    _auto_off = millis() + AUTO_OFF_MILLIS;   // extend auto-off timer
    _next_refresh = 0;  // trigger refresh
  }
  return c;
}

char UITask::handleLongPress(char c) {
  if (millis() - ui_started_at < 8000) {   // long press in first 8 seconds since startup -> CLI/rescue
    the_mesh.enterCLIRescue();
    c = 0;   // consume event
  }
  return c;
}

char UITask::handleDoubleClick(char c) {
  MESH_DEBUG_PRINTLN("UITask: double click triggered");
  checkDisplayOn(c);
  return c;
}

char UITask::handleTripleClick(char c) {
  MESH_DEBUG_PRINTLN("UITask: triple click triggered");
  checkDisplayOn(c);
  toggleBuzzer();
  c = 0;
  return c;
}



bool UITask::getGPSState() {
  #if ENV_INCLUDE_GPS == 1
    return _node_prefs != NULL && _node_prefs->gps_enabled;
  #else
    return false;
  #endif
}

void UITask::toggleGPS() {
  #if ENV_INCLUDE_GPS == 1
    if (_sensors != NULL) {
      if (_node_prefs->gps_enabled) {
        // Disable GPS — cut hardware power
        _sensors->setSettingValue("gps", "0");
        _node_prefs->gps_enabled = 0;
        #ifdef PIN_GPS_EN
          digitalWrite(PIN_GPS_EN, !GPS_EN_ACTIVE);
        #endif
        #if defined(MECK_TWATCH)
          board.gpsPowerOff();  // Watch: GPS power is the AXP2101 BLDO1 rail
        #endif
        notify(UIEventType::ack);
      } else {
        // Enable GPS — power on hardware
        _sensors->setSettingValue("gps", "1");
        _node_prefs->gps_enabled = 1;
        #ifdef PIN_GPS_EN
          digitalWrite(PIN_GPS_EN, GPS_EN_ACTIVE);
        #endif
        #if defined(MECK_TWATCH)
          board.gpsPowerOn();  // Watch: GPS power is the AXP2101 BLDO1 rail
        #endif
        notify(UIEventType::ack);
      }
      the_mesh.savePrefs();
      showAlert(_node_prefs->gps_enabled ? "GPS: Enabled" : "GPS: Disabled", 800);
      _next_refresh = 0;
    }
  #endif
}

void UITask::toggleBuzzer() {
    // Toggle buzzer quiet mode
  #ifdef PIN_BUZZER
    if (buzzer.isQuiet()) {
      buzzer.quiet(false);
      notify(UIEventType::ack);
    } else {
      buzzer.quiet(true);
    }
    _node_prefs->buzzer_quiet = buzzer.isQuiet();
    the_mesh.savePrefs();
    showAlert(buzzer.isQuiet() ? "Buzzer: OFF" : "Buzzer: ON", 800);
    _next_refresh = 0;  // trigger refresh
  #endif
}

void UITask::injectKey(char c) {
  if (c != 0 && curr) {
    // Turn on display if it's off
    if (_display != NULL && !_display->isOn()) {
      _display->turnOn();
    }
    curr->handleInput(c);
    _auto_off = millis() + AUTO_OFF_MILLIS;   // extend auto-off timer
    // Debounce refresh when editing UTC offset - e-ink takes 644ms per refresh
    // so don't queue another render until the current one could have finished
    if (isEditingHomeScreen()) {
      unsigned long earliest = millis() + 700;
      if (_next_refresh < earliest) {
        _next_refresh = earliest;
      }
    }
#ifdef EINK_FULL_REFRESH_ONLY
    // Full-refresh displays (SSD1681): debounce printable character input.
    // Compose typing (0x20-0x7E) pushes the render 2.5s into the future so
    // the user can type a whole word before a ~2.2s full refresh fires.
    // Navigation/special keys (arrows, enter, escape, etc.) refresh
    // immediately so scrolling and screen changes remain responsive.
    else if ((unsigned char)c >= 0x20 && (unsigned char)c <= 0x7E) {
      unsigned long earliest = millis() + 2500;
      if (_next_refresh < earliest) _next_refresh = earliest;
    } else {
      _next_refresh = 100;  // navigation key — refresh now
    }
#else
    else {
      _next_refresh = 100;  // trigger refresh
    }
#endif
  }
}

void UITask::gotoHomeScreen() {
  // Cancel any active editing state when navigating to home
  ((HomeScreen *) home)->cancelEditing();
  setCurrScreen(home);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;

  // Activate deferred boot hint now that home screen is visible
  if (_pendingBootHint) {
    _pendingBootHint = false;
    _hintActive = true;
    _hintExpiry = millis() + 8000;  // 8 seconds auto-dismiss
    _next_refresh = millis() + 100;
    Serial.println("[UI] Boot hint activated");
  }
}

#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
void UITask::gotoClockScreen() {
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  setCurrScreen(lock_screen);
  _auto_off = millis() + AUTO_OFF_MILLIS;
}
#endif

bool UITask::isEditingHomeScreen() const {
  return curr == home && ((HomeScreen *) home)->isEditingUTC();
}

bool UITask::isHomeOnRecentPage() const {
  return curr == home && ((HomeScreen *) home)->isOnRecentPage();
}

#if defined(MECK_TWATCH)
bool UITask::isHomeOnClocksPage() const {
  return curr == home && ((HomeScreen *) home)->isOnClocksPage();
}

bool UITask::isEditingClockSlot() const {
  return curr == home && ((HomeScreen *) home)->isEditingClock();
}

void UITask::beginHomeClockEdit(int vy) {
  if (curr == home) ((HomeScreen *) home)->beginClockEditAtVY(vy);
}
#endif

bool UITask::isHomeOnShutdownPage() const {
  return curr == home && ((HomeScreen *) home)->isOnShutdownPage();
}

void UITask::gotoChannelScreen(bool resetDmView) {
  ChannelScreen* cs = (ChannelScreen*)channel_screen;
  // If currently showing DM view, reset to channel 0 (unless caller opts out)
  if (resetDmView && cs->getViewChannelIdx() == 0xFF) {
    cs->setViewChannelIdx(0);
  }
  cs->resetScroll();
  // Mark the currently viewed channel as read
  cs->markChannelRead(cs->getViewChannelIdx());
  setCurrScreen(channel_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoChannelPickerScreen() {
  ChannelScreen* cs = (ChannelScreen*)channel_screen;
  ChannelPickerScreen* pick = (ChannelPickerScreen*)channel_picker_screen;
  pick->enter(cs->getViewChannelIdx());
  setCurrScreen(channel_picker_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

#ifdef TWATCH_COMPOSE_ENABLED
void UITask::openTWatchPicker() {
  TWatchChannelPicker* picker = (TWatchChannelPicker*)tw_picker;
  picker->beginChannelSelect();
  // DMs pseudo-row first, above the public channel. idx 0xFF is the DM
  // sentinel; the unread badge comes from getUnreadForChannel(0xFF) which
  // returns the DM total. Long-press routes to gotoDMTab() (see loop()).
  picker->addChannel(0xFF, "DMs");
  ChannelDetails ch;
  for (uint8_t i = 0; i < MAX_GROUP_CHANNELS; i++) {
    if (the_mesh.getChannel(i, ch) && ch.name[0] != 0) {
      picker->addChannel(i, ch.name);
    }
  }
  setCurrScreen(tw_picker);
}

void UITask::openTWatchKeyboard(int purpose, int contextIdx) {
  ((TWatchKeyboardScreen*)tw_keyboard)->activateFor(
      (TWatchKeyboardScreen::Purpose)purpose, contextIdx);
  setCurrScreen(tw_keyboard);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}
#endif

void UITask::gotoDMTab() {
  ((ChannelScreen *) channel_screen)->setViewChannelIdx(0xFF);  // switches + marks read
  ((ChannelScreen *) channel_screen)->resetScroll();
  setCurrScreen(channel_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoDMConversation(const char* contactName, int contactIdx, uint8_t perms) {
  ChannelScreen* cs = (ChannelScreen*)channel_screen;
  cs->setViewChannelIdx(0xFF);  // enters inbox mode + marks read
  cs->openConversation(contactName, contactIdx, perms);  // switches to conversation mode
  cs->resetScroll();
  setCurrScreen(channel_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoContactsScreen() {
  ((ContactsScreen *) contacts_screen)->resetScroll();
  setCurrScreen(contacts_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoTextReader() {
  if (!text_reader) return;  // Not available on this platform
  TextReaderScreen* reader = (TextReaderScreen*)text_reader;
#if defined(MECK_TWATCH)
  reader->resetToList();   // tile always lands on the file list
#endif
  if (_display != NULL) {
    reader->enter(*_display);
  }
  setCurrScreen(text_reader);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoNotesScreen() {
#if defined(MECK_TWATCH)
  // Watch: the shared NotesScreen is SD-bound; use the LittleFS note pad.
  if (watch_notes_screen) {
    ((WatchNotesScreen*)watch_notes_screen)->enter();
    setCurrScreen(watch_notes_screen);
    if (_display != NULL && !_display->isOn()) _display->turnOn();
    _auto_off = millis() + AUTO_OFF_MILLIS;
    _next_refresh = 100;
    return;
  }
#endif
  if (!notes_screen) return;  // Not available on this platform
  NotesScreen* notes = (NotesScreen*)notes_screen;
  if (_display != NULL) {
    notes->enter(*_display);
  }
  // Set fresh timestamp and wire up time getter for note creation
  notes->setTimestamp(rtc_clock.getCurrentTime(),
                      _node_prefs ? _node_prefs->utc_offset_hours : 0);
  notes->setTimeGetter([]() -> uint32_t { return rtc_clock.getCurrentTime(); });
  setCurrScreen(notes_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoSettingsScreen() {
  ((SettingsScreen *) settings_screen)->enter();
  setCurrScreen(settings_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoOnboarding() {
  ((SettingsScreen *) settings_screen)->enterOnboarding();
  setCurrScreen(settings_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoAudiobookPlayer() {
}



uint8_t UITask::getChannelScreenViewIdx() const {
  return ((ChannelScreen *) channel_screen)->getViewChannelIdx();
}

int UITask::getUnreadMsgCount() const {
  return ((ChannelScreen *) channel_screen)->getTotalUnread();
}

void UITask::addSentChannelMessage(uint8_t channel_idx, const char* sender, const char* text) {
  // Format the message as "Sender: message"
  char formattedMsg[CHANNEL_MSG_TEXT_LEN];
  snprintf(formattedMsg, sizeof(formattedMsg), "%s: %s", sender, text);

  // Tag the bubble with this send's fingerprint so the "Heard by" overlay can
  // later match it to the repeat track (MyMesh::getHeardBy).
  uint8_t fp[12];  // SENT_FINGERPRINT_SIZE
  bool haveFp = the_mesh.getLastSentFingerprint(fp);

  // Add to channel history with path_len=0 (local message)
  ((ChannelScreen *) channel_screen)->addMessage(channel_idx, 0, sender, formattedMsg,
                                                  nullptr, 0, nullptr, false, 0xFF, 0, 0,
                                                  haveFp ? fp : nullptr);
}

void UITask::addSentDM(const char* recipientName, const char* sender, const char* text,
                       uint32_t send_ref, uint8_t send_total) {
  // Format as "Sender: message" and tag with recipient's peer hash
  char formattedMsg[CHANNEL_MSG_TEXT_LEN];
  snprintf(formattedMsg, sizeof(formattedMsg), "%s: %s", sender, text);
  ((ChannelScreen *) channel_screen)->addMessage(0xFF, 0, sender, formattedMsg,
                                                  nullptr, 0, recipientName,
                                                  false, 0xFF, send_ref, send_total);
}

void UITask::dmSendStatus(uint32_t send_ref, uint8_t status, uint8_t attempt, uint8_t total) {
  if (((ChannelScreen *) channel_screen)->setSendStatus(send_ref, status, attempt, total)) {
    // Repaint promptly if the user is looking at the conversation
    if (isOnChannelScreen()) forceRefresh();
  }
}

void UITask::markChannelReadFromBLE(uint8_t channel_idx) {
  ((ChannelScreen *) channel_screen)->markChannelRead(channel_idx);
  // If clearing DMs, also zero all per-contact DM counts
  if (channel_idx == 0xFF && _dmUnread) {
    memset(_dmUnread, 0, MAX_CONTACTS * sizeof(uint8_t));
  }
  // Trigger a refresh so the home screen unread count updates in real-time
  _next_refresh = millis() + 200;
}

void UITask::markAllChannelsRead() {
  ((ChannelScreen *) channel_screen)->markAllRead();
  if (_dmUnread) {
    memset(_dmUnread, 0, MAX_CONTACTS * sizeof(uint8_t));
  }
  _next_refresh = millis() + 200;
}

bool UITask::hasDMUnread(int contactIdx) const {
  if (!_dmUnread || contactIdx < 0 || contactIdx >= MAX_CONTACTS) return false;
  return _dmUnread[contactIdx] > 0;
}

int UITask::getDMUnreadCount(int contactIdx) const {
  if (!_dmUnread || contactIdx < 0 || contactIdx >= MAX_CONTACTS) return 0;
  return _dmUnread[contactIdx];
}

void UITask::clearDMUnread(int contactIdx) {
  if (!_dmUnread || contactIdx < 0 || contactIdx >= MAX_CONTACTS) return;
  int count = _dmUnread[contactIdx];
  if (count > 0) {
    _dmUnread[contactIdx] = 0;
    ((ChannelScreen *) channel_screen)->subtractDMUnread(count);
    _next_refresh = millis() + 200;
  }
}

void UITask::gotoRepeaterAdmin(int contactIdx) {
  // Lazy-initialize on first use (same pattern as audiobook player)
  if (repeater_admin == nullptr) {
    repeater_admin = new RepeaterAdminScreen(this, &rtc_clock);
  }

  // Get contact name for the screen header
  ContactInfo contact;
  char name[32] = "Unknown";
  if (the_mesh.getContactByIdx(contactIdx, contact)) {
    strncpy(name, contact.name, sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
  }

  RepeaterAdminScreen* admin = (RepeaterAdminScreen*)repeater_admin;
  admin->openForContact(contactIdx, name);
  setCurrScreen(repeater_admin);

  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoRepeaterAdminDirect(int contactIdx) {
  // Open admin and auto-submit cached password (skips password screen)
  _skipRoomRedirect = true;  // Don't redirect back to conversation after login
  gotoRepeaterAdmin(contactIdx);
  RepeaterAdminScreen* admin = (RepeaterAdminScreen*)repeater_admin;
  if (admin && admin->getState() == RepeaterAdminScreen::STATE_PASSWORD_ENTRY) {
    // If password was pre-filled from cache, simulate Enter to submit login
    admin->handleInput('\r');
  }
}

void UITask::gotoPathEditor(int contactIdx) {
  // Lazy-initialize on first use
  if (path_editor == nullptr) {
    path_editor = new PathEditorScreen(this, &rtc_clock);
  }

  PathEditorScreen* editor = (PathEditorScreen*)path_editor;
  editor->openForContact(contactIdx);
  setCurrScreen(path_editor);

  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoDiscoveryScreen() {
  ((DiscoveryScreen*)discovery_screen)->resetScroll();
  setCurrScreen(discovery_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoLastHeardScreen() {
  ((LastHeardScreen*)last_heard_screen)->resetScroll();
  setCurrScreen(last_heard_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoRxLogScreen() {
  ((RxLogScreen*)rxlog_screen)->resetScroll();
  setCurrScreen(rxlog_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoTraceScreen() {
  TraceScreen* ts = (TraceScreen*)trace_screen;
  ts->enter(the_mesh.getNodePrefs()->path_hash_mode);
  setCurrScreen(trace_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

#if defined(MECK_TWATCH)

// Persisted step state. Lives on the LittleFS "maps" partition; the watches have
// no SD card. There is no clean-shutdown hook to save from -- a >=6s hold on the
// PWR key is a hardware power cut by the AXP2101 -- so saving is periodic.
#define STEPS_FILE           "/steps.dat"
#define STEPS_MAGIC          0x31505453UL   // "STP1"
#define STEPS_VERSION        2
#define STEPS_SAVE_INTERVAL_MS  300000UL    // flush at most every 5 minutes

// v1 layout (7 days: today + history[6]) -- read-only, for migration.
struct StepStoreV1 {
  uint32_t magic;
  uint8_t  version;
  uint8_t  _pad[3];
  int32_t  lastStepDay;
  uint32_t todaySteps;
  uint32_t history[6];
};

// v2 layout (14 days: today + history[13]). A v1 file is accepted once by
// loadSteps() and re-saved as v2 on the next periodic flush; the extra seven
// days start at zero.
struct StepStoreV2 {
  uint32_t magic;
  uint8_t  version;
  uint8_t  _pad[3];
  int32_t  lastStepDay;
  uint32_t todaySteps;
  uint32_t history[13];
};

// Day-of-epoch -> calendar date (civil-from-days, Howard Hinnant's algorithm)
// for the readable steps.csv companion file.
static void meckCivilFromDays(int32_t z, int& y, int& m, int& d) {
  z += 719468;
  int32_t era = (z >= 0 ? z : z - 146096) / 146097;
  uint32_t doe = (uint32_t)(z - era * 146097);
  uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int32_t yr = (int32_t)yoe + era * 400;
  uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint32_t mp = (5 * doy + 2) / 153;
  d = (int)(doy - (153 * mp + 2) / 5 + 1);
  m = (int)(mp < 10 ? mp + 3 : mp - 9);
  y = (int)(yr + (m <= 2));
}

void UITask::loadSteps() {
  File f = LittleFS.open(STEPS_FILE, "r");
  if (!f) return;
  StepStoreV2 st;
  memset(&st, 0, sizeof(st));
  size_t n = f.read((uint8_t*)&st, sizeof(st));
  f.close();
  if (n < sizeof(StepStoreV1) || st.magic != STEPS_MAGIC) return;

  if (st.version == 2 && n == sizeof(StepStoreV2)) {
    _lastStepDay = st.lastStepDay;
    _todaySteps  = st.todaySteps;
    memcpy(_stepHistory, st.history, sizeof(_stepHistory));
  } else if (st.version == 1 && n == sizeof(StepStoreV1)) {
    // One-time migration from the 7-day store: same header, shorter history.
    _lastStepDay = st.lastStepDay;
    _todaySteps  = st.todaySteps;
    memcpy(_stepHistory, st.history, sizeof(uint32_t) * 6);   // [6..12] stay 0
  }
}

void UITask::saveSteps() {
  StepStoreV2 st;
  memset(&st, 0, sizeof(st));
  st.magic       = STEPS_MAGIC;
  st.version     = STEPS_VERSION;
  st.lastStepDay = _lastStepDay;
  st.todaySteps  = _todaySteps;
  memcpy(st.history, _stepHistory, sizeof(_stepHistory));

  File f = LittleFS.open(STEPS_FILE, "w");
  if (!f) {
    Serial.println("steps: save FAILED (LittleFS)");
    return;
  }
  f.write((const uint8_t*)&st, sizeof(st));
  f.close();

  // Readable companion file beside the binary store: one date,steps row per
  // day of the 14-day window. Rewritten on every flush; download it from the
  // File Manager (maps drive) and open it in any spreadsheet.
  File c = LittleFS.open("/steps.csv", "w");
  if (c) {
    c.print("date,steps\n");
    for (int i = 0; i <= 13; i++) {
      int32_t day = _lastStepDay - i;
      if (day <= 0) break;
      int y, mo, d;
      meckCivilFromDays(day, y, mo, d);
      uint32_t v = (i == 0) ? _todaySteps : _stepHistory[i - 1];
      c.printf("%04d-%02d-%02d,%lu\n", y, mo, d, (unsigned long)v);
    }
    c.close();
  }
  _stepsDirtySince = 0;
}

void UITask::shiftStepHistory(uint32_t completedDay) {
  for (int i = 12; i > 0; i--) _stepHistory[i] = _stepHistory[i - 1];
  _stepHistory[0] = completedDay;
}

void UITask::rollStepDays(int32_t newDay) {
  int32_t gap = newDay - _lastStepDay;
  if (gap <= 0) {          // clock corrected backwards: re-anchor, keep history
    _lastStepDay = newDay;
    return;
  }
  shiftStepHistory(_todaySteps);                    // the day that just ended
  for (int32_t d = 1; d < gap && d < 13; d++) {
    shiftStepHistory(0);                            // days the watch was switched off
  }
  _todaySteps  = 0;
  _lastStepDay = newDay;
  saveSteps();
}

void UITask::updateSteps() {
  uint32_t raw = board.getStepCount();

  // Seed from the chip, not from the file: SensorBMA423::begin() re-flashes the
  // feature engine (bma423_write_config_file) on every boot, zeroing the step
  // register. Seeding here is correct whether or not the count survived.
  if (!_stepsSeeded) { _lastRaw = raw; _stepsSeeded = true; }

  uint32_t delta = (raw >= _lastRaw) ? (raw - _lastRaw) : raw;   // raw < last => counter reset
  _lastRaw = raw;

  uint32_t now = rtc_clock.getCurrentTime();
  if (now <= 1700000000) return;   // clock not set: nothing to attribute steps to

  int32_t localDay = ((int32_t)now + ((int32_t)the_mesh.getNodePrefs()->utc_offset_hours * 3600)) / 86400;
  if (_lastStepDay == 0) {
    _lastStepDay = localDay;       // first valid read on a fresh install
  } else if (localDay != _lastStepDay) {
    rollStepDays(localDay);
  }

  if (delta) {
    _todaySteps += delta;
    if (_stepsDirtySince == 0) _stepsDirtySince = millis();
  }
  if (_stepsDirtySince && millis() - _stepsDirtySince >= STEPS_SAVE_INTERVAL_MS) {
    saveSteps();
  }
}

uint32_t UITask::getTodaySteps() {
  return _todaySteps;
}

uint32_t UITask::getStepHistory(int daysAgo) {
  if (daysAgo <= 0) return _todaySteps;
  if (daysAgo > 13) return 0;
  return _stepHistory[daysAgo - 1];
}

void UITask::gotoStepsScreen() {
  setCurrScreen(steps_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

#if defined(MECK_HR_MONITOR)
void UITask::gotoHeartScreen() {
  if (!heart_screen) return;
  WatchHR::start();   // first call powers Bluetooth and starts the receiver; later calls do nothing
  setCurrScreen(heart_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}
#endif

#if defined(MECK_WATCH_VOICE)
void UITask::gotoVoiceScreen() {
  if (!watch_voice_screen) return;
  ((WatchVoiceScreen*)watch_voice_screen)->enter();
  setCurrScreen(watch_voice_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}
#endif

void UITask::gotoStepsHistoryScreen() {
  setCurrScreen(steps_history_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}
#endif


void UITask::gotoGamesMenu() {
  GamesMenuScreen* gm = (GamesMenuScreen*)games_menu_screen;
  gm->enter();
  setCurrScreen(games_menu_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoSnakeScreen() {
  SnakeScreen* ss = (SnakeScreen*)snake_screen;
  ss->enter();
  setCurrScreen(snake_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoMinesweeperScreen() {
  MinesweeperScreen* ms = (MinesweeperScreen*)minesweeper_screen;
  ms->enter();
  setCurrScreen(minesweeper_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::gotoGBCScreen() {
  WatchGBCScreen* gb = (WatchGBCScreen*)gbc_screen;
  gb->enter();
  setCurrScreen(gbc_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}

void UITask::onTraceResult(uint32_t tag, uint8_t flags, const uint8_t* path_snrs,
                           const uint8_t* path_hashes, uint8_t path_len, int8_t final_snr) {
  TraceScreen* ts = (TraceScreen*)trace_screen;
  if (ts) {
    ts->onTraceResult(tag, flags, path_snrs, path_hashes, path_len, final_snr);
    _next_refresh = 100;  // Force refresh to show results
  }
}

#ifdef MECK_WEB_READER
void UITask::gotoWebReader() {
  // Lazy-initialize on first use (same pattern as audiobook player)
  if (web_reader == nullptr) {
    Serial.printf("WebReader: lazy init - free heap: %d, largest block: %d\n",
                   ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    web_reader = new WebReaderScreen(this, _node_prefs);
    Serial.printf("WebReader: init complete - free heap: %d\n", ESP.getFreeHeap());
  }
  WebReaderScreen* wr = (WebReaderScreen*)web_reader;
  if (_display != NULL) {
    wr->enter(*_display);
  }
  // Heap diagnostic — check state after web reader entry (WiFi connects later)
  Serial.printf("[HEAP] WebReader enter - free: %u, largest: %u, PSRAM: %u\n",
      ESP.getFreeHeap(), ESP.getMaxAllocHeap(), ESP.getFreePsram());
  setCurrScreen(web_reader);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
}
#endif

#if HAS_GPS && !defined(MECK_NO_MAPS)
void UITask::gotoMapScreen() {
  if (!map_screen) return;  // Not available on this platform (T-Echo Card)
#if defined(MECK_TWATCH)
  WatchMapScreen* map = (WatchMapScreen*)map_screen;
  if (_display != NULL) {
    map->enter(*_display);
  }
  setCurrScreen(map_screen);
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
  }
  _auto_off = millis() + AUTO_OFF_MILLIS;
  _next_refresh = 100;
#endif
}
#endif

void UITask::onAdminLoginResult(bool success, uint8_t permissions, uint32_t server_time) {
  if (repeater_admin && isOnRepeaterAdmin()) {
    ((RepeaterAdminScreen*)repeater_admin)->onLoginResult(success, permissions, server_time);
    _next_refresh = 100;  // trigger re-render

    if (success) {
      int cidx = ((RepeaterAdminScreen*)repeater_admin)->getContactIdx();
      if (cidx >= 0) {
        clearDMUnread(cidx);

        // Room server login: redirect to conversation view with stored permissions.
        // Admin users see L:Admin footer to access the admin panel.
        // Skip redirect if user explicitly pressed L to get to admin.
        if (!_skipRoomRedirect) {
          ContactInfo contact;
          if (the_mesh.getContactByIdx(cidx, contact) && contact.type == ADV_TYPE_ROOM) {
            uint8_t maskedPerms = permissions & 0x03;
            gotoDMConversation(contact.name, cidx, maskedPerms);
            return;
          }
        }
        _skipRoomRedirect = false;
      }
    }
  }
}

void UITask::onAdminCliResponse(const char* from_name, const char* text) {
  if (repeater_admin && isOnRepeaterAdmin()) {
    ((RepeaterAdminScreen*)repeater_admin)->onCliResponse(text);
    _next_refresh = 100;  // trigger re-render
  }
}

void UITask::onAdminTelemetryResult(const uint8_t* data, uint8_t len) {
  Serial.printf("[UITask] onAdminTelemetryResult: %d bytes, onAdmin=%d\n", len, isOnRepeaterAdmin());
  if (repeater_admin && isOnRepeaterAdmin()) {
    ((RepeaterAdminScreen*)repeater_admin)->onTelemetryResult(data, len);
    _next_refresh = 100;  // trigger re-render
  }
}