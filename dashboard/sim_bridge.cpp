// Host simulator bridge for the CIRCUIT dashboard.
// Runs the exact DriveCycle, LegitScheduler, AttackEngine, parseCommand, and StreamMonitor
// C++11 classes from firmware/circuit_common/src/ over stdin/stdout so the dashboard exercises
// the identical telemetry and command protocol as ESP32 #1 and ESP32 #2.
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <chrono>
#include <thread>
#include <mutex>
#include <queue>
#include <string>

#include "circuit_j1939.h"
#include "circuit_sim.h"
#include "circuit_attack.h"
#include "circuit_cmd.h"
#include "circuit_monitor.h"

using namespace circuit;

static std::mutex g_cmd_mtx;
static std::queue<std::string> g_cmd_queue;
static bool g_eof = false;

static void stdin_reader() {
  char buf[256];
  while (fgets(buf, sizeof(buf), stdin) != NULL) {
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
      buf[--len] = '\0';
    }
    std::lock_guard<std::mutex> lock(g_cmd_mtx);
    g_cmd_queue.push(std::string(buf));
  }
  std::lock_guard<std::mutex> lock(g_cmd_mtx);
  g_eof = true;
}

static void print_params(const AttackParams& p) {
  printf("%s,sa=0x%X,prio=%u,pgn=%lu,period_us=%lu,dur_ms=%lu",
         attackName(p.type),
         (unsigned)p.sa,
         (unsigned)p.prio,
         (unsigned long)p.pgn,
         (unsigned long)p.period_us,
         (unsigned long)p.dur_ms);
}

static void print_mon_event(uint64_t now_us, const MonEvent& ev) {
  const char* kind = "NONE";
  switch (ev.kind) {
    case MonEvent::TIMEOUT: kind = "TIMEOUT"; break;
    case MonEvent::RECOVER: kind = "RECOVER"; break;
    case MonEvent::UNEXPECTED: kind = "UNEXPECTED"; break;
    default: break;
  }
  printf("B:EVT,%lu,%s,pgn=%lu,sa=%u,prio=%u,gap_us=%lu\n",
         (unsigned long)(uint32_t)now_us,
         kind,
         (unsigned long)ev.pgn,
         (unsigned)ev.sa,
         (unsigned)ev.prio,
         (unsigned long)ev.gap_us);
}

