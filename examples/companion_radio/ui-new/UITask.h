#pragma once

#include <MeshCore.h>
#include <helpers/ui/DisplayDriver.h>
#include <helpers/ui/UIScreen.h>
#include <helpers/SensorManager.h>
#include <helpers/BaseSerialInterface.h>
#include <Arduino.h>
#include <helpers/sensors/LPPDataHelpers.h>

#ifndef LED_STATE_ON
  #define LED_STATE_ON 1
#endif

#ifdef PIN_BUZZER
  #include <helpers/ui/buzzer.h>
#endif
#ifdef PIN_VIBRATION
  #include <helpers/ui/GenericVibration.h>
#endif

#include "../AbstractUITask.h"
#include "../NodePrefs.h"


#ifdef MECK_WEB_READER
  #include "WebReaderScreen.h"
#endif


#if defined(MECK_TWATCH)
  #include "VirtualKeyboard.h"
#endif

// WatchMapScreen.h included in UITask.cpp and main.cpp only (PNGdec headers
// conflict with BLE if pulled into the global include chain)

// Rows in the watch home tile grid (four are visible; the rest are reached by
// swiping down). Shared by the grid render (UITask.cpp) and the tap dispatch
// (main.cpp). Six only where the Heart tile needs a row of its own because
// the Voice tile already fills the slot beside Reader.
#if defined(MECK_HR_MONITOR) && defined(MECK_WATCH_VOICE)
  #define WATCH_TILE_ROWS 6
#else
  #define WATCH_TILE_ROWS 5
#endif

class UITask : public AbstractUITask {
  DisplayDriver* _display;
  SensorManager* _sensors;
#ifdef PIN_BUZZER
  genericBuzzer buzzer;
#endif
#ifdef PIN_VIBRATION
  GenericVibration vibration;
#endif
  unsigned long _next_refresh, _auto_off;
  bool _notifAudioActive = false;          // True while a notification tone plays; defers e-ink refresh (SPI bus contention)
  unsigned long _kb_flash_off_at;          // Keyboard flash turn-off timer
  NodePrefs* _node_prefs;
  char _alert[80];
  unsigned long _alert_expiry;
  bool _hintActive = false;          // Boot navigation hint overlay
  unsigned long _hintExpiry = 0;     // Auto-dismiss time for hint
  bool _pendingBootHint = false;     // Deferred hint -- show after splash screen
  int _msgcount;
  unsigned long ui_started_at, next_batt_chck;
  uint8_t _low_batt_count = 0;  // Consecutive low-voltage readings for debounce
  bool _full_poweroff = false;  // True = BQ25896 BATFET disconnect (USB-C wake only)
  int next_backlight_btn_check = 0;
#ifdef PIN_STATUS_LED
  int led_state = 0;
  int next_led_change = 0;
  int last_led_increment = 0;
#endif

#ifdef PIN_USER_BTN_ANA
  unsigned long _analogue_pin_read_millis = millis();
#endif

