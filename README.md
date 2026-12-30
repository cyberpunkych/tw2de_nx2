# TW2DE NX
Static Recompilation of The Witcher 2: Definitive Edition 0.0.1.2 for Nintendo Switch and Nintendo Switch 2

No game files are in this repository or its releases. You need your own copy of the Xbox 360 game and its title update.

This port is based on [recomp-nx/tw2de_nx](https://github.com/recomp-nx/tw2de_nx). The original Switch version uses deko3d; the Switch 2 version uses Vulkan through OunceVK. Use the build made for your console.

- [Nintendo Switch 2](#nintendo-switch-2)
- [Original Nintendo Switch](#original-nintendo-switch)
- [Startup menu, language, and controls](#startup-menu-language-and-controls)

Tested tutorial, prologue and beginning of first act.

If you want to contribute, you can send me `tw2de_variants.txt` and `pipeline_list.txt` from `tw2de_nx/shaders` folder after playing some part of game, the best would be if you would send it after finishing whole game.

The original Switch version was confirmed fully playable: https://github.com/recomp-nx/tw2de_nx/issues/6#issuecomment-7048168547

## Additions over the Xbox 360 release

A settings menu at the first start (smash A button after launching homebrew to show it again), with separate graphics settings for handheld and docked:

- Frame interval: 1 to 4 display refreshes a frame (2, the default, is 30 FPS; 1 is 60 FPS at 60 Hz); on Switch 2 also 40 FPS at 120 Hz
- Resolution of the 3D scene: 1024x576, 1280x672 (the game's own, the default on the original Switch), 1280x720, 1600x900, 1920x1080 (the default on Switch 2)
- Anti-aliasing: off, FXAA (the game's own, the default) or FSR 3.1
- Upscaler: bilinear (the default), Lanczos or FSR 1
- Dynamic resolution
- The list of achievements
- Option to swap between 2 action buttons layouts

Additional improvements:
- A popup when an achievement is unlocked
- Camera speed in game settings: 1% to 100%
- 1920x1080 output: docked on a 1080p TV, and on the Switch 2's own screen
- The Switch's buttons in the game's interface (the button pictures and the controller picture)
- Removed any notification about installing on drive and removed option for choosing mass storage from game settings.

## Known bugs:
- Game may randomly not boot
- Some graphics effects are still missing
- Randomly, game can get one frame worth of input lag more than usual

## Performance

Original Nintendo Switch: with the default settings and clocks of 1020 MHz (CPU), 460 MHz (GPU) and 1331 MHz (RAM), the tutorial's dock runs at 30 FPS in handheld / TV 720p. It is recommended though to use higher clocks for getting locked 30 FPS experience.

## Required game files

The Xbox 360 release with Title ID `4E4D0855` and Media ID `6FEB834A`, with title update 1.

This release has audio in English, German and French, and subtitles in English, German, French, Spanish, Italian and Polish. You can add more languages from other Xbox 360 releases. More below.

Skip to "Game data" section if you downloaded NRO from Releases.

## Nintendo Switch 2

### Requirements

- A Nintendo Switch 2 with homebrew support, such as kaiHEN, and a homebrew launcher that runs NRO files in full application mode.
- An SD card with enough space for both discs of your own Xbox 360 copy of The Witcher 2 and title update 1 (see [Required game files](#required-game-files)).
- The Switch 2 NRO from [Releases](https://github.com/cyberpunkych/tw2de_nx2/releases), or a build made with the Switch 2 instructions below.

Game files are not included in the repository or in releases. The NRO needs the game data extracted from your own copy.

### Installation

1. Copy the Switch 2 NRO to `/switch/tw2de.nro` on the SD card.
2. Copy the game data from both discs and the title update into `/switch/tw2de_nx/assets/`, following [Game data](#game-data).
3. Copy `pipeline_list_release.txt` and `tw2de_variants_release.txt` from the repository's `shaders/` folder (also attached to the release) into `/switch/shaders/`.
4. Launch `/switch/tw2de.nro` from your homebrew launcher in full application mode. The first start opens the settings menu and compiles the game's shaders.

```text
/switch/
├── tw2de.nro
├── shaders/
│   ├── pipeline_list_release.txt
│   └── tw2de_variants_release.txt
└── tw2de_nx/
    ├── assets/
    │   ├── default.xex
    │   ├── default.xexp
    │   └── Data/
    └── User/
```

Settings are saved in `/switch/tw2de_settings.ini`, next to the NRO. Saves and achievements are stored in `/switch/tw2de_nx/User/`. Keep that folder when updating the NRO.

On Switch 2, the default settings are a 1920x1080 scene, 1920x1080 output in handheld mode and when docked to a 1080p TV, FXAA, bilinear scaling, dynamic resolution off, and a frame interval of 2 (30 FPS). Docked play was confirmed on a console with v0.1.4. Set the frame interval to 1 in the startup menu to allow up to 60 FPS; the actual frame rate depends on the scene.

On Switch 2, the **40 fps (120 Hz)** choice in the same row holds the game to 40 FPS on a 120 Hz display, showing each frame for three refreshes. On a 60 Hz display this choice runs at 30 FPS. At 1920x1080 the game may not hold 40 FPS in every scene, so a lower resolution may be needed. This mode has not been fully tested. If it causes trouble, go back to frame interval 2 (30 FPS).

On Switch 2, the 3D scene uses the resolution chosen for the mode the game is started in. If you dock or undock the console while playing, restart the game to apply the other mode's resolution.

An existing `tw2de_settings.ini` keeps its own values after an update. To get the new defaults, choose **Reset settings** in the startup menu.

The Switch 2 build uses six CPU cores by default. To go back to three, put these lines in `/switch/tw2de.toml`:

```toml
tw2de_six_core = false
tw2de_ring_core = 1
tw2de_background_compile_core = 2
```

### Optimizations from upstream 0.4.0

`switch2-v0.1.5` brings selected optimizations from [recomp-nx/tw2de_nx 0.4.0](https://github.com/recomp-nx/tw2de_nx/releases/tag/0.4.0), adapted to Switch 2: native code for audio mixing, animation, and visibility checks, additional optimization passes over the generated code, and cheaper sampling of stacked textures. The first start after updating rebuilds the shader cache and takes longer. The performance gain on Switch 2 has not been measured.

If audio, animation, or object visibility looks wrong, you can turn off the matching group in `/switch/tw2de.toml`:

```toml
tw2de_native_mix = false         # audio mixing
tw2de_native_pose = false        # animation
tw2de_native_visibility = false  # visibility checks
```

The `switch2-v0.1.5` NRO is 130895989 bytes, SHA-256 `690bc05e4ddef8660918f8db47bbfd187f71961eb76c98084bb8bed5380e8d19`. Details are in section 9 of [PORTING.md](PORTING.md).

Known Switch 2 issues: occasional long frames of about 0.1 s remain. Some textures, including hair, a tent wall, and clothing, show duplicate images. These duplicates are present in the game's source textures.

### Building for Switch 2

Use a Switch 2 development environment with libounce, OunceVK, CMake, Ninja, Python 3, glslangValidator, and SPIRV-Tools. The commands below run in Linux from the repository root after loading the Switch 2 environment (`source "$DEVKITPRO/switch2vars.sh"`).

1. Build the host `rexglue` code generator from `sdk/` with Clang 20, or use the one produced by the original Switch build.
2. Put your `default.xex` and `default.xexp` into `app/assets/` and generate the game code:

```bash
(cd app && ../sdk/out/host/rexglue codegen tw2de_manifest.toml)
python3 tools/post_codegen_switch.py --gen app/generated/default
```

The generated code is derived from the game and must stay local. If you have generated code from an earlier version, run `post_codegen_switch.py` on it again before building.

3. Build the SDK and the Switch 2 NRO:

```bash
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

The result is `build-switch2-app/tw2de.nro`.

## Startup menu, language, and controls

These instructions apply to both the original Nintendo Switch and Nintendo Switch 2 unless noted otherwise.

The settings menu opens automatically on the first start. To open it again, hold **A** while launching the homebrew.

| Button | Startup menu action |
| --- | --- |
| Up / Down (D-pad or left stick) | Select an option |
| A | Open the selected submenu or start the game when **Start the game** is selected |
| Left / Right | Change the selected value |
| B | Return from a submenu |
| + | Save settings and start the game |

### Language

Choose the game's language in the **Language** row. The menu lists only languages whose text files are installed. On the first start, it selects the console's language if that language is available.

To add a language, copy its `.w2strings` file from an Xbox 360 release to `/switch/tw2de_nx/assets/Data/`. For Russian, copy `ru0.w2strings` and then select **Русский**. For additional audio, copy the matching `.w2speech` file to the same folder. PC language files are incompatible because of their byte order. Language packs can also be placed in `/switch/tw2de_nx/lang/`. Language files are not included.

### Controls

Use a Joy-Con pair or a Pro Controller. The left stick moves the character and the right stick controls the camera. Camera speed can be adjusted in the game's own Control options.

By default, the face buttons follow the letters printed on the Nintendo controller. Set **Xbox controller layout** to **Yes** in the startup menu to map them by position, as on an Xbox controller: the bottom button (**B** on a Nintendo controller) then acts as Xbox **A**. The game's button prompts follow the selected layout.

### FPS overlay

On Nintendo Switch 2, the game displays an FPS counter and a frame-time graph. It is enabled by default. To turn it off or on, open the startup menu and use Left / Right to change **FPS counter and graph** (**Счётчик FPS и график** in Russian). The choice is saved for later starts. The original Switch build does not include this overlay.

## Original Nintendo Switch

The following tools and build instructions are for the original Nintendo Switch. Copy the resulting `tw2de_nx` folder to `/switch/tw2de_nx/` and launch its NRO in full application mode. Shader lists go in `/switch/tw2de_nx/shaders/`, game data in `/switch/tw2de_nx/assets/`, and saves in `/switch/tw2de_nx/User/`.

## Tools (Windows)
```
    winget install Kitware.CMake
    winget install Ninja-build.Ninja
    winget install Python.Python.3.14
    winget install LLVM.LLVM --version 20.1.0
    winget install Microsoft.VisualStudio.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

Git (`winget install Git.Git`) is needed only by `build_ppc_tests.bat`.

devkitPro is not in winget. Install it with its installer (https://github.com/devkitPro/installer/releases,
"Switch Development"), then in the devkitPro MSYS2 shell:

    pacman -S switch-dev switch-zlib switch-zstd

Set `DEVKITPRO` to devkitPro's folder in Windows `PATH` variables.

## Building

1. Put `default.xex` (Disc 1) and `default.xexp` (the extracted title update 1, `disc001/default.xexp`) into
   `app/assets/`.
2. Run `build_switch_batched.bat`. The result is the folder `out/tw2de_nx`.
3. Copy `tw2de_nx` to the SD card's `/switch` and from root of repository copy `shaders` folder to `tw2de_nx`.

## Game data

On the SD card, into `/switch/tw2de_nx/assets`:

1. Copy the contents of Disc 1.
2. Copy the contents of Disc 2, skipping every file that is already there under the same name.
3. Copy `default.xexp` from the extracted title update 1 (`disc001/default.xexp`).

Full file tree expected:
```
switch
└── tw2de_nx
    ├── assets
    │   ├── Data
    │   │   ├── 1_rivia_mem.usm
    │   │   ├── 2_apple_island_mem.usm
    │   │   ├── 308jaskier.usm
    │   │   ├── 308radowid.usm
    │   │   ├── 308saskia.usm
    │   │   ├── 308triss.usm
    │   │   ├── 308vernon.usm
    │   │   ├── 3_wh_chase_mem.usm
    │   │   ├── 4_letho_mem.usm
    │   │   ├── 5_final_mem.usm
    │   │   ├── a2_loop.usm
    │   │   ├── a3_loop.usm
    │   │   ├── alchemy.usm
    │   │   ├── animation.cache
    │   │   ├── arena_movie.usm
    │   │   ├── arjan_dead_fb.usm
    │   │   ├── arjan_lives_fb.usm
    │   │   ├── bumpers.usm
    │   │   ├── character.usm
    │   │   ├── compiledscripts.w2scripts
    │   │   ├── config
    │   │   │   └── Release.name
    │   │   ├── credits.usm
    │   │   ├── cynthia.usm
    │   │   ├── de0.w2speech
    │   │   ├── de0.w2strings
    │   │   ├── dream_01_letho.usm
    │   │   ├── dream_02_baltimore.usm
    │   │   ├── dream_03_peasant.usm
    │   │   ├── dream_04_dragon.usm
    │   │   ├── dream_05_iorweth.usm
    │   │   ├── elf_sex.usm
    │   │   ├── en0.w2speech
    │   │   ├── en0.w2strings
    │   │   ├── es0.w2strings
    │   │   ├── final1a_loredo_lives.usm
    │   │   ├── final1b_loredo_dead.usm
    │   │   ├── final2a_pontar_valley_kaedwen.usm
    │   │   ├── final2b_pontar_valley_free.usm
    │   │   ├── final3a_temeria_divided_red_kaed.usm
    │   │   ├── final3b_temeria_divided_small.usm
    │   │   ├── final3c_temeria_free.usm
    │   │   ├── final3d_temeria_redania.usm
    │   │   ├── final3iorweth_temeria_divided_red_kaed.usm
    │   │   ├── final4a_mages_killed.usm
    │   │   ├── final4b_locmuinne_board.usm
    │   │   ├── final5_jaskier_oxen.usm
    │   │   ├── forrest.usm
    │   │   ├── fr0.w2speech
    │   │   ├── fr0.w2strings
    │   │   ├── globals
    │   │   │   └── gui
    │   │   │       └── savescreens
    │   │   │           ├── l01.dds
    │   │   │           ├── l02.dds
    │   │   │           ├── l03.dds
    │   │   │           └── l04.dds
    │   │   ├── henselt_dead_fb.usm
    │   │   ├── henselt_lives_fb.usm
    │   │   ├── intro.usm
    │   │   ├── intro01_cz.usm
    │   │   ├── intro01_de.usm
    │   │   ├── intro01_en.usm
    │   │   ├── intro01_es.usm
    │   │   ├── intro01_fr.usm
    │   │   ├── intro01_hu.usm
    │   │   ├── intro01_it.usm
    │   │   ├── intro01_pl.usm
    │   │   ├── intro01_ru.usm
    │   │   ├── intro01_zh.usm
    │   │   ├── intro02_cz.usm
    │   │   ├── intro02_de.usm
    │   │   ├── intro02_en.usm
    │   │   ├── intro02_es.usm
    │   │   ├── intro02_fr.usm
    │   │   ├── intro02_hu.usm
    │   │   ├── intro02_it.usm
    │   │   ├── intro02_pl.usm
    │   │   ├── intro02_ru.usm
    │   │   ├── intro02_zh.usm
    │   │   ├── inventory.usm
    │   │   ├── iorweth_saskia_fb.usm
    │   │   ├── it0.w2strings
    │   │   ├── journal.usm
    │   │   ├── load_a1_a2_i.usm
    │   │   ├── load_a1_a2_r.usm
    │   │   ├── load_a2_a3_i.usm
    │   │   ├── load_a2_a3_r.usm
    │   │   ├── load_p_a1.usm
    │   │   ├── loop.usm
    │   │   ├── mean_m_d.usm
    │   │   ├── mean_m_w_iorweth.usm
    │   │   ├── mean_m_w_roche.usm
    │   │   ├── mesh.cache
    │   │   ├── mesh_lod.cache
    │   │   ├── music.cache
    │   │   ├── names.pool
    │   │   ├── nightmare.usm
    │   │   ├── outro.usm
    │   │   ├── outro_cz.usm
    │   │   ├── outro_de.usm
    │   │   ├── outro_en.usm
    │   │   ├── outro_es.usm
    │   │   ├── outro_fr.usm
    │   │   ├── outro_hu.usm
    │   │   ├── outro_it.usm
    │   │   ├── outro_jp.usm
    │   │   ├── outro_pl.usm
    │   │   ├── outro_ru.usm
    │   │   ├── outro_zh.usm
    │   │   ├── pack0.dzip
    │   │   ├── pl0.w2strings
    │   │   ├── prolog_loop.usm
    │   │   ├── recap.usm
    │   │   ├── roche_henselt_fb.usm
    │   │   ├── runn_brig.usm
    │   │   ├── shader.cache
    │   │   ├── sounds.cache
    │   │   ├── staticshader.cache
    │   │   ├── stennis_dead_fb.usm
    │   │   ├── stennis_lives_fb.usm
    │   │   └── texture.cache
    │   ├── default.xex
    │   ├── default.xexp
    │   └── nxeart
    ├── shaders
    │   ├── pipeline_list_release.txt
    │   └── tw2de_variants_release.txt
    ├── tw2de_nx_o3_lto.nro
    └── tw2de_nx_o3_lto.sym
```

To add another audio language, extract its `.w2speech` file (for example `pl0.w2speech`) from an Xbox 360 release. For another text language, search for `.w2strings` file. Files from PC won't work because of endianness.
Copy them to `switch/tw2de_nx/assets/Data`. Game shouldn't have an issue with detecting Czech, Hungarian, Japanese, Russian, Traditional Chinese files.

The first start compiles the game's shaders on the console.

## Best performance

1. Build with `build_switch_batched.bat`, start it on the console and let the shader pre-pass finish.
2. Skip intro video, go through the main menu to a new game, choose the tutorial, play the whole tutorial, then close the game.
3. Build with `pgo_generate_switch_batched.bat` and start `tw2de_nx_pgo.nro` on the console.
4. Let the intro video play for 30 seconds, go through the main menu to a new game, choose the tutorial, play the whole tutorial, then close the game.
5. Copy the `run_*.fxpg` files from the SD card's `/switch/tw2de_nx/pgo` to `pgo/` in the project's root.
6. Build with `pgo_use_switch_o3_lto_batched.bat`. The final NRO is `out/tw2de_nx/tw2de_nx_o3_lto.nro`.

## Third-party code

- [reNut](https://github.com/masterspike52/reNut): the project this one started from, and its renderer
- [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base): optimization passes
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) (`sdk/` is a fork of it), itself derived from [Xenia](https://github.com/xenia-project/xenia)
- [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (reblue's fork): shader translation (modified version is stored in this repository)
- [plume](https://github.com/renderbag/plume): the rendering back end (modified version is stored in this repository)
- [uam](https://github.com/devkitPro/uam), with Mesa's GLSL compiler: the deko3d shader compiler (modified version is stored in this repository)
- AMD FidelityFX Super Resolution 3.1 (modded version) and 1.0
- PowerPC instruction tests of [Xenia Canary](https://github.com/xenia-canary/xenia-canary)
- FFmpeg, fmt, spdlog, toml++, inja, nlohmann/json, CLI11, SIMDe, libmspack, o1heap, xxHash, zstd, stb, utfcpp,
  tiny-AES-c, aes_128, smol-v, volk, Vulkan-Headers, VulkanMemoryAllocator
- devkitPro's devkitA64, libnx and deko3d (not in this repository)

Each keeps its own licence in its folder.

## Thanks

- [@ChanseyIsTheBest](https://github.com/ChanseyIsTheBest) for helping with first steps into porting this game
- [@masterspike52](https://github.com/masterspike52) for reNut
- Tom Clay and the ReXGlue contributors
- the [@Xenia](https://github.com/xenia-project/xenia) and [@Xenia Canary](https://github.com/xenia-canary) teams
- [@hedge-dev](https://github.com/hedge-dev) for XenonRecomp and XenosRecomp
- [@renderbag](https://github.com/renderbag) for plume
- [@fincs](https://github.com/fincs) for deko3d and uam
- [@devkitPro](https://github.com/devkitPro) and switchbrew for devkitA64 and libnx
- [@StevenSND](https://github.com/StevensND) for the Horizon layer of the ReXGlue fork
- AMD for FidelityFX Super Resolution
- Claude for porting this
