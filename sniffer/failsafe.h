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