  UIScreen* splash;
  UIScreen* home;
  UIScreen* msg_preview;
  UIScreen* channel_screen;  // Channel message history screen
  UIScreen* channel_picker_screen;  // Channel picker (bubble/list view)
  UIScreen* contacts_screen; // Contacts list screen
  UIScreen* text_reader;     // *** NEW: Text reader screen ***
  UIScreen* notes_screen;    // Notes editor screen
  UIScreen* settings_screen; // Settings/onboarding screen
  UIScreen* audiobook_screen; // Audiobook player screen (null if not available)
  UIScreen* repeater_admin;   // Repeater admin screen
  UIScreen* path_editor;      // Custom path editor screen (lazy-init)
  UIScreen* discovery_screen;  // Node discovery scan screen
  UIScreen* last_heard_screen; // Last heard passive advert list
  UIScreen* rxlog_screen;      // Rx Log packet sniffer
  UIScreen* trace_screen;      // Trace path screen (standalone trace tool)
  UIScreen* games_menu_screen; // Games launcher menu
  UIScreen* snake_screen;      // Snake game screen
  UIScreen* minesweeper_screen; // Minesweeper game screen
  UIScreen* gbc_screen;         // Game Boy emulator screen
#ifdef MECK_WEB_READER
  UIScreen* web_reader;       // Web reader screen (lazy-init, WiFi required)
#endif
  UIScreen* map_screen;       // Map tile screen (GPS + SD card tiles)
#ifdef TWATCH_COMPOSE_ENABLED
  UIScreen* tw_picker;
  UIScreen* tw_channel;
  UIScreen* tw_keyboard;
#endif
  UIScreen* curr;
  bool _homeShowingTiles = false;  // Set by HomeScreen render when tile grid is visible
  int _tileScroll = 0;           // hidden tile rows scrolled into view (0 = home position)
  int _tileGridVY = 44;           // Virtual Y of tile grid top (updated each render)
#if defined(MECK_TWATCH)
  UIScreen* lock_screen;     // Lock screen (big clock + battery + unread)
#if defined(MECK_TWATCH)
  UIScreen* steps_screen;         // Steps screen (big daily step count)
  UIScreen* steps_history_screen; // Steps subscreen: today + the previous 6 days
  // Step state. The BMA423 feature engine is re-flashed by bma423_write_config_file()
  // inside SensorBMA423::begin() on every boot, which zeroes the step register. So
  // the raw count cannot be used as an absolute; deltas are accumulated instead and
  // the totals are persisted. _lastRaw is seeded from the chip on the first read
  // rather than from the file, which is correct whether or not the count survived.
  int32_t  _lastStepDay = 0;      // local day-of-epoch that _todaySteps belongs to
  uint32_t _todaySteps = 0;       // accumulated steps for _lastStepDay
  uint32_t _stepHistory[13] = {0}; // [0] = yesterday ... [12] = 13 days ago (14 days incl. today)
  uint32_t _lastRaw = 0;          // last raw BMA423 count seen (runtime only)
  bool     _stepsSeeded = false;  // _lastRaw has been seeded from the chip
  unsigned long _stepsDirtySince = 0;  // millis of oldest unsaved change; 0 = clean
  void loadSteps();
  void updateSteps();             // called every loop()
  void rollStepDays(int32_t newDay);
  void shiftStepHistory(uint32_t completedDay);
#endif
#if defined(MECK_TWATCH)
  UIScreen* watch_notes_screen;  // LittleFS note pad (shared NotesScreen needs SD)
  UIScreen* watch_channel_cfg_screen;  // Per-channel region/notif/delete (touch UI)
#endif
#if defined(MECK_WATCH_VOICE)
  UIScreen* watch_voice_screen = nullptr;  // Voice notes (SX1280 builds only)
#endif
#if defined(MECK_HR_MONITOR)
  UIScreen* heart_screen = nullptr;        // Heart rate from a BLE monitor (HR builds only)
#endif
  UIScreen* _screenBeforeLock = nullptr;
  bool _locked = false;
  unsigned long _lastInputMillis = 0;  // Auto-lock idle tracking
  unsigned long _lastLockRefresh = 0;  // Periodic lock screen clock update

  VirtualKeyboard _vkb;
  bool _vkbActive = false;
  UIScreen* _screenBeforeVKB = nullptr;
  unsigned long _vkbOpenedAt = 0;

  // Powersaving: light sleep when locked + idle (standalone only -- no BLE/WiFi)
  // Wakes on LoRa packet (DIO1), boot button (GPIO0), or 30-min timer
#if !defined(BLE_PIN_CODE) && !defined(MECK_WIFI_COMPANION)
  unsigned long _psLastActive = 0;       // millis() at last wake or lock entry
  unsigned long _psNextSleepSecs = 60;   // Seconds before first sleep (60s), then 5s cycles
#endif
#endif

  // --- Message dedup ring buffer (suppress retry spam at UI level) ---
  #define MSG_DEDUP_SIZE 8
  #define MSG_DEDUP_WINDOW_MS 60000  // 60 seconds
  struct MsgDedup {
    uint32_t name_hash;
    uint32_t text_hash;
    unsigned long millis;
  };
  MsgDedup _dedup[MSG_DEDUP_SIZE];
  int _dedupIdx = 0;

  // --- Per-contact DM unread tracking ---
  uint8_t* _dmUnread = nullptr;  // PSRAM-allocated, MAX_CONTACTS entries

  static uint32_t simpleHash(const char* s) {
    uint32_t h = 5381;
    while (*s) { h = ((h << 5) + h) ^ (uint8_t)*s++; }
    return h;
  }

  void userLedHandler();

  // Button action handlers
  char checkDisplayOn(char c);
  char handleLongPress(char c);
  char handleDoubleClick(char c);
  char handleTripleClick(char c);

  void setCurrScreen(UIScreen* c);

public:

  void saveSteps();   // public: the slot-switch flush (main.cpp) writes pending steps before reboot
  // Synchronous centred toast: draws a complete frame NOW. For feedback
  // around long blocking work (slot-switch saves), where the normal alert
  // would never render because the loop is blocked.
  void showBlockingToast(const char* line1, const char* line2 = nullptr);

