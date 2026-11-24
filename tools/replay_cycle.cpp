// Replays data/feed_all.csv through the real gateway cycle logic (WasherCycle + phase_from_bands)
// and prints every event per washer, to check the done rule against real cycles.
// Build + run (host g++ is the WinLibs one, see README):
//   g++ -std=c++17 -O2 -Ilib/ww_proto/src tools/replay_cycle.cpp lib/ww_proto/src/washer_cycle.cpp -o replay
//   ./replay data/feed_all.csv [washer1_nominal_min washer2_nominal_min]
// The Feed only holds what the gateway logged and uploaded, so Feed gaps are missing messages
// here too (the real gateway saw any that were lost on upload rather than over ESP-NOW).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "features.h"
#include "washer_cycle.h"

struct Row {
  long long ts;
  int washer, vstd, lo, lid;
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
  if (argc < 2) {
    std::fprintf(stderr, "usage: replay feed_all.csv [w1_min w2_min]\n");
    return 2;
  }
  const int nominal[3] = {0, argc > 2 ? std::atoi(argv[2]) : 60, argc > 3 ? std::atoi(argv[3]) : 83};
  FILE* f = std::fopen(argv[1], "r");
  if (!f) {
    std::perror(argv[1]);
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
      rows.push_back({ts, washer, vstd, lo, lid, std::string(time, 16)});
  }
  std::fclose(f);
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ts < b.ts; });
  if (rows.empty()) return 1;

  WasherCycle cycles[3] = {WasherCycle(1), WasherCycle(nominal[1]), WasherCycle(nominal[2])};
  const long long t0 = rows.front().ts;
  std::string started[3];
  for (const Row& r : rows) {
    node_msg_t m = {};
    m.ver = MSG_VERSION;
    m.node_id = (uint8_t)r.washer;
    m.vstd_mg = (uint16_t)r.vstd;
    m.lo_mg = (uint16_t)r.lo;
    m.flags = r.lid ? FLAG_LID_OPEN : 0;
    m.phase = phase_from_bands(m.vstd_mg, m.lo_mg);
    CycleEvent e = cycles[r.washer].on_message(m, (uint32_t)(r.ts - t0));
    if (e == CycleEvent::None) continue;
    if (e == CycleEvent::Started) started[r.washer] = r.time;
    std::printf("w%d %s %s%s\n", r.washer, r.time.c_str(), name(e),
                e == CycleEvent::Done ? ("   (started " + started[r.washer].substr(11) + ")").c_str() : "");
  }
  return 0;
}
