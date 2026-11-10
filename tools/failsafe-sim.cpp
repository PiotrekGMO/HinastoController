// Scenario simulation of the link-loss failsafe, the automatic restarts and their limit, second by second.
//   g++ -std=c++17 -O2 -Wall -I sniffer tools/failsafe-sim.cpp -o sim && ./sim
// It runs the REAL decision code (sniffer/failsafe.h: Failsafe, RestartBudget, fsSyncRetryMs and the timing constants)
// against a model of the network, the sync task and the heater. What it cannot show: the glue in control.cpp / cloud.cpp
// and the radio, WiFi and TLS stacks themselves. Those need the real hardware.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <utility>
#include <vector>
#include "failsafe.h"

struct Net {
  bool wifi = true;
  bool server = true;
  double okProb = 1.0;  // chance that one sync attempt succeeds while wifi and server are up
  int failS = 5;        // how long one failed attempt takes (TLS handshake, timeouts)
};
enum HS { H_OFF, H_ACTIVE, H_COOLING };

struct Scn {
  std::function<Net(int)> net;
  int total = 3600;
  HS heater = H_ACTIVE;
  bool silent = false;  // the heater does not answer over the radio
  std::vector<std::pair<int, HS>> events;  // (second, state): e.g. the heater is started with the remote
  uint32_t capMs = FS_SYNC_RETRY_MAX_MS;
  int seed = 1;
  int bootGraceS = 20;  // WiFi + clock + TLS after a boot
};

struct Res {
  std::vector<int> offAt, restartAt, tripAt;
  int cooledAt = -1;
  int maxDry = 0;  // the longest time between two successful syncs
};

static Res run(const Scn& S, RestartBudget* budOut = nullptr) {
  std::mt19937 rng(S.seed);
  std::uniform_real_distribution<double> U(0, 1);
  Res R;
  Failsafe fs;
  RestartBudget bud;
  HS heater = S.heater;
  int coolLeft = heater == H_COOLING ? 100 : 0;
  int bootAt = 0, lastOk = 0, lastSuccess = 0;
  uint32_t failures = 0;
  int syncNextAt = S.bootGraceS, pendingOkAt = -1;
  int noServerSince = -1, wifiDownSince = -1;
  bool offPending = false, offOk = false;
  int offDoneAt = -1;
  for (int t = 0; t < S.total; t++) {
    Net n = S.net(t);
    for (auto& e : S.events) if (e.first == t) { heater = e.second; coolLeft = e.second == H_COOLING ? 135 : 0; }
    if (heater == H_COOLING && --coolLeft <= 0) heater = H_OFF;
    if (offPending && t >= offDoneAt) {
      offPending = false;
      if (offOk && heater == H_ACTIVE) { heater = H_COOLING; coolLeft = 135; if (R.cooledAt < 0) R.cooledAt = t; }
    }
    if (pendingOkAt == t) {
      lastOk = t;
      R.maxDry = std::max(R.maxDry, t - lastSuccess);
      lastSuccess = t;
      failures = 0;
      noServerSince = -1;
    }
    if (!n.wifi) { if (wifiDownSince < 0) { wifiDownSince = t; noServerSince = -1; } }
    else wifiDownSince = -1;

    if (t >= syncNextAt) {  // the sync task
      if (!n.wifi) syncNextAt = t + 1;
      else if (n.server && U(rng) < n.okProb) { pendingOkAt = t + 1; syncNextAt = t + 1 + 3; }
      else {
        failures++;
        if (noServerSince < 0) noServerSince = t;
        syncNextAt = t + n.failS + (int)(fsSyncRetryMs(failures, S.capMs) / 1000);
      }
    }

    bool want = (wifiDownSince >= 0 && (uint32_t)(t - wifiDownSince) > FS_WIFI_RESTART_S) ||
                (noServerSince >= 0 && n.wifi && (uint32_t)(t - noServerSince) > FS_SERVER_RESTART_S);
    if (want && bud.take()) {  // restart: tasks start over, the heater and the budget carry on
      R.restartAt.push_back(t);
      bootAt = t;
      lastOk = t;
      failures = 0;
      syncNextAt = t + S.bootGraceS;
      pendingOkAt = -1;
      noServerSince = -1;
      wifiDownSince = n.wifi ? -1 : t;
      fs = Failsafe();
      offPending = false;
    }

    if (t % 2 == 0) {  // controlFailsafe() runs every 2 s
      FsIn in;
      in.now = t;
      in.linkOk = lastOk;
      in.fresh = !S.silent;
      in.run = S.silent ? FS_UNKNOWN : heater == H_OFF ? FS_OFF : heater == H_COOLING ? FS_COOLING : FS_ACTIVE;
      in.offPending = offPending;
      FsOut o = fs.step(in);
      if (o.logTrip) R.tripAt.push_back(t);
      if (o.sendOff) {
        R.offAt.push_back(t);
        offPending = true;
        offDoneAt = t + (S.silent ? 17 : 4);  // three presses of 5.6 s without an answer, or one that works
        offOk = !S.silent;
      }
      bud.tick(t - bootAt, t - lastOk < (int)FS_LOST_S);
    }
  }
  if (budOut) *budOut = bud;
  return R;
}

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static bool in(int v, int lo, int hi) { return v >= lo && v <= hi; }
static std::function<Net(int)> outage(int from, int to, bool wifiDown, int failS = 8) {
  return [=](int t) { Net n; n.failS = failS; if (t >= from && t < to) { if (wifiDown) n.wifi = false; else n.server = false; } return n; };
}
static void title(const char* s) { printf("%s\n", s); }

