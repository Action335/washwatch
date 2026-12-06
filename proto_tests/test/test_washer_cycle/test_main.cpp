#include <unity.h>
#include "features.h"
#include "washer_cycle.h"

void setUp() {}
void tearDown() {}

constexpr uint32_t MIN = 60000;

static node_msg_t msg(uint8_t phase, bool lid_open = false, bool imu_fault = false) {
  node_msg_t m = {};
  m.ver = MSG_VERSION;
  m.node_id = 1;
  m.phase = phase;
  m.flags = (lid_open ? FLAG_LID_OPEN : 0) | (imu_fault ? FLAG_IMU_FAULT : 0);
  return m;
}

// Feeds one message every 2 s from t0 up to (not including) t1; returns the last event seen.
static CycleEvent feed(WasherCycle& c, uint8_t phase, uint32_t t0, uint32_t t1, bool lid_open = false) {
  CycleEvent last = CycleEvent::None;
  for (uint32_t t = t0; t < t1; t += 2000) {
    CycleEvent e = c.on_message(msg(phase, lid_open), t);
    if (e != CycleEvent::None) last = e;
  }
  return last;
}

// Someone opens the lid to load the washer (a still window with the lid open).
static void load(WasherCycle& c, uint32_t t) { c.on_message(msg(PHASE_IDLE, true), t); }

void test_starts_idle() {
  WasherCycle c(45);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
  TEST_ASSERT_EQUAL(0, c.minutes_left(0));
}

// Sustained motion: START_WINDOWS moving messages in a row, 2 s apart, from t0.
static CycleEvent start(WasherCycle& c, uint32_t t0) {
  load(c, t0);
  return feed(c, PHASE_WASH, t0, t0 + START_WINDOWS * 2000);
}

void test_motion_starts_a_cycle() {
  WasherCycle c(45);
  TEST_ASSERT_TRUE(start(c, 1000) == CycleEvent::Started);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
  // The cycle started at the first moving window, not when the debounce completed.
  TEST_ASSERT_EQUAL(35, c.minutes_left(1000 + 10 * MIN));
}

void test_isolated_bump_does_not_start_a_cycle() {
  // e.g. someone leaning on it, even right after loading
  WasherCycle c(45);
  load(c, 0);
  const uint32_t bump = (START_WINDOWS - 1) * 2000;
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, 0, bump) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, bump, 2 * bump) == CycleEvent::None);  // the score decays
  TEST_ASSERT_TRUE(feed(c, PHASE_SPIN, 2 * bump, 3 * bump) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_agitator_pauses_do_not_stop_a_start() {
  // A gentle wash: 3 moving windows, 1 still, over and over.
  WasherCycle c(60);
  load(c, 0);
  CycleEvent e = CycleEvent::None;
  for (uint32_t i = 0; i < 4 * START_WINDOWS && e == CycleEvent::None; i++)
    e = c.on_message(msg(i % 4 == 3 ? PHASE_IDLE : PHASE_WASH), i * 2000);
  TEST_ASSERT_TRUE(e == CycleEvent::Started);
}

void test_start_without_lid_needs_long_motion() {
  // 23 Nov 20:44: washer 2 picked up washer 1's spin next to it. No lid, no quick start.
  WasherCycle c(83);
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, 0, 10 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
  // A reed that missed the loading still lets a real cycle start, 15 min in.
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, 10 * MIN, 16 * MIN) == CycleEvent::Started);
  TEST_ASSERT_EQUAL(83 - 16, c.minutes_left(16 * MIN));  // started at the first moving window
}

