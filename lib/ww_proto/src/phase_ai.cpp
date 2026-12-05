#include "phase_ai.h"

bool PhaseAI::keeps(const node_msg_t& m, uint8_t prev_flags, uint32_t now_ms) {
  const bool fault = m.flags & FLAG_IMU_FAULT;
  if (!fault && m.vstd_mg >= PHASE_AI_MOVING_MG) {
    moved_ = true;
    last_moving_ms_ = now_ms;
    return true;
  }
  if (moved_ && now_ms - last_moving_ms_ < PHASE_AI_HOLD_MS) return true;  // unsigned: survives millis() wrap
  if ((m.flags ^ prev_flags) & FLAG_LID_OPEN) return true;
  return m.seq % PHASE_AI_IDLE_EVERY == 0;
}

void PhaseAI::features(const node_msg_t& m, uint32_t now_ms, bool keep, float f[PHASE_MODEL_N_FEATURES]) {
  if (keep) {
    buf_[next_] = {now_ms, m.vstd_mg, m.lo_mg, m.hi_mg};
    next_ = (next_ + 1) % PHASE_AI_CAPACITY;
    if (count_ < PHASE_AI_CAPACITY) count_++;
  }
  // Integer sums, so the means come out exactly as pandas computes them from the Feed.
  uint32_t n[PHASE_AI_SPANS] = {}, moving[PHASE_AI_SPANS] = {};
  uint32_t sum_vstd[PHASE_AI_SPANS] = {}, sum_lo[PHASE_AI_SPANS] = {}, sum_hi[PHASE_AI_SPANS] = {};
  uint16_t max_vstd[PHASE_AI_SPANS] = {};
  auto add = [&](uint32_t t_ms, uint16_t vstd, uint16_t lo, uint16_t hi) {
    const uint32_t age = now_ms - t_ms;
    for (size_t k = 0; k < PHASE_AI_SPANS; k++) {
      if (age >= PHASE_AI_SPAN_MS[k]) continue;
      n[k]++;
      sum_vstd[k] += vstd;
      sum_lo[k] += lo;
      sum_hi[k] += hi;
      if (vstd >= PHASE_AI_MOVING_MG) moving[k]++;
      if (vstd > max_vstd[k]) max_vstd[k] = vstd;
    }
  };
  if (!keep) add(now_ms, m.vstd_mg, m.lo_mg, m.hi_mg);
  // Newest first; stop at the first window older than the longest span.
  for (size_t i = 0; i < count_; i++) {
    const Entry& e = buf_[(next_ + PHASE_AI_CAPACITY - 1 - i) % PHASE_AI_CAPACITY];
    if (now_ms - e.t_ms >= PHASE_AI_SPAN_MS[PHASE_AI_SPANS - 1]) break;
    add(e.t_ms, e.vstd, e.lo, e.hi);
  }

  f[0] = m.std_mg;
  f[1] = m.p2p_mg;
  f[2] = m.vstd_mg;
  f[3] = m.lo_mg;
  f[4] = m.hi_mg;
  for (size_t k = 0; k < PHASE_AI_SPANS; k++) {
    float* g = f + 5 + 5 * k;
    const double d = n[k] > 0 ? (double)n[k] : 1.0;  // never 0: m itself is always in every span
    g[0] = (float)(sum_vstd[k] / d);
    g[1] = max_vstd[k];
    g[2] = (float)(sum_lo[k] / d);
    g[3] = (float)(sum_hi[k] / d);
    g[4] = (float)(moving[k] / d);
  }
}

uint8_t PhaseAI::on_window(const node_msg_t& m, uint8_t prev_flags, uint32_t now_ms) {
  if (m.flags & FLAG_IMU_FAULT) return phase_;
  const bool keep = keeps(m, prev_flags, now_ms);
  float f[PHASE_MODEL_N_FEATURES];
  features(m, now_ms, keep, f);
  phase_ = phase_model_predict(f);
  has_phase_ = true;
  return phase_;
}