  UITask(mesh::MainBoard* board, BaseSerialInterface* serial) : AbstractUITask(board, serial), _display(NULL), _sensors(NULL) {
    next_batt_chck = _next_refresh = 0;
    _kb_flash_off_at = 0;
    ui_started_at = 0;
    curr = NULL;
  }
  void begin(DisplayDriver* display, SensorManager* sensors, NodePrefs* node_prefs);

  void gotoHomeScreen();
#if defined(LILYGO_TWATCH_S3_PLUS) && defined(MECK_NO_MAPS)
  // Wake the display (if off) and show the clock face. Used by the PWR key
  // poll in loop() and by the display-off wake-tap gate in main.cpp.
  void gotoClockScreen();
  bool isDisplayOn() const { return _display != NULL && _display->isOn(); }
#endif
  void gotoChannelScreen(bool resetDmView = true);  // Navigate to channel message screen
  void gotoChannelPickerScreen();  // Navigate to channel picker (bubble/list)
#ifdef TWATCH_COMPOSE_ENABLED
  void openTWatchPicker();
  void openTWatchKeyboard(int purpose, int contextIdx);
#endif
  void gotoDMTab();          // Navigate directly to DM tab on channel screen
  void gotoDMConversation(const char* contactName, int contactIdx = -1, uint8_t perms = 0);
  void gotoContactsScreen(); // Navigate to contacts list
  void gotoTextReader();     // *** NEW: Navigate to text reader ***
  void gotoNotesScreen();    // Navigate to notes editor
  void gotoSettingsScreen(); // Navigate to settings
  void gotoOnboarding();     // Navigate to settings in onboarding mode
  void gotoAudiobookPlayer(); // Navigate to audiobook player
  void gotoRepeaterAdmin(int contactIdx);  // Navigate to repeater admin
  void gotoRepeaterAdminDirect(int contactIdx);  // Auto-login admin (L key from conversation)
  void gotoPathEditor(int contactIdx);     // Navigate to custom path editor
  void gotoDiscoveryScreen();              // Navigate to node discovery scan
  void gotoLastHeardScreen();              // Navigate to last heard passive list
  void gotoRxLogScreen();                  // Navigate to Rx Log packet sniffer
  void gotoTraceScreen();                  // Navigate to trace path screen
  void gotoGamesMenu();                    // Navigate to games launcher menu
  void gotoSnakeScreen();                  // Navigate to snake game
  void gotoMinesweeperScreen();            // Navigate to minesweeper game
  void gotoGBCScreen();                    // Navigate to Game Boy emulator
#if defined(MECK_TWATCH)
  void gotoStepsScreen();                  // Navigate to the step counter screen
  void gotoStepsHistoryScreen();           // Navigate to the 7-day step history
  uint32_t getTodaySteps();                // Steps accumulated today
  uint32_t getStepHistory(int daysAgo);    // 0 = today, 1..13 = previous days
#endif
#if defined(MECK_WATCH_VOICE)
  void gotoVoiceScreen();                  // Navigate to voice notes
#endif
#if defined(MECK_HR_MONITOR)
  void gotoHeartScreen();                  // Navigate to heart rate (first open starts Bluetooth)
#endif
#if HAS_GPS && !defined(MECK_NO_MAPS)
  void gotoMapScreen();         // Navigate to map tile screen
#endif
#ifdef MECK_WEB_READER
  void gotoWebReader();         // Navigate to web reader (browser)
#endif
  void showAlert(const char* text, int duration_millis) override;
  void forceRefresh() override { _next_refresh = 100; }
  void setNotifAudioActive(bool active) { _notifAudioActive = active; }
  void showBootHint(bool immediate = false);  // Show navigation hint overlay on first boot
  void dismissBootHint();  // Dismiss hint and save preference
  bool isHintActive() const { return _hintActive; }
  // BQ25896 BATFET disconnect -- true power off, USB-C required to wake
  void setFullPowerOff(bool v) { _full_poweroff = v; }
  // Wake display and extend auto-off timer. Call this when handling keys
  // outside of injectKey() to prevent display auto-off during direct input.
  void keepAlive() {
    if (_display != NULL && !_display->isOn()) _display->turnOn();
    _auto_off = millis() + 15000;  // matches AUTO_OFF_MILLIS default
  }
  int  getMsgCount() const { return _msgcount; }
  int  getUnreadMsgCount() const;  // Per-channel unread tracking (standalone)
  