void test_lid_opened_long_ago_is_not_loading() {
  // 24 Nov: laundry collected 12:36 (lid open), both washers shaken from 12:46.
  WasherCycle c(83);
  load(c, 0);
  const uint32_t t = LOAD_WINDOW_MS + 2000;
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, t, t + 5 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_minutes_left_never_reaches_zero_while_running() {
  WasherCycle c(45);
  start(c, 0);
  TEST_ASSERT_EQUAL(1, c.minutes_left(60 * MIN));
}

void test_short_pause_is_not_done() {
  WasherCycle c(45);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 10 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 10 * MIN, 10 * MIN + DONE_QUIET_MS - 2000) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
  const uint32_t resume = 10 * MIN + DONE_QUIET_MS - 2000;
  feed(c, PHASE_SPIN, resume, resume + MIN);  // the cycle carries on after a soak
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_washer2_mid_cycle_gap_is_not_done() {
  // Washer 2 on 7 Nov 2026: rinse ended 14:39, quiet until the spin at 14:47-14:48 (~8 min).
  WasherCycle c(83);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 22 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 22 * MIN, 30 * MIN) == CycleEvent::None);
  feed(c, PHASE_SPIN, 30 * MIN, 36 * MIN);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_long_quiet_after_running_is_done() {
  // The fallback when no final spin was seen.
  WasherCycle c(45);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 40 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 40 * MIN, 40 * MIN + DONE_QUIET_MS + 2000) == CycleEvent::Done);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  TEST_ASSERT_EQUAL(0, c.minutes_left(45 * MIN));
}

void test_offline_gap_does_not_fake_done() {
  WasherCycle c(45);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 5 * MIN);
  // Node silent for 10 min, then one quiet message: no evidence of any quiet time yet.
  TEST_ASSERT_TRUE(c.on_message(msg(PHASE_IDLE), 15 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_opening_the_lid_collects_finished_laundry() {
  WasherCycle c(45);
  load(c, 0);
  const uint32_t after_done = 30 * MIN + DONE_QUIET_MS + MIN;
  feed(c, PHASE_WASH, 0, 30 * MIN);
  feed(c, PHASE_IDLE, 30 * MIN, after_done);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  TEST_ASSERT_TRUE(c.on_message(msg(PHASE_IDLE, true), after_done + MIN) == CycleEvent::Collected);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_lid_open_while_running_is_ignored() {
  WasherCycle c(45);
  start(c, 0);
  TEST_ASSERT_TRUE(c.on_message(msg(PHASE_WASH, true), START_WINDOWS * 2000) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_one_reminder_when_left_uncollected() {
  WasherCycle c(45);
  load(c, 0);
  const uint32_t done_at = 30 * MIN + DONE_QUIET_MS;  // quiet from 30 min
  feed(c, PHASE_WASH, 0, 30 * MIN);
  feed(c, PHASE_IDLE, 30 * MIN, done_at + MIN);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  const uint32_t remind_at = done_at + REMIND_AFTER_MS;
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, done_at + MIN, remind_at - MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, remind_at - MIN, remind_at + 3 * MIN) == CycleEvent::Reminder);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, remind_at + 3 * MIN, remind_at + 40 * MIN) == CycleEvent::None);  // only once
}

void test_motion_after_done_resumes_running() {
  // A long soak looked like the end; the final spin proves it wasn't.
  WasherCycle c(90);
  load(c, 0);
  const uint32_t t = 20 * MIN + DONE_QUIET_MS + MIN;
  feed(c, PHASE_WASH, 0, 20 * MIN);
  feed(c, PHASE_IDLE, 20 * MIN, t);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  const uint32_t t_end = t + START_WINDOWS * 2000;
  TEST_ASSERT_TRUE(feed(c, PHASE_SPIN, t, t_end) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
  TEST_ASSERT_EQUAL(90 - t_end / MIN, c.minutes_left(t_end));  // keeps the original start time (0)
}

void test_bump_while_done_stays_done() {
  // A neighbour's spin must not reopen a finished cycle (and later send a second "done").
  WasherCycle c(45);
  load(c, 0);
  const uint32_t t = 20 * MIN + DONE_QUIET_MS + MIN;
  feed(c, PHASE_WASH, 0, 20 * MIN);
  feed(c, PHASE_IDLE, 20 * MIN, t);
  TEST_ASSERT_TRUE(feed(c, PHASE_SPIN, t, t + 6000) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, t + 6000, t + DONE_QUIET_MS + 2 * MIN) != CycleEvent::Done);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
}

void test_phase_from_bands() {
  TEST_ASSERT_EQUAL(PHASE_IDLE, phase_from_bands(MOVE_VSTD_MG - 1, SPIN_LO_MG - 1));
  TEST_ASSERT_EQUAL(PHASE_WASH, phase_from_bands(MOVE_VSTD_MG, SPIN_LO_MG - 1));
  TEST_ASSERT_EQUAL(PHASE_SPIN, phase_from_bands(MOVE_VSTD_MG - 1, SPIN_LO_MG));  // lo decides spin
  TEST_ASSERT_EQUAL(PHASE_SPIN, phase_from_bands(130, 90));  // washer 1 spin, 23 Nov
}

void test_lone_spikes_do_not_break_the_quiet() {
  // Idle washers throw single vstd spikes every few minutes; they must not hold off "done".
  WasherCycle c(45);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 20 * MIN);
  CycleEvent last = CycleEvent::None;
  for (uint32_t t = 20 * MIN; t < 20 * MIN + DONE_QUIET_MS + MIN; t += 2000) {
    CycleEvent e = c.on_message(msg((t / 2000) % 60 == 0 ? PHASE_WASH : PHASE_IDLE), t);
    if (e != CycleEvent::None) last = e;
  }
  TEST_ASSERT_TRUE(last == CycleEvent::Done);
}

