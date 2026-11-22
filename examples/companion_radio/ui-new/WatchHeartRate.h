#pragma once
// =============================================================================
// WatchHeartRate -- Bluetooth heart rate receiver for the watch (HR builds only,
// MECK_HR_MONITOR).
//
// Connects out to the first nearby device advertising the standard Bluetooth
// Heart Rate service (0x180D) and subscribes to Heart Rate Measurement
// (0x2A37). No pairing is requested. Works with anything that broadcasts that
// service: a Garmin watch in heart rate broadcast mode, a chest strap, an arm
// band.
//
// Bluetooth is NOT powered at boot. start() powers it on the first call (the
// first time the Heart tile is opened) and it then stays on until the next
// restart. All Bluetooth work runs on its own task, so the mesh loop is never
// blocked by a scan or a connect.
//
// stop() (long-press on the Heart page) disconnects from the monitor or ends
// the search and leaves the receiver idle; Bluetooth itself stays powered.
// Only resume() (another long-press) starts it searching again.
// =============================================================================
#if defined(MECK_HR_MONITOR)

namespace WatchHR {

enum State {
  HR_OFF = 0,       // start() has not been called yet
  HR_SCANNING,      // looking for a heart rate monitor
  HR_CONNECTING,    // found one, connecting
  HR_CONNECTED,     // connected and subscribed
  HR_LOST,          // connection dropped; a new search follows shortly
  HR_STOPPED        // stopped from the Heart page; idle until resume()
};

void start();               // first call powers Bluetooth and starts the task; later calls do nothing
void stop();                // disconnect / end the search and stay idle (takes effect within ~5 s)
void resume();              // leave the stopped state and search again
bool isStopped();           // true from stop() until resume()
State state();
int bpm();                  // latest reading; 0 when not connected or no reading in the last 10 s
const char* deviceName();   // name of the connected monitor ("HR monitor" if it sent none)

}  // namespace WatchHR

#endif  // MECK_HR_MONITOR