int main() {
  title("1. router dies for 20 min, heater running");
  { Scn S; S.net = outage(300, 1500, true); S.total = 2400;
    Res r = run(S);
    printf("  trip at %d s, off sent at %d s, cooling since %d s, restarts at", r.tripAt.empty() ? -1 : r.tripAt[0], r.offAt.empty() ? -1 : r.offAt[0], r.cooledAt);
    for (int x : r.restartAt) printf(" %d", x);
    printf("\n");
    CHECK(r.tripAt.size() == 1 && in(r.tripAt[0], 356, 368));
    CHECK(r.offAt.size() == 1 && r.cooledAt >= 0 && r.cooledAt <= r.offAt[0] + 5);
    CHECK(r.restartAt.size() == 1 && in(r.restartAt[0], 1195, 1210)); }

  title("2. server dead with WiFi up for 40 min: at most 2 restarts");
  { Scn S; S.net = outage(300, 2700, false); S.total = 3000;
    Res r = run(S);
    printf("  trip at %d s, restarts:", r.tripAt.empty() ? -1 : r.tripAt[0]);
    for (int x : r.restartAt) printf(" %d", x);
    printf("\n");
    CHECK(r.tripAt.size() == 1 && in(r.tripAt[0], 356, 372));
    CHECK(r.offAt.size() == 1);  // later restarts find the heater already cooling or off: nothing more is sent
    CHECK(r.restartAt.size() == 2); }

  title("3. the count is cleared after 10 min of a working link, a later outage may restart again");
  { Scn S; S.net = [](int t) { Net n; n.failS = 8; if ((t >= 300 && t < 1700) || (t >= 2400 && t < 3600)) n.server = false; return n; };
    S.total = 3300;
    Res r = run(S);
    printf("  restarts:");
    for (int x : r.restartAt) printf(" %d", x);
    printf("\n");
    CHECK(r.restartAt.size() == 3); }

  title("4. controller boots without a network and a heater is running (started with the remote)");
  { Scn S; S.net = [](int) { Net n; n.wifi = false; return n; }; S.total = 300;
    Res r = run(S);
    printf("  off sent at %d s\n", r.offAt.empty() ? -1 : r.offAt[0]);
    CHECK(!r.offAt.empty() && in(r.offAt[0], 60, 64)); }

  title("5. heater is off during a 2 h outage: nothing is sent");
  { Scn S; S.heater = H_OFF; S.net = outage(0, 99999, true); S.total = 7200;
    Res r = run(S);
    CHECK(r.offAt.empty() && r.tripAt.empty()); }

  title("6. heater started with the remote during the outage is switched off too");
  { Scn S; S.heater = H_OFF; S.net = outage(0, 99999, true); S.total = 900; S.events = {{400, H_ACTIVE}};
    Res r = run(S);
    printf("  started at 400 s, off sent at %d s\n", r.offAt.empty() ? -1 : r.offAt[0]);
    CHECK(!r.offAt.empty() && in(r.offAt[0], 400, 440)); }

  title("7. heater out of radio range during an outage: the off request is repeated every 30 s");
  { Scn S; S.silent = true; S.net = outage(100, 99999, true); S.total = 700;
    Res r = run(S);
    printf("  %d off requests\n", (int)r.offAt.size());
    CHECK(r.offAt.size() >= 18 && r.offAt.size() <= 21);
    for (size_t i = 1; i < r.offAt.size(); i++) CHECK(r.offAt[i] - r.offAt[i - 1] >= (int)FS_RETRY_S); }

  title("8. watchdog / restart budget");
  { RestartBudget b;
    b.selfReset(); CHECK(b.used == 1 && b.watchdogAllowed());
    b.selfReset(); CHECK(b.used == 2 && !b.watchdogAllowed());
    b.selfReset(); CHECK(b.used == 2);  // never above the limit
    CHECK(!b.take());
    b.tick(FS_STABLE_S, true); CHECK(b.used == 2);        // not yet
    b.tick(FS_STABLE_S + 1, false); CHECK(b.used == 2);   // up long enough, but the link is bad
    b.tick(FS_STABLE_S + 1, true); CHECK(b.used == 0);
    b.take(); b.powerOn(); CHECK(b.used == 0); }

  title("9. how long an outage must last before the heater is switched off (server down with WiFi up, 8 s per failed attempt, back after L s)");
  printf("  L [s]   retry cap 30 s   retry cap 10 s\n");
  int minTrip30 = -1, minTrip10 = -1;
  for (int L = 10; L <= 100; L += 5) {
    Scn a; a.net = outage(300, 300 + L, false); a.total = 600;
    Scn b = a; b.capMs = 10000;
    bool t30 = !run(a).tripAt.empty(), t10 = !run(b).tripAt.empty();
    if (t30 && minTrip30 < 0) minTrip30 = L;
    if (t10 && minTrip10 < 0) minTrip10 = L;
    printf("  %4d    %-15s  %s\n", L, t30 ? "heater OFF" : "-", t10 ? "heater OFF" : "-");
  }
  CHECK(minTrip10 >= 50);  // a short outage with a fast reconnect must not switch the heater off

  title("10. unstable link: sync attempts fail at random (5 s each), 2 h, heater running, mean over 20 runs");
  printf("  fail rate   switch-offs / 2 h (cap 30 s)   (cap 10 s)\n");
  for (double pf : {0.1, 0.3, 0.5, 0.7, 0.9}) {
    double s30 = 0, s10 = 0;
    for (int seed = 1; seed <= 20; seed++) {
      Scn a; a.seed = seed; a.total = 7200; a.net = [pf](int) { Net n; n.okProb = 1 - pf; n.failS = 5; return n; };
      a.events = {};
      Scn b = a; b.capMs = 10000;
      // after each switch-off the heater is started again by hand, so every trip is counted
      for (int k = 600; k < 7200; k += 600) { a.events.push_back({k, H_ACTIVE}); b.events.push_back({k, H_ACTIVE}); }
      s30 += run(a).offAt.size();
      s10 += run(b).offAt.size();
    }
    printf("  %4.0f %%      %6.1f                         %6.1f\n", pf * 100, s30 / 20, s10 / 20);
  }

  printf(fails ? "\n%d CHECKS FAILED\n" : "\nall checks passed\n", fails);
  return fails ? 1 : 0;
}
