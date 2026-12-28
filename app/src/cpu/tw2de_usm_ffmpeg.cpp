// TW2 (2026-11-12): the game's USM movies (CRI Sofdec: an MPEG-1 video stream and ADX audio) decoded by FFmpeg on the
// host instead of Sofdec's MPEG decoder in guest code, which took about 110 % of a core on two threads at 1280x720.
//
// What the game does (the console profile of the intro movie, and the code):
//   sub_828BA288(dec, sj, params)  decode one picture (its header already parsed): params +32/+36/+40 the output
//                                  planes Cb, Cr, Y (128-byte aligned), +44/+46 the chroma and luma pitches; copied to
//                                  dec+4976
//   -> sub_828C2290(dec, sj)       the picture's slices: one by one (dec+5416 = 0), or handed to a thread pool
//   -> sub_828C1FA0(dec, sj, out)  one slice: its header, then the macroblock decoder at dec+5084 (I / P / B)
// The bitstream is a CRI stream joint (sj): vtable +24 GetChunk(sj, line, max, &chunk), +28 UngetChunk(sj, line,
// &chunk), +32 PutChunk(sj, line, &chunk); a chunk is {pointer, length}; line 1 holds the data, line 0 takes what was
// consumed.
//
// Here (tw2de_usm_ffmpeg):
//   sub_828C2290  runs the slices one by one (the pool off for the call), and then hands the picture to FFmpeg;
//   sub_828C1FA0  takes the slice's bytes (from its start code to the next one) off the stream joint as Sofdec would
//                 have consumed them, without decoding them (mode 1), or lets Sofdec decode them too (mode 2, verify);
//   FFmpeg (mpeg2video, which decodes MPEG-1 too; AV_CODEC_FLAG_LOW_DELAY: every picture out at once, in decode
//   order, as the guest decodes it) gets the picture header and the slices, after the sequence header when one
//   precedes the picture; its planes are written over the guest's output planes (store cards marked: Renut's
//   texture copies of them).
// Mode 2 compares FFmpeg's picture with Sofdec's, plane by plane, and logs it ([usm] lines): which plane is which and
// how far apart the two decoders' pictures are (their IDCTs round differently: a few levels at most expected).
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/switch2_copy_trace.h>
#if defined(__SWITCH__)
#include <rex/switch_boot_log.h>
#include "renut_engine/gpu/guest/guest_memory.h"
#endif

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
}

