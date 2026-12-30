/**
 * @file    gpu/backend/present.cpp
 * @brief   End of frame: swapchain acquire, guest image scan-out,
 *          submit and present.
 */
#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>
#include <cstring>

#include <plume_render_interface.h>

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/compile_notice.h"  // tw2de (2026-10-22)
#include "renut_engine/gpu/backend/achievement_popup.h"
#if defined(__SWITCH2__)
#include <memory>
#include "renut_engine/gpu/backend/fps_overlay_image.h"
REXCVAR_DECLARE(bool, tw2de_fps_overlay);
#endif
#include <cmath>  // tw2de (2026-10-23)
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/graphics_options.h"  // tw2de (2026-11-07): Output1080p
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/tw2de_renut_tuning.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/tw2de_renut_capture.h"
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // tw2de: tw2de_renut_capture_raw's format check
#endif
#if defined(__SWITCH__)
#include <rex/switch_boot_log.h>
#include <switch.h>
#endif
#if defined(__SWITCH2__)
#include <plume_vulkan.h>
#endif

// tw2de (2026-10-17, deko3d renderer tests): the captures copy the game's frame texture as it is (4-byte formats only,
// its channels as BGRA), without the scan-out pass: which of the two a wrong capture comes from.
REXCVAR_DEFINE_BOOL(tw2de_renut_capture_raw, false, "Game/Renut",
                    "Test: frame captures copy the game's frame texture itself instead of the scanned-out picture "
                    "(deko3d builds, 4-byte formats)");

// tw2de (2026-10-18, the deko3d depth of field): one of the game's textures on screen and in the captures in place of
// the frame, to compare a pass's inputs between the back ends (the [trace] resolve lines name the headers).
REXCVAR_DEFINE_STRING(tw2de_renut_diag_show_texture, "", "Game/Renut",
                      "Diagnostic: show the host texture of this guest texture header (hex address, as the [trace] "
                      "resolve lines name them) instead of the frame, on screen and in captures");
REXCVAR_DEFINE_DOUBLE(tw2de_renut_diag_show_gamma, 1.0, "Game/Renut",
                      "Diagnostic: tw2de_renut_diag_show_texture's exponent (depth near 1 shows with 64 or so)");

// tw2de (2026-10-20): see GameGamma below.
// tw2de (2026-11-20): on by default: the game's Brightness / Gamma option sets this ramp (D3DDevice_SetGammaRamp /
// SetPWLGamma, the game's own code: the device's ramp read at each Swap), and with it off the option did nothing.
REXCVAR_DEFINE_BOOL(tw2de_renut_game_gamma, true, "Game/Renut",
                    "Apply the gamma ramp the game loads to the output, as the Xbox 360's display does: the game's "
                    "Brightness / Gamma option. Off: the ramp ignored (the option does nothing)");

REXCVAR_DEFINE_BOOL(renut_vsync, true, "Nuts&Bolts/Graphics",
                    "Show each frame at the display's refresh: no tearing, and the game runs at "
                    "the refresh rate (frame_cap then only limits below it). Off shows frames at "
                    "once, with tearing.");

#include "renut_engine/frame_interval.h"  // tw2de (2026-10-25)
#include "renut_engine/frame_timing.h"    // tw2de (2026-11-05, tw2de_diag_vsync_timing)
REXCVAR_DECLARE(bool, log_diagnostics);  // tw2de (2026-10-25): sdk/src/system/xobject.cpp

#if defined(__SWITCH__)
extern "C" void RexSwitchPerfResolution(unsigned w, unsigned h);  // sdk/src/ui/switch_perf.cpp
extern "C" void RexStallDumpNote(const char *note);               // sdk/src/ui/switch_perf.cpp
#endif
REXCVAR_DECLARE(int32_t, tw2de_renut_upscale_filter);  // render/draw.cpp
REXCVAR_DEFINE_INT32(tw2de_diag_dump_threads_at, 0, "Game/Diagnostics",
                     "Diagnostic (2026-11-07): every thread's stack into rex_stall.log at this many seconds after the "
                     "first present, and every 10 s after it, 4 times (0 off): what a loading screen that never ends waits on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)
uint64_t Tw2deCopyMovieRgba(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height);
#endif

#if defined(__SWITCH__)
extern "C" void Tw2deLogMenuPresentStateLocked();
#endif

namespace renut::gpu {

namespace {

// renut_vsync onto the swapchain (both backends start with it on). Vulkan
// makes the change by recreating the swapchain, which needsResize asks for.
// tw2de (2026-10-25): and the frame interval (frame_interval.h: the boot menu's, 1 while a movie plays).
void ApplyVsync(VideoState &s) {
  static uint32_t applied = 1;
  const uint32_t interval = tw2de::frame_interval::SwapInterval(REXCVAR_GET(renut_vsync));
  if (interval == applied)
    return;
  s.swap_chain->setSwapInterval(interval);
  applied = interval;
  if (REXCVAR_GET(log_diagnostics)) RGPU_INFO("Swap interval {}", interval);
}

void RebuildSwapChain(VideoState &s) {
  // Submit rather than abandon an open list: plume tracks layouts on record.
  if (s.list_open)
    detail::SubmitAndAdvance(s, nullptr, nullptr);
  detail::WaitAllSubmitted(s);
  s.swap_framebuffers.clear();
  if (!s.swap_chain->resize() || !detail::BuildSwapChainTargets(s)) {
    if (s.swap_chain->getWidth() && s.swap_chain->getHeight())
      RGPU_ERROR("Swapchain resize failed");  // 0x0 while minimized is expected
  }
}

// The most of the game's frame trimmed off either axis to fill the output.
constexpr float kMaxTrim = 0.15f;

struct FrameFit {
  plume::RenderViewport viewport;
  float visible[2] = {1.0f, 1.0f};  // the share of the frame shown on each axis
};

// The frame fills the output (a window that is not the frame's shape, say a
// maximized one) without bars: it covers it, keeping its proportions, and the
// part that overflows is trimmed evenly from both edges. Past kMaxTrim, the
// rest is fitted with bars.
FrameFit FitFrame(uint32_t out_w, uint32_t out_h, uint32_t src_w, uint32_t src_h) {
  FrameFit fit;
  fit.viewport = plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h));
  if (src_w == 0 || src_h == 0 || out_w == 0 || out_h == 0)
    return fit;
  const float out_aspect = float(out_w) / float(out_h);
  float src_aspect = float(src_w) / float(src_h);
  if (src_aspect > out_aspect) {
    fit.visible[0] = std::max(out_aspect / src_aspect, 1.0f - kMaxTrim);
    src_aspect *= fit.visible[0];
  } else {
    fit.visible[1] = std::max(src_aspect / out_aspect, 1.0f - kMaxTrim);
    src_aspect /= fit.visible[1];
  }
  float w = float(out_w), h = float(out_h);
  if (src_aspect > out_aspect)
    h = w / src_aspect;
  else
    w = h * src_aspect;
  fit.viewport = plume::RenderViewport((float(out_w) - w) * 0.5f, (float(out_h) - h) * 0.5f, w, h);
  return fit;
}

// tw2de (2026-10-20, tw2de_renut_game_gamma): the gamma ramp the game loads, which the 360's display applies to
// every 8-bit value it scans out (N&B's is about x^1.17: entries [64] = 192, [128] = 459, [255] = 1019 of 1023) and
// Renut's present never did. Off by default (it changes the picture); on, the present looks the ramp up by the value.
struct GameGamma {
  std::mutex mutex;
  std::array<uint16_t, 768> ramp{};  // 10-bit entries: red, green, blue
  uint32_t version = 0;
  // Render thread.
  uint32_t uploaded = 0;
  std::unique_ptr<plume::RenderTexture> texture;  // 256 x 1, RGBA32F
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = kInvalidDescriptor;
  float param = 0.0f;  // UtilityPush::param1 of the scan-outs: the slot as raw bits, 0 = no ramp
};
GameGamma g_gamma;

// Before the frame's passes (a copy may not be recorded inside one). Caller holds s.mutex.
void PrepareGameGammaLocked(VideoState &s) {
  g_gamma.param = 0.0f;
  if (!REXCVAR_GET(tw2de_renut_game_gamma))
    return;
  std::array<uint16_t, 768> ramp;
  uint32_t version;
  {
    std::lock_guard lock(g_gamma.mutex);
    ramp = g_gamma.ramp;
    version = g_gamma.version;
  }
  if (!version || !Video::EnsureCommandListLocked())
    return;
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R32G32B32A32_FLOAT;
  if (!g_gamma.texture) {
    g_gamma.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(256, 1, 1, kFormat));
    if (!g_gamma.texture)
      return;
    g_gamma.texture->setName("tw2de game gamma ramp");
    g_gamma.view = g_gamma.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_gamma.slot = g_gamma.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_gamma.slot == kInvalidDescriptor) {
      g_gamma.view.reset();
      g_gamma.texture.reset();
      return;
    }
    Video::SetTextureSlotLocked(g_gamma.slot, g_gamma.texture.get(), g_gamma.view.get());
    g_gamma.uploaded = 0;
  }
  // Every frame (4 KB): a frame's list can be dropped at start-up (run 78's first upload never arrived: black output),
  // and the copy is cheaper than tracking that.
  {
    UploadAllocation staging = s.uploads[s.frame].Allocate(256 * 16, 512);
    if (!staging)
      return;
    auto *texels = static_cast<float *>(staging.cpu);
    for (uint32_t i = 0; i < 256; ++i) {
      texels[i * 4 + 0] = float(ramp[i]) / 1023.0f;
      texels[i * 4 + 1] = float(ramp[256 + i]) / 1023.0f;
      texels[i * 4 + 2] = float(ramp[512 + i]) / 1023.0f;
      texels[i * 4 + 3] = 1.0f;
    }
    plume::RenderCommandList *cmd = s.command_list;
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_gamma.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 256, 1, 1, 256,
                                                                             staging.ref.offset),
                           0, 0, 0, nullptr);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    if (g_gamma.uploaded != version) {
      REXLOG_INFO("[renut] game gamma ramp applied (tw2de_renut_game_gamma): [0]={}/{}/{} [64]={}/{}/{} [128]={}/{}/{} "
                  "[255]={}/{}/{}", ramp[0], ramp[256], ramp[512], ramp[64], ramp[320], ramp[576], ramp[128], ramp[384],
                  ramp[640], ramp[255], ramp[511], ramp[767]);
    }
    g_gamma.uploaded = version;
  }
  // Switch 2 scan-out samples this ramp through present_ps. A failed float-texture
  // fetch returns 0 and paints the frame black even when the front buffer was written.
  // Leave the ramp uploaded, and let scan-out use the sampled colour directly.
