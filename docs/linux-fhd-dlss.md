# Linux: 1080p60 output, FHD reporting and DLSS

Practical notes for running KytyPS5 on Linux (including CachyOS) on a 1920x1080 @ 60 Hz
display with an Intel CPU and an NVIDIA RTX GPU.

## Building on CachyOS / Arch (Clang + Ninja)

`x86-64-v3` (AVX2, BMI2, FMA) is always on because guest PS5 code requires it. By default the
compiler tunes for a generic v3 CPU. To also tune instruction scheduling for the local CPU
(e.g. Coffee Lake on an i7-9700F) and enable ThinLTO, use the `linux-native` preset (it writes
to its own `_Build/linux-native` directory so it never mixes objects with `_Build/linux`):

```bash
git submodule update --init --recursive
cmake --preset linux-native
cmake --build --preset linux-native --parallel
# Collect launcher + kyty_emulator + kyty_updater + assets + Qt libs/plugins into ONE folder
# (the preset sets CMAKE_INSTALL_PREFIX to _Build/linux-native/install, not /usr/local):
cmake --install _Build/linux-native
# Run the GUI launcher from that single portable folder:
./_Build/linux-native/install/kyty_launcher
```

After `cmake --build` alone the targets stay in their subproject folders
(`_Build/linux-native/kyty_emulator`, `_Build/linux-native/launcher/launcher`,
`_Build/linux-native/updater/kyty_updater`) and use the system Qt. The `install` step copies
`launcher`, `kyty_emulator`, `kyty_updater`, `assets/`, `plugins/` and `lib/libQt6*` into
`_Build/linux-native/install/` with `qt.conf` and `$ORIGIN/lib` RPATH. You can move that folder
anywhere (e.g. `~/Games/KytyPS5`) and launch `./kyty_launcher` from it (the CMake target is `launcher`, the binary is `kyty_launcher`); logs (`_kyty.txt`),
`_PipelineCache/` and save data are created inside that folder as well. On an already-configured
build tree whose cache still has `/usr/local`, pass an explicit prefix instead:
`cmake --install _Build/linux-native --prefix "$PWD/_Build/linux-native/install"`.

Equivalent manual flags on top of a normal Clang Release configure:

```bash
-DKYTY_MTUNE=native -DKYTY_ENABLE_LTO=ON
```

- `KYTY_MTUNE` accepts any Clang/GCC `-mtune` value (`native`, `skylake`, `znver2`, ...). It
  does **not** raise the ISA above `x86-64-v3`.
- `KYTY_ENABLE_LTO` is checked with `check_ipo_supported` first; on Clang it uses ThinLTO and
  requires the `llvm` package (`llvm-ar` + `lld`), which CachyOS installs with `clang`.
- Note: rebuilding the emulator changes the executable timestamp, which invalidates
  `_PipelineCache/<TITLEID>.shaders`. Expect one slow warm-up run after each rebuild.

### Transparent Huge Pages for guest memory

Guest direct memory (16+ GiB) is backed by a `memfd` shared mapping. Kyty requests
`MADV_HUGEPAGE` on it and on large guest views, which reduces STLB misses on CPUs with small
4 KiB TLBs (such as Coffee Lake). Linux applies huge pages to `memfd`/shmem only when
`shmem_enabled` allows it:

```bash
cat /sys/kernel/mm/transparent_hugepage/shmem_enabled
# If it says [never] or [within_size], enable 'advise' (persistent via tmpfiles.d):
echo 'w /sys/kernel/mm/transparent_hugepage/shmem_enabled - - - - advise' | \
  sudo tee /etc/tmpfiles.d/kyty-thp.conf
sudo systemd-tmpfiles --create /etc/tmpfiles.d/kyty-thp.conf
```

The startup log prints `guest direct-memory THP (MADV_HUGEPAGE): requested` when the hint was
accepted. This is best-effort: write tracking still works because the kernel splits a huge page
automatically whenever a 4 KiB subrange is protected.

## Why `--video-out-fhd` matters on a 1080p screen

`sceVideoOutGetOutputStatus` reports `resolution = 2` (4K) to the game unless `param.json`
sets `ATTRIBUTE3` bit 2 (resolution detection). Several titles — including UFC 5 — do not set
that bit, so even in a 1920x1080 window the game believes a 4K TV is attached and pins its
renderer to a 4K path, wasting GPU time and VRAM before the final downscale.

With **Report FHD to 4K-pinned games** in the launcher (or `--video-out-fhd` on the CLI), any
window smaller than 3840x2160 reports Full HD (`resolution = 1`) instead. At 4K window sizes
nothing changes. The first report logs:

```
--video-out-fhd: reporting Full HD output to the game
```

## DLSS on Linux (PSSR surrogate on the PS5 Pro path)

Three pieces must be present:

