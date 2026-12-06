// Gateway-side cycle logic for one washer: IDLE -> RUNNING -> DONE -> (lid opened) IDLE.
// Driven only by node messages, so a node that goes silent can't fake a finished cycle.
// Time is passed in, so it runs on the PC too.
#pragma once
#include <stdint.h>
#include "ww_msg.h"

// Done rule, from the real cycles of 22-24 Nov 2026:
// - Normally: the final spin has ended and SPIN_DONE_QUIET_MS of quiet followed (washer 2 on
//   7 Nov finished ~75 s after its last spin). A spin counts as final only if it is long
//   (SPIN_MIN_WINDOWS) and ends late in the cycle (FINAL_SPIN_PCT of the nominal length):
//   washer 1 also spins mid-cycle (24 Nov: spin at 24-33 min, quiet rinse ~17 min, final spin
//   at 52-58 min of ~60).
// - Fallback when no final spin was seen (short program, IMU trouble): DONE_QUIET_MS of quiet.
//   It must stay above the longest mid-cycle quiet (washer 1 rinse ~17 min, washer 2 6-10 min).
constexpr uint32_t DONE_QUIET_MS = 25 * 60 * 1000;
constexpr uint32_t SPIN_DONE_QUIET_MS = 2 * 60 * 1000;
constexpr uint16_t SPIN_MIN_WINDOWS = 45;        // 90 s of spin windows in one spin
constexpr uint32_t SPIN_GAP_MS = 2 * 60 * 1000;  // spin windows further apart = a new spin
constexpr uint8_t FINAL_SPIN_PCT = 75;
constexpr uint32_t REMIND_AFTER_MS = 15 * 60 * 1000;  // done and still not collected
// Motion score: +1 per moving window, -1 per still one, capped at START_WINDOWS. A cycle starts
// or resumes when it reaches START_WINDOWS (30 s of motion), so agitator pauses don't reset it.
// A moving window only breaks a quiet stretch once the score reaches BUMP_WINDOWS: idle washers
// throw single spikes (vstd 10-30 mg) every few minutes.
// Loading a top-loader means opening its lid, so without a lid opening in the last LOAD_WINDOW_MS
// a start needs START_NO_LID_WINDOWS (15 min, a second score with that cap) instead. Replayed
// false starts without it: 24 Nov 12:52 something shook both idle washers for minutes, and on
// 23 Nov 20:44 washer 2 picked up washer 1's spin next to it (spins last up to ~9 min). The
// The lid opening that collects the laundry may also reload it (22 Nov 14:41, 100 s) or not
// (25 Nov 12:18, then a false start at 12:26 on daytime noise that only reached 30 s of net
// motion); its length doesn't tell (collect-only openings took 10-115 s). So after a collecting
// opening a start needs START_AFTER_COLLECT_WINDOWS (3 min of net motion; a real wash gets there
// in ~3 min, idle noise peaked at ~50 windows over 22-26 Nov). A fresh opening needs only
// START_WINDOWS. Washer 1 fills for up to ~10 min with hardly any vibration before it washes
// (25 Nov: lid closed 23:37:22, start score full at 23:47:30), so the window is 15 min. A reed
// that misses the loading still lets a cycle start, just later.
constexpr uint8_t START_WINDOWS = 15;
constexpr uint16_t START_AFTER_COLLECT_WINDOWS = 90;
constexpr uint16_t START_NO_LID_WINDOWS = 450;
constexpr uint32_t LOAD_WINDOW_MS = 15 * 60 * 1000;
// DONE -> RUNNING again (a soak longer than DONE_QUIET_MS) only when DONE came from the quiet
// fallback, not from a final spin, and only within RESUME_WITHIN_MS of it. Otherwise noise and
// the neighbour's spin, which shakes this washer too (25 Nov 20:19), reopened a finished cycle
// again and again (25 Nov: DONE at 12:57, 14:31, 18:47 and 21:45 for one false start).
constexpr uint32_t RESUME_WITHIN_MS = 20 * 60 * 1000;
constexpr uint8_t BUMP_WINDOWS = 3;

