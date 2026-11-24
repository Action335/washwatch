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
// window is short because collecting also opens the lid (24 Nov: collected 12:36, false start
// 12:52); real loads opened the lid 0-9 min before the start. A reed that misses the loading
// still lets a cycle start, just later.
constexpr uint8_t START_WINDOWS = 15;
constexpr uint16_t START_NO_LID_WINDOWS = 450;
constexpr uint32_t LOAD_WINDOW_MS = 10 * 60 * 1000;
constexpr uint8_t BUMP_WINDOWS = 3;

enum class WasherState : uint8_t { Idle, Running, Done };
enum class CycleEvent : uint8_t { None, Started, Done, Reminder, Collected };

class WasherCycle {
 public:
  // nominal_min: the washer's usual cycle length, for minutes left and for telling the final
  // spin from a mid-cycle one.
  explicit WasherCycle(uint16_t nominal_min) : nominal_min_(nominal_min) {}
  // Uses m.phase: the gateway sets it with phase_from_bands() before calling.
  CycleEvent on_message(const node_msg_t& m, uint32_t now_ms);
  WasherState state() const { return state_; }
  // 0 unless running; while running it counts down but stays at least 1.
  uint16_t minutes_left(uint32_t now_ms) const;

 private:
  bool final_spin_seen() const;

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
  uint32_t run_start_ms_ = 0;  // when the score last rose from 0
  uint16_t spin_windows_ = 0;  // spin windows in the latest spin (stops counting at 65535)
  uint32_t last_spin_ms_ = 0;
  bool reminded_ = false;  // the reminder for this Done was sent
};