// Washer 1 on 24 Nov 2026: wash, a mid-cycle spin, a ~17 min quiet rinse, then the final spin.
static void washer1_cycle(WasherCycle& c) {
  load(c, 0);
  feed(c, PHASE_WASH, 0, 24 * MIN);
  feed(c, PHASE_SPIN, 24 * MIN, 33 * MIN);
}

void test_mid_cycle_spin_and_long_rinse_is_not_done() {
  WasherCycle c(60);
  washer1_cycle(c);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 33 * MIN, 50 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_quiet_after_final_spin_is_done() {
  WasherCycle c(60);
  washer1_cycle(c);
  feed(c, PHASE_IDLE, 33 * MIN, 52 * MIN);
  feed(c, PHASE_SPIN, 52 * MIN, 58 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 58 * MIN, 58 * MIN + SPIN_DONE_QUIET_MS - 2000) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 58 * MIN + SPIN_DONE_QUIET_MS - 2000, 61 * MIN) == CycleEvent::Done);
}

void test_lid_right_after_final_spin_collects() {
  // 23 Nov 18:53: the lid opened within a minute of the spin, before "done" was due.
  WasherCycle c(60);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 48 * MIN);
  feed(c, PHASE_SPIN, 48 * MIN, 55 * MIN);
  feed(c, PHASE_IDLE, 55 * MIN, 55 * MIN + 30000);
  TEST_ASSERT_TRUE(c.on_message(msg(PHASE_IDLE, true), 55 * MIN + 30000) == CycleEvent::Collected);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_short_spin_burst_is_not_final() {
  // Washer 2 on 23 Nov: a short spin burst, ~3 min quiet, then the main spin.
  WasherCycle c(83);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 73 * MIN);
  feed(c, PHASE_SPIN, 73 * MIN, 73 * MIN + 40000);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 73 * MIN + 40000, 76 * MIN + 40000) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Running);
}

void test_imu_fault_neither_starts_nor_finishes() {
  WasherCycle c(45);
  TEST_ASSERT_TRUE(c.on_message(msg(PHASE_SPIN, false, true), 0) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_collecting_lid_is_not_loading() {
  // 25 Nov: collected 12:18 (lid open ~1 min), daytime noise from 12:26 -> false start.
  WasherCycle c(83);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 30 * MIN);
  feed(c, PHASE_IDLE, 30 * MIN, 30 * MIN + DONE_QUIET_MS + MIN);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  const uint32_t t = 60 * MIN;
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, t, t + MIN, true) == CycleEvent::Collected);  // lid held open
  feed(c, PHASE_IDLE, t + MIN, t + 2 * MIN);                                          // lid closed
  // Noise of 30 s+ of net motion after collecting is not enough...
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, t + 8 * MIN, t + 8 * MIN + 2 * START_WINDOWS * 2000) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_collect_and_reload_in_one_opening_starts() {
  // 22 Nov 14:41: one 100 s lid opening took the laundry out and put the next load in.
  WasherCycle c(83);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 30 * MIN);
  feed(c, PHASE_IDLE, 30 * MIN, 30 * MIN + DONE_QUIET_MS + MIN);
  const uint32_t t = 60 * MIN;
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, t, t + 2 * MIN, true) == CycleEvent::Collected);
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, t + 2 * MIN, t + 2 * MIN + START_AFTER_COLLECT_WINDOWS * 2000 + 2000) ==
                   CycleEvent::Started);
}