#if defined(__SWITCH__)
  g_gamma.param = 0.0f;
  static bool logged_skip = false;
  if (!logged_skip) {
    logged_skip = true;
    RexSwitchBootLogf("scan-out gamma ramp skipped slot=%u", g_gamma.slot);
  }
#else
  g_gamma.param = std::bit_cast<float>(g_gamma.slot);  // the slot's bits (present_ps.hlsl); never 0, a dynamic slot
#endif
}

void RecordScanOut(VideoState &s, const PresentImage &image, uint32_t out_w, uint32_t out_h) {
  plume::RenderCommandList *cmd = s.command_list;
  if (image.layout && *image.layout != plume::RenderTextureLayout::SHADER_READ) {
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
    *image.layout = plume::RenderTextureLayout::SHADER_READ;
  }

  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  const FrameFit fit = FitFrame(out_w, out_h, src_w, src_h);
  const plume::RenderViewport &vp = fit.viewport;
  cmd->setViewports(vp);
  cmd->setScissors(plume::RenderRect(int32_t(vp.x), int32_t(vp.y), int32_t(vp.x + vp.width),
                                     int32_t(vp.y + vp.height)));

  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  // tw2de (2026-11-07): a scan-out that upscales (a 1280x720 scene's picture to a 1920x1080 output) with the boot
  // menu's Upscaler (tw2de_renut_upscale_filter 1 Lanczos-2, 3 FSR 1's EASU); the rest bilinear.
  plume::RenderPipeline *pipeline = s.present_pipeline.get();
  if (vp.width > float(src_w) * 1.05f && image.gamma <= 0.0f) {
    static const int32_t setting = REXCVAR_GET(tw2de_renut_upscale_filter);
    // tw2de (2026-11-08): prerendered movies always with Lanczos-2 (FSR 1 gave them random hitches).
    const int32_t filter = setting == 3 && tw2de::frame_interval::MoviePlaying() ? 1 : setting;
    if (filter == 1 && s.present_lanczos_pipeline)
      pipeline = s.present_lanczos_pipeline.get();
    else if (filter == 3 && s.present_easu_pipeline)
      pipeline = s.present_easu_pipeline.get();
  }
  cmd->setPipeline(pipeline);
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);

  UtilityPush push{};
  // The frame's share of the texture, less what the fit trims from its edges.
  const float frame_u = image.width ? float(src_w) / float(image.width) : 1.0f;
  const float frame_v = image.height ? float(src_h) / float(image.height) : 1.0f;
  push.scale[0] = frame_u * fit.visible[0];
  push.scale[1] = frame_v * fit.visible[1];
  push.translate[0] = frame_u * (1.0f - fit.visible[0]) * 0.5f;
  push.translate[1] = frame_v * (1.0f - fit.visible[1]) * 0.5f;
#if defined(__SWITCH__) && defined(PLUME_SWITCH_OUNCEVK)
  // OunceVK uses Vulkan NDC, where Y+ is the bottom of the swapchain. The
  // present shader puts texture V=0 on that edge, so a top-first movie upload
  // is shown upside down. Switch 1 deko3d keeps the unflipped coordinates.
  if (image.flip_v) {
    push.translate[1] += push.scale[1];
    push.scale[1] = -push.scale[1];
  }
#endif
  push.texture_index = image.descriptor;
  push.sampler_index = kLinearClampSamplerSlot;
  push.param0 = image.gamma > 0.0f ? image.gamma : s.output_gamma;
  push.param1 = image.gamma > 0.0f ? 0.0f : g_gamma.param;  // tw2de: not on tw2de_renut_diag_show_texture's views
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
}

// tw2de: the test captures (tw2de_renut_capture.h). CaptureFrame asks; the next Present, minimized or not, scans
// the guest image out once more into an offscreen target of the frame's size and reads it back.
struct FrameCapture {
  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<uint64_t> requested{0};
  uint64_t served = 0;  // under mutex
  bool ok = false;
  rex::ui::RawImage image;
  // Render thread only. Kept between captures of one size (the recording takes one per frame); never in flight
  // between them, as each capture waits for the GPU.
  std::unique_ptr<plume::RenderTexture> target;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  std::unique_ptr<plume::RenderBuffer> readback;
  uint32_t width = 0, height = 0, row_texels = 0;
  uint64_t served_render = 0;
};
FrameCapture g_capture;

// The present pipeline's format (kSwapChainFormat in video.cpp).
constexpr plume::RenderFormat kCaptureFormat = kSwapChainFormat;

bool CaptureFrameLocked(VideoState &s, const PresentImage &image, rex::ui::RawImage &out) {
  const uint32_t w = image.source_width ? image.source_width : image.width;
  const uint32_t h = image.source_height ? image.source_height : image.height;
  if (!w || !h || !Video::EnsureCommandListLocked())
    return false;
  FrameCapture &c = g_capture;
  if (!c.target || c.width != w || c.height != h) {
    c.framebuffer.reset();
    c.target.reset();
    c.readback.reset();
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(w, h, 1, kCaptureFormat);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
    c.target = s.device->createTexture(desc);
    if (!c.target)
      return false;
    const plume::RenderTexture *attachment = c.target.get();
    c.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
    c.row_texels = (w + 63) & ~63u;  // D3D12 copies rows of 256-byte multiples
    c.readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(c.row_texels) * h * 4));
    if (!c.framebuffer || !c.readback) {
      c.framebuffer.reset();
      c.target.reset();
      c.readback.reset();
      return false;
    }
    c.width = w;
    c.height = h;
  }
  plume::RenderCommandList *cmd = s.command_list;
  bool raw = false;
  bool raw_rgba = false;  // the frame texture's bytes are R G B A (else B G R A, as the scan-out's readback)
#if defined(PLUME_DEKO3D)
  if (REXCVAR_GET(tw2de_renut_capture_raw) && IsDeko3D()) {
    const auto *t = static_cast<const plume::Deko3DTexture *>(image.texture);
    if (t && t->valid) {
      switch (t->desc.format) {
      case plume::RenderFormat::R8G8B8A8_TYPELESS:
      case plume::RenderFormat::R8G8B8A8_UNORM:
        raw = raw_rgba = true;
        break;
      case plume::RenderFormat::B8G8R8A8_UNORM:
        raw = true;
        break;
      default:
        break;
      }
    }
    static int logged = 0;
    if (t && logged++ < 4)
      RGPU_INFO("tw2de_renut_capture_raw: frame texture {}x{} format {}{}", t->desc.width, t->desc.height,
                int(t->desc.format), raw ? "" : ": not 8-bit RGBA or BGRA, the scan-out is captured");
  }