REXCVAR_DEFINE_INT32(tw2de_usm_ffmpeg, 1, "tw2de",  // TW2 (2026-11-12): 1 by default after the intro movie's compare (mode 2: |Sofdec - FFmpeg| 0.01-0.03 a pixel) and run (CPU 216-243 % -> 49-71 %)
                     "TW2: the USM movies' MPEG video decoded by FFmpeg on the host: 0 Sofdec's decoder (guest code), "
                     "1 FFmpeg, 2 both, compared ([usm] log lines; Sofdec's picture is shown)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(tw2de_usm_planes, "UVY", "tw2de",
                      "TW2: which picture plane each of the guest's three output planes (params +32, +36, +40) is "
                      "(from tw2de_usm_ffmpeg 2's [usm] lines: +32 Cb, +36 Cr, +40 Y in the intro movie)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(tw2de_usm_black_incomplete, true, "tw2de",
                    "TW2: a movie picture that lost slices (a skipped movie's stream cut mid-picture) or that FFmpeg "
                    "marks as damaged is shown black instead of half decoded (with tw2de_usm_ffmpeg 1)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_828C2290);
REX_EXTERN(__imp__sub_828C1FA0);
REX_EXTERN(__imp__sub_828BB068);

namespace {

constexpr uint32_t kDecPlanes = 4976 + 32;  // dec+4976: the 64 bytes of params
constexpr uint32_t kDecPitches = 4976 + 44;
constexpr uint32_t kDecChunk = 5288;
constexpr uint32_t kDecPool = 5416;
constexpr uint32_t kDecLastMb = 5204;
constexpr uint32_t kDecMbCount = 5216;
constexpr uint32_t kDecSliceErrors = 5408;

// Guest addresses fold onto one Switch 2 arena. Generated code uses REX_RAW_ADDR,
// which folds. These helpers must fold too: movie planes and bitstream pointers
// can sit in a physical alias.
uint8_t *Host(uint8_t *base, uint32_t va) { return rex::memory::GuestPtr<uint8_t *>(base, va); }
const uint8_t *Host(const uint8_t *base, uint32_t va) {
  return rex::memory::GuestPtr<uint8_t *>(const_cast<uint8_t *>(base), va);
}

uint32_t Ld32(const uint8_t *base, uint32_t va) {
  uint32_t v;
  std::memcpy(&v, Host(base, va), 4);
  return __builtin_bswap32(v);
}
uint16_t Ld16(const uint8_t *base, uint32_t va) {
  uint16_t v;
  std::memcpy(&v, Host(base, va), 2);
  return __builtin_bswap16(v);
}
void St32(uint8_t *base, uint32_t va, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(Host(base, va), &v, 4);
  rex::memory::MarkStoreCardsAt(base, va, 4);
}
void CopyFromGuest(const uint8_t *base, uint32_t va, uint8_t *dst, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i)
    dst[i] = *Host(base, va + i);
}

struct Movie {
  std::mutex mutex;
  AVCodecContext *avctx = nullptr;
  AVPacket *packet = nullptr;
  AVFrame *frame = nullptr;
  bool have_sequence = false;
  std::vector<uint8_t> bytes;  // this picture's: [sequence header,] picture header, slices
  uint32_t slices = 0;
  bool header_found = false;
  bool unterminated = false;
  uint64_t pictures = 0, decoded = 0, failed = 0, compared = 0, blacked = 0;
  uint32_t width = 0, height = 0;  // the last picture's (BlackPlanes)
  // TW2 (2026-11-13, the user's report: a grey or purple frame when the first prologue movie starts or is skipped):
  // the reference pictures FFmpeg has of this stream (0-2), and when the last picture came. A new stream (a sequence
  // header after a pause) drops the old movie's references; a P picture without one, or a B picture without two (an
  // open GOP's leading B pictures at a movie's start), is drawn by FFmpeg against a grey stand-in or a picture of the
  // movie before: those are written black.
  uint32_t refs = 0;
  std::chrono::steady_clock::time_point last_picture{};
  uint64_t missing_refs = 0;
  uint64_t bad_sequences = 0;
};

std::mutex g_movies_mutex;
std::unordered_map<uint32_t, Movie *> g_movies;  // by the guest decoder's address; never freed (a few a game)

Movie &MovieFor(uint32_t dec) {
  std::lock_guard lock(g_movies_mutex);
  Movie *&m = g_movies[dec];
  if (!m)
    m = new Movie();
  return *m;
}

struct Current {
  uint32_t dec = 0;
  Movie *movie = nullptr;
  int mode = 0;
};
thread_local Current t_cur;

// The next start code (00 00 01 xx) in [p + from, p + n): its offset, or n.
uint32_t NextStartCode(const uint8_t *p, uint32_t from, uint32_t n) {
  for (uint32_t i = from; i + 3 < n; ++i)
    if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)
      return i;
  return n;
}

// A guest function through a pointer (the stream joint's vtable).
void CallGuest(PPCContext &ctx, uint8_t *base, uint32_t address) {
  PPCFunc *f = rex::runtime::ResolveIndirectFunction(address);
  f(ctx, base);
}