void test_fresh_lid_after_collecting_is_loading() {
  WasherCycle c(83);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 30 * MIN);
  feed(c, PHASE_IDLE, 30 * MIN, 30 * MIN + DONE_QUIET_MS + MIN);
  const uint32_t t = 60 * MIN;
  feed(c, PHASE_IDLE, t, t + MIN, true);       // collect
  feed(c, PHASE_IDLE, t + MIN, t + 2 * MIN);   // close
  feed(c, PHASE_IDLE, t + 5 * MIN, t + 6 * MIN, true);  // the next person loads
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, t + 7 * MIN, t + 8 * MIN) == CycleEvent::Started);
}

void test_washer1_slow_fill_still_starts() {
  // 25 Nov 23:37 lid closed, little vibration while filling, start score full ~10 min later.
  WasherCycle c(60);
  feed(c, PHASE_IDLE, 0, 4 * MIN, true);
  const uint32_t t = 4 * MIN + 10 * MIN + 10000;
  feed(c, PHASE_IDLE, 4 * MIN, t);
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, t - START_WINDOWS * 2000 + 2000, t + 2 * MIN) == CycleEvent::Started);
}

void test_no_resume_long_after_done() {
  // 25 Nov: a fallback DONE at 12:57 was reopened by noise at 13:55, then DONE again.
  WasherCycle c(83);
  load(c, 0);
  const uint32_t t = 20 * MIN + DONE_QUIET_MS + MIN;
  feed(c, PHASE_WASH, 0, 20 * MIN);
  feed(c, PHASE_IDLE, 20 * MIN, t);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  const uint32_t late = t + RESUME_WITHIN_MS + MIN;
  feed(c, PHASE_IDLE, t, late);
  feed(c, PHASE_WASH, late, late + 2 * MIN);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, late + 2 * MIN, late + 2 * MIN + DONE_QUIET_MS + MIN) != CycleEvent::Done);
}

void test_no_resume_after_final_spin_done() {
  // The neighbour's spin shakes this washer too (25 Nov 20:19): a cycle that ended on its own
  // final spin stays done.
  WasherCycle c(60);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 48 * MIN);
  feed(c, PHASE_SPIN, 48 * MIN, 55 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 55 * MIN, 58 * MIN) == CycleEvent::Done);
  feed(c, PHASE_SPIN, 60 * MIN, 66 * MIN);
  TEST_ASSERT_TRUE(c.state() == WasherState::Done);
}