#endif
  if (raw) {
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::COPY_SOURCE));
    if (image.layout)
      *image.layout = plume::RenderTextureLayout::COPY_SOURCE;
    const plume::RenderBox box(0, 0, int32_t(w), int32_t(h));
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
        plume::RenderTextureCopyLocation::Subresource(image.texture), 0, 0, 0, &box);
  } else {
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(c.framebuffer.get());
  RecordScanOut(s, image, w, h);
  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COPY_SOURCE));
  cmd->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
      plume::RenderTextureCopyLocation::Subresource(c.target.get()));
  }
  // Submits the frame's work with the capture and waits; the next list starts with nothing bound.
  detail::SubmitAndWaitLocked(s);
  const auto *data = static_cast<const uint8_t *>(c.readback->map());
  if (!data)
    return false;
  out.width = w;
  out.height = h;
  out.stride = size_t(w) * 4;
  out.data.resize(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t *row = data + size_t(y) * c.row_texels * 4;
    uint8_t *dest = out.data.data() + size_t(y) * w * 4;
    // B G R A -> R G B X; a raw RGBA frame texture is in order already (before 2026-10-17 it was swapped too: every
    // raw capture of the Ryujinx runs had red and blue exchanged, the screen itself did not).
    const bool capture_rgba = raw_rgba || kCaptureFormat == plume::RenderFormat::R8G8B8A8_UNORM;
    const uint32_t r = capture_rgba ? 0 : 2, b = capture_rgba ? 2 : 0;
    for (uint32_t x = 0; x < w; ++x) {
      dest[x * 4 + 0] = row[x * 4 + r];
      dest[x * 4 + 1] = row[x * 4 + 1];
      dest[x * 4 + 2] = row[x * 4 + b];
      dest[x * 4 + 3] = 0xFF;
    }
  }
  c.readback->unmap();
  return true;
}

// From PresentLocked: one relaxed load when nobody asked.
void ServeCaptureLocked(VideoState &s, const PresentImage *image) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return;
#endif
  FrameCapture &c = g_capture;
  const uint64_t requested = c.requested.load(std::memory_order_acquire);
  if (requested == c.served_render || !image || !image->texture || image->descriptor == kInvalidDescriptor)
    return;
  rex::ui::RawImage out;
  const bool ok = CaptureFrameLocked(s, *image, out);
  c.served_render = requested;
  {
    std::lock_guard lock(c.mutex);
    c.image = std::move(out);
    c.ok = ok;
    c.served = requested;
  }
  c.cv.notify_all();
}

#if defined(__SWITCH__)
// First presents show a solid host texture through the same scan-out shader as the
// front buffer. A visible colour means that path can reach the display.
struct DiagSolid {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t slot = kInvalidDescriptor;
  bool uploaded = false;
};
DiagSolid g_diag_solid;

bool DiagSolidImageLocked(VideoState &s, PresentImage &out, uint32_t present_n) {
  if (present_n > 180)
    return false;
  if (!Video::EnsureCommandListLocked())
    return false;
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_diag_solid.texture) {
    g_diag_solid.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(4, 4, 1, kFormat));
    if (!g_diag_solid.texture)
      return false;
    g_diag_solid.view = g_diag_solid.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_diag_solid.slot = g_diag_solid.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_diag_solid.slot == kInvalidDescriptor)
      return false;
    Video::SetTextureSlotLocked(g_diag_solid.slot, g_diag_solid.texture.get(), g_diag_solid.view.get());
  }
  if (!g_diag_solid.uploaded) {
    UploadAllocation staging = s.uploads[s.frame].Allocate(256, 512);
    if (!staging)
      return false;
    auto *texels = static_cast<uint8_t *>(staging.cpu);
    for (uint32_t i = 0; i < 16; ++i) {
      texels[i * 4 + 0] = 0xFF;
      texels[i * 4 + 1] = 0x40;
      texels[i * 4 + 2] = 0x00;
      texels[i * 4 + 3] = 0xFF;
    }
    plume::RenderCommandList *cmd = s.command_list;
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(g_diag_solid.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_diag_solid.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 4, 4, 1, 4,
                                                                             staging.ref.offset),
                           0, 0, 0, nullptr);
    g_diag_solid.layout = plume::RenderTextureLayout::COPY_DEST;
    g_diag_solid.uploaded = true;
  }
  out.texture = g_diag_solid.texture.get();
  out.layout = &g_diag_solid.layout;
  out.descriptor = g_diag_solid.slot;
  out.width = 4;
  out.height = 4;
  out.source_width = 4;
  out.source_height = 4;
  out.gamma = 1.0f;
  return true;
}
#endif

#if defined(__SWITCH__)
// The R8 movie texture was filled and scanned out, and the panel stayed black.
// Upload the decoded picture as RGBA, the format the orange scan-out already showed.
struct DiagMovieRgba {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t slot = kInvalidDescriptor;
  uint32_t width = 0, height = 0;
  uint64_t uploaded_gen = 0;
};
DiagMovieRgba g_diag_movie_rgba;

extern "C" int Tw2deMenuReached();
extern "C" void Tw2deArmMenuDiag();
extern "C" int Tw2deMenuDiagArmed();
extern "C" int Tw2deMenuDiagWindow();
extern "C" uint32_t Tw2deMenuASeq();
extern "C" uint32_t Tw2deMenuTextDraws();
extern "C" u32 Tw2deMenuTextMask();
extern "C" u32 Tw2deMenuTextRt();
extern "C" u32 Tw2deMenuTextPsNonzero();
extern "C" float Tw2deMenuTextPsRgb();
extern "C" float Tw2deMenuTextPsA();

bool g_title_movie_ended = false;

void ArmMenuDiagLocked(const char *why, uint64_t gen) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return;
#endif
  if (Tw2deMenuDiagArmed())
    return;
  Tw2deArmMenuDiag();
  RexSwitchBootLogf("menu diag armed: %s gen=%llu", why, (unsigned long long)gen);
  RGPU_INFO("[renut] menu diag armed: {} gen={}", why, gen);
}