int main() {
  setvbuf(stdout, NULL, _IONBF, 0);

  std::thread reader(stdin_reader);
  reader.detach();

  DriveCycle sim(1);
  LegitScheduler sched;
  AttackEngine atk;
  StreamMonitor mon;

  uint64_t sim_us = 0;
  uint32_t last_sim_ms = 0;
  uint32_t last_val_ms = 0;
  uint32_t last_stat_ms = 0;
  uint32_t atk_sent = 0;
  uint32_t tx_fail = 0;
  uint32_t unexpected_printed = 0;
  bool verbose_rx = false;

  sched.init(0);
  mon.reset(0);

  printf("A:CIRCUIT ESP32#1 vehicle+attacker, host-sim build\n");
  printf("A:MCP2515 ready, 250 kbit/s\n");
  printf("B:CIRCUIT ESP32#2 protected ECU, host-sim build\n");
  printf("B:MCP2515 ready, 250 kbit/s\n");
  fflush(stdout);

  // Startup Address Claim frame (forwarded straight across in direct mode).
  Frame claim;
  buildAddressClaim(nameEngine(), SA_ENGINE, claim);
  {
    MonEvent ev;
    if (mon.onFrame(sim_us, claim, ev)) {
      print_mon_event(sim_us, ev);
    }
  }

  auto wall_prev = std::chrono::steady_clock::now();

  while (true) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto wall_now = std::chrono::steady_clock::now();
    uint64_t dt_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(wall_now - wall_prev).count();
    wall_prev = wall_now;
    if (dt_us > 50000ull) dt_us = 50000ull;

    // Step in 2 ms sub-ticks so 20 ms / 50 ms periods and flood limits behave smoothly.
    uint64_t target_us = sim_us + dt_us;
    while (sim_us < target_us) {
      uint64_t step_us = target_us - sim_us;
      if (step_us > 2000ull) step_us = 2000ull;
      sim_us += step_us;
      uint32_t ms = (uint32_t)(sim_us / 1000ull);

      while ((uint32_t)(ms - last_sim_ms) >= 10u) {
        sim.step(10);
        last_sim_ms += 10u;
      }

      Signals sig = sim.signals();
      atk.applyOverride(sig);

      Frame f;
      int guard = 0;
      while (guard++ < 4 && sched.poll(sim_us, sig, f)) {
        atk.recordLegit(sim_us, f);
        MonEvent ev;
        if (verbose_rx) {
          printf("B:RX,%lu,%lX,", (unsigned long)(uint32_t)sim_us, (unsigned long)f.id);
          for (int i = 0; i < f.len; i++) printf("%02X", f.data[i]);
          printf("\n");
        }
        if (mon.onFrame(sim_us, f, ev)) {
          if (ev.kind != MonEvent::UNEXPECTED || unexpected_printed < 5) {
            print_mon_event(sim_us, ev);
            if (ev.kind == MonEvent::UNEXPECTED) unexpected_printed++;
          }
        }
      }

      AttackParams sp;
      uint32_t fr = 0;
      bool more = true;
      for (int burst = 0; burst < 4 && more; burst++) {
        more = atk.poll(sim_us, f);
        if (atk.takeStarted(sp)) {
          printf("A:EVT,%lu,ATTACK_START,", (unsigned long)(uint32_t)sim_us);
          print_params(sp);
          printf("\n");
        }
        if (more) {
          atk_sent++;
          MonEvent ev;
          if (verbose_rx) {
            printf("B:RX,%lu,%lX,", (unsigned long)(uint32_t)sim_us, (unsigned long)f.id);
            for (int i = 0; i < f.len; i++) printf("%02X", f.data[i]);
            printf("\n");
          }
          if (mon.onFrame(sim_us, f, ev)) {
            if (ev.kind != MonEvent::UNEXPECTED || unexpected_printed < 5) {
              print_mon_event(sim_us, ev);
              if (ev.kind == MonEvent::UNEXPECTED) unexpected_printed++;
            }
          }
        }
      }
      if (atk.takeStopped(sp, fr)) {
        printf("A:EVT,%lu,ATTACK_STOP,%s,frames=%lu\n",
               (unsigned long)(uint32_t)sim_us,
               attackName(sp.type),
               (unsigned long)fr);
      }

      MonEvent tev;
      while (mon.tick(sim_us, tev)) {
        print_mon_event(sim_us, tev);
      }

      if ((uint32_t)(ms - last_val_ms) >= 500u) {
        last_val_ms += 500u;
        const Signals& msig = mon.signals();
        printf("B:VAL,%lu,rpm=%.1f,speed=%.1f,gear=%d,coolant=%.0f,pedal=%.1f\n",
               (unsigned long)ms,
               (double)msig.rpm,
               (double)msig.speed_kmh,
               msig.gear,
               (double)msig.coolant_c,
               (double)msig.pedal_pct);
      }

      if ((uint32_t)(ms - last_stat_ms) >= 1000u) {
        last_stat_ms += 1000u;
        unexpected_printed = 0;

        printf("A:TX,%lu", (unsigned long)ms);
        for (int i = 0; i < kNumStreams; i++) {
          printf(",%lu=%lu", (unsigned long)kStreams[i].pgn, (unsigned long)sched.sent(i));
        }
        printf(",atk=%lu,fail=%lu\n", (unsigned long)atk_sent, (unsigned long)tx_fail);

        printf("B:RXSTAT,%lu", (unsigned long)ms);
        for (int i = 0; i < kNumStreams; i++) {
          printf(",%lu=%lu/%lu",
                 (unsigned long)kStreams[i].pgn,
                 (unsigned long)mon.count(i),
                 (unsigned long)mon.timeouts(i));
        }
        printf(",unexpected=%lu,malformed=%lu,std=%lu,eec1_gap_us=%lu/%lu\n",
               (unsigned long)mon.unexpected(),
               (unsigned long)mon.malformed(),
               0ul,
               (unsigned long)mon.minGapUs(0),
               (unsigned long)mon.maxGapUs(0));
        mon.clearGapStats();
      }
    }
    fflush(stdout);

    // Drain incoming commands from dashboard.
    while (true) {
      std::string line;
      bool eof_now = false;
      {
        std::lock_guard<std::mutex> lock(g_cmd_mtx);
        if (g_cmd_queue.empty()) {
          eof_now = g_eof;
        } else {
          line = g_cmd_queue.front();
          g_cmd_queue.pop();
        }
      }
      if (line.empty()) {
        if (eof_now) return 0;
        break;
      }

      if (line.rfind("A:", 0) == 0) {
        std::string cmd_str = line.substr(2);
        Command c;
        parseCommand(cmd_str.c_str(), c);
        switch (c.kind) {
          case CMD_NONE: break;
          case CMD_HELP:
            printf("A:OK commands: help status stop normal attack run\n");
            break;
          case CMD_STOP:
            atk.stop(sim_us);
            printf("A:OK stop\n");
            break;
          case CMD_VERBOSE:
            printf("A:OK (v is used by the receiver only)\n");
            break;
          case CMD_STATUS:
            printf("A:STATUS,active=%d,reps_left=%u,recorded=%u,tx_fail=%lu\n",
                   atk.active() ? 1 : 0,
                   (unsigned)atk.repsLeft(),
                   (unsigned)atk.recorded(),
                   (unsigned long)tx_fail);
            break;
          case CMD_ATTACK:
            atk.stop(sim_us);
            atk.schedule(c.params, 1, 0, sim_us);
            printf("A:OK attack scheduled\n");
            break;
          case CMD_RUN:
            atk.stop(sim_us);
            atk.schedule(c.params, c.reps, c.off_ms, sim_us);
            printf("A:OK run scheduled\n");
            break;
          case CMD_ERROR:
            printf("A:ERR,%s\n", c.err);
            break;
        }
      } else if (line.rfind("B:", 0) == 0) {
        std::string cmd_str = line.substr(2);
        if (cmd_str == "v 1") {
          verbose_rx = true;
          printf("B:OK verbose on\n");
        } else if (cmd_str == "v 0") {
          verbose_rx = false;
          printf("B:OK verbose off\n");
        } else if (cmd_str == "reset") {
          mon.reset(sim_us);
          unexpected_printed = 0;
          printf("B:OK reset\n");
        } else if (cmd_str == "status") {
          printf("B:STATUS,total=%lu\n", (unsigned long)mon.total());
        } else {
          printf("B:ERR,commands: v 0|1, reset, status\n");
        }
      } else if (line == "RESET_BOTH") {
        sim.reset(1);
        sched.init(sim_us);
        atk.stop(sim_us);
        mon.reset(sim_us);
        atk_sent = 0;
        tx_fail = 0;
        unexpected_printed = 0;
        printf("A:OK reset\n");
        printf("B:OK reset\n");
      }
    }
  }
  return 0;
}
