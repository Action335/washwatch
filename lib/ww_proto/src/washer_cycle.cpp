#include "washer_cycle.h"

bool WasherCycle::final_spin_seen() const {
  if (spin_windows_ < SPIN_MIN_WINDOWS) return false;
  const uint32_t late_ms = (uint32_t)nominal_min_ * 60000u / 100u * FINAL_SPIN_PCT;
  return last_spin_ms_ - started_ms_ >= late_ms;
}

CycleEvent WasherCycle::collect() {
  state_ = WasherState::Idle;
  collect_lid_ = true;  // this lid opening took the laundry out; it may or may not reload
  score_ = 0;  // the finished cycle's motion must not count towards the next start
  long_score_ = 0;
  return CycleEvent::Collected;
}

CycleEvent WasherCycle::on_message(const node_msg_t& m, uint32_t now_ms) {
  const bool lid_open = m.flags & FLAG_LID_OPEN;
  if (lid_open) {
    if (!lid_was_open_) collect_lid_ = false;  // a fresh opening; collect() may mark it below
    lid_seen_ = true;
    last_lid_ms_ = now_ms;
  }
  lid_was_open_ = lid_open;

  if (m.flags & FLAG_IMU_FAULT) {
    // No vibration data: only the lid can still tell us the laundry was collected.
    if (state_ == WasherState::Done && lid_open) return collect();
    return CycleEvent::None;
  }

  const bool moving = m.phase != PHASE_IDLE;
  if (moving) {
    if (score_ == 0) run_start_ms_ = now_ms;
    if (score_ < START_WINDOWS) score_++;
    if (long_score_ < START_NO_LID_WINDOWS) long_score_++;
  } else {
    if (score_ > 0) score_--;
    if (long_score_ > 0) long_score_--;
  }
  // Quiet is measured from the first still message we actually received, so a silent (offline)
  // node never counts as quiet time. A lone spike doesn't end a quiet stretch.
  if (moving && score_ >= BUMP_WINDOWS) {
    quiet_ = false;
  } else if (!moving && !quiet_) {
    quiet_ = true;
    quiet_since_ms_ = now_ms;
  }
  // Counted in every state: a spin can come before the start is confirmed.
  if (m.phase == PHASE_SPIN) {
    if (spin_windows_ > 0 && now_ms - last_spin_ms_ > SPIN_GAP_MS) spin_windows_ = 0;
    if (spin_windows_ < UINT16_MAX) spin_windows_++;
    last_spin_ms_ = now_ms;
  }
  const bool sustained = score_ >= START_WINDOWS;
  const uint32_t quiet_ms = quiet_ ? now_ms - quiet_since_ms_ : 0;

  switch (state_) {
    case WasherState::Idle: {
      const bool loaded = lid_seen_ && now_ms - last_lid_ms_ <= LOAD_WINDOW_MS;
      const bool start = !loaded       ? long_score_ >= START_NO_LID_WINDOWS
                         : collect_lid_ ? long_score_ >= START_AFTER_COLLECT_WINDOWS
                                        : sustained;
      if (start) {
        state_ = WasherState::Running;
        started_ms_ = run_start_ms_;  // the cycle began when the motion began
        spin_windows_ = 0;
        return CycleEvent::Started;
      }
      return CycleEvent::None;
    }

    case WasherState::Running:
      if (lid_open && quiet_ && final_spin_seen()) {
        // Collected straight after the final spin, before the quiet time ran out (23 Nov 18:53).
        return collect();
      }
      if (quiet_ms >= DONE_QUIET_MS || (final_spin_seen() && quiet_ms >= SPIN_DONE_QUIET_MS)) {
        state_ = WasherState::Done;
        done_by_spin_ = final_spin_seen();
        done_ms_ = now_ms;
        reminded_ = false;
        return CycleEvent::Done;
      }
      return CycleEvent::None;

    case WasherState::Done:
      if (lid_open) return collect();
      if (sustained && !done_by_spin_ && now_ms - done_ms_ <= RESUME_WITHIN_MS) {
        state_ = WasherState::Running;  // a long soak, not the end; keep the start time
        spin_windows_ = 0;              // that spin wasn't the final one
        return CycleEvent::None;
      }
      if (!reminded_ && now_ms - done_ms_ >= REMIND_AFTER_MS) {
        reminded_ = true;
        return CycleEvent::Reminder;
      }
      return CycleEvent::None;
  }
  return CycleEvent::None;
}

