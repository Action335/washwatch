// Replays data/feed_all.csv through the real gateway logic (WasherCycle + phase_from_bands, and the
// PhaseAI classifier) and prints every cycle event per washer, to check the done rule against real
// cycles. With --features it also writes each row's 20 model inputs and the model's phase, so they
// can be checked against tools/train_phase.py's own features (pandas) for the same rows.
// Build + run (host g++ is the WinLibs one, see README):
//   g++ -std=c++17 -O2 -Ilib/ww_proto/src tools/replay_cycle.cpp lib/ww_proto/src/washer_cycle.cpp lib/ww_proto/src/phase_ai.cpp -o replay
//   ./replay data/feed_all.csv [washer1_nominal_min washer2_nominal_min] [--features out.csv]
//            [--reboot <ts_ms> [--restore]]
// --reboot simulates a gateway reboot at that time (6 Dec 2026: brownout at 10:53): the cycles and
// the classifier start fresh, as they did before persist.cpp; with --restore the cycles come back
// from a snapshot, as the gateway's NVS restore does now.
// The Feed only holds what the gateway logged and uploaded, so Feed gaps are missing messages
// here too (the real gateway saw any that were lost on upload rather than over ESP-NOW). For the
// same reason every row is a window the Feed kept: PhaseAI stores them all, without its own gate.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "features.h"
#include "phase_ai.h"
#include "washer_cycle.h"

struct Row {
  long long ts;
  int washer, sd, p2p, vstd, lo, hi, lid;
  std::string time;
};

static const char* name(CycleEvent e) {
  switch (e) {
    case CycleEvent::Started: return "STARTED";
    case CycleEvent::Done: return "DONE";
    case CycleEvent::Reminder: return "reminder";
    case CycleEvent::Collected: return "collected";
    default: return "";
  }
}

int main(int argc, char** argv) {
  const char* features_path = nullptr;
  bool use_ai = false;  // --ai: the classifier's phase drives WasherCycle, as on the gateway
  long long reboot_ts = 0;
  bool restore = false;
  std::vector<const char*> args;
  for (int i = 1; i < argc; i++) {
    if (std::strcmp(argv[i], "--features") == 0 && i + 1 < argc) features_path = argv[++i];
    else if (std::strcmp(argv[i], "--ai") == 0) use_ai = true;
    else if (std::strcmp(argv[i], "--reboot") == 0 && i + 1 < argc) reboot_ts = std::atoll(argv[++i]);
    else if (std::strcmp(argv[i], "--restore") == 0) restore = true;
    else args.push_back(argv[i]);
  }
  if (args.empty()) {
    std::fprintf(stderr, "usage: replay feed_all.csv [w1_min w2_min] [--features out.csv]\n");
    return 2;
  }
  const int nominal[3] = {0, args.size() > 1 ? std::atoi(args[1]) : 60, args.size() > 2 ? std::atoi(args[2]) : 83};
  FILE* f = std::fopen(args[0], "r");
  if (!f) {
    std::perror(args[0]);
    return 1;
  }
  std::vector<Row> rows;
  char line[512];
  std::fgets(line, sizeof line, f);  // header: time,ts_ms,washer,std,p2p,vstd,lo,hi,state,lid
  while (std::fgets(line, sizeof line, f)) {
    char time[64];
    long long ts;
    int washer, sd, p2p, vstd, lo, hi, state, lid;
    if (std::sscanf(line, "%63[^,],%lld,%d,%d,%d,%d,%d,%d,%d,%d", time, &ts, &washer, &sd, &p2p, &vstd, &lo, &hi,
                    &state, &lid) == 10 && (washer == 1 || washer == 2))
      rows.push_back({ts, washer, sd, p2p, vstd, lo, hi, lid, std::string(time, 16)});
  }
  std::fclose(f);
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ts < b.ts; });
  if (rows.empty()) return 1;

  FILE* out = nullptr;
  if (features_path != nullptr) {
    out = std::fopen(features_path, "w");
    if (!out) {
      std::perror(features_path);
      return 1;
    }
    std::fprintf(out, "ts_ms,washer");
    for (int i = 0; i < PHASE_MODEL_N_FEATURES; i++) std::fprintf(out, ",f%d", i);
    std::fprintf(out, ",ai_phase,rule_phase\n");
  }

  WasherCycle cycles[3] = {WasherCycle(1), WasherCycle(nominal[1]), WasherCycle(nominal[2])};
  static PhaseAI ai[3];
  const long long t0 = rows.front().ts;
  std::string started[3];
  for (const Row& r : rows) {
    if (reboot_ts != 0 && r.ts >= reboot_ts) {
      const uint32_t now = (uint32_t)(r.ts - t0);
      for (int w = 1; w <= 2; w++) {
        CycleSnapshot snap = cycles[w].snapshot(now);
        cycles[w] = WasherCycle(nominal[w]);
        ai[w] = PhaseAI();
        bool ok = restore && cycles[w].restore(snap, now, 0);
        std::printf("w%d %s gateway reboot%s\n", w, r.time.c_str(), ok ? ", cycle restored" : ", cycle lost");
      }
      reboot_ts = 0;
    }
    node_msg_t m = {};
    m.ver = MSG_VERSION;
    m.node_id = (uint8_t)r.washer;
    m.std_mg = (uint16_t)r.sd;
    m.p2p_mg = (uint16_t)r.p2p;
    m.vstd_mg = (uint16_t)r.vstd;
    m.lo_mg = (uint16_t)r.lo;
    m.hi_mg = (uint16_t)r.hi;
    m.flags = r.lid ? FLAG_LID_OPEN : 0;
    m.phase = phase_from_bands(m.vstd_mg, m.lo_mg);
    const uint32_t now = (uint32_t)(r.ts - t0);
    if (use_ai) m.phase = phase_gate(m.phase, ai[r.washer].on_window(m, 0, now));
    if (out != nullptr && !use_ai) {
      float feat[PHASE_MODEL_N_FEATURES];
      ai[r.washer].features(m, now, true, feat);
      std::fprintf(out, "%lld,%d", r.ts, r.washer);
      for (float v : feat) std::fprintf(out, ",%.9g", v);
      std::fprintf(out, ",%u,%u\n", phase_model_predict(feat), m.phase);
    }
    CycleEvent e = cycles[r.washer].on_message(m, now);
    if (e == CycleEvent::None) continue;
    if (e == CycleEvent::Started) started[r.washer] = r.time;
    std::printf("w%d %s %s%s\n", r.washer, r.time.c_str(), name(e),
                e == CycleEvent::Done ? ("   (started " + started[r.washer].substr(11) + ")").c_str() : "");
  }
  if (out != nullptr) std::fclose(out);
  return 0;
}