// Before the picture's first slice: its picture header, and the sequence header (and GOP header) before that when
// there is one, from the memory just before the slice (consumed a moment ago, still there).
void TakeHeaders(Movie &m, uint8_t *base, uint32_t slice_va) {
  constexpr uint32_t kBack = 4096;
  const uint32_t from = slice_va > kBack ? slice_va - kBack : 0;
  const uint32_t n = slice_va - from;
  uint8_t lookbehind[kBack];
  CopyFromGuest(base, from, lookbehind, n);
  const uint8_t *p = lookbehind;
  int64_t picture = -1, sequence = -1;
  for (int64_t i = int64_t(n) - 4; i >= 0; --i) {
    if (p[i] != 0 || p[i + 1] != 0 || p[i + 2] != 1)
      continue;
    if (picture < 0) {
      if (p[i + 3] == 0x00)
        picture = i;
      else if (p[i + 3] != 0xB5 && p[i + 3] != 0xB2)  // extensions and user data may follow the picture header
        break;
      continue;
    }
    if (p[i + 3] == 0xB3) {
      sequence = i;
      break;
    }
    if (p[i + 3] != 0xB8 && p[i + 3] != 0xB5 && p[i + 3] != 0xB2)  // GOP header, extensions, user data
      break;
  }
  if (picture < 0)
    return;
  // TW2 (2026-11-13): a sequence header found this way must be a sane one: the bytes before the slice are whatever the
  // stream buffer last held there, and a stale 00 00 01 B3 ("frame_rate_index 15 is invalid" in the log) made FFmpeg
  // drop its reference pictures (the grey frame of the user's report). Width and height not 0, aspect ratio code 1-4,
  // frame rate code 1-8; else only the picture header is taken.
  if (sequence >= 0) {
    const uint8_t *q = p + sequence + 4;
    const bool sane = sequence + 8 <= picture && ((q[0] << 4) | (q[1] >> 4)) != 0 &&
                      (((q[1] & 0xF) << 8) | q[2]) != 0 && (q[3] >> 4) >= 1 && (q[3] >> 4) <= 4 &&
                      (q[3] & 0xF) >= 1 && (q[3] & 0xF) <= 8;
    if (!sane) {
      if (m.bad_sequences++ < 8)
        REXLOG_INFO("[usm] a sequence header before a picture is not a sane one ({:02X} {:02X} {:02X} {:02X}): left out",
                    q[0], q[1], q[2], q[3]);
      sequence = -1;
    }
  }
  m.header_found = true;
  const int64_t start = sequence >= 0 ? sequence : picture;
  if (sequence >= 0)
    m.have_sequence = true;
  m.bytes.insert(m.bytes.end(), p + start, p + n);
}

// TW2 (2026-11-13): FFmpeg's messages. A picture decoded against a stand-in reference (mpegvideo.c ff_mpv_frame_start:
// "first frame is no keyframe" / "allocating dummy last picture": grey 0x80, the grey frame of the user's report)
// is marked for this thread's picture; FFmpeg's warnings and errors go to the log (the first 32).
thread_local bool t_stand_in_ref = false;
void AvLogCallback(void *, int level, const char *fmt, va_list vl) {
  if (!fmt)
    return;
  if (std::strstr(fmt, "no keyframe") || std::strstr(fmt, "dummy"))
    t_stand_in_ref = true;
  if (level > AV_LOG_WARNING)
    return;
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1, std::memory_order_relaxed) >= 32)
    return;
  char line[256];
  std::vsnprintf(line, sizeof(line), fmt, vl);
  size_t n = std::strlen(line);
  while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
    line[--n] = 0;
  REXLOG_INFO("[usm] FFmpeg: {}", line);
}

bool OpenDecoder(Movie &m) {
  if (m.avctx)
    return true;
  static std::once_flag log_once;
  std::call_once(log_once, [] { av_log_set_callback(AvLogCallback); });
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO);
  if (!codec)
    return false;
  m.avctx = avcodec_alloc_context3(codec);
  m.avctx->flags |= AV_CODEC_FLAG_LOW_DELAY;  // each picture out as it is decoded (the guest's order)
  m.avctx->thread_count = 1;
  if (avcodec_open2(m.avctx, codec, nullptr) < 0) {
    avcodec_free_context(&m.avctx);
    return false;
  }
  m.packet = av_packet_alloc();
  m.frame = av_frame_alloc();
  return true;
}

int PlaneIndex(char c) { return c == 'Y' ? 0 : c == 'U' ? 1 : c == 'V' ? 2 : -1; }

#if defined(__SWITCH__)
struct MoviePlaneSnap {
  uint32_t va = 0, pitch = 0, width = 0, height = 0;
};
MoviePlaneSnap g_movie_y, g_movie_u, g_movie_v;
std::unordered_set<uint32_t> g_usm_phys_mirrored;
uint32_t g_movie_chroma_fill = 0;
// Host copy of the latest decoded picture. Scan-out uploads this as RGBA:
// the filled guest movie texture was sampled and the panel stayed black.
std::mutex g_movie_frame_mutex;
std::vector<uint8_t> g_movie_frame_y, g_movie_frame_u, g_movie_frame_v;
uint32_t g_movie_frame_w = 0, g_movie_frame_h = 0;
uint64_t g_movie_frame_gen = 0;

