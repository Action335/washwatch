// On-device washer phase classifier (E7): the decision tree that tools/train_phase.py trained on
// the real cycles (phase_model.h, generated) and the 20 features it needs, computed live from one
// washer's windows on the gateway.
//
// The tree answers "which phase of a cycle is this washer in" (idle / wash / spin), so a quiet soak
// inside a cycle counts as wash. WasherCycle runs on phase_gate(band, model) below, so the model's
// answer drives the cycle state, the servo dial/flag and the Discord alerts; it is also reported raw
// as the shadow's ai_phase. Replaying all labelled cycles (tools/replay_cycle --ai) gives the same
// start/done/collected times as the band rule alone (0-3 min), with no false starts.
//
// Training saw only the windows the Feed holds, so the context here is built from the same subset,
// chosen by the rule the gateway logged with when that data was recorded (22-26 Nov 2026, LogGate):
// every window from a moving one (vstd >= PHASE_AI_MOVING_MG) until PHASE_AI_HOLD_MS after the last,
// every lid change, and one quiet window in PHASE_AI_IDLE_EVERY otherwise. The window being classified
// always counts, as in training (pandas time windows (t - span, t] include the row itself).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "phase_model.h"
#include "ww_msg.h"

constexpr uint16_t PHASE_AI_MOVING_MG = 6;              // MOVING_MG in train_phase.py, LOG_MOVING_VSTD_MG
constexpr uint32_t PHASE_AI_HOLD_MS = 10 * 60 * 1000;   // LOG_HOLD_MS
constexpr uint32_t PHASE_AI_IDLE_EVERY = 15;            // IDLE_LOG_EVERY
constexpr size_t PHASE_AI_SPANS = 3;
constexpr uint32_t PHASE_AI_SPAN_MS[PHASE_AI_SPANS] = {60000, 300000, 600000};  // CONTEXT_WINDOWS
// 10 min of 2 s windows is ~300 live. The Feed's timestamps are whole seconds, so its 10-min spans
// hold up to 343 rows (22-25 Nov 2026); the replay needs room for those to match training exactly.
constexpr size_t PHASE_AI_CAPACITY = 400;

// The phase WasherCycle runs on (closed loop, M4): the model decides idle / wash / spin, but only for
// a window that is vibrating now (the band rule's motion check). The model's 1-10 min context keeps
// saying "wash" for a while after the drum stops, which alone gave false starts on ambient bumps
// and would delay "done"; the gate cuts that lag without overriding the model's wash/spin call.
constexpr uint8_t phase_gate(uint8_t band_phase, uint8_t ai_phase) {
  return band_phase == PHASE_IDLE ? PHASE_IDLE : ai_phase;
}

class PhaseAI {
 public:
  // Whether the Feed would have kept this window when the training data was logged.
  // prev_flags: flags of the node's previous accepted message (0 if none).
  bool keeps(const node_msg_t& m, uint8_t prev_flags, uint32_t now_ms);
  // The model's inputs for window m at now_ms, in phase_model.h's order: m's own five values, then
  // per span the mean and max of vstd, the means of lo and hi and the share of moving windows, over
  // the kept windows in (now_ms - span, now_ms] plus m. Stores m in the context first if keep.
  void features(const node_msg_t& m, uint32_t now_ms, bool keep, float f[PHASE_MODEL_N_FEATURES]);
  // One accepted (not duplicate) message: classifies it and returns PHASE_*. An IMU fault window has
  // no vibration data, so it is skipped and the previous answer returned.
  uint8_t on_window(const node_msg_t& m, uint8_t prev_flags, uint32_t now_ms);
  uint8_t phase() const { return phase_; }
  bool has_phase() const { return has_phase_; }  // false until the first window was classified

 private:
  struct Entry {
    uint32_t t_ms;
    uint16_t vstd, lo, hi;
  };
  Entry buf_[PHASE_AI_CAPACITY] = {};
  size_t next_ = 0;   // where the next window goes
  size_t count_ = 0;  // stored windows, at most PHASE_AI_CAPACITY
  bool moved_ = false;
  uint32_t last_moving_ms_ = 0;
  uint8_t phase_ = PHASE_IDLE;
  bool has_phase_ = false;
};