bool DiagMovieRgbaImageLocked(VideoState &s, PresentImage &out) {
  static const bool cvar_set = [] {
    return !REXCVAR_GET(tw2de_renut_diag_show_texture).empty();
  }();
  if (cvar_set)
    return false;
  if (Tw2deMenuReached()) {
    static bool logged_menu = false;
    if (!logged_menu) {
      logged_menu = true;
      RexSwitchBootLog("present movie overlay stopped: menu is up");
      RGPU_INFO("[renut] present movie overlay stopped: menu is up");
    }
    return false;
  }
  // Fresh decoded movie frames are scanned out from the host RGBA picture
  // until the main menu starts. The menu items are drawn into the game frame,
  // so the looping menu movie must not cover that frame. The last frame still
  // drops after 1.5 s without a new generation.
  std::vector<uint8_t> rgba;
  uint32_t width = 0, height = 0;
  const uint64_t gen = Tw2deCopyMovieRgba(rgba, width, height);
  if (!gen || !width || !height)
    return false;
  // Show the host movie picture only while decoded frames are still arriving.
  // The last intro frame used to stay on screen, covering the title menu.
  static uint64_t last_gen = 0;
  static std::chrono::steady_clock::time_point last_change{};
  const auto now = std::chrono::steady_clock::now();
  if (gen != last_gen) {
    last_gen = gen;
    last_change = now;
  }
  const bool fresh = last_change.time_since_epoch().count() != 0 &&
                     now - last_change < std::chrono::milliseconds(1500);
  if (!fresh) {
    static uint64_t logged_return_gen = 0;
    if (logged_return_gen != gen) {
      logged_return_gen = gen;
      RexSwitchBootLogf("present movie rgba ended gen=%llu; scan-out returns to the game frame",
                        (unsigned long long)gen);
      RGPU_INFO("[renut] present movie rgba ended gen={}; scan-out returns to the game frame", gen);
    }
    // tw2de_040 never opened WorldChoices.ini, so the menu draw logs never armed.
    // The first movie end is the title movie in sessions 038-040 (gen=293).
    g_title_movie_ended = true;
    ArmMenuDiagLocked("title movie ended", gen);
    return false;
  }
  if (!Video::EnsureCommandListLocked())
    return false;
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_diag_movie_rgba.texture || g_diag_movie_rgba.width != width || g_diag_movie_rgba.height != height) {
    // The GPU can still be reading the old texture, through its slot too, for the frame before this one.
    Video::RetireLocked(std::move(g_diag_movie_rgba.view));
    Video::RetireLocked(std::move(g_diag_movie_rgba.texture));
    if (g_diag_movie_rgba.slot != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(g_diag_movie_rgba.slot);
    g_diag_movie_rgba.slot = kInvalidDescriptor;
    g_diag_movie_rgba.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(width, height, 1, kFormat));
    if (!g_diag_movie_rgba.texture)
      return false;
    g_diag_movie_rgba.texture->setName("tw2de movie rgba");
    g_diag_movie_rgba.view = g_diag_movie_rgba.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    if (!g_diag_movie_rgba.view)
      return false;
    g_diag_movie_rgba.slot = Video::AllocateTextureSlotLocked();
    if (g_diag_movie_rgba.slot == kInvalidDescriptor)
      return false;
    Video::SetTextureSlotLocked(g_diag_movie_rgba.slot, g_diag_movie_rgba.texture.get(), g_diag_movie_rgba.view.get());
    g_diag_movie_rgba.width = width;
    g_diag_movie_rgba.height = height;
    g_diag_movie_rgba.layout = plume::RenderTextureLayout::UNKNOWN;
    g_diag_movie_rgba.uploaded_gen = 0;
  }
  if (g_diag_movie_rgba.uploaded_gen != gen) {
    const uint32_t row_bytes = width * 4;
    const uint32_t row_pitch = (row_bytes + 255u) & ~255u;
    UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(row_pitch) * height, 512);
    if (!staging)
      return false;
    auto *dst = static_cast<uint8_t *>(staging.cpu);
    for (uint32_t y = 0; y < height; ++y)
      std::memcpy(dst + size_t(y) * row_pitch, rgba.data() + size_t(y) * row_bytes, row_bytes);
    plume::RenderCommandList *cmd = s.command_list;
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(g_diag_movie_rgba.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_diag_movie_rgba.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, width, height, 1,
                                                                             row_pitch / 4, staging.ref.offset),
                           0, 0, 0, nullptr);
    g_diag_movie_rgba.layout = plume::RenderTextureLayout::COPY_DEST;
    g_diag_movie_rgba.uploaded_gen = gen;
    static bool logged = false;
    if (!logged) {
      logged = true;
      RexSwitchBootLogf("present diag movie rgba %ux%u slot=%u gen=%llu rgb=%02X%02X%02X", width, height,
                        g_diag_movie_rgba.slot, (unsigned long long)gen, rgba[0], rgba[1], rgba[2]);
      RGPU_INFO("[renut] present diag movie rgba {}x{} slot={} gen={} rgb={:02X}{:02X}{:02X}", width, height,
                g_diag_movie_rgba.slot, gen, rgba[0], rgba[1], rgba[2]);
    }
  }
  out.texture = g_diag_movie_rgba.texture.get();
  out.layout = &g_diag_movie_rgba.layout;
  out.descriptor = g_diag_movie_rgba.slot;
  out.width = width;
  out.height = height;
  out.source_width = width;
  out.source_height = height;
  out.gamma = 1.0f;
  out.flip_v = true;
  return true;
}

// The colour surface and the resolve destination are render targets. Scan-out
// of those images stayed black, while scan-out of a Texture2D without
// RENDER_TARGET (the orange diagnostic and the movie RGBA picture) was visible.
// Copy the game frame into such a texture and scan that copy.
struct GameFrameSample {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t slot = kInvalidDescriptor;
  uint32_t width = 0, height = 0;
};
GameFrameSample g_game_frame_sample;

bool GameFrameSampleImageLocked(VideoState &s, const PresentImage &source, PresentImage &out) {
  if (!source.texture || !source.width || !source.height)
    return false;
  if (!Video::EnsureCommandListLocked())
    return false;
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_game_frame_sample.texture || g_game_frame_sample.width != source.width ||
      g_game_frame_sample.height != source.height) {
    // The GPU can still be reading the old texture, through its slot too, for the frame before this one.
    Video::RetireLocked(std::move(g_game_frame_sample.view));
    Video::RetireLocked(std::move(g_game_frame_sample.texture));
    if (g_game_frame_sample.slot != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(g_game_frame_sample.slot);
    g_game_frame_sample.slot = kInvalidDescriptor;
    g_game_frame_sample.texture =
        s.device->createTexture(plume::RenderTextureDesc::Texture2D(source.width, source.height, 1, kFormat));
    if (!g_game_frame_sample.texture)
      return false;
    g_game_frame_sample.texture->setName("tw2de game frame sample");
    g_game_frame_sample.view =
        g_game_frame_sample.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    if (!g_game_frame_sample.view)
      return false;
    g_game_frame_sample.slot = Video::AllocateTextureSlotLocked();
    if (g_game_frame_sample.slot == kInvalidDescriptor)
      return false;
    Video::SetTextureSlotLocked(g_game_frame_sample.slot, g_game_frame_sample.texture.get(),
                                g_game_frame_sample.view.get());
    g_game_frame_sample.width = source.width;
    g_game_frame_sample.height = source.height;
    g_game_frame_sample.layout = plume::RenderTextureLayout::UNKNOWN;
  }
  plume::RenderCommandList *cmd = s.command_list;
  const plume::RenderTextureLayout source_before =
      source.layout ? *source.layout : plume::RenderTextureLayout::COLOR_WRITE;
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(source.texture, plume::RenderTextureLayout::COPY_SOURCE));
  if (source.layout)
    *source.layout = plume::RenderTextureLayout::COPY_SOURCE;
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(g_game_frame_sample.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  g_game_frame_sample.layout = plume::RenderTextureLayout::COPY_DEST;
  // Without a box the whole source is copied, whatever the destination's size.
  uint32_t copy_width = g_game_frame_sample.width, copy_height = g_game_frame_sample.height;
#if defined(__SWITCH2__)
  if (IsVulkan()) {
    const auto &desc = static_cast<const plume::VulkanTexture *>(source.texture)->desc;
    copy_width = std::min(copy_width, uint32_t(desc.width));
    copy_height = std::min(copy_height, uint32_t(desc.height));
  }
#endif
  const plume::RenderBox copy_box(0, 0, int32_t(copy_width), int32_t(copy_height));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_game_frame_sample.texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::Subresource(source.texture, 0, 0), 0, 0, 0, &copy_box);
  // Leave the source in the layout the next bind expects to transition from.
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(source.texture, source_before == plume::RenderTextureLayout::UNKNOWN
                                                                ? plume::RenderTextureLayout::COLOR_WRITE
                                                                : source_before));
  if (source.layout)
    *source.layout = source_before == plume::RenderTextureLayout::UNKNOWN ? plume::RenderTextureLayout::COLOR_WRITE
                                                                         : source_before;
  out = source;
  out.texture = g_game_frame_sample.texture.get();
  out.layout = &g_game_frame_sample.layout;
  out.descriptor = g_game_frame_sample.slot;
  // The copy keeps the colour surface's rows, row 0 at the top. OunceVK present
  // puts texture V=0 on the bottom of the swapchain, the same as the movie RGBA
  // upload, so the game frame needs that V flip. Switch 1 deko3d does not.
  out.flip_v = false;
#if defined(PLUME_SWITCH_OUNCEVK)
  out.flip_v = true;
#endif
  static bool logged = false;
  if (!logged) {
    logged = true;
    RexSwitchBootLogf("present game frame sample desc=%u %ux%u from desc=%u", g_game_frame_sample.slot, source.width,
                      source.height, source.descriptor);
    RexSwitchBootLogf("menu copy path clear=0 desc=%u from desc=%u", g_game_frame_sample.slot, source.descriptor);
    RGPU_INFO("[renut] present game frame sample desc={} {}x{} from desc={}", g_game_frame_sample.slot, source.width,
              source.height, source.descriptor);
  }
  return true;
}

// Session tw2de_037 scanned out desc=33 through the menu and logged no pixels.
// Read that Texture2D with target_readback_cs. The swapchain copy and the
// guest-image capture both use copyTextureRegion into a buffer, which this
// Vulkan backend does not implement.
struct GameFrameCopyDiag {
  std::unique_ptr<plume::RenderBuffer> output;
  std::unique_ptr<plume::RenderBuffer> readback;
  std::unique_ptr<plume::RenderDescriptorSet> set;
  uint32_t width = 0, height = 0;
};
GameFrameCopyDiag g_game_frame_copy_diag;

