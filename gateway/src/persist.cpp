#include "persist.h"

#include <Arduino.h>
#include <Preferences.h>
#include <time.h>

#include "state.h"

// Every minute plus on every state change: a reboot loses at most a minute of motion score, and
// flash wear stays low (~2 small writes a minute, spread over the NVS pages).
constexpr uint32_t SAVE_PERIOD_MS = 60 * 1000;
constexpr const char* NVS_NAMESPACE = "ww_cycle";
constexpr uint32_t EPOCH_VALID_S = 1700000000;  // before this the clock hasn't synced

struct SavedCycle {
  CycleSnapshot snap;
  uint32_t epoch_s;  // wall clock at the save, 0 if not synced yet
};

static Preferences prefs;
static bool ready = false;
static uint32_t last_save_ms = 0;
static WasherState saved_state[WASHER_COUNT];

static uint32_t epoch_now() {
  time_t t = time(nullptr);
  return t >= (time_t)EPOCH_VALID_S ? (uint32_t)t : 0;
}

static void key_for(size_t i, char* key) { snprintf(key, 8, "w%u", (unsigned)g_washers[i].node_id); }

void persist_restore() {
  prefs.begin(NVS_NAMESPACE, false);
  const uint32_t now_epoch = epoch_now();
  const uint32_t now = millis();
  xSemaphoreTake(g_state_mtx, portMAX_DELAY);
  for (size_t i = 0; i < WASHER_COUNT; i++) {
    char key[8];
    key_for(i, key);
    SavedCycle s;
    const char* result;
    uint32_t down = 0;
    if (prefs.getBytes(key, &s, sizeof(s)) != sizeof(s)) result = "nothing saved";
    else if (!restore_downtime_ms(s.epoch_s, now_epoch, &down)) result = "too old, dropped";
    else if (!g_washers[i].cycle.restore(s.snap, now, down)) result = "invalid, dropped";
    else result = "restored";
    saved_state[i] = g_washers[i].cycle.state();
    Serial.printf("persist: washer %u %s (state %u, down %lu s)\n", (unsigned)g_washers[i].node_id, result,
                  (unsigned)saved_state[i], (unsigned long)(down / 1000));
  }
  xSemaphoreGive(g_state_mtx);
  last_save_ms = now;
  ready = true;
}

void persist_tick(uint32_t now_ms) {
  if (!ready) return;
  SavedCycle s[WASHER_COUNT];
  bool changed = false;
  xSemaphoreTake(g_state_mtx, portMAX_DELAY);
  for (size_t i = 0; i < WASHER_COUNT; i++) {
    s[i].snap = g_washers[i].cycle.snapshot(now_ms);
    if (g_washers[i].cycle.state() != saved_state[i]) changed = true;
  }
  xSemaphoreGive(g_state_mtx);
  if (!changed && now_ms - last_save_ms < SAVE_PERIOD_MS) return;
  // The flash write (a few ms) happens outside the lock.
  const uint32_t epoch = epoch_now();
  for (size_t i = 0; i < WASHER_COUNT; i++) {
    char key[8];
    key_for(i, key);
    s[i].epoch_s = epoch;
    if (prefs.putBytes(key, &s[i], sizeof(s[i])) == sizeof(s[i])) saved_state[i] = (WasherState)s[i].snap.state;
  }
  last_save_ms = now_ms;
}