  // Per-contact DM unread tracking
  bool hasDMUnread(int contactIdx) const;
  int  getDMUnreadCount(int contactIdx) const;
  void clearDMUnread(int contactIdx);

  // Flag: suppress room->conversation redirect on next login (L key admin access)
  bool _skipRoomRedirect = false;
  bool hasDisplay() const { return _display != NULL; }
  bool isButtonPressed() const;
  bool isOnChannelScreen() const { return curr == channel_screen; }
  bool isOnChannelPickerScreen() const { return curr == channel_picker_screen; }
  bool isOnContactsScreen() const { return curr == contacts_screen; }
  bool isOnTextReader() const { return curr == text_reader; }  // *** NEW ***
  bool isOnHomeScreen() const { return curr == home; }
  bool isHomeShowingTiles() const { return _homeShowingTiles; }
  void setHomeShowingTiles(bool v) { _homeShowingTiles = v; }
  // Tile page scroll: each swipe down reveals one more hidden row (Reader,
  // then Heart on builds with a sixth row), each swipe up hides one again.
  // Counted in rows, clamped so the last row stops at the bottom of the
  // four visible rows. Cleared whenever the tile page is left.
  int  getTileScroll() const { return _tileScroll; }
  void setTileScroll(int rows) {
    if (rows < 0) rows = 0;
    if (rows > WATCH_TILE_ROWS - 4) rows = WATCH_TILE_ROWS - 4;
    _tileScroll = rows;
  }
  int  getTileGridVY() const { return _tileGridVY; }
  void setTileGridVY(int vy) { _tileGridVY = vy; }
  bool isOnNotesScreen() const { return curr == notes_screen; }
  bool isOnSettingsScreen() const { return curr == settings_screen; }
  bool isOnAudiobookPlayer() const { return curr == audiobook_screen; }
  bool isOnRepeaterAdmin() const { return curr == repeater_admin; }
  bool isOnPathEditor() const { return curr == path_editor; }
  bool isOnDiscoveryScreen() const { return curr == discovery_screen; }
  bool isOnLastHeardScreen() const { return curr == last_heard_screen; }
  bool isOnRxLogScreen() const { return curr == rxlog_screen; }
  bool isOnTraceScreen() const { return curr == trace_screen; }
  bool isOnGamesMenu() const { return curr == games_menu_screen; }
  bool isOnSnakeScreen() const { return curr == snake_screen; }
  bool isOnGBCScreen() const { return curr == gbc_screen; }
#if defined(MECK_TWATCH)
  bool isOnStepsScreen() const { return curr == steps_screen; }
  bool isOnStepsHistoryScreen() const { return curr == steps_history_screen; }
#endif
#if defined(MECK_HR_MONITOR)
  bool isOnHeartScreen() const { return curr == heart_screen; }
#endif
#if defined(MECK_TWATCH)
  bool isOnWatchNotesScreen() const { return curr == watch_notes_screen; }
  bool isOnWatchChannelConfigScreen() const { return curr == watch_channel_cfg_screen; }
#endif
#if defined(MECK_WATCH_VOICE)
  bool isOnWatchVoiceScreen() const { return curr == watch_voice_screen; }
#endif
#ifdef TWATCH_COMPOSE_ENABLED
  bool isOnTWatchChannelScreen() const { return curr == tw_channel; }
  bool isOnTWatchKeyboardScreen() const { return curr == tw_keyboard; }
#endif
  bool isOnMinesweeperScreen() const { return curr == minesweeper_screen; }
  bool isOnMapScreen() const { return curr == map_screen; }
#if defined(MECK_TWATCH)
  bool isLocked() const { return _locked; }
  void lockScreen();
  void unlockScreen();
#endif
#if defined(MECK_TWATCH)
  bool isVKBActive() const { return _vkbActive; }
  unsigned long vkbOpenedAt() const { return _vkbOpenedAt; }
  VirtualKeyboard& getVKB() { return _vkb; }
  void showVirtualKeyboard(VKBPurpose purpose, const char* label, const char* initial, int maxLen, int contextIdx = 0);
  void onVKBSubmit();
  void onVKBCancel();
#endif
#ifdef MECK_WEB_READER
  bool isOnWebReader() const { return curr == web_reader; }
#endif

  uint8_t getChannelScreenViewIdx() const;

  void toggleBuzzer();
  bool getGPSState();
  void toggleGPS();

