// Link-loss failsafe: when the controller has not talked to the server for FS_LOST_S seconds (WiFi gone, router dead,
// server down, sync task stuck) nobody can see or stop the heater, so the controller switches it off by itself.
// Pure logic, no hardware: tools/failsafe-test.cpp runs it on the host. The glue is in control.cpp (failsafeTick).
#pragma once
#include <stdint.h>

static const uint32_t FS_LOST_S = 60;   // no successful sync for this long: switch the heater off
static const uint32_t FS_RETRY_S = 30;  // the heater did not confirm (out of radio range?): try again this often

enum FsRun : uint8_t { FS_UNKNOWN, FS_OFF, FS_ACTIVE, FS_COOLING };  // FS_ACTIVE = starting or running

struct FsIn {
  uint32_t now;      // seconds, from a clock that never wraps in practice (64-bit timer)
  uint32_t linkOk;   // second of the last successful, approved sync (or of the boot / the end of an update)
  FsRun run;         // what the heater last said
  bool fresh;        // ... and that reply is recent
  bool offPending;   // an off job is already running or queued
};

struct FsOut {
  bool sendOff = false;  // queue a power off now
  bool logTrip = false;  // first off of this outage: write it to the log
  bool logBack = false;  // the link is back after a trip
};

struct Failsafe {
  bool tripped = false;  // an outage that has already led to an off request
  bool tried = false;
  uint32_t lastTry = 0;

  FsOut step(const FsIn& in) {
    FsOut o;
    uint32_t lost = in.now > in.linkOk ? in.now - in.linkOk : 0;
    if (lost < FS_LOST_S) {
      if (tripped) o.logBack = true;
      tripped = false;
      tried = false;
      return o;
    }
    // Only a heater that is known to be off or cooling down is left alone. A silent one gets the off request too:
    // pressing off on a heater that is already off does no harm, and one we cannot hear may still be burning.
    if (in.fresh && (in.run == FS_OFF || in.run == FS_COOLING)) return o;
    if (in.offPending) return o;
    if (tried && in.now - lastTry < FS_RETRY_S) return o;
    tried = true;
    lastTry = in.now;
    o.sendOff = true;
    if (!tripped) { tripped = true; o.logTrip = true; }
    return o;
  }
};

// ---- restarts the controller makes on its own, and the pacing of the sync retries (shared with tools/failsafe-sim.cpp) ----
static const uint32_t FS_WIFI_RESTART_S = 900;    // no WiFi for this long: restart
static const uint32_t FS_SERVER_RESTART_S = 600;  // WiFi up, no sync succeeded for this long: restart
static const int FS_MAX_RESTARTS = 2;             // restarts in a row that the controller makes on its own
static const uint32_t FS_STABLE_S = 600;          // uptime with a working link that clears the count
static const uint32_t FS_SYNC_RETRY_MAX_MS = 30000;

// wait before the next sync after `failures` failures in a row
inline uint32_t fsSyncRetryMs(uint32_t failures, uint32_t capMs = FS_SYNC_RETRY_MAX_MS) {
  uint32_t w = 3000 + failures * 2000UL;
  return w > capMs ? capMs : w;
}

struct RestartBudget {
  int used = 0;
  bool take() {  // a restart is about to be made: allowed?
    if (used >= FS_MAX_RESTARTS) return false;
    used++;
    return true;
  }
  void selfReset() { if (used < FS_MAX_RESTARTS) used++; }  // found at boot: the chip reset itself (watchdog, panic)
  void powerOn() { used = 0; }
  void tick(uint32_t uptimeS, bool linkOk) { if (used && uptimeS > FS_STABLE_S && linkOk) used = 0; }
  bool watchdogAllowed() const { return used < FS_MAX_RESTARTS; }
};