void StoreMovieFrameLocked(const AVFrame *f, bool incomplete) {
  if (!f || f->width <= 0 || f->height <= 0)
    return;
  const int w = f->width, h = f->height;
  const int cw = w / 2, ch = h / 2;
  std::lock_guard lock(g_movie_frame_mutex);
  g_movie_frame_y.resize(size_t(w) * size_t(h));
  g_movie_frame_u.resize(size_t(cw) * size_t(ch));
  g_movie_frame_v.resize(size_t(cw) * size_t(ch));
  for (int y = 0; y < h; ++y) {
    uint8_t *dst = g_movie_frame_y.data() + size_t(y) * size_t(w);
    if (incomplete || !f->data[0])
      std::memset(dst, 0, size_t(w));
    else
      std::memcpy(dst, f->data[0] + y * f->linesize[0], size_t(w));
  }
  for (int y = 0; y < ch; ++y) {
    uint8_t *du = g_movie_frame_u.data() + size_t(y) * size_t(cw);
    uint8_t *dv = g_movie_frame_v.data() + size_t(y) * size_t(cw);
    if (incomplete || !f->data[1] || !f->data[2]) {
      std::memset(du, 128, size_t(cw));
      std::memset(dv, 128, size_t(cw));
    } else {
      std::memcpy(du, f->data[1] + y * f->linesize[1], size_t(cw));
      std::memcpy(dv, f->data[2] + y * f->linesize[2], size_t(cw));
    }
  }
  g_movie_frame_w = uint32_t(w);
  g_movie_frame_h = uint32_t(h);
  ++g_movie_frame_gen;
}
#endif

// TW2 (2026-11-12): the guest's output planes black (luma 0, chroma 128) at the movie's last size: a picture FFmpeg
// could not decode (mode 1 only; Sofdec decoded nothing either) is black, not whatever the buffer held before.
void BlackPlanes(Movie &m, uint8_t *base, uint32_t dec) {
  if (!m.width || !m.height || !REXCVAR_GET(tw2de_usm_black_incomplete))
    return;
  const uint32_t pitch_c = Ld16(base, dec + kDecPitches), pitch_y = Ld16(base, dec + kDecPitches + 2);
  for (int g = 0; g < 3; ++g) {
    const uint32_t plane = Ld32(base, dec + kDecPlanes + uint32_t(g) * 4);
    const bool luma = g == 2;  // +32 Cb, +36 Cr, +40 Y
    const uint32_t pw = luma ? m.width : m.width / 2, ph = luma ? m.height : m.height / 2;
    const uint32_t pitch = luma ? pitch_y : pitch_c;
    if (!plane || pitch < pw)
      continue;
    for (uint32_t y = 0; y < ph; ++y)
      std::memset(Host(base, plane + y * pitch), luma ? 0 : 128, pw);
    rex::memory::MarkStoreCardsAt(base, plane, pitch * ph);
#if defined(__SWITCH2__)
    rex::switch2trace::Record("movie clear", base, plane, 0, pitch * ph);
#endif
  }
}