uint16_t WasherCycle::minutes_left(uint32_t now_ms) const {
  if (state_ != WasherState::Running) return 0;
  uint32_t elapsed_min = (now_ms - started_ms_) / 60000;
  return elapsed_min + 1 > nominal_min_ ? 1 : nominal_min_ - elapsed_min;
}

CycleSnapshot WasherCycle::snapshot(uint32_t now_ms) const {
  CycleSnapshot s = {};
  s.version = SNAPSHOT_VERSION;
  s.state = (uint8_t)state_;
  s.bits = (quiet_ ? SNAP_QUIET : 0) | (lid_seen_ ? SNAP_LID_SEEN : 0) | (lid_was_open_ ? SNAP_LID_WAS_OPEN : 0) |
           (collect_lid_ ? SNAP_COLLECT_LID : 0) | (done_by_spin_ ? SNAP_DONE_BY_SPIN : 0) |
           (reminded_ ? SNAP_REMINDED : 0);
  s.score = score_;
  s.long_score = long_score_;
  s.spin_windows = spin_windows_;
  s.nominal_min = nominal_min_;
  s.age_started_ms = now_ms - started_ms_;
  s.age_done_ms = now_ms - done_ms_;
  s.age_quiet_ms = now_ms - quiet_since_ms_;
  s.age_lid_ms = now_ms - last_lid_ms_;
  s.age_run_start_ms = now_ms - run_start_ms_;
  s.age_last_spin_ms = now_ms - last_spin_ms_;
  return s;
}

bool WasherCycle::restore(const CycleSnapshot& s, uint32_t now_ms, uint32_t downtime_ms) {
  if (s.version != SNAPSHOT_VERSION || s.nominal_min != nominal_min_ || s.state > (uint8_t)WasherState::Done ||
      s.score > START_WINDOWS || s.long_score > START_NO_LID_WINDOWS)
    return false;
  state_ = (WasherState)s.state;
  quiet_ = s.bits & SNAP_QUIET;
  lid_seen_ = s.bits & SNAP_LID_SEEN;
  lid_was_open_ = s.bits & SNAP_LID_WAS_OPEN;
  collect_lid_ = s.bits & SNAP_COLLECT_LID;
  done_by_spin_ = s.bits & SNAP_DONE_BY_SPIN;
  reminded_ = s.bits & SNAP_REMINDED;
  score_ = s.score;
  long_score_ = s.long_score;
  spin_windows_ = s.spin_windows;
  // Unsigned wrap-around is fine: every use is a difference with a later now_ms.
  started_ms_ = now_ms - s.age_started_ms - downtime_ms;
  done_ms_ = now_ms - s.age_done_ms - downtime_ms;
  quiet_since_ms_ = now_ms - s.age_quiet_ms;
  last_lid_ms_ = now_ms - s.age_lid_ms - downtime_ms;
  run_start_ms_ = now_ms - s.age_run_start_ms - downtime_ms;
  last_spin_ms_ = now_ms - s.age_last_spin_ms - downtime_ms;
  return true;
}

bool restore_downtime_ms(uint32_t saved_epoch_s, uint32_t now_epoch_s, uint32_t* downtime_ms) {
  *downtime_ms = 0;
  if (saved_epoch_s == 0 || now_epoch_s == 0 || now_epoch_s < saved_epoch_s) return true;
  const uint32_t gap_s = now_epoch_s - saved_epoch_s;
  if (gap_s > MAX_RESTORE_GAP_MS / 1000) return false;
  *downtime_ms = gap_s * 1000;
  return true;
}