enum class WasherState : uint8_t { Idle, Running, Done };
enum class CycleEvent : uint8_t { None, Started, Done, Reminder, Collected };

// Saved to flash so a gateway reboot mid-cycle doesn't forget the cycle (6 Dec 2026: a brownout at
// 10:53 reset both running washers to Idle; washer 1's gentle wash was never picked up again and
// got no done alert). Times are kept as ages (ms before the save), since millis() restarts at 0.
constexpr uint8_t SNAPSHOT_VERSION = 1;
// A snapshot older than this (by wall clock) is dropped: the washer may have finished, been
// emptied and reloaded meanwhile. A brownout reboot is back in well under a minute.
constexpr uint32_t MAX_RESTORE_GAP_MS = 30 * 60 * 1000;

struct CycleSnapshot {
  uint8_t version;
  uint8_t state;
  uint8_t bits;  // SNAP_* below
  uint8_t score;
  uint16_t long_score;
  uint16_t spin_windows;
  uint16_t nominal_min;
  uint16_t reserved;
  uint32_t age_started_ms;
  uint32_t age_done_ms;
  uint32_t age_quiet_ms;
  uint32_t age_lid_ms;
  uint32_t age_run_start_ms;
  uint32_t age_last_spin_ms;
};
enum : uint8_t {
  SNAP_QUIET = 1, SNAP_LID_SEEN = 2, SNAP_LID_WAS_OPEN = 4,
  SNAP_COLLECT_LID = 8, SNAP_DONE_BY_SPIN = 16, SNAP_REMINDED = 32,
};

// How long the gateway was down, from the wall-clock (epoch seconds, 0 = unknown) of the save and
// of now. Unknown clocks count as a quick reboot (0). Returns false if the snapshot is too old.
bool restore_downtime_ms(uint32_t saved_epoch_s, uint32_t now_epoch_s, uint32_t* downtime_ms);

class WasherCycle {
 public:
  // nominal_min: the washer's usual cycle length, for minutes left and for telling the final
  // spin from a mid-cycle one.
  explicit WasherCycle(uint16_t nominal_min) : nominal_min_(nominal_min) {}
  // Uses m.phase: the gateway sets it with phase_gate(phase_from_bands(), PhaseAI) before calling.
  CycleEvent on_message(const node_msg_t& m, uint32_t now_ms);
  WasherState state() const { return state_; }
  // 0 unless running; while running it counts down but stays at least 1.
  uint16_t minutes_left(uint32_t now_ms) const;

  CycleSnapshot snapshot(uint32_t now_ms) const;
  // Puts back a saved cycle. The downtime counts towards the cycle's length (started, done, lid,
  // spin times move back by it) but not towards quiet: no data came in, so it isn't known to be
  // quiet. Returns false and changes nothing if the snapshot is invalid or for another washer.
  bool restore(const CycleSnapshot& s, uint32_t now_ms, uint32_t downtime_ms);

 private:
  bool final_spin_seen() const;
  CycleEvent collect();

  uint16_t nominal_min_;
  WasherState state_ = WasherState::Idle;
  uint32_t started_ms_ = 0;
  uint32_t done_ms_ = 0;
  uint32_t quiet_since_ms_ = 0;
  bool quiet_ = false;         // no real motion since quiet_since_ms_
  uint8_t score_ = 0;          // motion score, see START_WINDOWS
  uint16_t long_score_ = 0;     // the same, capped at START_NO_LID_WINDOWS
  bool lid_seen_ = false;      // the lid has opened since boot
  uint32_t last_lid_ms_ = 0;   // when it was last seen open
  bool lid_was_open_ = false;  // the lid was open in the previous message
  bool collect_lid_ = false;   // the latest lid opening collected the laundry
  bool done_by_spin_ = false;  // the last DONE followed a final spin
  uint32_t run_start_ms_ = 0;  // when the score last rose from 0
  uint16_t spin_windows_ = 0;  // spin windows in the latest spin (stops counting at 65535)
  uint32_t last_spin_ms_ = 0;
  bool reminded_ = false;  // the reminder for this Done was sent
};