void DiagGameFrameCopyPixelsLocked(VideoState &s, const PresentImage &image) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return;
#endif
  static uint32_t menu_presents = 0;
  static uint32_t menu_samples = 0;
  static bool baseline_done = false;
  static bool logged_fail = false;
  const bool menu = Tw2deMenuDiagArmed() != 0;
  bool sample = false;
  if (menu) {
    ++menu_presents;
    static uint32_t seen_a = 0;
    static uint32_t a_left = 0;
    const uint32_t aseq = Tw2deMenuASeq();
    if (aseq != seen_a) {
      seen_a = aseq;
      a_left = 4;
    }
    // First menu frames, then every 60th present, and a few presents after A
    // so a brief selection label is on the scanned copy.
    sample = menu_samples < 8 || a_left > 0 || (menu_presents % 60 == 0 && menu_samples < 120);
    if (a_left)
      --a_left;
  } else if (!baseline_done) {
    sample = true;
  }
  if (!sample || !image.texture || image.descriptor == kInvalidDescriptor || !image.width || !image.height)
    return;
  if (menu)
    ++menu_samples;

  const uint32_t sample_n = menu ? menu_samples : 0;
  RexSwitchBootLogf("present copy diag begin desc=%u %ux%u menu=%d sample=%u", image.descriptor, image.width,
                    image.height, menu ? 1 : 0, sample_n);

  if (!s.target_readback_pipeline || !s.target_readback_layout || !s.texture_set ||
      !Video::EnsureCommandListLocked()) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("present copy diag failed desc=%u reason=pipeline", image.descriptor);
    }
    return;
  }

  GameFrameCopyDiag &d = g_game_frame_copy_diag;
  const uint64_t bytes = uint64_t(image.width) * image.height * 4;
  if (!d.output || !d.readback || !d.set || d.width != image.width || d.height != image.height) {
    d.set.reset();
    d.output.reset();
    d.readback.reset();
    d.output = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(bytes, StorageBufferFlags()));
    d.readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes));
    d.set = detail::CreateTargetReadbackSet(s);
    d.width = image.width;
    d.height = image.height;
  }
  if (!d.output || !d.readback || !d.set) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("present copy diag failed desc=%u reason=buffer", image.descriptor);
    }
    return;
  }
  d.set->setBuffer(0, d.output.get());

  plume::RenderCommandList *cmd = s.command_list;
  if (image.layout && *image.layout != plume::RenderTextureLayout::SHADER_READ) {
    cmd->barriers(plume::RenderBarrierStage::COMPUTE,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
    *image.layout = plume::RenderTextureLayout::SHADER_READ;
  }
  const plume::RenderTextureBarrier read(image.texture, plume::RenderTextureLayout::SHADER_READ);
  const plume::RenderBufferBarrier write(d.output.get(), plume::RenderBufferAccess::WRITE);
  cmd->barriers(plume::RenderBarrierStage::COMPUTE, &write, 1, &read, 1);
  cmd->setComputePipelineLayout(s.target_readback_layout.get());
  cmd->setPipeline(s.target_readback_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(d.set.get(), 1);
  TargetReadbackPush push{};
  push.texture_index = image.descriptor;
  push.width = image.width;
  push.height = image.height;
  push.scale_numerator = 1;
  push.scale_denominator = 1;
  cmd->setComputePushConstants(0, &push, 0, sizeof(push));
  cmd->dispatch((image.width + 7) / 8, (image.height + 7) / 8, 1);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderBufferBarrier(d.output.get(), plume::RenderBufferAccess::READ));
  cmd->copyBufferRegion(plume::RenderBufferReference(d.readback.get()),
                        plume::RenderBufferReference(d.output.get()), bytes);
  detail::SubmitAndWaitLocked(s);

  const auto *words = static_cast<const uint32_t *>(d.readback->map());
  if (!words) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("present copy diag failed desc=%u reason=map", image.descriptor);
    }
    return;
  }

  // target_readback_cs packs one word as A=255, R, G, B.
  const uint32_t w = image.width;
  const uint32_t h = image.height;
  uint32_t nonblack = 0;
  uint32_t max_r = 0, max_g = 0, max_b = 0;
  int32_t min_x = int32_t(w), min_y = int32_t(h), max_x = -1, max_y = -1;
  uint32_t top = 0, mid = 0, bot = 0;
  const uint32_t band = h > 48 ? 48 : h;
  auto channel = [](uint32_t word, uint32_t shift) { return (word >> shift) & 255u; };
  auto rgb_at = [&](uint32_t x, uint32_t y, uint32_t &r, uint32_t &g, uint32_t &b) {
    const uint32_t word = words[size_t(y) * w + x];
    r = channel(word, 8);
    g = channel(word, 16);
    b = channel(word, 24);
  };
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t r, g, b;
      rgb_at(x, y, r, g, b);
      max_r = std::max(max_r, r);
      max_g = std::max(max_g, g);
      max_b = std::max(max_b, b);
      if (std::max(r, std::max(g, b)) <= 8)
        continue;
      ++nonblack;
      min_x = std::min(min_x, int32_t(x));
      min_y = std::min(min_y, int32_t(y));
      max_x = std::max(max_x, int32_t(x));
      max_y = std::max(max_y, int32_t(y));
      if (y < band)
        ++top;
      else if (y >= h - band)
        ++bot;
      else
        ++mid;
    }
  }
  uint32_t cr = 0, cg = 0, cb = 0, tl_r = 0, tl_g = 0, tl_b = 0, br_r = 0, br_g = 0, br_b = 0;
  rgb_at(w / 2, h / 2, cr, cg, cb);
  rgb_at(0, 0, tl_r, tl_g, tl_b);
  rgb_at(w - 1, h - 1, br_r, br_g, br_b);
  d.readback->unmap();
  if (!menu)
    baseline_done = true;

  const char *kind = "pixels";
  if (nonblack == 0) {
    kind = "black";
  } else {
    const int32_t bw = max_x - min_x + 1;
    const int32_t bh = max_y - min_y + 1;
    const bool thin = bh < 48 || bw < 48;
    const bool edge_only = mid == 0 && (top != 0 || bot != 0);
    if (thin || edge_only)
      kind = "clipped";
  }
  RexSwitchBootLogf(
      "present copy diag desc=%u %ux%u n=%u menu=%d sample=%u kind=%s nonblack=%u max=%u,%u,%u bbox=%d,%d-%d,%d "
      "top=%u mid=%u bot=%u center=%u,%u,%u corner00=%u,%u,%u corner11=%u,%u,%u",
      image.descriptor, w, h, menu_presents, menu ? 1 : 0, sample_n, kind, nonblack, max_r, max_g, max_b, min_x,
      min_y, max_x, max_y, top, mid, bot, cr, cg, cb, tl_r, tl_g, tl_b, br_r, br_g, br_b);
}

// After menu text draws and before the desc=33 copy: read 44CE5710 with the
// same compute shader as the copy diagnostic. Image-to-buffer copies are not
// used; this Vulkan backend does not implement them.
bool g_menu_solid_done = false;