  // Check if home screen is in an editing mode (e.g. UTC offset editor)
  bool isEditingHomeScreen() const;
  // Check if home screen is showing the Recent Adverts page
  bool isHomeOnRecentPage() const;
  bool isHomeOnShutdownPage() const;
#if defined(MECK_TWATCH)
  // World clock page: row hit-test + offset picker state (see main.cpp touch
  // handlers -- a long press on a row opens that row's picker).
  bool isHomeOnClocksPage() const;
  bool isEditingClockSlot() const;
  void beginHomeClockEdit(int vy);
#endif

  // Inject a key press from external source (e.g., keyboard)
  void injectKey(char c);
  
  // Add a sent message to the channel screen history
  void addSentChannelMessage(uint8_t channel_idx, const char* sender, const char* text) override;
  void addSentDM(const char* recipientName, const char* sender, const char* text,
                 uint32_t send_ref = 0, uint8_t send_total = 0);
  // DM send status push from the MyMesh retry engine
  void dmSendStatus(uint32_t send_ref, uint8_t status, uint8_t attempt, uint8_t total) override;

  // Mark channel as read when BLE companion app syncs messages
  void markChannelReadFromBLE(uint8_t channel_idx) override;
  // Mark all channels + DMs as read (companion app connected)
  void markAllChannelsRead() override;

  // Repeater admin callbacks
  void onAdminLoginResult(bool success, uint8_t permissions, uint32_t server_time) override;
  void onAdminCliResponse(const char* from_name, const char* text) override;
  void onAdminTelemetryResult(const uint8_t* data, uint8_t len) override;

  // Trace path callback (from MyMesh::onTraceRecv)
  void onTraceResult(uint32_t tag, uint8_t flags, const uint8_t* path_snrs,
                     const uint8_t* path_hashes, uint8_t path_len, int8_t final_snr) override;
  
  // Get current screen for checking state
  UIScreen* getCurrentScreen() const { return curr; }
  UIScreen* getMsgPreviewScreen() const { return msg_preview; }
  UIScreen* getTextReaderScreen() const { return text_reader; }  // *** NEW ***
  UIScreen* getNotesScreen() const { return notes_screen; }
  UIScreen* getContactsScreen() const { return contacts_screen; }
  UIScreen* getChannelScreen() const { return channel_screen; }
  UIScreen* getChannelPickerScreen() const { return channel_picker_screen; }
  UIScreen* getSettingsScreen() const { return settings_screen; }
  NodePrefs* getNodePrefs() const { return _node_prefs; }
  UIScreen* getAudiobookScreen() const { return audiobook_screen; }
  void setAudiobookScreen(UIScreen* s) { audiobook_screen = s; }
  void setHomeScreen(UIScreen* s) { if (home) delete home; home = s; }
  UIScreen* getRepeaterAdminScreen() const { return repeater_admin; }
  UIScreen* getPathEditorScreen() const { return path_editor; }
  UIScreen* getDiscoveryScreen() const { return discovery_screen; }
  UIScreen* getLastHeardScreen() const { return last_heard_screen; }
  UIScreen* getRxLogScreen() const { return rxlog_screen; }
  UIScreen* getTraceScreen() const { return trace_screen; }
  UIScreen* getGamesMenuScreen() const { return games_menu_screen; }
  UIScreen* getSnakeScreen() const { return snake_screen; }
  UIScreen* getGBCScreen() const { return gbc_screen; }
#if defined(MECK_TWATCH)
  UIScreen* getStepsScreen() const { return steps_screen; }
  UIScreen* getStepsHistoryScreen() const { return steps_history_screen; }
#endif
#if defined(MECK_TWATCH)
  UIScreen* getWatchNotesScreen() const { return watch_notes_screen; }
  UIScreen* getWatchChannelConfigScreen() const { return watch_channel_cfg_screen; }
#endif
#if defined(MECK_WATCH_VOICE)
  UIScreen* getWatchVoiceScreen() const { return watch_voice_screen; }
#endif
  UIScreen* getMinesweeperScreen() const { return minesweeper_screen; }
  UIScreen* getMapScreen() const { return map_screen; }
#ifdef MECK_WEB_READER
  UIScreen* getWebReaderScreen() const { return web_reader; }
#endif

  // from AbstractUITask
  void msgRead(int msgcount) override;
  void newMsg(uint8_t path_len, const char* from_name, const char* text, int msgcount,
             const uint8_t* path = nullptr, int8_t snr = 0,
             uint8_t scope_idx = 0xFF) override;
  void notify(UIEventType t = UIEventType::none) override;
  void loop() override;

  void shutdown(bool restart = false);
};