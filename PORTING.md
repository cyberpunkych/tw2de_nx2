# Porting The Witcher 2 (Xbox 360 recompilation) to Nintendo Switch 2

Русская версия: [PORTING.ru.md](PORTING.ru.md)

Standalone note for the repository `cyberpunkych/tw2de_nx2`. It repeats the shared process, so you need no other file. Written on 2026-12-30 from the project notes, then checked against the source at `e98bab1f` and the console logs. The occlusion and scene resolution fixes of `switch2-v0.1.2` were added later the same day. The 40 FPS mode of `switch2-v0.1.3` was added that evening. The optimizations taken from upstream 0.4.0 for `switch2-v0.1.5` were added on 2026-12-31.

This is a handoff for an agent that will port a similar game: a static recompilation of an Xbox 360 title, or another large engine with a guest address space and translated shaders. It records what was done, what broke and why, and what is still unknown.

Evidence labels used in this file:

- **Measured / hardware**: a number or result recorded from a console run.
- **Host**: seen only on a PC build or by static inspection. Not proof for the console.
- **Source**: read from the published source tree on 2026-12-30.
- **Release text**: stated in a GitHub release or README.
- **Not measured / not verified**: nobody recorded a result. Treat it as an open question, not as a pass.

## 1. Status in one page

| Item | Value |
| --- | --- |
| Repository | [cyberpunkych/tw2de_nx2](https://github.com/cyberpunkych/tw2de_nx2) |
| Upstream | [recomp-nx/tw2de_nx](https://github.com/recomp-nx/tw2de_nx), original Switch, deko3d, GPL-3.0 |
| Release this note was first written for (2026-12-30, 02:30 Moscow time) | `switch2-v0.1.1`, commit `e98bab1fb2e12429d4db25b02b63734393955246` |
| Its NRO | `tw2de-switch2.nro`, 134086773 bytes, SHA-256 `27d325ac4e1c9b7018aeb95879874addc03273f1125f12e4b103417bba30c9ec` |
| Later release | `switch2-v0.1.2`: occlusion queries counted on Vulkan and the scene resolution of the current mode (section 8). Tested on build `ce716196`. The size and SHA-256 of the released NRO are in its release notes. |
| Later release | `switch2-v0.1.3`: an optional 40 FPS mode for 120 Hz displays (section 9). The default is still 30 FPS. |
| Later release | `switch2-v0.1.4`: 1920x1080 output when docked to a 1080p TV. |
| Later release | `switch2-v0.1.5`: selected optimizations from upstream 0.4.0 (section 9). NRO 130895989 bytes, SHA-256 `690bc05e4ddef8660918f8db47bbfd187f71961eb76c98084bb8bed5380e8d19`. |
| Game version | Xbox 360, Title ID `4E4D0855`, Media ID `6FEB834A`, title update 1. PC files do not work: the byte order differs. |
| Defaults | Handheld, 1920x1080 scene and output, FXAA, bilinear, 30 FPS cap, dynamic resolution off |
| Measured speed | 29.82-30.00 FPS on 16 camp walks in a 20-minute run, P99 about 36 ms, 17 walk frames over 50 ms, longest 229.90 ms. Build `0540d182`, before the crash fix. |
| Tested content | Tutorial, prologue, beginning of act one (README) |
| Not tested | The rest of the game, FSR 1 against bilinear. Docked play was confirmed by the owner on the build released as `switch2-v0.1.4`. |

## 2. The process in order

1. Audit the upstream port. List every Switch 1 assumption: deko3d, shader format, memory mapping calls, paths, core masks.
2. Build unchanged code with the Switch 2 toolchain and collect errors. Do not redesign yet.
3. Fix compile and link errors with the smallest guards.
4. Build the host code generator. Generate C++ from the user's own `default.xex` and `default.xexp`.
5. Switch the renderer to Vulkan and convert all host shaders to SPIR-V. Validate with `spirv-val`.
6. Package an NRO and add flushed boot breadcrumbs.
7. Fix boot: threads, memory mapping, heap, renderer selection, swapchain format.
8. Get video on screen: movie, then title, then menu, then a level.
9. Fix rendering: vertex inputs, descriptors, cache coherency, guest addresses in native hooks.
10. Only then measure performance: logging cost, address translation, core assignment, frame limiter, presets.
11. Run a 20-minute soak. Check saves before and after.
12. Clean, document, get approval, publish.

The order matters. Steps 8 and 9 took the most diagnostic builds. Measure speed only when the picture is right, or you measure the wrong work.

## 3. Switch 2 environment: toolchain, launch, GPU facts

### Toolchain

| Item | Value |
| --- | --- |
| Docker image | `ounce-devkit:latest`. The user supplies it. It is not on GitHub and must not be published. |
| Build the image | `docker build --network=host -t ounce-devkit <path to vendor/ounce-devkit>` |
| Contents | devkitA64 (GCC 16.2.0), libounce (the Switch 2 libnx-style library), OunceVK (Vulkan driver based on Mesa NVK), libkaihen. It also holds Switch 1 libnx and libdeko3d. |
| Environment | `source /opt/devkitpro/switch2vars.sh` |
| CMake toolchain | `/opt/devkitpro/libounce/cmake/Switch2.cmake` |
| Compiler flags | `-mcpu=cortex-a78c+crypto -mtp=soft -D__SWITCH__ -D__SWITCH2__` |
| Vulkan library | `libvulkan.a` is a linker script: `INPUT(-louncevk -lstdc++ -lm)` |
| Surface creation | `vkCreateViSurfaceNN` on the default `NWindow` |

Traps that apply to any project:

- `__SWITCH__` is defined on Switch 2 as well. Code guarded only by `__SWITCH__` compiles for both consoles. Where they differ, test `__SWITCH2__`.
- The image contains deko3d for Switch 1. Linking it for Switch 2 can succeed at symbol level and still give no renderer. Use Vulkan through OunceVK.
- OunceVK is linked statically. `dlopen("libvulkan.so.1")` cannot work: a statically linked program that calls `dlopen` does not link with libounce. Get entry points from the linked `vkGetInstanceProcAddr`.
- Switch 2 portlibs in this image have no zlib. Vendor it or build it.
- Run the container with `--user "$(id -u):$(id -g)"` and mount the source at the same path, or generated files end up owned by root.
- Never run an AArch64 helper on the build host. If CMake builds a code generator or a packer, build a separate host copy.
- Do not run `pacman -Syu` or `docker prune` against the shared image. One bad update breaks every port that uses it.

### Launching homebrew

1. Start kaiHEN on the console. It must be started again after every reboot.
2. Hold **R** while starting a **native Switch 2 title**. hbmenu opens with full application memory.
3. Start the NRO from hbmenu.
4. Do not use Album or applet mode. The memory limit is too small for a game.
5. If the NRO exits on **+**, ignore a **+** that was already held at launch.

### GPU facts recorded on a real Switch 2 (2026-12-22)

| Item | Value |
| --- | --- |
| Device name | `Switch 2 GPU (NVK model 0x808)` |
| Vulkan API / driver | 1.4.0 / 26.2.2 |
| Device extensions | 137 |
| Swapchain in the probe | 1280x720, format 37 `R8G8B8A8_UNORM`, 3 images |
| `VK_FORMAT_B8G8R8A8_UNORM` (44) as swapchain format | Not supported. Request format 37. |
| Working depth format | D32 |
| BC1, BC2, BC3 | Upload, sampling and rendering passed |
| BC4 | Partly reported |
| BC5, BC6H, BC7 | Not reported. Test them before relying on them. |
| Descriptor indexing | Runtime arrays, partially bound, update-after-bind, variable count and non-uniform indexing all passed with GPU readback |
| Clip space | Vulkan Y points down. A deko3d or OpenGL renderer needs a negative-height viewport or an equivalent flip. |

## 4. Bring-up ladder: prove each layer before the game

Do not start with the game. Each step below removes one class of unknowns. The samples are small private projects that were built beside the ports; they are not in this repository, but each takes little code to recreate.

| Step | What it proves | Recorded result |
| --- | --- | --- |
| 1. Console hello (libounce text) | Toolchain, NRO packing | Built, 340024 bytes. Runtime was never tested. |
| 2. SDL2 hello | SDL2 video and pad, exit to hbmenu | Booted on hardware |
| 3. Vulkan hello (textured cube, depth, uniform buffer, swapchain) | OunceVK, VI surface, shaders, present | Confirmed on hardware 2026-12-22, 9633848 bytes |
| 4. Capability probe | Formats, features, limits | Ran on hardware. Its bindless test failed. |
| 5. Bindless diagnostic (one descriptor feature per row, GPU readback) | Which descriptor feature really fails | Every row passed on hardware |
| 6. Game: compile, link, NRO structure check | Host-side completeness | See the game sections |
| 7. Game: window and one clear colour on screen | Present path inside the engine | See the game sections |
| 8. Game: menu, then level, then sound, then save | Real function | See the game sections |

**The lesson of steps 4 and 5.** The probe reported that bindless sampling failed. The driver was fine. The probe had two bugs: its descriptor pool lacked `VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT`, and its expected colour was wrong. Audit your own test before you blame the driver or write a fallback. No fallback renderer was needed.

### NRO structure check, every build

- `HOMEBREW` at offset 0x08 and `NRO0` at offset 0x10.
- `ASET` block present, so title and icon show in hbmenu.
- The ELF is AArch64.
- Record size in bytes and SHA-256. Everything after this refers to a build by its hash.

## 5. Building this port

### Inputs and tools

- `ounce-devkit` environment, CMake, Ninja, Python 3, glslangValidator, SPIRV-Tools.
- A host build of `rexglue` (the recompiler) made with **Clang 20**.
- The user's own `default.xex` and `default.xexp` in `app/assets/`. The generated code is derived from the game. Keep it local and never commit it.

### Commands

```bash
source "$DEVKITPRO/switch2vars.sh"

(cd app && ../sdk/out/host/rexglue codegen tw2de_manifest.toml)
python3 tools/post_codegen_switch.py --gen app/generated/default

cmake -S sdk -B build-switch2-sdk -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/tools/switch/cmake/switch2-ounce.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DDEVKITPRO="$DEVKITPRO"
cmake --build build-switch2-sdk -j

cmake -S app -B build-switch2-app -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/tools/switch/cmake/switch2-ounce.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DDEVKITPRO="$DEVKITPRO" \
  -DREXSDK_DIR="$PWD/sdk"
cmake --build build-switch2-app -j
```

Result: `build-switch2-app/tw2de.nro`.

Recorded sizes of the job: SDK 463 build steps; code generation 187 s and 527 files; app 1066 steps in about 5.2 minutes on the build machine.

### Build failures, in the order they appeared

| Failure | Cause | Fix |
| --- | --- | --- |
| App CMake refuses to configure | `REXGLUE_PLATFORM_SWITCH` not set | Set it from the Switch 2 toolchain wrapper |
| Missing `generated/rexglue.cmake` | Code generation had not run | Run codegen first |
| fmt/spdlog: `fileno`, `fdopen`, `fwrite_unlocked`, `tm_gmtoff` | Newlib feature macros | `switch2-ounce-flags.cmake` defines `_GNU_SOURCE`, `SPDLOG_NO_TZ_OFFSET`, `NX` |
| Host `rexglue` fails in `clock_time_conversion` | Debian bookworm with Clang 19 | Ubuntu 24.04 with Clang 20.1.2 worked |
| Duplicate symbols `nwindowGetDefault`, `__nx_win_init`, `__nx_win_exit`, `_malloc_r` | The Switch 1 port replaces parts of libnx. `_malloc_r` was pulled in by reading the allocator's internal `__malloc_av_`. | Guard with `!__SWITCH2__`; use `heapGetFreeSize` and `heapGetTotalSize` |
| Links, but no renderer | deko3d resolves at symbol level only | Use the Vulkan back end |

Codegen writes a stray `cache/` folder beside the game dump. Delete it.

Two traps give a wrong build without any error:

- All build trees write the SDK libraries to `sdk/out/switch-arm64`, so a tree can link another tree's code. This happened once: a normal build linked O3 LTO libraries. Delete the `*.a` files there before you switch trees, or give each tree its own `-DREX_OUTPUT_DIR`.
- `switch2vars.sh` puts `-fPIC` into the compiler flags. The builds measured in section 9 had it; the released build was configured without it. The speed difference was not measured. Compare the flags in `CMakeCache.txt` before you compare two builds.

In the SDK's own tests on the PC, 16 of 17 pass. `fcti_copy_test` fails because it still expects the old result for NaN, which was changed on purpose.

### SD card layout

```text
/switch/
  tw2de.nro
  tw2de.toml                 optional overrides
  tw2de_settings.ini         menu settings
  shaders/                   pipeline_list_release.txt, tw2de_variants_release.txt
  cache/renut_pipelines.bin  driver pipeline cache
  log/                       rex_boot.log, rex_stderr.log, rex_crash.log,
                             shader_prepass.log, sessions/
  tw2de_nx/assets/           disc 1, then disc 2 without overwriting, then TU1 default.xexp
  tw2de_nx/User/             saves and achievements; keep on update
```

Hold **A** at launch to open the startup menu. An old `tw2de_settings.ini` keeps old values after an update; choose **Reset settings** to get new defaults. For Russian, add `ru0.w2strings` from an Xbox 360 release to `assets/Data/`.

## 6. Renderer: from deko3d to Vulkan

- The renderer uses plume. Its Vulkan back end was taken from the `Lightmaxifrvr/plume` fork (commit starts `3b5869a0`) and enabled with `PLUME_SWITCH_OUNCEVK`.
- Link `-lvulkan` directly. Do not use volk here: its `dlopen` path is wrong, and assigning to `vkCreateGraphicsPipelines` does not compile when that name is a real function.
- Two separate settings choose the output. `ResolveBackend` in `backend.cpp` always picks Vulkan on Switch 2. `tw2de_renderer` picks the presenter: its old default, `native`, gave a live process and a black screen, so Switch 2 now selects Renut.
- `app/cmake/tw2de_vulkan_glsl.py` converts the uam-flavoured GLSL to Vulkan GLSL. All 39 host shaders pass `spirv-val`.
- Game shaders are translated at run time from the shader cache, so a wrong translation is not found at build time.

## 7. What broke at boot

Follow this list top to bottom on a similar port.

| Symptom | How it was found | Cause | Fix |
| --- | --- | --- | --- |
| Instant exit, empty logs | Added a boot log flushed per line, before the logging library starts | Death in a static constructor that starts a Switch 1 profiler thread | Skip that startup on Switch 2 |
| Exit at the first guest memory commit | Breadcrumbs around each step of the commit | `svcMapProcessCodeMemory` (0x77) is privileged under the game policy. The kernel kills the process. | Stop aliasing memory. See the next section. |
| `Memory::Initialize` failed | Boot log printed `alloc result=0x0` | `memalign` of the 3 GB arena on a small heap | `svcSetHeapSize` for the arena plus 1 GB before the first allocation |
| Alive but black | Renderer selection logged | Default presenter `native` | Force Renut's Vulkan presenter |
| Menu visible, then black | Swapchain creation logged | BGRA (44) unsupported. The menu had used the CPU framebuffer, so it proved nothing. | RGBA (37) |
| Intro frames "damaged" | Compared struct sizes and versions | FFmpeg headers and library did not match: libavutil 59 against 56, `AVFrame` 440 against 536 bytes, `decode_error_flags` at 344 against 440 | Vendored headers first in the include path |
| Movie decodes, screen black | Orange test colour reached the display, so present worked | Movie planes were never copied to the scanned-out image | Upload planes, convert to RGBA. The intro became visible on 2026-12-25. |
| New game: the save folder cannot be created | Session log: `0xc0000022`, then `0xc0000035` | `gamesaves` is inside the read-only game folder. After the redirect, the folder already existed and the game insisted on creating it. | Redirect to `/switch/tw2de_nx/User/gamesaves` and open the folder if it exists. This did not cure the crash in the next row. |
| New game: crash at guest address 0 | Logged the return address of the null call | A physics worker ran before the constructor had stored its owner | `sub_825CA858` waits until the owner and its method table are filled in (`tw2de_physics_start.cpp`) |
| Upside-down picture, torn 3D | Compared the deko3d and Vulkan viewport rules | Viewport Y direction | Negative-height viewport for game draws only. Present and the copies that use `gl_FragCoord` keep a positive one. |
| Wait on an occlusion query never ends | Log | Queries were not counted on the Vulkan path | Up to `switch2-v0.1.1`: return "visible". That left light halos visible through floors (section 8). Since `switch2-v0.1.2` the GPU counts them, and a query with no result after 200 ms is answered "visible". |
| Crash on load: `Invalid argument` when locking a mutex | Crash stack, then the memory layout of the binary | Likely an out-of-range chunk index in the device-state deltas, which would overwrite that mutex. The code fault is real; the log did not show that it happened. | Bounds checks; drop bad headers |

One of these steps was wasted on the wrong logs: they came from an older NRO. Check the build before you read a log.

### Guest memory without memory aliases

The Xbox 360 maps the same physical memory at several addresses. The Switch 1 port reproduced this with kernel page mapping. **No allowed Switch 2 call keeps writable aliases**, so addresses are folded in software:

- One arena of `0xC0001000` bytes holds everything.
- The executable at `0x80000000` is also visible at `0x90000000`.
- Physical memory at `0xA0000000` is also visible at `0x7F…`, `0xC0…`, `0xE0…` (plus 0x1000) and `0x100000000`.
- Every access goes through one function that maps an alias to its place in the arena.

This was a design decision with a performance cost, so the owner approved it first. The rule that follows from it: **every piece of native code that receives a guest address must fold it.** One missed place gives wrong data, not a crash.

## 8. What broke in rendering

### Black menu: about 20 diagnostic builds

The menu geometry was accepted, positions were right, and the target stayed black. Tests that helped: a constant magenta pixel shader (visible, so geometry and target were fine), forced copy blending, and reading the target after each draw. The value read back was 51/255, which equals the shader constant `0.2` added to a zero vertex colour.

**Root cause.** The translator renumbers vertex inputs 0, 1, 2… for uam and stores the original numbers in a `vin=` note. deko3d used that note. The Vulkan path did not, so colour and texture coordinates read an empty stream. **Fix:** keep the original input locations, and change the translator tag and the pipeline list version (to 5) so stale caches are discarded.

**For the next port:** compare the shader's input locations with the pipeline's vertex layout *first*. It takes minutes and would have saved about 20 builds.

### Other rendering faults

| Symptom | Cause | Fix |
| --- | --- | --- |
| Wrong or missing textures | Texture descriptor index masked with `0x03FFFFFF` | Mask `0x0000FFFF` |
| Stale GPU data on the CPU and the reverse | Non-coherent memory not invalidated or flushed; missing `TRANSFER_DST` usage and barriers | Add all three |
| Broken fonts, bones, minimap, terrain | All bad resources sat in the `0xE…` alias window; good ones did not. Native `memcpy`-style hooks computed `base + address` without folding. | A `GuestPtr` type for all hooks. 228 sanitizer checks passed. After this build, most visual bugs were gone. |
| Ghost images in hair, cloth, a tent wall | The extracted textures are byte-identical to `texture.cache` | None. It is in the game's own data. |
| Device loss (`Vulkan device lost`), three times on 29 December | **Likely:** when the shown frame changed size, the code freed its texture and view at once and reused the descriptor slot while the GPU could still read them. Movie frames had the same fault. | Retire the old texture, view and slot until the GPU is done (`present.cpp`). Fixed in `switch2-v0.1.1`. |
| Picture cropped to the top left with 1920x1080 output | `FrontBufferImageLocked` scaled the size of the shown surface but not its source rectangle | Scale both. Fixed in `switch2-v0.1.1`. |
| Light halos drawn through the floor, for example from windows one floor below in the Flotsam tavern | The game draws halos without a depth test and hides them only by occlusion queries. Every query was answered "visible". | Count samples with Vulkan occlusion queries (`query.cpp`, `plume_vulkan.cpp`). Fixed in `switch2-v0.1.2`. |
| A lower handheld resolution did not change the scene | The scene was made at the larger of the handheld and docked resolutions. Only deko3d then draws the smaller one inside it. | On Vulkan, use the resolution of the mode the game starts in (`boot_menu_switch.cpp`). Docking during play keeps that size until the next start. Fixed in `switch2-v0.1.2`. |

The alias-window pattern was found by sorting bad and good resources by guest address. Do this early when only some assets are broken.

**How sure is the device-loss cause?** One of the three crash logs has the driver's code: channel error `0x1f`, a GPU access to an unmapped address. The driver gives no address, so nothing ties it to that texture directly. The evidence is the fault in the code and one clean session after the fix: session 147, build `93a2c18c`, about 21 minutes, 16 changes of frame size, no GPU fault, normal exit. The owner says it included the story scene where the crashes happened; the log does not name scenes. That session ran handheld with a 1920x1080 scene, 1920x1080 output, FXAA and frame interval 1. The handheld setting was 1280x672, but the scene took the docked setting's 1920x1080 because of the resolution fault in the table above. It mostly held 30-50 FPS outside menus and movies.

### Occlusion queries and light halos

For each halo the game draws an invisible box twice: once without a depth test and once with it. The ratio of the two sample counts sets the halo's brightness. The deko3d path reads a running samples-passed counter before and after the box. A Vulkan occlusion query lives only inside one render pass, so each stretch of draws in a pass is its own query, and the results are added up into the same running counter.

Measured on build `ce716196` in the tavern at 1280x672: the halos from the floor below were gone, and the GPU time stayed at about 15 ms. A new game loaded, and about 14 minutes of walking in the tavern ran at 59-60 FPS without a crash. `tw2de_vk_occlusion = 0` in `/switch/tw2de.toml` brings back the old "visible" answer.

Halos of visible windows are dimmer than before, because the game now sets their brightness from the share of the box that is visible. Two windows measured 36% and 41%. Before, every halo was at full brightness.

With the resolution fix, the same spot in the tavern took 15.1 ms of GPU time (60 FPS) at 1280x672 and 25.2 ms (39.6 FPS) at 1920x1080.

## 9. Performance: what helped and what did not

### Results

| Change | Before | After | Note |
| --- | ---: | ---: | --- |
| Stop flushing every log line (28,024 lines) | 17.6 FPS | 42.6 FPS | Indoor idle, not the same route |
| Inline the address fold (13.88% of samples) | 27.14 FPS | 35.72 FPS | Similar walks. NRO shrank from 172.7 to 134.8 MB. |
| Ring thread on core 3, shader compile on core 4 | 34.37 FPS | 39.69 FPS | Same 43 s route |
| Guest threads on six cores, on top of the row above | 39.61 FPS | 51.91 FPS | Same route. Frames over 33 ms: 42 to 5. Over 50 ms: 2 to 0. |
| Same, standing and turning the camera | 44.03 FPS | 55.29 FPS | The camera turns were not identical |
| Scene from 1280x720 to 1920x1080, output still 1280x720 | 52.21 FPS | about 41.5 FPS | A cost, not a gain. GPU-limited: CPU 18.6 ms, GPU 24.3 ms. |

### Threads and cores

The upstream mask allowed cores 0-2 only (`& 0x7`). On Switch 2 Horizon let the game use cores 0-5, with thread priorities 28-59. kaiHEN's documentation puts plugins on core 7; we did not measure that. Current layout: the swap thread on core 0; audio and the first copy helper on core 1; the second copy helper on core 2; the render (ring) thread on core 3; shader compilation on core 4; other guest threads on 2-5, preferring 5. To return to three cores, put this in `/switch/tw2de.toml`:

```toml
tw2de_six_core = false
tw2de_ring_core = 1
tw2de_background_compile_core = 2
```

**When you move an engine to a console with more cores, search for hard-coded masks first.** This was the largest gain measured on an identical route.

### Frame limiter and presets

On this Vulkan path `setSwapInterval` only turns vsync on or off, so it cannot hold 30 FPS. `LimitVulkanGameFrame` in `frame_interval.cpp` does it in software for frame intervals 2-4, except during movies. We measured every combination of FXAA or no anti-aliasing, a 30 or 60 FPS cap, and 1280x720 or 1920x1080 **output**; the scene was always 1920x1080. The choice was FXAA, 30 FPS and 1920x1080 output: 29.96 FPS, P99 about 36 ms, longest frames 95.9 and 99.5 ms. FXAA or none made no difference to speed. With a 60 FPS cap the game reached only 38-42 FPS, unevenly.

`switch2-v0.1.3` adds an optional 40 FPS mode, taken from another port on the same engine. `ApplyDisplayRate` in `frame_interval.cpp` calls `nwindowSetFrameRates(window, 40, 30, true)`. libounce then asks for 120 Hz, and the Vulkan driver holds each frame for 25 ms, three refreshes, or for 33.3 ms if the display stays at 60 Hz. `LimitVulkanGameFrame` holds the game thread to the same period plus 0.4 %, so that a queue of finished frames drains. During movies the window keeps 120 Hz and the limiter holds 60 FPS. `tw2de_settings.ini` stores the mode as `handheld_40fps = on` or `docked_40fps = on` next to an interval of 2, so older builds read it as 30 FPS. Log lines start with `[hz]`. At a 1920x1080 scene the game ran at 38-42 FPS with a 60 FPS cap, so a steady 40 FPS may need a lower scene resolution.

### Long frames that remain

In the 20-minute run (build `0540d182`, 16 save reloads and camp walks in 1217 s) the walks held 29.82-30.00 FPS with P99 35.8-36.5 ms. They had 17 frames over 50 ms: usually 96-119 ms, the longest 229.90 ms. There was no crash.

**The cause of these frames is unknown.** An earlier test at a 1280x720 scene with a 60 FPS cap gives a hint, not an answer. In 9 of its 10 walk frames over 33.3 ms the swap thread was asleep in repeated 200 µs idle waits, while the game's main thread was usually busy for 31-56 ms, at two fixed places on the route. We do not know what the main thread was doing, or whether the longer frames at 30 FPS are the same thing.

What we tried:

- Moving the first copy helper from core 0 to core 1: no gain, but kept.
- Moving the swap thread to core 2: worse, 48.56 and 51.02 FPS, 15 walk frames over 33.3 ms.
- A change to the queue lock, and `-O3`: no gain beyond run-to-run spread.
- A sampler for the main thread was built but never run. An O3 LTO build was never installed.

On 30 December the owner chose to stop performance work. No further work is planned. The ready-made optimizations in the next subsection were ported separately on 31 December.

### Optimizations taken from upstream 0.4.0

`switch2-v0.1.5` ports selected optimizations from [recomp-nx/tw2de_nx 0.4.0](https://github.com/recomp-nx/tw2de_nx/releases/tag/0.4.0) (commit `7d542e33`). Upstream reports about 30 % less CPU time for its whole release on the original Switch. The gain on Switch 2 was not measured. At a 1920x1080 scene this port is mostly GPU-limited, so CPU savings may barely show there.

| Change | Where | How to turn it off |
| --- | --- | --- |
| Native FMOD mixer: three gain loops, resampler, low-pass filter | `app/src/cpu/tw2de_native_mix.*` | `tw2de_native_mix = false` in `tw2de.toml` |
| Native poses, bone matrices and skinning palettes (4 functions) | `app/src/cpu/tw2de_native_pose.*` | `tw2de_native_pose = false` |
| Native visibility walks (2 functions) | `app/src/cpu/tw2de_native_visibility.*` | `tw2de_native_visibility = false` |
| Second layer of a stacked texture read only when its weight is over 1/512 | `tfetchStacked` in `shader_common_vk_glsl.h` | Revert that function |
| Inline `memcpy`/`memset` up to 256 bytes (246 more sites) | `tools/inline_memcalls.py` | `RENUT_MEMCALLS_MAX=64` |
| Unaligned and splat vector loads (234 and 792 sites) | `tools/vec_unaligned_loads.py` | `RENUT_VEC_UNALIGNED=0` |
| Byte loops (764) | `tools/byte_loops.py` | `TW2DE_BYTE_LOOPS=0` |
| Interlocked loops (963) | `tools/interlocked.py` | `TW2DE_INTERLOCKED=0` |
| Prefetch hints (39 sites) | `tools/prefetch_ahead.py`, `app/config/prefetch_ahead.txt` | CMake `-DTW2DE_PREFETCH_AHEAD=OFF` |
| Guarded direct calls in place of indirect ones (509 sites) | `tools/indirect_calls.py`, `app/indirect_promotions.txt` | Remove the list and generate the code again |
| Guest lock mode 0 fixed at compile time | `tools/msr_fences.py`, `tw2de_enhancements.cpp` | CMake `-DTW2DE_GUEST_ATOMIC_LOCK_SWITCH=ON` |
| No run-time test for the legacy atomic barrier | `sdk/include/rex/thread/atomic.h` | CMake `-DTW2DE_ATOMIC_LEGACY_BARRIER_SWITCH=ON` |
| Fixed flush mode at compile time | `sdk/include/rex/ppc/context.h`, `xthread.cpp` | Compile with `-DREX_FLUSH_MODE_SWITCHABLE` |
| Cold trap helper, `loop_locals.py` fix | `tools/post_codegen_switch.py` | `-DREX_TRAP_ATTR=` or revert |

The environment variables apply when `python3 tools/post_codegen_switch.py --gen app/generated/default` runs. With the default build, `tw2de_guest_atomic_lock` and `switch_flush_mode_fixed = false` are ignored with a warning in the log.

**Adapting to folded memory.** Upstream code assumes one flat address space. Every guest access in the new code goes through `rex::memory::GuestHookPtr` or `REX_RAW_ADDR`, and store cards stay at `base[ea >> 12]`. Mixer and pose calls that cross a fold boundary, or whose ranges overlap through a mirror, fall back to the original function. The visibility walks translate each access separately and fall back when their arguments cross a boundary. Byte loops use the C++ helpers, because upstream's assembly helpers assume a flat space. In the shader, the layer count is still a size query: upstream packs it into bits 20-25 of the texture word, which hold the dynamic-resolution code here. The shader cache key includes the header's hash, so the first start rebuilds the cache.

**Checks on the PC.** The native functions matched the generated code bit for bit in 3080 cases over 7 guest address regions under qemu. Game constants were filled in from how the code uses them. `sdk/tests/memcalls_test.cpp` (515372 checks) and `tools/prefetch_ahead_test.py` passed. Samples of the rewritten generated code gave the same results as before. The shader header compiled for Vulkan 1.2 and passed `spirv-val`.

**Left out:**

- The render path without the Renut thread and the deko3d changes. Our Vulkan fixes and six-core layout depend on that thread.
- Upstream's `Output1080pNow`, which allows 1080p only on deko3d.
- The NRO bootstrapper and 2 MB code blocks, which call `svcMapProcessCodeMemory`, and the 2 MB guest memory alignment written for Switch 1 mapping.
- The 8-bit post-processing default, upstream PGO data, `inline_leaves.py` and the indirect-call census.
- `ro_constants`, `ro_constants_cfg` and `dcbt_prefetch`. They need the game executable or a full regeneration, which were not available for this port. The `REX_PREFETCH` macro in `context.h` is unused.

### Options that do nothing on this Vulkan path

This comes from the source; we did not compare the options on the console.

- **Dynamic resolution and FSR 3.1** run only when the back end is deko3d, so on Switch 2 they do nothing.
- **Upscaler (bilinear, Lanczos, FSR 1):** the game's final upscale (`Tw2FinalUpscale`) also returns early without deko3d. The present pass uses the chosen filter only when it enlarges the shown frame by more than 5%. That covers 1280x720 frames, such as menus or loading, at 1920x1080 output. It does not cover the finished 1920x1080 game frame. Movies always use Lanczos.

The startup menu still offers these options. Do not suggest them as a fix for speed or sharpness until they are connected. Session 147 had FSR 1 selected, which does not show that it did anything.

## 10. Diagnosing silent deaths, hangs and black screens

There is no crash report you can rely on. A process that breaks a kernel policy disappears and returns to hbmenu with nothing written. What worked:

1. **Flushed breadcrumbs.** Write `BEGIN x` before and `OK x` after each startup stage, and flush every line. Start them before the logging library exists. The last line gives the stage, not always the exact call.
2. **Narrow by halves.** Add breadcrumbs only inside the last open stage. Several rounds are normal.
3. **A missing line is not proof of the stall point.** In one save hang the last line moved between captures while the cause stayed in the same place. Confirm with a bisect between a good and a bad build.
4. **Match the log to the build.** Print a build id in the log. Without one, check that the log contains a string that only the new build prints. Time was lost more than once by reading logs from an older NRO.
5. **For a black screen, split the chain.** Present a constant colour. Then read back the image being scanned out. Then read back the render target after each draw. Force one thing at a time: constant pixel shader, copy blend, solid geometry. If the constant colour appears, presentation works and the fault is upstream.
6. **A menu drawn with a CPU framebuffer proves nothing about Vulkan.**
7. **Turn diagnostics off by default.** Every flushed line costs an SD write. Per-line flushing caused a major false performance problem in two different ports of this project.

### Platform rules that cost days

- **Privileged system calls kill the process.** We saw this with `svcMapProcessCodeMemory` (0x77): no error code, the call never returns. kaiHEN's documentation lists its neighbours 0x73-0x78 and 0x4B, 0x4C, 0x50, 0x51 as blocked too. `svcMapPhysicalMemory` (0x2C) returns 0xFA01 according to a published Switch 2 probe; we did not run it ourselves.
- **`std::thread::detach` throws.** `pthread_detach` returns 88 (ENOSYS), so libstdc++ throws `std::system_error`; the message can be just `error`. Keep every thread joinable and join it at exit.
- **`rename` does not replace an existing file.** It fails with "File exists". Remove or move the old file first.
- **`std::filesystem::copy_file` can leave an empty file.** Found on the original Switch; expect the same here until you test it. libstdc++ truncates the target, then calls `fchmod`, which the SD driver refuses, and returns before copying. Write your own read/write copy, check the size, then swap files.
- **`memalign` for a multi-gigabyte block can return null** even when memory exists, because the heap starts small. Raise the heap with `svcSetHeapSize` before the first allocation.
- **Settings files edited on a PC may start with a UTF-8 BOM.** Strip it before parsing, or every option silently returns to default.
- **Blocking USB reads can hang exit.** Use asynchronous transfers with a short wait (50 ms worked).
- **Libraries linked twice.** If a vendored library and a system one share names (FFmpeg did), headers of one version can meet code of the other. Fields shift and data looks corrupt. Put the vendored include path first and print the library version at run time.

### Measuring frame time without fooling yourself

- Use the same save, the same route and the same duration. A different place in the level is a different test.
- Report average FPS, P99, the count over 33.3 ms and 50 ms, and the longest frame. Average alone hides stutter.
- Keep records in memory and write them after the run. A logger that did work inside the frame once cost about 10 ms per frame and halved the result.
- Host milliseconds are not console milliseconds. Use the PC only for correctness and for relative counts.
- Change one thing at a time and keep the previous NRO. Revert changes that measure no gain.

## 11. Copying builds and collecting logs

- Copy with `gio copy -T <file> "mtp://…/SD Card/switch/<name>.nro"`. A plain `cp` into the MTP mount failed with "Operation not supported" and can remove the old file.
- **Always read the file back and compare SHA-256.** A finished copy is not proof.
- Keep every NRO that ran on hardware in a folder named by its hash. You will need it for a bisect.
- If two consoles or cards are connected, identify the right one by a marker folder before writing.
- Back up the save folder and hash it before and after a test. Use a separate test save where the port supports it.
- In this port, an empty file `/switch/tw2de_walk_test` makes the game use `/switch/tw2de_nx/UserTest/` instead of `User/`. Copy the saves there first, and delete the file afterwards. Creating `/switch/tw2de_end_walk_test` while the game runs removes that marker, but **also deletes `tw2de.toml` and `tw2de_diagnostics`**.
- USB identities seen on this project: stock `057e:2060`; homebrew MTP `057e:201d` or `057e:2000`; NX2 Capture `057e:4e58`; control plugin `057e:4e59`. Only one USB client can own the port at a time, so close MTP before capture and the reverse.
- MTP hides `sdmc:/kaihen/` and the `Nintendo/` folder. Nothing is wrong if you cannot see them.
- On Linux, USB access without root needs a udev rule for the device id.

Optional capture tool: [NX2 Capture](https://github.com/cyberpunkych/NX2Capture) links into the NRO and streams its own frames and log to a PC (`nx2cap stream -o clip.avi --log nx2cap.log`). It sees only the NRO, not HOME or hbmenu. The stream is limited to 30 FPS, so a clip's file rate is not the game's frame rate; read the on-screen counter instead. Automatic screenshots on slow frames caused their own FPS collapse and were turned off. **Remove the capture code before a public release.**

## 12. Checklist before you call it done

- [ ] NRO structure check passed; size and SHA-256 recorded; card copy read back and equal.
- [ ] Cold start and second start both reach the menu. Cache files from an older build do not break it.
- [ ] Startup menu, intro (played and skipped), title, main menu, new game, load game.
- [ ] Picture is upright, not cropped, and colours are right in handheld. Docked is tested or named as untested.
- [ ] Fonts, minimap, character skinning, terrain and movies are correct.
- [ ] A scene that changes the frame size, and a movie after it, do not lose the device.
- [ ] Save, quit, start again, load. The `User` folder hash is unchanged by tests that should not touch it.
- [ ] Sound and movie sound are in sync. The notes contain no separate audio test, so do one.
- [ ] A 20-minute run on a fixed route: average, P99, count over 33.3 ms and 50 ms, longest frame, no crash.
- [ ] Diagnostics are off by default. `/switch/tw2de_diagnostics` turns them back on.
- [ ] No generated game code and no game file in the repository or the release.
- [ ] The released file is the tested file, or the README says that it is not.

## 13. What carries over and what does not

**Reuse directly:** the toolchain file and flags; boot breadcrumbs; the rule about privileged calls; early `svcSetHeapSize`; RGBA swapchain; OunceVK linked statically; negative-height viewport; six-core layout as a starting point; software limiter; keeping GPU resources alive until the fence; the copy-and-hash routine.

**Reuse for another ReXGlue/reNut title:** address folding and `GuestPtr`; the shader input-location fix; descriptor mask; movie plane upload; the codegen and post-codegen steps.

**Check again for each game:** which addresses are aliased, title-specific hooks, core placement, long-frame causes, resolution presets, title update version, save paths.

**Does not carry over:** the function list and hooks generated for this executable, shader and pipeline lists, the statement about ghosting (it is this game's texture data), every FPS number.

## 14. Publishing

1. Get the owner's approval for each release. A private build is not permission to publish.
2. Start from a clean publication tree. Export tracked files only. Leave out game files, dumps, keys, `ounce-devkit`, logs and machine paths.
3. Search the tree and the NRO for game data: archive magics, executables, and code generated from a game.
4. Check inherited CI before publishing. Upstream workflows that trigger on `release: published` will start on your release.
5. Attach the NRO and publish its size and SHA-256. This release attached the NRO, `pipeline_list_release.txt` and `tw2de_variants_release.txt`, with the hashes in the release notes. `switch2-v0.1.5` also attaches `SHA256SUMS`.
6. Download the published NRO and compare its hash with the file you built. Here they matched.
7. State what was tested, on which build, and what was not. If the released file differs from the tested file, say so.
8. Rebuilds are not expected to match byte for byte. Never promise that they do.

## 15. Open questions and thin evidence

- The long runs before `switch2-v0.1.1` used two earlier builds: `0540d182` for 20 minutes without the crash fix, and `93a2c18c` for about 21 minutes with it. The released file (`27d325ac`) was played later.
- The fixes of `switch2-v0.1.2` were tested on build `ce716196`, which has the same code except for a build guard for the original Switch and the level of two log lines. The release notes say whether the released file itself was run.
- The 40 FPS mode of `switch2-v0.1.3` was not fully tested. The same pacing was measured in another port. The release notes say what was run.
- The cause of the device loss is likely, not proven. See section 8.
- Docked play was confirmed by the owner on the build released as `switch2-v0.1.4`. In the source, docked Switch 2 output follows the TV: 1920x1080 when the display is 1080p, otherwise 1280x720. Earlier Switch 2 builds sent 1280x720 to the TV.
- The owner played the build released as `switch2-v0.1.5` and found it fine. Frame times were not compared with `switch2-v0.1.4`, so the speed gain on Switch 2 is unknown.
- Motion shimmer and FSR 1 against bilinear were not tested.
- Content beyond the start of act one was not tested on Switch 2.
- The cause of the remaining long frames is unknown, and no further work on them is planned.
- Audio quality, battery use and temperature have no measurements.
- Several speed comparisons used similar routes, not identical ones. They are marked in the table.

## 16. Where the evidence came from

The measurements and the order of events come from the project's own notes and console logs, which are not public. Code statements were checked against this repository at `e98bab1f` on 2026-12-30. Test coverage and defaults also appear in the README. No new console run was made for the first version of this file. The `switch2-v0.1.2` results come from console runs made for those fixes.