1. **NGX runtime from the NVIDIA driver**: `libnvidia-ngx.so.1` (`nvidia-utils` on CachyOS/Arch,
   `libnvidia-ngx1` on Debian/Ubuntu). If it is missing, the log prints:
   `DLSS: libnvidia-ngx.so.1 could not be loaded (...)`.
2. **Vulkan interop extensions**: NGX requests `VK_NVX_binary_import` and
   `VK_NVX_image_view_handle`. If the driver rejects `vkCreateDevice` with an optional
   extension (for example when a large low-address reservation already exists), Kyty now probes
   the optional extensions one at a time instead of aborting at startup, logs each rejected
   extension, and boots with the surviving set. Without `VK_NVX_binary_import`, NGX reports
   `SuperSampling.Available = 0` (`0xbad00002`) and PSSR falls back to linear upscaling while
   the game keeps running.
3. **The Linux DLSS model** `libnvidia-ngx-dlss.so.*` in the configured **DLSS model folder**.
   A Windows `nvngx_dlss.dll` is a PE binary and cannot be loaded on Linux. Fetch the official
   Linux model with:

   ```bash
   packaging/download-dlss-linux.sh
   # or: packaging/download-dlss-linux.sh /path/to/DLSS-Models 310.5.3
   ```

   Preset K requires a DLSS 310.2.0+ model. Super Resolution needs only
   `libnvidia-ngx-dlss.so.*` (`dlssd` / `dlssg` are Ray Reconstruction / Frame Generation and
   are not used).

### DLSS presets

`Default (auto)` (`--dlss-preset` omitted, `dlss_preset = 0`) selects **preset K** on NVIDIA
Turing and Ampere (RTX 20 / GTX 16 / RTX 30) and keeps the model default on Ada/Blackwell.
DLSS 4.5 presets L/M target FP8 tensor cores that Turing/Ampere lack and run 12-30% slower
there. An explicit preset `A`–`O` in the launcher or `--dlss-preset K` on the CLI always wins.
Frame Generation requires Ada or newer and is not used on Turing.

### Reading the log

```bash
grep -iE 'video-out-fhd|dlss|ngx|optional extension|vulkan device-local|THP|Shader cache' _kyty.txt
```

- `DLSS: upscaling PSSR with the model in ...` — DLSS is active.
- `DLSS: SuperSampling.Available query ..., value 0, FeatureInitResult 0x........` — NGX core
  loaded, but capabilities or the model were refused (`0xbad00002` = platform/extension error;
  other codes indicate a missing/incompatible model). Check the
  `vkCreateDevice rejected optional extension ...` lines just above.
- `Shader cache: loaded ... pipelines in ... ms with N threads` — warm-up uses one thread per
  physical core within the current CPU affinity (on an 8-core non-SMT i7-9700F: 7 host threads
  while the 8th core is reserved for the GPU command processor, instead of 4 previously).

## UFC 5 / UFC 6 per-game config (1080p60, Intel CPU)

`docs/game-configs/ufc-1080p60-intel.json` contains launcher-importable settings for:

- `PPSA03540` — EA Sports UFC 5 (US/JP)
- `PPSA03541` — EA Sports UFC 5 (EU/AU)
- `PPSA23566` — EA Sports UFC 6

Import via **Global settings -> Import game configs**, then set **DLSS model folder** in the
game's settings (paths are machine-specific and intentionally not in the JSON).

Equivalent CLI flags for `kyty_emulator`:

```bash
kyty_emulator --game /path/to/game/eboot.bin \
  --screen-width 1920 --screen-height 1080 --fullscreen \
  --present-mode Mailbox --vblank-frequency 60 \
  --video-out-fhd \
  --trinity --pssr-upscaler DLSS --dlss-folder "$HOME/.local/share/kytyps5/dlss" \
  --amd-cpu --relaxed-shader-float --shader-cache
```

Notes:
- `--amd-cpu` is required on Intel hosts: it statically rewrites guest `CLZERO`,
  `MONITORX/MWAITX`, `EXTRQ/INSERTQ` (SSE4a) and `VRSQRTPS` at load time instead of trapping on
  `SIGILL` at runtime.
- Depth/color copy extents (`CopyImageWithBuffer`, `DepthStencilCopy`, `CopyDepthToColor`) are
  clamped to both backing images so dynamic-resolution target resizes do not write out of
  bounds and reset the GPU (`ErrorDeviceLost`). If a device loss still happens,
  `MasterSemaphore` now logs the exact failing Vulkan call and tick before exiting.
- Keep debug dumps (`--graphics-debug-dump`, `--shader-log-direction File`, validation layers)
  off for normal play: they add CPU/IO stalls and VRAM pressure.
- Known limitation: UFC 6's `ShaderProgram_LightTileMinMaxDepthCS` uses GPU-selected
  `S_SWAPPC_B64` call targets, which the shader recompiler does not support yet; that dispatch
  is skipped independently of the FHD/DLSS settings above.