void DiagMenuTargetReadbackLocked(VideoState &s, bool after_solid = false) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return;
#endif
  static uint32_t samples = 0;
  static uint32_t solid_samples = 0;
  static bool logged_fail = false;
  if (!Tw2deMenuDiagArmed() || !Tw2deMenuDiagWindow() || !Tw2deMenuTextDraws())
    return;
  static uint32_t menu_presents = 0;
  if (after_solid) {
    if (solid_samples)
      return;
    ++solid_samples;
  } else {
    ++menu_presents;
    static uint32_t seen_a = 0;
    static uint32_t a_left = 0;
    const uint32_t aseq = Tw2deMenuASeq();
    if (aseq != seen_a) {
      seen_a = aseq;
      a_left = 4;
    }
    // First menu frames, then every 60th present, and a few presents after A
    // so a brief selection label is on 44CE5710.
    if (!(samples < 8 || a_left > 0 || (menu_presents % 60 == 0 && samples < 48)))
      return;
    if (a_left)
      --a_left;
    ++samples;
  }

  const u32 va = 0x44CE5710u;
  HostSurface *surface = FindHostSurfaceLocked(va);
  const u32 mask = Tw2deMenuTextMask();
  const u32 text_rt = Tw2deMenuTextRt();
  const u32 ps_nonzero = Tw2deMenuTextPsNonzero();
  if (!surface || surface->depth || !surface->texture) {
    RexSwitchBootLogf(
        "%s n=%u va=%08X found=0 mask=%04X text_rt=%08X ps_nonzero=%u ps_rgb=%.4f ps_a=%.4f post_solid=%d",
        after_solid ? "menu solid readback" : "menu rt readback", after_solid ? solid_samples : samples, va, mask,
        text_rt, ps_nonzero, Tw2deMenuTextPsRgb(), Tw2deMenuTextPsA(), g_menu_solid_done ? 1 : 0);
    return;
  }

  const uint32_t width = surface->width;
  const uint32_t height = surface->height;
  if (!s.target_readback_pipeline || !s.target_readback_layout || !s.texture_set || !width || !height ||
      !Video::EnsureCommandListLocked()) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("menu rt readback failed va=%08X reason=pipeline", va);
    }
    return;
  }

  const uint32_t slot = SurfaceSampleSlotLocked(surface);
  if (slot == kInvalidDescriptor) {
    RexSwitchBootLogf("menu rt readback failed va=%08X reason=slot fmt=%u format_word=%08X", va, u32(surface->format),
                      surface->format_word);
    return;
  }

  GameFrameCopyDiag &d = g_game_frame_copy_diag;
  const uint64_t bytes = uint64_t(width) * height * 4;
  if (!d.output || !d.readback || !d.set || d.width != width || d.height != height) {
    d.set.reset();
    d.output.reset();
    d.readback.reset();
    d.output = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(bytes, StorageBufferFlags()));
    d.readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes));
    d.set = detail::CreateTargetReadbackSet(s);
    d.width = width;
    d.height = height;
  }
  if (!d.output || !d.readback || !d.set) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("menu rt readback failed va=%08X reason=buffer", va);
    }
    return;
  }
  d.set->setBuffer(0, d.output.get());

  const plume::RenderTextureLayout before = surface->layout;
  TransitionSurfaceLocked(surface, plume::RenderTextureLayout::SHADER_READ);
  plume::RenderCommandList *cmd = s.command_list;
  const plume::RenderTextureBarrier read(surface->texture.get(), plume::RenderTextureLayout::SHADER_READ);
  const plume::RenderBufferBarrier write(d.output.get(), plume::RenderBufferAccess::WRITE);
  cmd->barriers(plume::RenderBarrierStage::COMPUTE, &write, 1, &read, 1);
  cmd->setComputePipelineLayout(s.target_readback_layout.get());
  cmd->setPipeline(s.target_readback_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(d.set.get(), 1);
  TargetReadbackPush push{};
  push.texture_index = slot;
  push.width = width;
  push.height = height;
  push.scale_numerator = surface->scale.Numerator();
  push.scale_denominator = surface->scale.Denominator();
  cmd->setComputePushConstants(0, &push, 0, sizeof(push));
  cmd->dispatch((width + 7) / 8, (height + 7) / 8, 1);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderBufferBarrier(d.output.get(), plume::RenderBufferAccess::READ));
  cmd->copyBufferRegion(plume::RenderBufferReference(d.readback.get()),
                        plume::RenderBufferReference(d.output.get()), bytes);
  detail::SubmitAndWaitLocked(s);
  TransitionSurfaceLocked(surface, before == plume::RenderTextureLayout::UNKNOWN
                                       ? plume::RenderTextureLayout::COLOR_WRITE
                                       : before);

  const auto *words = static_cast<const uint32_t *>(d.readback->map());
  if (!words) {
    if (!logged_fail) {
      logged_fail = true;
      RexSwitchBootLogf("menu rt readback failed va=%08X reason=map", va);
    }
    return;
  }

  uint32_t nonzero = 0;
  uint32_t max_r = 0, max_g = 0, max_b = 0;
  int32_t min_x = int32_t(width), min_y = int32_t(height), max_x = -1, max_y = -1;
  auto channel = [](uint32_t word, uint32_t shift) { return (word >> shift) & 255u; };
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t word = words[size_t(y) * width + x];
      const uint32_t r = channel(word, 8);
      const uint32_t g = channel(word, 16);
      const uint32_t b = channel(word, 24);
      max_r = std::max(max_r, r);
      max_g = std::max(max_g, g);
      max_b = std::max(max_b, b);
      if (r | g | b) {
        ++nonzero;
        min_x = std::min(min_x, int32_t(x));
        min_y = std::min(min_y, int32_t(y));
        max_x = std::max(max_x, int32_t(x));
        max_y = std::max(max_y, int32_t(y));
      }
    }
  }
  d.readback->unmap();
  RexSwitchBootLogf(
      "%s n=%u va=%08X found=1 %ux%u fmt=%u format_word=%08X mask=%04X text_rt=%08X "
      "nonzero=%u max=%u,%u,%u any=%d bbox=%d,%d-%d,%d ps_nonzero=%u ps_rgb=%.4f ps_a=%.4f text_draws=%u slot=%u post_solid=%d",
      after_solid ? "menu solid readback" : "menu rt readback", after_solid ? solid_samples : samples, va, width,
      height, u32(surface->format), surface->format_word, mask, text_rt, nonzero, max_r, max_g, max_b, nonzero ? 1 : 0,
      min_x, min_y, max_x, max_y, ps_nonzero, Tw2deMenuTextPsRgb(), Tw2deMenuTextPsA(), Tw2deMenuTextDraws(), slot,
      g_menu_solid_done ? 1 : 0);
}

void DiagMenuSolidWriteLocked(VideoState &s) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return;
#endif
  if (g_menu_solid_done || !Tw2deMenuDiagArmed() || !Tw2deMenuDiagWindow() || !Tw2deMenuTextDraws())
    return;
  g_menu_solid_done = true;
  const int drew = DrawMenuSolidTargetLocked();
  RexSwitchBootLogf("menu solid draw va=44CE5710 drew=%d", drew);
  if (drew)
    detail::SubmitAndWaitLocked(s);
  DiagMenuTargetReadbackLocked(s, true);
}
#endif

// tw2de_renut_diag_show_texture: the texture to show instead of the frame, when it has a 2D host texture and slot.
bool DiagTextureImageLocked(PresentImage &out) {
  static const u32 cvar_va = [] {
    const std::string v = REXCVAR_GET(tw2de_renut_diag_show_texture);
    return v.empty() ? 0u : u32(std::strtoul(v.c_str(), nullptr, 16));
  }();
  u32 va = cvar_va;
  if (!va)
    return false;
  HostTexture *t = FindHostTextureLocked(va);
  if (!t || !t->texture || t->slot == UINT32_MAX || t->slot == kInvalidDescriptor ||
      t->dimension != TextureDimension::Tex2D || t->stacked)
    return false;
  out.texture = t->texture.get();
  out.layout = &t->layout;
  out.descriptor = t->slot;
  out.width = t->alloc_width;
  out.height = t->alloc_height;
  out.source_width = t->width;
  out.source_height = t->height;
  out.gamma = float(REXCVAR_GET(tw2de_renut_diag_show_gamma));
  out.flip_v = false;
  return true;
}

#if defined(__SWITCH2__)
struct FpsOverlay {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t slot = kInvalidDescriptor;
  bool uploaded = false;
  bool failed = false;
  std::chrono::steady_clock::time_point last_update{};
  std::vector<uint8_t> pixels;
};
FpsOverlay g_fps_overlay;

void PrepareFpsOverlayLocked(VideoState &s) {
  if (!REXCVAR_GET(tw2de_fps_overlay)) return;
  auto &o = g_fps_overlay;
  if (o.failed || !Video::EnsureCommandListLocked()) return;
  const auto now = std::chrono::steady_clock::now();
  if (o.uploaded && now - o.last_update < std::chrono::milliseconds(200)) return;
  constexpr plume::RenderFormat format = plume::RenderFormat::R8G8B8A8_UNORM;
  constexpr uint32_t w = fps_overlay::kWidth, h = fps_overlay::kHeight;
  if (!o.texture) {
    o.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(w, h, 1, format));
    if (o.texture) {
      o.texture->setName("tw2de FPS overlay");
      o.view = o.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
    }
    if (o.view) o.slot = Video::AllocateTextureSlotLocked();
    if (!o.texture || !o.view || o.slot == kInvalidDescriptor) {
      o.failed = true;
      RGPU_ERROR("[fps] could not create the FPS overlay");
      return;
    }
    Video::SetTextureSlotLocked(o.slot, o.texture.get(), o.view.get());
  }
  constexpr uint32_t pitch = (w * 4 + 255u) & ~255u;
  UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(pitch) * h, 512);
  if (!staging) return;
  o.pixels.resize(size_t(w) * h * 4);
  fps_overlay::Compose(renut::frame_stats::Get(), o.pixels.data());
  auto *dst = static_cast<uint8_t *>(staging.cpu);
  for (uint32_t y = 0; y < h; ++y)
    std::memcpy(dst + size_t(y) * pitch, o.pixels.data() + size_t(y) * w * 4, w * 4);
  plume::RenderCommandList *cmd = s.command_list;
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(o.texture.get(), plume::RenderTextureLayout::COPY_DEST));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(o.texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, format, w, h, 1,
                                                                           pitch / 4, staging.ref.offset),
                         0, 0, 0, nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(o.texture.get(), plume::RenderTextureLayout::SHADER_READ));
  o.layout = plume::RenderTextureLayout::SHADER_READ;
  if (!o.uploaded) RGPU_INFO("[fps] FPS counter and frame-time graph enabled");
  o.uploaded = true;
  o.last_update = now;
}