void test_collect_right_after_spin_needs_new_motion() {
  // The finished cycle's motion score must not start the next one: collected 1 min after the
  // final spin, then only a short bump.
  WasherCycle c(60);
  load(c, 0);
  feed(c, PHASE_WASH, 0, 48 * MIN);
  feed(c, PHASE_SPIN, 48 * MIN, 55 * MIN);
  feed(c, PHASE_IDLE, 55 * MIN, 56 * MIN);
  TEST_ASSERT_TRUE(feed(c, PHASE_IDLE, 56 * MIN, 57 * MIN, true) == CycleEvent::Collected);
  TEST_ASSERT_TRUE(feed(c, PHASE_WASH, 57 * MIN, 57 * MIN + 2 * START_WINDOWS * 2000) == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}


// --- Surviving a gateway reboot (snapshot / restore) ---

// 6 Dec 2026: washer 1 loaded 10:32, gentle wash, gateway brownout 10:53. Without the snapshot the
// fresh WasherCycle never started again (no lid, wash too gentle for the 15-min no-lid start).
void test_restore_keeps_a_running_cycle_across_reboot() {
  WasherCycle before(60);
  TEST_ASSERT_TRUE(start(before, 0) == CycleEvent::Started);
  feed(before, PHASE_WASH, 1 * MIN, 20 * MIN);
  CycleSnapshot s = before.snapshot(20 * MIN);

  // Reboot: millis() starts again near 0; the gateway was down 40 s.
  WasherCycle after(60);
  TEST_ASSERT_TRUE(after.restore(s, 1000, 40000));
  TEST_ASSERT_TRUE(after.state() == WasherState::Running);
  // 20 min 40 s into a 60-min cycle.
  TEST_ASSERT_EQUAL(40, after.minutes_left(1000));
  // The rest of the cycle: more wash, a final spin late, then quiet -> Done.
  const uint32_t t0 = 1000;
  TEST_ASSERT_TRUE(feed(after, PHASE_WASH, t0, t0 + 25 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(after, PHASE_SPIN, t0 + 25 * MIN, t0 + 32 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(after, PHASE_IDLE, t0 + 32 * MIN, t0 + 35 * MIN) == CycleEvent::Done);
}

void test_fresh_cycle_after_reboot_misses_gentle_wash() {
  // The failure the snapshot fixes: same wash, no restore.
  WasherCycle c(60);
  CycleEvent e = CycleEvent::None;
  for (uint32_t i = 0; i < 30 * MIN / 2000; i++) {
    CycleEvent x = c.on_message(msg(i % 3 == 2 ? PHASE_IDLE : PHASE_WASH), i * 2000);
    if (x != CycleEvent::None) e = x;
  }
  TEST_ASSERT_TRUE(e == CycleEvent::None);
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_restore_keeps_done_and_reminder() {
  WasherCycle before(45);
  start(before, 0);
  feed(before, PHASE_WASH, 1 * MIN, 30 * MIN);
  feed(before, PHASE_SPIN, 30 * MIN, 40 * MIN);
  TEST_ASSERT_TRUE(feed(before, PHASE_IDLE, 40 * MIN, 43 * MIN) == CycleEvent::Done);
  CycleSnapshot s = before.snapshot(50 * MIN);  // done for ~8 min
  WasherCycle after(45);
  TEST_ASSERT_TRUE(after.restore(s, 0, 60000));
  TEST_ASSERT_TRUE(after.state() == WasherState::Done);
  // Reminder 15 min after done: ~6 min more after the 1-min downtime.
  TEST_ASSERT_TRUE(feed(after, PHASE_IDLE, 0, 5 * MIN) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(after, PHASE_IDLE, 5 * MIN, 8 * MIN) == CycleEvent::Reminder);
  TEST_ASSERT_TRUE(after.on_message(msg(PHASE_IDLE, true), 8 * MIN) == CycleEvent::Collected);
}

void test_downtime_does_not_count_as_quiet() {
  // Final spin just ended, 30 s of quiet, then a 10-min reboot gap: no data came in, so it must
  // not be taken as 10 min of quiet (Done needs 2 min of quiet actually seen).
  WasherCycle before(45);
  start(before, 0);
  feed(before, PHASE_WASH, 1 * MIN, 30 * MIN);
  feed(before, PHASE_SPIN, 30 * MIN, 40 * MIN);
  feed(before, PHASE_IDLE, 40 * MIN, 40 * MIN + 30000);
  CycleSnapshot s = before.snapshot(40 * MIN + 30000);
  WasherCycle after(45);
  TEST_ASSERT_TRUE(after.restore(s, 0, 10 * MIN));
  TEST_ASSERT_TRUE(after.on_message(msg(PHASE_IDLE), 0) == CycleEvent::None);
  TEST_ASSERT_TRUE(feed(after, PHASE_IDLE, 2000, 2 * MIN) == CycleEvent::Done);
}

void test_restore_rejects_bad_snapshots() {
  WasherCycle before(60);
  start(before, 0);
  CycleSnapshot s = before.snapshot(MIN);
  WasherCycle other(83);  // another washer's nominal length
  TEST_ASSERT_FALSE(other.restore(s, 0, 0));
  TEST_ASSERT_TRUE(other.state() == WasherState::Idle);
  CycleSnapshot bad = s;
  bad.version = 0;  // erased flash / never saved
  WasherCycle c(60);
  TEST_ASSERT_FALSE(c.restore(bad, 0, 0));
  bad = s;
  bad.state = 7;
  TEST_ASSERT_FALSE(c.restore(bad, 0, 0));
  TEST_ASSERT_TRUE(c.state() == WasherState::Idle);
}

void test_restore_downtime_from_wall_clock() {
  uint32_t d = 123;
  TEST_ASSERT_TRUE(restore_downtime_ms(0, 1796530000, &d));  // saved before NTP: assume quick
  TEST_ASSERT_EQUAL_UINT32(0, d);
  TEST_ASSERT_TRUE(restore_downtime_ms(1796530000, 0, &d));  // no NTP yet after boot
  TEST_ASSERT_EQUAL_UINT32(0, d);
  TEST_ASSERT_TRUE(restore_downtime_ms(1796530000, 1796530040, &d));
  TEST_ASSERT_EQUAL_UINT32(40000, d);
  TEST_ASSERT_TRUE(restore_downtime_ms(1796530000, 1796530000 + 30 * 60, &d));
  TEST_ASSERT_EQUAL_UINT32(30 * MIN, d);
  TEST_ASSERT_FALSE(restore_downtime_ms(1796530000, 1796530000 + 30 * 60 + 1, &d));  // too old
  TEST_ASSERT_TRUE(restore_downtime_ms(1796530040, 1796530000, &d));  // clock went back
  TEST_ASSERT_EQUAL_UINT32(0, d);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_starts_idle);
  RUN_TEST(test_motion_starts_a_cycle);
  RUN_TEST(test_isolated_bump_does_not_start_a_cycle);
  RUN_TEST(test_agitator_pauses_do_not_stop_a_start);
  RUN_TEST(test_start_without_lid_needs_long_motion);
  RUN_TEST(test_lid_opened_long_ago_is_not_loading);
  RUN_TEST(test_minutes_left_never_reaches_zero_while_running);
  RUN_TEST(test_short_pause_is_not_done);
  RUN_TEST(test_washer2_mid_cycle_gap_is_not_done);
  RUN_TEST(test_long_quiet_after_running_is_done);
  RUN_TEST(test_offline_gap_does_not_fake_done);
  RUN_TEST(test_opening_the_lid_collects_finished_laundry);
  RUN_TEST(test_lid_open_while_running_is_ignored);
  RUN_TEST(test_one_reminder_when_left_uncollected);
  RUN_TEST(test_motion_after_done_resumes_running);
  RUN_TEST(test_bump_while_done_stays_done);
  RUN_TEST(test_phase_from_bands);
  RUN_TEST(test_lone_spikes_do_not_break_the_quiet);
  RUN_TEST(test_mid_cycle_spin_and_long_rinse_is_not_done);
  RUN_TEST(test_quiet_after_final_spin_is_done);
  RUN_TEST(test_lid_right_after_final_spin_collects);
  RUN_TEST(test_short_spin_burst_is_not_final);
  RUN_TEST(test_imu_fault_neither_starts_nor_finishes);
  RUN_TEST(test_collecting_lid_is_not_loading);
  RUN_TEST(test_fresh_lid_after_collecting_is_loading);
  RUN_TEST(test_collect_and_reload_in_one_opening_starts);
  RUN_TEST(test_collect_right_after_spin_needs_new_motion);
  RUN_TEST(test_washer1_slow_fill_still_starts);
  RUN_TEST(test_no_resume_long_after_done);
  RUN_TEST(test_no_resume_after_final_spin_done);
  RUN_TEST(test_restore_keeps_a_running_cycle_across_reboot);
  RUN_TEST(test_fresh_cycle_after_reboot_misses_gentle_wash);
  RUN_TEST(test_restore_keeps_done_and_reminder);
  RUN_TEST(test_downtime_does_not_count_as_quiet);
  RUN_TEST(test_restore_rejects_bad_snapshots);
  RUN_TEST(test_restore_downtime_from_wall_clock);
  return UNITY_END();
}
