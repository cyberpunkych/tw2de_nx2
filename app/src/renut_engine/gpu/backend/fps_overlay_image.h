#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "renut_engine/gpu/backend/popup_font.h"
#include "renut_engine/perf/frame_stats.h"

namespace renut::gpu::fps_overlay {

constexpr uint32_t kWidth = 448;
constexpr uint32_t kHeight = 154;

struct Color {
  uint8_t r, g, b;
};

inline void Compose(const frame_stats::Snapshot& stats, uint8_t* pixels) {
  auto pixel = [&](int x, int y, Color c, int coverage = 255) {
    if (x < 0 || y < 0 || x >= int(kWidth) || y >= int(kHeight)) return;
    uint8_t* p = pixels + (size_t(y) * kWidth + size_t(x)) * 4;
    p[0] = uint8_t((p[0] * (255 - coverage) + c.r * coverage) / 255);
    p[1] = uint8_t((p[1] * (255 - coverage) + c.g * coverage) / 255);
    p[2] = uint8_t((p[2] * (255 - coverage) + c.b * coverage) / 255);
    p[3] = 255;
  };
  auto rect = [&](int x0, int y0, int x1, int y1, Color c) {
    for (int y = std::max(0, y0); y < std::min(int(kHeight), y1); ++y)
      for (int x = std::max(0, x0); x < std::min(int(kWidth), x1); ++x)
        pixel(x, y, c);
  };
  const Color white{240, 240, 240}, gray{175, 180, 188};
  const Color green{90, 220, 130}, yellow{255, 205, 70}, red{255, 95, 85};
  auto text = [&](int x, int baseline, const char* str, Color c) {
    const auto& font = popup_font::k720;
    for (; *str; ++str) {
      const auto cp = uint32_t(static_cast<unsigned char>(*str));
      const auto* end = font.glyphs + font.count;
      const auto* g = std::lower_bound(font.glyphs, end, cp,
          [](const popup_font::Glyph& a, uint32_t v) { return a.codepoint < v; });
      if (g == end || g->codepoint != cp) continue;
      for (int y = 0; y < g->h; ++y)
        for (int gx = 0; gx < g->w; ++gx)
          pixel(x + g->x + gx, baseline + g->y + y, c,
                font.coverage[g->offset + size_t(y) * g->w + gx]);
      x += g->advance;
    }
  };

  rect(0, 0, kWidth, kHeight, {90, 95, 105});
  rect(1, 1, kWidth - 1, kHeight - 1, {18, 20, 25});

  const int count = std::clamp(stats.history_count, 0, frame_stats::Snapshot::kHistory);
  std::vector<float> sorted(stats.history, stats.history + count);
  std::sort(sorted.begin(), sorted.end());
  const float p95 = count ? sorted[std::min(count - 1, int(std::ceil(count * .95)) - 1)] : 0;
  const float maximum = count ? sorted.back() : 0;

  char line[128];
  std::snprintf(line, sizeof(line), "%.1f FPS", stats.fps);
  text(10, 21, line, stats.fps >= 55 ? green : stats.fps >= 28 ? yellow : red);
  std::snprintf(line, sizeof(line), "%.1f ms   P95 %.1f   Max %.1f", stats.frame_ms, p95, maximum);
  text(112, 21, line, white);

  char gpu[32] = "-", render[32] = "-";
  if (stats.gpu_known) std::snprintf(gpu, sizeof(gpu), "%.1f", stats.gpu_ms);
  if (stats.render_thread_known) std::snprintf(render, sizeof(render), "%.1f", stats.render_thread_ms);
  std::snprintf(line, sizeof(line), "CPU %.1f ms   Render %s ms   GPU %s ms", stats.cpu_ms, render, gpu);
  text(10, 43, line, gray);

  constexpr int left = 43, right = int(kWidth) - 10, top = 53, bottom = int(kHeight) - 10;
  rect(left, top, right + 1, bottom + 1, {30, 33, 40});
  const float scale = maximum > 100.0f ? std::ceil(maximum / 50.0f) * 50.0f : 100.0f;
  auto graph_y = [&](float ms) {
    return bottom - int(std::lround(std::clamp(ms / scale, 0.0f, 1.0f) * (bottom - top)));
  };
  for (float reference : {16.667f, 33.333f, 50.0f, 100.0f}) {
    if (reference > scale) continue;
    const int y = graph_y(reference);
    rect(left, y, right + 1, y + 1, {65, 69, 79});
  }
  text(5, graph_y(33.333f) + 5, "33", gray);
  text(5, graph_y(50.0f) + 5, "50", gray);
  std::snprintf(line, sizeof(line), "%.0f", scale);
  text(5, top + 12, line, gray);

  int prev_x = 0, prev_y = 0;
  for (int i = 0; i < count; ++i) {
    const float ms = stats.history[i];
    const int index = frame_stats::Snapshot::kHistory - count + i;
    const int x = left + index * (right - left) / (frame_stats::Snapshot::kHistory - 1);
    const int y = graph_y(ms);
    const Color c = ms <= 35.0f ? green : ms <= 50.0f ? yellow : red;
    if (i == 0) {
      pixel(x, y, c);
    } else {
      const int steps = std::max(std::abs(x - prev_x), std::abs(y - prev_y));
      for (int j = 0; j <= steps; ++j) {
        const float t = steps ? float(j) / float(steps) : 0;
        const int lx = int(std::lround(prev_x + (x - prev_x) * t));
        const int ly = int(std::lround(prev_y + (y - prev_y) * t));
        pixel(lx, ly, c);
        pixel(lx, ly + 1, c);
      }
    }
    prev_x = x;
    prev_y = y;
  }
}

}  // namespace renut::gpu::fps_overlay