void DrawFpsOverlayLocked(VideoState &s, uint32_t out_w, uint32_t out_h) {
  auto &o = g_fps_overlay;
  if (!REXCVAR_GET(tw2de_fps_overlay) || !o.uploaded || !o.texture) return;
  const float scale = float(out_h) / 720.0f;
  const uint32_t w = uint32_t(std::lround(fps_overlay::kWidth * scale));
  const uint32_t h = uint32_t(std::lround(fps_overlay::kHeight * scale));
  const int32_t margin = int32_t(std::lround(10 * scale));
  if (!w || !h || w > out_w || h + margin > out_h) return;
  const int32_t x = int32_t(out_w - w) / 2;
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setViewports(plume::RenderViewport(float(x), float(margin), float(w), float(h)));
  cmd->setScissors(plume::RenderRect(x, margin, x + int32_t(w), margin + int32_t(h)));
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setPipeline(s.present_pipeline.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  UtilityPush push{};
  push.scale[0] = 1.0f;
  push.scale[1] = 1.0f;
#if defined(PLUME_SWITCH_OUNCEVK)
  push.translate[1] = 1.0f;
  push.scale[1] = -1.0f;
#endif
  push.texture_index = o.slot;
  push.sampler_index = kLinearClampSamplerSlot;
  push.param0 = 1.0f;
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
}
#endif

// tw2de (2026-10-22): Video::LastOutputSize.
std::atomic<uint64_t> g_last_output_size{0};

// Records the back-buffer pass and presents. Caller holds s.mutex.
void PresentLocked(VideoState &s, const PresentImage *image) {
  // Logs, once, why the GPU stopped if an earlier submission faulted.
  ReportDeviceLost(s.device.get());
  PresentImage diag_image;
#if defined(__SWITCH__)
  if (image && DiagMovieRgbaImageLocked(s, diag_image))
    image = &diag_image;
  else if (image) {
    static bool logged_game_frame = false;
    if (!logged_game_frame) {
      logged_game_frame = true;
      RexSwitchBootLogf("present game frame desc=%u %ux%u", image->descriptor, image->width, image->height);
    }
    DiagMenuTargetReadbackLocked(s);
    if (GameFrameSampleImageLocked(s, *image, diag_image)) {
      image = &diag_image;
      // desc=33 is the game-frame copy. After the title movie, arm the same
      // menu logs even if WorldChoices.ini has not opened yet.
      if (g_title_movie_ended)
        ArmMenuDiagLocked("desc=33 after title movie", 0);
      // The first armed presents carry the missing runtime state.
      if (Tw2deMenuDiagArmed())
        Tw2deLogMenuPresentStateLocked();
      DiagGameFrameCopyPixelsLocked(s, *image);
    }
    DiagMenuSolidWriteLocked(s);
  }
#endif
  if (image && DiagTextureImageLocked(diag_image))
    image = &diag_image;
  ApplyVsync(s);
#if defined(PLUME_DEKO3D)
  // tw2de (2026-11-07, tw2de_test_output_1080p): the window at the output's size (1920x1080 docked).
  if (IsDeko3D()) {
    static bool applied_1080p = false;
    if (Output1080p() != applied_1080p) {
      applied_1080p = Output1080p();
      plume::Deko3DSetSwapChainSize(s.swap_chain.get(), applied_1080p ? 1920 : 1280, applied_1080p ? 1080 : 720);
      s.resize_requested.store(true, std::memory_order_release);
    }
  }
#endif
#if defined(__SWITCH2__)
  // Vulkan's swap chain takes the NWindow's size unless SetSwitchSwapChainSize says otherwise: both have to change.
  if (IsVulkan()) {
    static bool applied_1080p = false;
    if (Output1080p() != applied_1080p) {
      applied_1080p = Output1080p();
      const uint32_t w = applied_1080p ? 1920 : 1280, h = applied_1080p ? 1080 : 720;
      if (NWindow *win = nwindowGetDefault())
        nwindowSetDimensions(win, w, h);
      plume::SetSwitchSwapChainSize(w, h);
      s.resize_requested.store(true, std::memory_order_release);
    }
  }
#endif
  if (s.swap_chain->needsResize() || s.resize_requested.exchange(false, std::memory_order_acq_rel))
    RebuildSwapChain(s);
#if defined(__SWITCH2__)
  if (IsVulkan())
    tw2de::frame_interval::ApplyDisplayRate();  // the 40 FPS mode
#endif
  PrepareGameGammaLocked(s);     // tw2de (2026-10-20, tw2de_renut_game_gamma)
#if defined(__SWITCH2__)
  PrepareFpsOverlayLocked(s);
#endif
  ServeCaptureLocked(s, image);  // tw2de: test captures (tw2de_renut_capture.h)
  if (s.swap_framebuffers.empty()) {
    // Minimized or failed resize: keep the frame ring moving without a present.
    static uint32_t empty_logs = 0;
    if (empty_logs++ < 8) {
      RGPU_INFO("[present] swapchain framebuffers empty, present skipped");
#if defined(__SWITCH__)
      RexSwitchBootLog("present: swapchain framebuffers empty, present skipped");
#endif
    }
    if (s.list_open)
      detail::SubmitAndAdvance(s, nullptr, nullptr);
    return;
  }

  namespace ft = tw2de::frame_timing;  // tw2de (2026-11-05): the stages against the refresh (frame_timing.h)
  const uint64_t timed_swap = ft::Presenting();
  ft::Mark(timed_swap, ft::kAcquireBegin);
  if (ft::On())
    ft::NoteWaitedBeforeAcquire(timed_swap, render_thread::WaitedMsThisFrame());
  plume::RenderCommandSemaphore *acquire = s.acquire_semaphores[s.frame].get();
#if defined(PLUME_DEKO3D)
  // tw2de (2026-11-05, sixth round): a fence before the acquire and one after it, the display's real changes
  // (frame_timing::NoteAcquire). Only with tw2de_diag_vsync_timing.
  const bool seen_probe = ft::On() && IsDeko3D();
  plume::Deko3DFenceCopy seen_before;
  if (seen_probe)
    seen_before = plume::Deko3DSignalNow(s.device.get());
#endif
  uint32_t image_index = 0;
  auto acquire_image = [&] {
    render_thread::WaitScope wait;
    return s.swap_chain->acquireTexture(acquire, &image_index);
  };
  if (!acquire_image()) {
    RebuildSwapChain(s);
    acquire = s.acquire_semaphores[s.frame].get();
    if (s.swap_framebuffers.empty() || !acquire_image()) {
      static uint32_t acquire_fail_logs = 0;
      if (acquire_fail_logs++ < 8) {
        RGPU_INFO("[present] acquire failed, present skipped");
#if defined(__SWITCH__)
        RexSwitchBootLog("present: acquire failed, present skipped");
#endif
      }
      if (s.list_open)
        detail::SubmitAndAdvance(s, nullptr, nullptr);
      return;
    }
  }

  ft::Mark(timed_swap, ft::kAcquired);
#if defined(PLUME_DEKO3D)
  if (seen_probe)
    ft::NoteAcquire(timed_swap, image_index, seen_before, plume::Deko3DSignalNow(s.device.get()));
#endif
  if (!Video::EnsureCommandListLocked())
    return;
  static const uint32_t kProfileLabel = gpu_profile::Label("present");
  gpu_profile::Mark(s, kProfileLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTexture *back = s.swap_chain->getTexture(image_index);
  plume::RenderFramebuffer *back_fb = s.swap_framebuffers[image_index].get();
  const uint32_t out_w = s.swap_chain->getWidth();
  const uint32_t out_h = s.swap_chain->getHeight();
  g_last_output_size.store(uint64_t(out_w) << 32 | out_h, std::memory_order_relaxed);  // tw2de (2026-10-22)
#if defined(__SWITCH__)
  {
    static const int32_t dump_at = REXCVAR_GET(tw2de_diag_dump_threads_at);
    static auto first = std::chrono::steady_clock::now();
    static int dumps = 0;
    if (dump_at > 0 && dumps < 4 &&
        std::chrono::steady_clock::now() - first >= std::chrono::seconds(dump_at + 10 * dumps)) {
      ++dumps;
      RexStallDumpNote("tw2de_diag_dump_threads_at");
    }
  }
  {
    // tw2de (2026-11-07): the Status Monitor overlay's "Viewport": the presented size (was 1280x720 always).
    static uint64_t reported = 0;
    const uint64_t size = uint64_t(out_w) << 32 | out_h;
    if (size != reported) {
      reported = size;
      RexSwitchPerfResolution(out_w, out_h);
    }
  }
#endif

  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(back_fb);
  const bool scan_out = image && image->texture && image->descriptor != kInvalidDescriptor;
#if defined(__SWITCH__)
  {
    static uint32_t present_logs = 0;
    ++present_logs;
    static uint32_t last_desc = UINT32_MAX;
    const uint32_t desc = image ? image->descriptor : 0;
    if (present_logs <= 8 || present_logs % 120 == 0 || desc != last_desc)
      RexSwitchBootLogf("present scan_out=%d desc=%u %ux%u source=%ux%u n=%u", scan_out ? 1 : 0,
                        desc, image ? image->width : 0, image ? image->height : 0,
                        image && image->source_width ? image->source_width : (image ? image->width : 0),
                        image && image->source_height ? image->source_height : (image ? image->height : 0),
                        present_logs);
    last_desc = desc;
  }
#endif
  // Letterbox bars (and the whole output when there is no guest image). tw2de (2026-10-19, GPU): not when the
  // frame covers the whole output, where the scan-out writes every pixel the clear would.
  bool covers = false;
  if (scan_out) {
    const FrameFit fit = FitFrame(out_w, out_h, image->source_width ? image->source_width : image->width,
                                  image->source_height ? image->source_height : image->height);
    covers = fit.viewport.x <= 0.0f && fit.viewport.y <= 0.0f && fit.viewport.x + fit.viewport.width >= float(out_w) &&
             fit.viewport.y + fit.viewport.height >= float(out_h);
  }
  if (!covers)
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));

  if (scan_out)
    RecordScanOut(s, *image, out_w, out_h);
  // tw2de (2026-10-23): the picture's top left on the output, for the achievement popup.
  int32_t picture_x = 0, picture_y = 0;
  if (scan_out) {
    const FrameFit fit = FitFrame(out_w, out_h, image->source_width ? image->source_width : image->width,
                                  image->source_height ? image->source_height : image->height);
    picture_x = int32_t(std::lround(fit.viewport.x));
    picture_y = int32_t(std::lround(fit.viewport.y));
  }

  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(out_w), int32_t(out_h)));
  // tw2de (2026-10-22): "Compiling shaders...", over everything (the GPU's own draw: compile_notice.h).
  const bool notice = compile_notice::DrawLocked(s, cmd, out_w, out_h);
  // tw2de (2026-10-23): "Achievement unlocked", at the picture's top left (below the notice when it is up).
  achievement_popup::DrawLocked(s, cmd, out_w, out_h, picture_x, picture_y, compile_notice::BottomLocked());
