// Host test of the link-loss failsafe (sniffer/failsafe.h):  g++ -std=c++17 -I sniffer tools/failsafe-test.cpp -o t && ./t
#include <cstdio>
#include "failsafe.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static FsIn in(uint32_t now, uint32_t linkOk, FsRun run, bool fresh = true, bool pending = false) {
  FsIn i;
  i.now = now; i.linkOk = linkOk; i.run = run; i.fresh = fresh; i.offPending = pending;
  return i;
}

int main() {
  { // link fine: never acts
    Failsafe f;
    CHECK(!f.step(in(1000, 990, FS_ACTIVE)).sendOff);
    CHECK(!f.step(in(1000 + FS_LOST_S - 1, 1000, FS_ACTIVE)).sendOff);
  }
  { // lost for FS_LOST_S with a running heater: off, logged once, retried only after FS_RETRY_S
    Failsafe f;
    FsOut o = f.step(in(1000 + FS_LOST_S, 1000, FS_ACTIVE));
    CHECK(o.sendOff && o.logTrip);
    o = f.step(in(1000 + FS_LOST_S + 5, 1000, FS_ACTIVE));
    CHECK(!o.sendOff);
    o = f.step(in(1000 + FS_LOST_S + FS_RETRY_S, 1000, FS_ACTIVE));
    CHECK(o.sendOff && !o.logTrip);
  }
  { // heater already off or cooling: left alone, nothing logged
    Failsafe f;
    CHECK(!f.step(in(5000, 1000, FS_OFF)).sendOff);
    CHECK(!f.step(in(5000, 1000, FS_COOLING)).sendOff);
    CHECK(!f.tripped);
  }
  { // silent heater (stale reply): the off request goes out anyway
    Failsafe f;
    CHECK(f.step(in(5000, 1000, FS_OFF, false)).sendOff);
  }
  { // an off job already queued or running is not doubled
    Failsafe f;
    CHECK(!f.step(in(5000, 1000, FS_ACTIVE, true, true)).sendOff);
  }
  { // the link returns: logged once, a later outage trips again
    Failsafe f;
    CHECK(f.step(in(5000, 1000, FS_ACTIVE)).logTrip);
    FsOut o = f.step(in(5010, 5009, FS_ACTIVE));
    CHECK(o.logBack && !o.sendOff);
    o = f.step(in(5011, 5009, FS_ACTIVE));
    CHECK(!o.logBack);
    o = f.step(in(5009 + FS_LOST_S, 5009, FS_ACTIVE));
    CHECK(o.sendOff && o.logTrip);
  }
  { // a heater started by hand (the remote) during the outage is switched off too
    Failsafe f;
    CHECK(!f.step(in(5000, 1000, FS_OFF)).sendOff);
    CHECK(f.step(in(5001, 1000, FS_ACTIVE)).sendOff);
  }
  { // clock safety: a link stamp from the "future" counts as no time lost
    Failsafe f;
    CHECK(!f.step(in(10, 20, FS_ACTIVE)).sendOff);
  }
  printf(fails ? "%d FAILED\n" : "failsafe tests passed\n", fails);
  return fails ? 1 : 0;
}