// FFmpeg's picture into the guest's planes (mode 1), or compared with them (mode 2).
void FinishPicture(Movie &m, uint8_t *base, uint32_t dec, int mode) {
  ++m.pictures;
  if (m.bytes.empty() || !m.slices || !m.header_found || !m.have_sequence || !OpenDecoder(m)) {
    ++m.failed;
    if (m.failed <= 8)
      REXLOG_WARN("[usm] {:08X}: picture {} not decoded by FFmpeg ({} slices, header {}, sequence {})", dec,
                  m.pictures, m.slices, m.header_found, m.have_sequence);
    if (mode == 1)
      BlackPlanes(m, base, dec);
    return;
  }
  {
    const auto now = std::chrono::steady_clock::now();
    const bool sequence_first = m.bytes.size() > 4 && m.bytes[0] == 0 && m.bytes[1] == 0 && m.bytes[2] == 1 &&
                                m.bytes[3] == 0xB3;
    if (sequence_first && m.last_picture.time_since_epoch().count() != 0 &&
        now - m.last_picture > std::chrono::milliseconds(250)) {
      avcodec_flush_buffers(m.avctx);
      m.refs = 0;
    }
    m.last_picture = now;
  }
  av_packet_unref(m.packet);
  if (av_new_packet(m.packet, int(m.bytes.size())) < 0)
    return;
  std::memcpy(m.packet->data, m.bytes.data(), m.bytes.size());
  int got = 0;
  t_stand_in_ref = false;
  if (avcodec_send_packet(m.avctx, m.packet) >= 0) {
    while (avcodec_receive_frame(m.avctx, m.frame) >= 0) {
      got = 1;
      break;  // one picture a packet (low delay)
    }
  }
  if (!got) {
    ++m.failed;
    if (m.failed <= 8)
      REXLOG_WARN("[usm] {:08X}: FFmpeg gave no picture for picture {} ({} bytes, {} slices)", dec, m.pictures,
                  m.bytes.size(), m.slices);
    if (mode == 1)
      BlackPlanes(m, base, dec);
    return;
  }
  ++m.decoded;
  const AVFrame *f = m.frame;
  const uint32_t planes[3] = {Ld32(base, dec + kDecPlanes), Ld32(base, dec + kDecPlanes + 4),
                              Ld32(base, dec + kDecPlanes + 8)};
  // +44 the chroma planes' pitch, +46 the luma plane's (mode 2's first run: 640 / 1280 at 1280x720)
  const uint32_t pitch_c = Ld16(base, dec + kDecPitches), pitch_y = Ld16(base, dec + kDecPitches + 2);
  const int w = f->width, h = f->height;
  m.width = uint32_t(w);
  m.height = uint32_t(h);
  if (mode == 2) {
    if (m.compared++ < 24) {
      // Every guest plane against every FFmpeg plane: the mean absolute difference over the top rows.
      std::string line;
      for (int g = 0; g < 3; ++g) {
        for (int k = 0; k < 3; ++k) {
          const int pw = k ? w / 2 : w, ph = k ? h / 2 : h;
          const uint32_t pitch = k ? pitch_c : pitch_y;
          const int rows = ph < 64 ? ph : 64;
          uint64_t sum = 0;
          for (int y = 0; y < rows; ++y) {
            const uint8_t *a = Host(base, planes[g] + uint32_t(y) * pitch);
            const uint8_t *b = f->data[k] + y * f->linesize[k];
            for (int x = 0; x < pw; ++x)
              sum += uint32_t(a[x] > b[x] ? a[x] - b[x] : b[x] - a[x]);
          }
          line += fmt::format(" g{}-{}c {:.2f}", g, "YUV"[k], double(sum) / double(rows * pw));
        }
      }
      REXLOG_INFO("[usm] {:08X} picture {} type {} {}x{} pitches {}/{} planes {:08X} {:08X} {:08X}; {} bytes {} "
                  "slices{}; mean |Sofdec - FFmpeg| by plane:{}",
                  dec, m.pictures, int(f->pict_type), w, h, pitch_y, pitch_c, planes[0], planes[1], planes[2],
                  m.bytes.size(), m.slices, m.unterminated ? " (a slice ran to its chunk's end)" : "", line);
    }
    return;
  }
  // TW2 (2026-11-12, the user's report: a skipped movie's last frame shows up broken): a picture that lost slices (the
  // stream cut off mid-picture when a movie is skipped: fewer slices than macroblock rows) or that FFmpeg flags as
  // damaged is written black (tw2de_usm_black_incomplete) instead of a half-decoded picture.
  const uint32_t rows = uint32_t(h + 15) / 16;
  const bool damaged = f->decode_error_flags != 0 || (f->flags & AV_FRAME_FLAG_CORRUPT) != 0;
  bool missing_ref = t_stand_in_ref;
  if (f->pict_type == AV_PICTURE_TYPE_B) {
    missing_ref = missing_ref || m.refs < 2;
  } else {
    missing_ref = missing_ref || (f->pict_type != AV_PICTURE_TYPE_I && m.refs < 1);
    m.refs = m.refs < 2 ? m.refs + 1 : 2;
  }
  const bool incomplete = REXCVAR_GET(tw2de_usm_black_incomplete) && (m.slices < rows || damaged || missing_ref);
  if (incomplete && m.blacked++ < 16)
    REXLOG_INFO("[usm] {:08X}: picture {} (type {}) incomplete ({} of {} slices{}{}): shown black", dec, m.pictures,
                av_get_picture_type_char(f->pict_type), m.slices, rows, damaged ? ", FFmpeg: damaged" : "",
                missing_ref ? ", its reference pictures missing" : "");
  static const std::string order = [] {
    std::string s = REXCVAR_GET(tw2de_usm_planes);
    return s.size() == 3 ? s : std::string("UVY");
  }();
#if defined(__SWITCH__)
  g_movie_chroma_fill = 0;
#endif
  for (int g = 0; g < 3; ++g) {
    const int k = PlaneIndex(order[g]);
    if (k < 0 || !planes[g])
      continue;
    const int pw = k ? w / 2 : w, ph = k ? h / 2 : h;
    const uint32_t pitch = k ? pitch_c : pitch_y;
    if (pitch < uint32_t(pw))
      continue;
    for (int y = 0; y < ph; ++y) {
      if (incomplete)  // black: luma 0, chroma 128
        std::memset(Host(base, planes[g] + uint32_t(y) * pitch), k ? 128 : 0, size_t(pw));
      else
        std::memcpy(Host(base, planes[g] + uint32_t(y) * pitch), f->data[k] + y * f->linesize[k], size_t(pw));
    }
    rex::memory::MarkStoreCardsAt(base, planes[g], pitch * uint32_t(ph));
#if defined(__SWITCH2__)
    rex::switch2trace::Record("movie decode", base, planes[g], dec, pitch * uint32_t(ph));
#endif
#if defined(__SWITCH__)
    // Virtual plane bytes and the physical window of CpuToGpuAddress(plane) are
    // different host copies. A movie copy that reads the physical view otherwise
    // sees zeros, and the linear movie textures stay empty.
    const uint32_t gpu = (planes[g] & 0x1FFFFFFFu) + ((((planes[g] >> 20) + 0x200u) & 0x1000u));
    uint8_t *phys = renut::gpu::GuestPhysicalPtr<uint8_t>(gpu);
    const uint8_t *virt = Host(base, planes[g]);
    if (phys && virt && phys != virt) {
      bool phys_busy = false;
      for (int y = 0; y < ph && !phys_busy; ++y) {
        const uint8_t *prow = phys + size_t(y) * pitch;
        for (int x = 0; x < pw; ++x) {
          if (prow[x] != 0 && !(k ? prow[x] == 128 : false)) {
            // A later picture overwrites the mirror this path wrote. A nonzero
            // page that this path has not written belongs to something else.
            phys_busy = g_usm_phys_mirrored.count(gpu) == 0;
            break;
          }
        }
      }
      if (!phys_busy) {
        for (int y = 0; y < ph; ++y)
          std::memcpy(phys + size_t(y) * pitch, virt + size_t(y) * pitch, size_t(pw));
        rex::memory::MarkStoreCardsHost(phys, size_t(pitch) * uint32_t(ph));
#if defined(__SWITCH2__)
        rex::switch2trace::Record("movie mirror", base, 0xA0000000u + gpu, planes[g], pitch * uint32_t(ph));
#endif
        g_usm_phys_mirrored.insert(gpu);
      } else if (m.pictures <= 4) {
        RexSwitchBootLogf("usm plane mirror skipped gpu=%08X busy=1", gpu);
      }
    }
    if (k == 0)
      g_movie_y = {planes[g], pitch, uint32_t(pw), uint32_t(ph)};
    else if (k == 1)
      g_movie_u = {planes[g], pitch, uint32_t(pw), uint32_t(ph)};
    else if (k == 2)
      g_movie_v = {planes[g], pitch, uint32_t(pw), uint32_t(ph)};
#endif
  }
#if defined(__SWITCH__)
  StoreMovieFrameLocked(f, incomplete);
#endif
  if (m.pictures <= 4
#if defined(__SWITCH2__)
      && RexSwitch2DiagnosticsEnabled()
#endif
  ) {
    const uint32_t y_plane = planes[2];
    uint32_t y_min = 255, y_max = 0;
    if (y_plane && pitch_y >= uint32_t(w) && h > 0) {
      const uint8_t *row = Host(base, y_plane);
      for (int x = 0; x < w; ++x) {
        if (row[x] < y_min)
          y_min = row[x];
        if (row[x] > y_max)
          y_max = row[x];
      }
    }
    REXLOG_INFO("[usm] {:08X}: picture {} wrote planes {:08X} {:08X} {:08X} y_min={} y_max={} incomplete={}",
                dec, m.pictures, planes[0], planes[1], planes[2], y_min, y_max, incomplete ? 1 : 0);
#if defined(__SWITCH__)
    RexSwitchBootLogf("usm picture %llu planes %08X %08X %08X y_min=%u y_max=%u incomplete=%d",
                      (unsigned long long)m.pictures, planes[0], planes[1], planes[2], y_min, y_max,
                      incomplete ? 1 : 0);
    if (y_plane) {
      const uint32_t gpu = (y_plane & 0x1FFFFFFFu) + ((((y_plane >> 20) + 0x200u) & 0x1000u));
      const uint8_t *virt = Host(base, y_plane);
      const uint8_t *phys = renut::gpu::GuestPhysicalPtr<const uint8_t>(gpu);
      RexSwitchBootLogf("usm plane y cpu=%08X gpu=%08X virt0=%02X phys0=%02X same=%d mirrored=%d", y_plane, gpu,
                        virt ? virt[0] : 0, phys ? phys[0] : 0, (virt && phys && virt == phys) ? 1 : 0,
                        g_usm_phys_mirrored.count(gpu) ? 1 : 0);
      REXLOG_INFO("[usm] plane y cpu={:08X} gpu={:08X} virt0={:02X} phys0={:02X} same={}", y_plane, gpu,
                  virt ? virt[0] : 0, phys ? phys[0] : 0, (virt && phys && virt == phys) ? 1 : 0);
    }
#endif
  }
}

}  // namespace