#if defined(__SWITCH2__)
  DrawFpsOverlayLocked(s, out_w, out_h);
#endif

  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::PRESENT));

  plume::RenderCommandSemaphore *present_semaphore = s.present_semaphores[image_index].get();
  detail::SubmitAndAdvance(s, acquire, present_semaphore);
  ft::Mark(timed_swap, ft::kSubmitted);
  plume::RenderCommandSemaphore *waits[] = {present_semaphore};
  bool presented;
  {
    // With vsync the present can hold until the display takes a frame.
    render_thread::WaitScope wait;
    presented = s.swap_chain->present(image_index, waits, 1);
  }
  ft::Mark(timed_swap, ft::kPresented);
#if defined(__SWITCH2__)
  if (presented && scan_out)
    RexSwitchBootLogFinishStartup();
#endif
  compile_notice::NotePresentedLocked(s, presented ? image_index : UINT32_MAX, notice);
  if (!presented)
    s.resize_requested.store(true, std::memory_order_release);
}

} // namespace

namespace {


int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

// tw2de (2026-10-19, latency batch 3): the fences of the last guest presents' frames, as copies (the slot's fence is
// re-armed two frames later), for the display thread (renut_engine/display_sync.cpp) to test without waiting. Its own
// mutex: the render thread holds State().mutex for whole frames.
namespace {
constexpr uint32_t kPresentFences = 8;
struct PresentFence {
  uint64_t index = 0;
#if defined(PLUME_DEKO3D)
  plume::Deko3DFenceCopy fence;
#endif
};
std::mutex g_present_fence_mutex;
PresentFence g_present_fences[kPresentFences];
std::atomic<uint64_t> g_present_count{0};
} // namespace

uint64_t Video::PresentCount() {
  return g_present_count.load(std::memory_order_acquire);
}

int Video::PresentDone(uint64_t index) {
#if defined(PLUME_DEKO3D)
  if (!index || index > g_present_count.load(std::memory_order_acquire))
    return -1;
  plume::Deko3DFenceCopy fence;
  {
    // Copied out: the test (an ioctl) runs without the mutex the render thread takes at every present.
    std::lock_guard lock(g_present_fence_mutex);
    const PresentFence &p = g_present_fences[index % kPresentFences];
    if (p.index != index)
      return 1;  // older than the ring: long finished (two frames in flight)
    fence = p.fence;
  }
  return plume::Deko3DFenceCopyDone(fence) ? 1 : 0;
#else
  (void)index;
  return -1;
#endif
}

void Video::NoteGameGamma(const uint8_t *ramp) {
  if (!ramp || !REXCVAR_GET(tw2de_renut_game_gamma))
    return;
  std::array<uint16_t, 768> r;
  for (uint32_t i = 0; i < 768; ++i)
    r[i] = uint16_t(((uint32_t(ramp[i * 2]) << 8 | ramp[i * 2 + 1]) >> 6) & 0x3FF);
  std::lock_guard lock(g_gamma.mutex);
  if (r != g_gamma.ramp || !g_gamma.version) {
    g_gamma.ramp = r;
    ++g_gamma.version;
  }
}

void Video::Present(const PresentImage *image) {
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(s.mutex);
  tw2de::frame_timing::Mark(tw2de::frame_timing::Presenting(), tw2de::frame_timing::kPresentLocked);
  if (!s.host_ready || s.shutting_down.load(std::memory_order_acquire))
    return;
  PresentLocked(s, image);
  s.last_guest_present_ms.store(NowMs(), std::memory_order_release);
  detail::LatencyTrimLocked(s);  // tw2de (2026-10-20, input latency, tw2de_deko3d_latency_trim)
  {
    // The frame just submitted: the slot before the one SubmitAndAdvance moved to.
    std::lock_guard fence_lock(g_present_fence_mutex);
    const uint64_t index = g_present_count.load(std::memory_order_relaxed) + 1;
    PresentFence &p = g_present_fences[index % kPresentFences];
    p.index = index;
#if defined(PLUME_DEKO3D)
    p.fence = plume::Deko3DCopyFence(s.fences[(s.frame + kFramesInFlight - 1) % kFramesInFlight].get());
#endif
    g_present_count.store(index, std::memory_order_release);
  }
}

// tw2de (2026-11-05, tw2de_diag_vsync_timing): waits until the GPU has finished the frame of the 'index'-th
// present; false when that is not known (too old for the ring, no fence copies, the queue failed).
bool Video::WaitPresentDone(uint64_t index) {
#if defined(PLUME_DEKO3D)
  if (!index || index > g_present_count.load(std::memory_order_acquire))
    return false;
  plume::Deko3DFenceCopy fence;
  {
    std::lock_guard lock(g_present_fence_mutex);
    const PresentFence &p = g_present_fences[index % kPresentFences];
    if (p.index != index)
      return false;
    fence = p.fence;
  }
  return plume::Deko3DFenceCopyWait(fence, State().device.get());
#else
  (void)index;
  return false;
#endif
}

bool Video::LastOutputSize(uint32_t &width, uint32_t &height) {
  const uint64_t v = g_last_output_size.load(std::memory_order_relaxed);
  width = uint32_t(v >> 32);
  height = uint32_t(v);
  return width && height;
}

bool CaptureFrame(rex::ui::RawImage &out, int timeout_ms) {
#if defined(__SWITCH2__)
  if (!RexSwitch2DiagnosticsEnabled())
    return false;
#endif
  FrameCapture &c = g_capture;
  std::unique_lock lock(c.mutex);
  const uint64_t ticket = c.requested.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (!c.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return c.served >= ticket; }) || !c.ok)
    return false;
  out = c.image;
  return true;
}

} // namespace renut::gpu
