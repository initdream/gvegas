# gvegas

<img src="logo.png" width="70%" alt="gvegas">

Port of **Gangstar Vegas** (Android, v1.8.2f) to GNU/Linux, via an so-loader
that loads the Android 32-bit x86 `libGangstar4.so` inside a glibc process
(fake JNI/EGL/OpenSL environment and Bionic→glibc import bridges).

## Requirements

- Game files from a legitimate copy of **Gangstar Vegas** for Android
- CMake (>= 3.10)
- C11/C++14 compatible compiler with 32-bit x86 support (`-m32`:
  `gcc-multilib` / `lib32-...` on Debian, `multilib` on Arch)
- SDL2
- EGL / OpenGL ES 2.0
- OpenAL
- libmpg123

### Installing dependencies

**Debian / Ubuntu / Linux Mint:**

```bash
sudo apt update
sudo apt install build-essential cmake gcc-multilib \
                 libsdl2-dev:i386 libegl1-mesa-dev:i386 libgles2-mesa-dev:i386 \
                 libopenal-dev:i386 libmpg123-dev:i386
```

**Arch Linux:**

```bash
sudo pacman -S base-devel cmake gcc-multilib sdl2 openal mpg123 mesa
```

## Game Files Layout

The port reads game data from the OBB archives only (the patch OBB wins over
the main OBB), plus the APK's `assets/` tree, which ships outside the OBBs.
`tools/regen_data.py` builds this layout from a distribution zip (any
filename) or an extracted distribution folder — it discovers the APK and
OBBs itself — and also generates `src/iap_products.h` (the offline store
catalog) from the main OBB:

```bash
python3 tools/regen_data.py <distribution.zip|folder>
```

Without a generated `src/iap_products.h`, the build compiles the store
shim out automatically (CMake warns and uses a no-op stub instead). Re-run
CMake after generating the header to pick it up.

Place the compiled `gvegas` executable in the root directory alongside your
game files:

```text
.
├── gvegas                     (compiled binary)
├── libGangstar4.so            (from the APK's lib/x86/)
├── run.sh
└── data/                      (GV_DATA, default ./data)
    ├── main.obb
    ├── patch.obb
    ├── game.apk                   (opened by the integrity check)
    ├── assets/                      (APK assets: shader packs, profiles)
    ├── profile.bin, *.json          (APK loose files)
    └── saves/
```

> Keep the `GV_DATA` path short: the engine stores the data root in
> fixed-size buffers, and a long host path corrupts its stack during boot.

## Build

```bash
mkdir build
cd build
cmake ..
make
```

After building, copy the `gvegas` binary to the root directory alongside
`libGangstar4.so`, or just use `run.sh` from the repository root (it builds
if needed, then launches).

## Run

Navigate to the directory containing your game files and executable, then run:

```bash
./run.sh
```

or run the binary directly from the directory containing `libGangstar4.so`,
with `GV_DATA` pointing at the data tree:

```bash
./gvegas
```

### Optional environment variables

- `GV_DATA` — data root (default `./data`); keep this path short.
- `GV_TITLE` — window title.
- `GV_W`, `GV_H` — run windowed at a custom size instead of fullscreen-desktop.
- `GV_MSAA` — multisampling samples (0 = off).
- `GV_HEAP_MB` — engine heap size in MB (default 512).
- `GV_GL_VENDOR`, `GV_GL_RENDERER` — GL vendor/renderer strings reported to
  the engine (its graphics-tier selection reads them).
- `GV_DEVICE_MODEL` and friends — spoofed Android device properties
  (`GV_DEVICE_MANUFACTURER`, `GV_DEVICE_CPU`, `GV_DEVICE_ARCH`,
  `GV_DEVICE_GPU`, `GV_DEVICE_FIRMWARE`); defaults present an NVIDIA Tegra
  tablet.
- `GV_PROFILE_INDEX` — force the device-profile table index (default 49).
- `GV_SAVEFOLDER` — save directory (default `$GV_DATA/saves`).
- `GV_OFFLINE_IAP=0` — disable the offline store shim (the shop then behaves
  as it would with no network and no purchases).
- `GV_GLOT_REDIRECT=<ip>` — redirect GLOTv3/GAIA telemetry DNS (all
  `*.gameloft.com`) to a local capture server (`tools/glot_server.py`) and
  tap telemetry events into `glot-events-var.jsonl` (decode with
  `tools/glot_decode.py`). Requires a build with `-DGV_GLOT_TAP=ON`; the
  tap code is compiled out by default.


### Saves

Save data lives in `$GV_DATA/saves`. Always launch from the same data tree
so progress is kept together.

## Legal

This repository does not contain any copyrighted game assets or proprietary
libraries. You must own a legitimate copy of **Gangstar Vegas** (Android) to
extract and run the game files.