#if defined(__SWITCH__)
// A linear movie texture whose guest bytes are still zero gets the latest decoded
// plane. Y is the 2048x1024 texture; the two 1024x512 textures take U then V.
bool Tw2deFillEmptyMovieTexture(uint8_t *dst, uint32_t dst_pitch, uint32_t width, uint32_t height) {
  if (!dst || !dst_pitch)
    return false;
  const MoviePlaneSnap *plane = nullptr;
  if (width == 2048 && height == 1024)
    plane = &g_movie_y;
  else if (width == 1024 && height == 512)
    plane = (g_movie_chroma_fill++ & 1u) ? &g_movie_v : &g_movie_u;
  if (!plane || !plane->va || plane->pitch < plane->width)
    return false;
  auto *memory = REX_KERNEL_MEMORY();
  uint8_t *base = memory ? memory->virtual_membase() : nullptr;
  if (!base)
    return false;
  const uint32_t rows = std::min(height, plane->height);
  const uint32_t cols = std::min({width, plane->width, dst_pitch});
  for (uint32_t y = 0; y < rows; ++y)
    std::memcpy(dst + size_t(y) * dst_pitch, Host(base, plane->va + y * plane->pitch), cols);
  return true;
}

static uint8_t ClampByte(int v) {
  if (v < 0)
    return 0;
  if (v > 255)
    return 255;
  return uint8_t(v);
}

