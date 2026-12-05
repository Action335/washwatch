#include <unity.h>

#include "phase_ai.h"

void setUp() {}
void tearDown() {}

static node_msg_t win(uint32_t seq, uint16_t vstd, uint16_t lo = 1, uint16_t hi = 2, uint8_t flags = 0,
                      uint16_t std_mg = 2, uint16_t p2p = 10) {
  node_msg_t m = {};
  m.ver = MSG_VERSION;
  m.node_id = 1;
  m.seq = seq;
  m.std_mg = std_mg;
  m.p2p_mg = p2p;
  m.vstd_mg = vstd;
  m.lo_mg = lo;
  m.hi_mg = hi;
  m.flags = flags;
  return m;
}

// f[5 + 5k + i]: span k (1, 5, 10 min), i = vstd mean, vstd max, lo mean, hi mean, moving share.
static float ctx(const float* f, int span, int i) { return f[5 + 5 * span + i]; }

void test_first_window_is_its_own_context() {
  PhaseAI ai;
  float f[PHASE_MODEL_N_FEATURES];
  ai.features(win(1, 9, 3, 4, 0, 5, 40), 1000, true, f);
  TEST_ASSERT_EQUAL_FLOAT(5, f[0]);
  TEST_ASSERT_EQUAL_FLOAT(40, f[1]);
  TEST_ASSERT_EQUAL_FLOAT(9, f[2]);
  TEST_ASSERT_EQUAL_FLOAT(3, f[3]);
  TEST_ASSERT_EQUAL_FLOAT(4, f[4]);
  for (int k = 0; k < 3; k++) {
    TEST_ASSERT_EQUAL_FLOAT(9, ctx(f, k, 0));
    TEST_ASSERT_EQUAL_FLOAT(9, ctx(f, k, 1));
    TEST_ASSERT_EQUAL_FLOAT(3, ctx(f, k, 2));
    TEST_ASSERT_EQUAL_FLOAT(4, ctx(f, k, 3));
    TEST_ASSERT_EQUAL_FLOAT(1, ctx(f, k, 4));  // 9 >= PHASE_AI_MOVING_MG
  }
}

// Spans are (now - span, now], like pandas' time windows: a window exactly one span old is out.
void test_span_edges() {
  PhaseAI ai;
  float f[PHASE_MODEL_N_FEATURES];
  ai.features(win(1, 10), 0, true, f);
  ai.features(win(2, 20), 60000, true, f);
  TEST_ASSERT_EQUAL_FLOAT(20, ctx(f, 0, 0));  // 1 min: the 10 is exactly 60 s old
  TEST_ASSERT_EQUAL_FLOAT(15, ctx(f, 1, 0));
  TEST_ASSERT_EQUAL_FLOAT(15, ctx(f, 2, 0));
  TEST_ASSERT_EQUAL_FLOAT(20, ctx(f, 1, 1));
  ai.features(win(3, 30), 600000, true, f);
  TEST_ASSERT_EQUAL_FLOAT(30, ctx(f, 1, 0));  // 5 min: the 20 is 540 s old
  TEST_ASSERT_EQUAL_FLOAT(25, ctx(f, 2, 0));  // 10 min: 20 and 30; the 10 is exactly 600 s old
}

// A window the training log would have skipped counts for its own features but is not remembered.
void test_unkept_window_counts_only_for_itself() {
  PhaseAI ai;
  float f[PHASE_MODEL_N_FEATURES];
  ai.features(win(1, 3), 0, true, f);
  ai.features(win(2, 9), 2000, false, f);
  TEST_ASSERT_EQUAL_FLOAT(6, ctx(f, 0, 0));
  TEST_ASSERT_EQUAL_FLOAT(0.5f, ctx(f, 0, 4));
  ai.features(win(3, 5), 4000, true, f);
  TEST_ASSERT_EQUAL_FLOAT(4, ctx(f, 0, 0));  // (3 + 5) / 2: the 9 is gone
  TEST_ASSERT_EQUAL_FLOAT(5, ctx(f, 0, 1));
  TEST_ASSERT_EQUAL_FLOAT(0, ctx(f, 0, 4));
}

