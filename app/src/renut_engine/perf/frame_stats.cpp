// tw2de: the frame statistics Renut's renderer reports into (renut_engine/perf/frame_stats.h, copied from Renut by
// tools/renut_gpu_import.py). Renut's own frame_stats.cpp also hooks the game's main loop (appMainTickPreDraw /
// appMainDraw), which tw2de's FPS code hooks already, so this keeps the numbers without those hooks: a game frame is
// one D3DDevice_Swap, its length the time between two.
#include "renut_engine/perf/frame_stats.h"

#include <algorithm>
#include <chrono>
#include <atomic>
#include <mutex>
#if defined(__SWITCH2__)
#include <cstdio>
#include <cmath>
#include <vector>
#include <rex/logging.h>
#endif

// Counter 0 of the console profiler: presented frames, which the Status Monitor overlay's FPS (SaltyNX) and the
// profiler's "game N fps" are made from (sdk/src/ui/switch_perf.cpp; a stub on the PC, me_pc_stubs.cpp).
extern "C" void RexSwitchPerfCount(unsigned id);

#include "profiler/profiler.h"                      // the on-screen profiler's GPU, present and render thread rows
#include "renut_engine/gpu/tw2de_renut_tuning.h"  // the [renut] report and its in-run A/B

namespace renut::frame_stats {

namespace {

using Clock = std::chrono::steady_clock;

struct State {
  std::mutex mutex;
  Snapshot snap;
  Clock::time_point last_frame{};
  Clock::time_point window_start{};
  int window_frames = 0;
  double window_worst = 0.0;
  double gpu_sum = 0.0, render_sum = 0.0, wait_sum = 0.0;
  int gpu_n = 0, render_n = 0;
#if defined(__SWITCH2__)
  struct Report {
    Clock::time_point start{};
    unsigned frames = 0, gpu_n = 0, render_n = 0;
    double worst = 0, gpu = 0, gpu_max = 0, render = 0, render_max = 0, wait = 0;
    std::vector<float> times;
  } report, walk;
  bool walking = false;
#endif
};

State& S() {
  static State s;
  return s;
}

}  // namespace

#if defined(__SWITCH2__)
namespace {
void LogPacing(const char* kind, std::vector<float>& times) {
  if (times.empty()) return;
  double sum = 0, squares = 0;
  unsigned over33 = 0, over50 = 0, over100 = 0, uneven = 0;
  for (size_t i = 0; i < times.size(); ++i) {
    const double t = times[i];
    sum += t;
    squares += t * t;
    over33 += t > 35.0;
    over50 += t > 50.0;
    over100 += t > 100.0;
    if (i && std::abs(t - double(times[i - 1])) > 8.0) ++uneven;
  }
  const double mean = sum / times.size();
  const double sd = std::sqrt(std::max(0.0, squares / times.size() - mean * mean));
  std::sort(times.begin(), times.end());
  auto pct = [&](double p) {
    const size_t i = std::min(times.size() - 1, size_t(std::ceil(p * times.size())) - (p > 0 ? 1 : 0));
    return double(times[i]);
  };
  REXLOG_INFO("[{}] seconds={:.2f} frames={} fps={:.2f} p50_ms={:.2f} p95_ms={:.2f} p99_ms={:.2f} "
              "max_ms={:.2f} stddev_ms={:.2f} over35={} over50={} over100={} uneven={}",
              kind, sum / 1000.0, times.size(), sum > 0 ? times.size() * 1000.0 / sum : 0.0,
              pct(.50), pct(.95), pct(.99), double(times.back()), sd, over33, over50, over100, uneven);
}
}  // namespace

extern "C" void Tw2deToggleWalkMeasurement() {
  State& s = S();
  std::vector<float> times;
  bool started = false;
  {
    std::lock_guard lock(s.mutex);
    s.walking = !s.walking;
    started = s.walking;
    times.swap(s.walk.times);
    s.walk = {};
    s.walk.start = Clock::now();
  }
  if (started) {
    REXLOG_INFO("[walk] started");
  } else {
    LogPacing("walk", times);
    REXLOG_INFO("[walk] stopped");
  }
}
#endif

void OnGameFrame() {
  tw2de::renut_gpu::StatsGameFrame();
  State& s = S();
  std::unique_lock lock(s.mutex);
  const auto now = Clock::now();
  if (s.last_frame != Clock::time_point{}) {
    const double ms = std::chrono::duration<double, std::milli>(now - s.last_frame).count();
#if defined(__SWITCH2__)
    ++s.report.frames;
    s.report.worst = std::max(s.report.worst, ms);
    s.report.times.push_back(float(ms));
    if (s.walking) s.walk.times.push_back(float(ms));
#endif
    Snapshot& snap = s.snap;
    if (snap.history_count < Snapshot::kHistory) {
      snap.history[snap.history_count++] = float(ms);
    } else {
      std::copy(snap.history + 1, snap.history + Snapshot::kHistory, snap.history);
      snap.history[Snapshot::kHistory - 1] = float(ms);
    }
    s.window_worst = std::max(s.window_worst, ms);
    ++s.window_frames;
  } else {
    s.window_start = now;
#if defined(__SWITCH2__)
    s.report = {};
    s.report.start = now;
#endif
  }
  s.last_frame = now;
  const double window = std::chrono::duration<double>(now - s.window_start).count();
  if (window >= 1.0 && s.window_frames) {
    Snapshot& snap = s.snap;
    snap.fps = s.window_frames / window;
    snap.frame_ms = window * 1000.0 / s.window_frames;
    snap.worst_ms = s.window_worst;
    snap.cpu_ms = std::max(0.0, snap.frame_ms - s.wait_sum / s.window_frames);
    if (s.gpu_n) {
      snap.gpu_ms = s.gpu_sum / s.gpu_n;
      snap.gpu_known = true;
    }
    if (s.render_n) {
      snap.render_thread_ms = s.render_sum / s.render_n;
      snap.render_thread_known = true;
    }
    s.window_start = now;
    s.window_frames = 0;
    s.window_worst = 0.0;
    s.gpu_sum = s.render_sum = s.wait_sum = 0.0;
    s.gpu_n = s.render_n = 0;
  }
#if defined(__SWITCH2__)
  // Aggregate every frame and write one summary per ten seconds.
  const double elapsed = std::chrono::duration<double>(now - s.report.start).count();
  if (elapsed >= 10.0 && s.report.frames) {
    auto r = std::move(s.report);
    s.report = {};
    s.report.start = now;
    lock.unlock();
    const double frame = elapsed * 1000.0 / r.frames;
    const double wait = r.wait / r.frames;
    char gpu[96] = "gpu_ms=unavailable";
    char render[96] = "render_cpu_ms=unavailable";
    if (r.gpu_n)
      std::snprintf(gpu, sizeof(gpu), "gpu_ms=%.2f gpu_max_ms=%.2f", r.gpu / r.gpu_n, r.gpu_max);
    if (r.render_n)
      std::snprintf(render, sizeof(render), "render_cpu_ms=%.2f render_cpu_max_ms=%.2f", r.render / r.render_n,
                    r.render_max);
    REXLOG_INFO("[perf] seconds={:.1f} frames={} fps={:.2f} frame_ms={:.2f} frame_max_ms={:.2f} "
                "game_cpu_ms={:.2f} game_wait_ms={:.2f} {} {} gpu_samples={}",
                elapsed, r.frames, r.frames / elapsed, frame, r.worst, std::max(0.0, frame - wait), wait,
                render, gpu, r.gpu_n);
    LogPacing("pacing", r.times);
  }
#endif
}

void OnGpuFrame(double ms) {
  tw2de::renut_gpu::StatsGpuFrame(ms);
  tw2de::profiler::SetGpuFrameMs(ms);  // the profiler window's "GPU Frame" (package 27: nobody fed it before)
  State& s = S();
  std::lock_guard lock(s.mutex);
  s.gpu_sum += ms;
  ++s.gpu_n;
#if defined(__SWITCH2__)
  if (s.report.start != Clock::time_point{} && ms > 0.0) {
    s.report.gpu += ms;
    s.report.gpu_max = std::max(s.report.gpu_max, ms);
    ++s.report.gpu_n;
  }
#endif
}

void OnRenderThreadFrame(double busy_ms) {
  tw2de::renut_gpu::StatsRenderThreadFrame(busy_ms);
  // The profiler window (package 27): the render thread's frame ends with its present, so this is also the time
  // between two host presents ("Present"); one thread, as RecordHostPresent needs.
  tw2de::profiler::SetRenderThreadMs(busy_ms);
  tw2de::profiler::RecordHostPresent();
  // Package 27c: the presented frame for the console's FPS. Only tw2de's own renderer (and the SDK's) counted
  // them, so with Renut's renderer the Status Monitor kept an old value (19.7) and the profile said "game 0.0 fps".
  RexSwitchPerfCount(0);
  State& s = S();
  std::lock_guard lock(s.mutex);
  s.render_sum += busy_ms;
  ++s.render_n;
#if defined(__SWITCH2__)
  if (s.report.start != Clock::time_point{}) {
    s.report.render += busy_ms;
    s.report.render_max = std::max(s.report.render_max, busy_ms);
    ++s.report.render_n;
  }
#endif
}

std::atomic<uint64_t> g_game_wait_us{0};  // tw2de (2026-10-28): TakeGameThreadWaitMs

double TakeGameThreadWaitMs() {
  return double(g_game_wait_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
}

void OnGameThreadWait(double ms) {
  g_game_wait_us.fetch_add(uint64_t(ms * 1000.0), std::memory_order_relaxed);
  State& s = S();
  std::lock_guard lock(s.mutex);
  s.wait_sum += ms;
#if defined(__SWITCH2__)
  if (s.report.start != Clock::time_point{})
    s.report.wait += ms;
#endif
}

Snapshot Get() {
  State& s = S();
  std::lock_guard lock(s.mutex);
  return s.snap;
}

}  // namespace renut::frame_stats