// Latest decoded movie picture as tightly packed RGBA, BT.601 limited range.
// Returns the picture generation, or 0 when no picture has been stored.
uint64_t Tw2deCopyMovieRgba(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height) {
  std::lock_guard lock(g_movie_frame_mutex);
  if (!g_movie_frame_gen || !g_movie_frame_w || !g_movie_frame_h)
    return 0;
  width = g_movie_frame_w;
  height = g_movie_frame_h;
  rgba.resize(size_t(width) * size_t(height) * 4);
  const uint32_t cw = width / 2;
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t *yp = g_movie_frame_y.data() + size_t(y) * width;
    const uint8_t *up = g_movie_frame_u.data() + size_t(y / 2) * cw;
    const uint8_t *vp = g_movie_frame_v.data() + size_t(y / 2) * cw;
    uint8_t *out = rgba.data() + size_t(y) * width * 4;
    for (uint32_t x = 0; x < width; ++x) {
      const int c = int(yp[x]) - 16;
      const int d = int(up[x / 2]) - 128;
      const int e = int(vp[x / 2]) - 128;
      out[x * 4 + 0] = ClampByte((298 * c + 409 * e + 128) >> 8);
      out[x * 4 + 1] = ClampByte((298 * c - 100 * d - 208 * e + 128) >> 8);
      out[x * 4 + 2] = ClampByte((298 * c + 516 * d + 128) >> 8);
      out[x * 4 + 3] = 255;
    }
  }
  return g_movie_frame_gen;
}
#endif