// The same windows the Feed kept when the training data was logged (LogGate, 22-26 Nov 2026).
void test_keeps_what_the_training_log_kept() {
  PhaseAI ai;
  TEST_ASSERT_FALSE(ai.keeps(win(1, 3), 0, 0));                                 // quiet
  TEST_ASSERT_TRUE(ai.keeps(win(15, 3), 0, 2000));                              // one quiet window in 15
  TEST_ASSERT_TRUE(ai.keeps(win(16, 3, 1, 2, FLAG_LID_OPEN), 0, 4000));         // the lid opened
  TEST_ASSERT_FALSE(ai.keeps(win(17, 3, 1, 2, FLAG_LID_OPEN), FLAG_LID_OPEN, 6000));  // still open
  TEST_ASSERT_TRUE(ai.keeps(win(18, 3), FLAG_LID_OPEN, 8000));                  // closed again
  TEST_ASSERT_TRUE(ai.keeps(win(19, PHASE_AI_MOVING_MG), 0, 10000));            // moving
  TEST_ASSERT_TRUE(ai.keeps(win(20, 3), 0, 10000 + PHASE_AI_HOLD_MS - 1));      // within the hold
  TEST_ASSERT_FALSE(ai.keeps(win(21, 3), 0, 10000 + PHASE_AI_HOLD_MS));
  TEST_ASSERT_FALSE(ai.keeps(win(22, 50, 1, 2, FLAG_IMU_FAULT), 0, 10000 + PHASE_AI_HOLD_MS + 2000));  // no data
}

// Past its capacity the buffer drops the oldest windows; the spans see the newest ones.
void test_buffer_wraps() {
  PhaseAI ai;
  float f[PHASE_MODEL_N_FEATURES];
  const uint32_t n = PHASE_AI_CAPACITY + 50;
  for (uint32_t i = 0; i < n; i++) ai.features(win(i, i < PHASE_AI_CAPACITY ? 10 : 40), i * 1000, true, f);
  TEST_ASSERT_EQUAL_FLOAT((10 * 10 + 50 * 40) / 60.0f, ctx(f, 0, 0));  // 1 s apart: 60 in 1 min
  TEST_ASSERT_EQUAL_FLOAT(((PHASE_AI_CAPACITY - 50) * 10 + 50 * 40) / (float)PHASE_AI_CAPACITY, ctx(f, 2, 0));
}

void test_imu_fault_keeps_the_last_phase() {
  PhaseAI ai;
  TEST_ASSERT_FALSE(ai.has_phase());
  uint8_t p = ai.on_window(win(1, 3), 0, 0);
  TEST_ASSERT_TRUE(ai.has_phase());
  TEST_ASSERT_EQUAL(p, ai.on_window(win(2, 0, 0, 0, FLAG_IMU_FAULT), 0, 2000));
  TEST_ASSERT_EQUAL(p, ai.phase());
}

// The trained tree on steady windows at the labelled medians (feed_all.csv, 22-26 Nov 2026).
void test_model_on_typical_windows() {
  PhaseAI idle, wash, spin1, spin2;
  uint8_t p = 0;
  for (uint32_t i = 1; i <= 300; i++) p = idle.on_window(win(i, 3, 1, 2, 0, 2, 12), 0, i * 2000);
  TEST_ASSERT_EQUAL(PHASE_IDLE, p);
  for (uint32_t i = 1; i <= 150; i++) p = wash.on_window(win(i, 10, 3, 7, 0, 3, 18), 0, i * 2000);
  TEST_ASSERT_EQUAL(PHASE_WASH, p);  // washer 2 wash
  for (uint32_t i = 1; i <= 90; i++) p = spin1.on_window(win(i, 132, 87, 42, 0, 43, 169), 0, i * 2000);
  TEST_ASSERT_EQUAL(PHASE_SPIN, p);  // washer 1 spin
  for (uint32_t i = 1; i <= 90; i++) p = spin2.on_window(win(i, 57, 30, 24, 0, 14, 69), 0, i * 2000);
  TEST_ASSERT_EQUAL(PHASE_SPIN, p);  // washer 2 spin
}

void test_phase_gate() {
  // The model decides, but never for a window that isn't vibrating now.
  TEST_ASSERT_EQUAL(PHASE_IDLE, phase_gate(PHASE_IDLE, PHASE_WASH));
  TEST_ASSERT_EQUAL(PHASE_IDLE, phase_gate(PHASE_IDLE, PHASE_SPIN));
  TEST_ASSERT_EQUAL(PHASE_IDLE, phase_gate(PHASE_WASH, PHASE_IDLE));
  TEST_ASSERT_EQUAL(PHASE_SPIN, phase_gate(PHASE_WASH, PHASE_SPIN));
  TEST_ASSERT_EQUAL(PHASE_WASH, phase_gate(PHASE_SPIN, PHASE_WASH));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_first_window_is_its_own_context);
  RUN_TEST(test_span_edges);
  RUN_TEST(test_unkept_window_counts_only_for_itself);
  RUN_TEST(test_keeps_what_the_training_log_kept);
  RUN_TEST(test_buffer_wraps);
  RUN_TEST(test_imu_fault_keeps_the_last_phase);
  RUN_TEST(test_model_on_typical_windows);
  RUN_TEST(test_phase_gate);
  return UNITY_END();
}