// The picture's slices.
extern "C" REX_FUNC(sub_828C2290) {
  const int mode = REXCVAR_GET(tw2de_usm_ffmpeg);
  if (mode == 0) {
    __imp__sub_828C2290(ctx, base);
    return;
  }
  const uint32_t dec = ctx.r3.u32;
  Movie &m = MovieFor(dec);
  std::lock_guard lock(m.mutex);
  m.bytes.clear();
  m.slices = 0;
  m.header_found = false;
  m.unterminated = false;
  t_cur = {dec, &m, mode};
  const uint32_t pool = Ld32(base, dec + kDecPool);
  St32(base, dec + kDecPool, 0);  // one by one, on this thread, through sub_828C1FA0 below
  __imp__sub_828C2290(ctx, base);
  St32(base, dec + kDecPool, pool);
  t_cur = {};
  const uint64_t result = ctx.r3.u64;
  FinishPicture(m, base, dec, mode);
  ctx.r3.u64 = result;
}

// One slice.
extern "C" REX_FUNC(sub_828C1FA0) {
  const Current cur = t_cur;
  const uint32_t dec = ctx.r3.u32, sj = ctx.r4.u32, out = ctx.r5.u32;
  if (!cur.movie || cur.dec != dec) {
    __imp__sub_828C1FA0(ctx, base);
    return;
  }
  Movie &m = *cur.movie;
  const uint32_t vtable = Ld32(base, sj);
  // The slice's bytes: GetChunk(sj, 1, max, &dec->chunk).
  ctx.r3.u64 = sj;
  ctx.r4.u64 = 1;
  ctx.r5.u64 = 0x7FFFFFFF;
  ctx.r6.u64 = dec + kDecChunk;
  CallGuest(ctx, base, Ld32(base, vtable + 24));
  const uint32_t ptr = Ld32(base, dec + kDecChunk), len = Ld32(base, dec + kDecChunk + 4);
  uint32_t end = len, next = 0;
  bool last = true;
  if (ptr && len >= 4) {
    end = NextStartCode(Host(base, ptr), 4, len);
    if (end + 3 < len) {
      next = *Host(base, ptr + end + 3);
      last = !(next >= 0x01 && next <= 0xAF);
    } else {
      m.unterminated = true;
    }
    if (!m.slices)
      TakeHeaders(m, base, ptr);
    const size_t old = m.bytes.size();
    m.bytes.resize(old + end);
    CopyFromGuest(base, ptr, m.bytes.data() + old, end);
    ++m.slices;
  }
  if (cur.mode == 2) {
    // Sofdec decodes it too: the chunk back as it was, then the original.
    const uint32_t r1 = ctx.r1.u32;
    ctx.r3.u64 = sj;
    ctx.r4.u64 = 1;
    ctx.r5.u64 = dec + kDecChunk;
    CallGuest(ctx, base, Ld32(base, vtable + 28));
    ctx.r1.u64 = r1;
    ctx.r3.u64 = dec;
    ctx.r4.u64 = sj;
    ctx.r5.u64 = out;
    __imp__sub_828C1FA0(ctx, base);
    return;
  }
  // Consumed: {ptr, end} into line 0, the rest {ptr + end, len - end} back into line 1 (sub_828C3A98's split).
  const uint32_t r1 = ctx.r1.u32;
  ctx.r1.u64 = r1 - 128;  // a guest stack frame for the rest's chunk
  const uint32_t rest = ctx.r1.u32 + 80;
  St32(base, dec + kDecChunk, ptr);
  St32(base, dec + kDecChunk + 4, end);
  St32(base, rest, end < len ? ptr + end : 0);
  St32(base, rest + 4, len - end);
  ctx.r3.u64 = sj;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = dec + kDecChunk;
  CallGuest(ctx, base, Ld32(base, vtable + 32));
  ctx.r3.u64 = sj;
  ctx.r4.u64 = 1;
  ctx.r5.u64 = rest;
  CallGuest(ctx, base, Ld32(base, vtable + 28));
  ctx.r3.u64 = sj;
  __imp__sub_828BB068(ctx, base);  // as the macroblock decoder ends: the next start code looked at
  ctx.r1.u64 = r1;
  // The slice's results as Sofdec leaves them: no errors, the picture done after its last slice.
  St32(base, dec + kDecSliceErrors, 0);
  const uint32_t mbs = Ld32(base, dec + kDecMbCount);
  St32(base, dec + kDecLastMb, last ? mbs : mbs - 1);
  St32(base, out + 0, 0);
  St32(base, out + 4, 0);
  St32(base, out + 8, 0);
  St32(base, out + 12, 0xFFFFFFFFu);
  St32(base, out + 16, 0xFFFFFFFFu);
  St32(base, out + 20, last ? 1u : 0u);
  ctx.r3.u64 = 0;
}
