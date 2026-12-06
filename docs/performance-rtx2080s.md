# KytyPS5: performance on an i7-9700F + RTX 2080 Super

Guide to the hardware-aware defaults and per-game configs.

Target machine: Intel Core i7-9700F (8 cores / 8 threads, no HT), 64 GB DDR4,
NVIDIA GeForce RTX 2080 Super (Turing, 8 GB), **1920x1080 @ 60 Hz** output.

Notes on the hardware:

- CPU is the bottleneck for emulation work (instruction patching, shader
  compile); 64 GB RAM is far more than needed, so the profile never limits
  emulation memory.
- The 9700F has no IGP; the GPU is the only render device.
- RTX 2080 Super = Turing, no FP8 tensor cores. DLSS presets L/M (4.5
  second-generation transformer) cost 12-30% on Turing/Ampere; preset K
  (first-generation transformer) is the safe default. Frame generation and
  multi-frame generation are not available on Turing and are not enabled.

## “Optimize for this PC” (General tab)

Preserves folders, user name, ID, console language, audio/controller,
draw flushes. Sets:

| Setting | Value | Why |
| --- | --- | --- |
| Resolution | 1920x1080 (matches your display; 1440p if a 12+ GB card is detected) | Pro path renders 1600p-4K internally; a 4K window adds a pointless downscale on 8 GB VRAM |
| Present mode | Mailbox | vsync, low latency |
| Virtual vblank | 60 Hz | UFC targets 30/60 fps |
| PS5 Pro / Trinity | on | UFC 5 (4K) and UFC 6 (PSSR + RT AO) are Pro-enhanced |
| PSSR upscaler | DLSS (NVIDIA) / FSR (AMD) | Falls back to linear if models missing |
| DLSS preset | K on Turing/Ampere, model default elsewhere | No FP8 on Turing |
| Shader cache | on | Warm launches are much faster |
| Relaxed shader float | on | Faster shader math |
| Tessellation / occlusion queries / native RT | off | No benefit, wasted GPU work |
| Intel CPU compatibility patch | on (Intel host) | Guest is Zen 2 |
| Guest TSC rate | off | enable per game only if timing is wrong |
| Report FHD to 4K-pinned games | on | Games without the param.json resolution-detection flag (UFC 5) pin a 4K render on any window size; reporting FHD lets them take the lighter path |

## Other profiles

- `docs/performance-rtx4090.md` + `docs/game-configs/ufc-rtx4090.json` —
  i9-13900K + RTX 4090, 3840x2160 @ 144 Hz, PS5 Pro path with DLSS as the
  PSSR surrogate (see that guide for what "same as on console" can mean).

## Required DLSS models

KytyPS5 does not download NVIDIA models. You need a folder with the NGX
model (`nvngx_dlss.dll` on Windows / `libnvidia-ngx-dlss.so.*` on Linux).
Set it as **DLSS model folder**. If missing or unsupported, DLSS init fails
cleanly and the game falls back to linear upscaling.

## Making DLSS actually work on this machine (Linux)

The 2080S game config already sets Pro + DLSS + preset K. On Linux, Kyty
loads the driver's `libnvidia-ngx.so.1` and then hands NGX the model
folder; NGX then dlopens the *Linux* model by itself. A **Windows**
`nvngx_dlss.dll` in that folder is useless on Linux — it is a PE binary
and neither NGX nor SDL/dlopen can load it. Diagnose instead of guessing
— run once and check:

    grep -iE 'dlss|ngx|fsr' <full log>

You will see exactly one of these:

- `DLSS: NVSDK_NGX_VULKAN_GetCapabilityParameters failed` — NGX core is
  present but refused capabilities (driver/NGX mismatch).
- `DLSS: SuperSampling.Available query ..., value 0, FeatureInitResult 0x...`
  — NGX works but no usable Linux model was found. The `FeatureInitResult`
  hex tells why (model not found / engine mismatch / driver too old).
- `DLSS: upscaling PSSR with the model in ...` — it works.

The model folder must contain the Linux NGX DLSS model
`libnvidia-ngx-dlss.so.*`. NVIDIA publishes it officially in its DLSS
repository on GitHub — no developer account required. Easiest path: run
the bundled helper on your machine (it downloads straight from NVIDIA,
verifies the payload, and prints the sha256):

    packaging/download-dlss-linux.sh            # installs to ~/.local/share/kytyps5/dlss
    packaging/download-dlss-linux.sh /mnt/storage/DLSS-Models
    packaging/download-dlss-linux.sh /mnt/storage/DLSS-Models 310.5.3   # older model if NGX refuses the latest

Manual equivalent (the sandbox used for this repo cannot fetch
raw.githubusercontent.com, so run these locally):

    cd /mnt/storage/DLSS-Models
    wget https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16
    chmod +x libnvidia-ngx-dlss.so.310.9.16

The model is deliberately NOT committed to this repository or bundled in
release tarballs: the NVIDIA RTX SDKs LICENSE (LICENSE.txt in the DLSS
repo) only allows distribution of SDK materials incorporated into a
software application under its terms (section 1(c)), forbids
redistributing it as a stand-alone product (section 4(b)) and forbids
using it in a way that makes it subject to an open source license
(section 4(e)). Downloading it on your own machine with your acceptance
of that license is the supported path — the same way NVIDIA's own Linux
guide sets it up.

Notes:

- Keep `nvngx_dlss.dll` in the folder if you dual-boot; Linux NGX uses the
  `.so` only.
- Super Resolution needs exactly this file — `libnvidia-ngx-dlssd.so.*`
  (Ray Reconstruction) and `libnvidia-ngx-dlssg.so.*` (Frame Generation)
  are separate features and are not required for upscaling.
- Preset K was introduced in DLSS SDK 310.2.0, so any 310.2.0+ model
  supports it. If the newest model is refused by your driver's NGX, take
  an older tag from the same repo (e.g. v310.5.3, which NVIDIA's Linux
  driver guide uses as the example) — same folder layout, just a different
  URL.
- Do not commit the model into git; it is a 40-60 MB proprietary binary
  and belongs in the machine folder.

FSR (the fallback needing no NVIDIA anything) is **not** a two-DLL drop on
Linux: AMD only ships the FidelityFX SDK prebuilt for Windows (verified:
`Kits/FidelityFX/signedbin` in the SDK tree contains `.dll`/`.lib` only —
no Linux `.so`). To use it on Linux you must build the FFX SDK from
source (MIT, https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) —
the ffx-api loader plus the FSR3 Vulkan provider — and install the
resulting Linux libraries. Kyty then loads them: it tries
`libamd_fidelityfx_loader_vk.so` in the folder first, then falls back to
the Windows name `amd_fidelityfx_loader_vk.dll` (dlopen does not care
about the extension, only about ELF vs PE). Note the loader internally
loads the upscaler provider — check its own build/runtime logs if the
upscaler itself is not found. If any of this fails, the game still runs —
just with the default linear upscaler. XeSS is not supported by this
build.

With DLSS or FSR on the Pro path, UFC 5/6 render their Pro-tier internal
resolution (well above 720p) and the upscaler reconstructs 1920x1080 —
this is the same class of path the PS5 Pro uses, and it is both faster
and better-looking than the game's own base-PS5 performance tier.

## UFC 5 / UFC 6 ready configs

`docs/game-configs/ufc-rtx2080s.json` ships entries for:

- `PPSA03540` — UFC 5 (US / JP store)
- `PPSA03541` — UFC 5 (EU / AU)
- `PPSA23566` — UFC 6

All three are set to your 1920x1080 @ 60 Hz: Mailbox, vblank 60, Pro on,
DLSS preset K, shader cache and relaxed float on, Intel patch on, native RT
off. To install:

1. Make sure the games in the launcher have the correct PPSA title ID.
2. Global settings -> Import game configs -> select the JSON -> Apply.
3. Open the game’s settings and set **DLSS model folder** (path is
   machine-specific, so it is deliberately not in the JSON).

Import accepts only PPSA IDs and only canonical values.

## Practical notes

- **VRAM is the constraint**. 1080p output with the DLSS upscale path is the sweet spot
  on 8 GB; avoid DLAA/4K for UFC on this card.
- **First launch is slow** (shader compile). Shader cache is on; let it warm.
- **Performance overlay**: F2 (Cmd+P on macOS); Shift+F2 for detail.
- **UFC 6** (PPSA23566) has dedicated in-repo workarounds. UFC 5 relies on
  the generic Frostbite/Pro path — same profile.
- **Disable the Intel patch** only if a specific game crashes with AMD-CPU
  patch related errors. **Enable Guest TSC** only if a game runs too
  fast/slow.
- If the compatibility database flags a title as not booting, perf settings
  won’t help — report title ID + driver version.

Note: `D:\Games\Emu\PS5\KytyPS5` is your Windows checkout. This clone gets
the same changes when you pull/merge this branch.

### DLSS on the RTX 2080 Super (verified, driver 621.x)

On the target machine Kyty always falls back to linear PSSR, and it is not
the model folder's fault. `vkCreateDevice` refuses `VK_NVX_binary_import`
when a large guest address-space reservation already exists (NVIDIA forum
repro on Turing/2080 Ti, March 2025:
<https://forums.developer.nvidia.com/t/minimal-repro-attached-vkcreatedevice-fails-if-vk-nvx-binary-import-is-specified-and-a-large-windows-memory-reservation-has-previously-been-made/327221>).
The driver reports the extension, then fails device creation for it; Kyty
probes optional extensions one at a time, keeps the rest, and NGX then
reports `SuperSampling.Available=0` with `FeatureInitResult=0xbad00002`
(`NVSDK_NGX_Result_FAIL_PlatformError`) — long before any model DLL is
loaded. Driver updates do not help: 621.47 (R620, Dec 2026) lists no fix;
the forum thread has no NVIDIA response. On Turing, DLSS Frame Generation
is unavailable (needs Ada+), and DLSS 4.5 transformer presets L/M are slow
without FP8 — preset K is used automatically.

The working alternative for temporal AI upscaling here is XeSS (not
integrated yet) or plain linear PSSR. Fixing DLSS for real means reserving
the guest address space so the driver can accept `VK_NVX_binary_import`
(RyGT-style interop window) — a kernel rework, not a settings change.

## Precompiling shaders (the shader cache)

The emulated guest compiles pipelines lazily on first draw, which shows up
as multi-second hitches in game (`Pipeline compiles` in the F2 overlay).
Kyty can instead rebuild every pipeline the guest has already used, in
parallel, at startup. Requirements and behaviour:

- **`--shader-cache` must be passed** (the launcher's optimized profile and
  the JSON game configs set it; raw CLI runs should too). Without the flag
  the store is never opened, let alone reused.
- Store: `_PipelineCache\<TITLEID>.shaders` (SPIR-V + pipeline keys). The
  **driver** cache `_PipelineCache\<TITLEID>.bin` works independently.
- The store header hashes the executable's last-write time, the SPIR-V
  profile (relaxed float, robustness, ray query, …) and compute limits.
  **Every rebuild of the emulator invalidates the store** — re-warm after
  each rebuild. Keep flags that affect SPIR-V identical between runs
  (e.g. `--relaxed-shader-float`) or the store is rebuilt from scratch.
- Warm-up runs: launch with `--shader-cache`, play menu → fight → replay
  and quit **normally** so the store flushes. Two or three warm runs cover
  most scenes. The first warm run is slow by design; later runs log
  `Shader cache: loaded X programs, Y modules, Z pipelines in T ms`
  (this machine: ~700 ms, 3686 programs / 3741 pipelines after warm-up).
- Anything the guest has never requested still compiles lazily at first
  use — a warm cache removes repeat hitches, it cannot predict new scenes.

## The internal 4K (Pro) path

With `--trinity`, UFC 5 takes its PS5 Pro path and renders internally at a
much higher resolution. Kyty does not downscale guest-chosen internal
resolution; `--screen-width/height` only sizes the final output. The only
lever to reduce the internal load is to drop `--trinity` (the game falls
back to its standard path) — less VRAM pressure (8 GB cards thrash easily),
fewer shaders, lower quality. A 720p output helps the presentation cost and
the final upscale only.

## UFC forks (analyzed 2026-12-05) and the depth-copy fixes

Two Windows builds packaged for EA Sports UFC were reviewed against our tree
(the fork's history is unrelated to the re-imported upstream snapshot, so
fixes were ported by hand):

- **roshanarunk/KytyPS5-UFC5-builds** — prebuilt-only "tuned for UFC 5" zip
  (2026-10-18). No public source, no changelog; GPL source on request.
  Nothing verifiable to port.
- **fxandrei/KytyPS5-ufc6** — GPL-2.0 fork of the real KytyPS5 history
  (Oct 31 base) with a `ufc6-perf` branch and releases `ufc6-v20261031(b..d)`,
  `ufc6-v20261124-preview.1`. The current preview is explicitly "not a stable
  or 60 FPS release" and still shows native-4K corruption and instability.
  At 1080p output it reaches clean combat; the config that worked was
  default BAR allocation + 1080p.

### Ported: CopyImageWithBuffer extent clamp (bbf19c98)

`Image::CopyImageWithBuffer` copied the **source** extent into a possibly
**smaller** destination for depth/cache images. UFC resizes D32 targets with
the dynamic resolution (1600x904, 1728x976, 960x544, ...) every few frames; the
out-of-bounds copy reset the GPU (nvlddmkm event 153) — 4 of 4 fight runs died
before the menu or at the fight start, all passed after the clamp. **This was
the suspected root cause of our `MasterSemaphore: vkWaitSemaphores failed ...
ErrorDeviceLost` fatals (GPU reset mid-run, any driver).**

### Also ported: same class, remaining paths (90cd5afe)

- `DepthStencilCopy` (`depthRenderTarget.cpp`) used `write_desc.info.extent`
  between the force-dirty depth read/write targets, which can differ in size
  under dynamic resolution; now clamps to both backing images.
- `CopyDepthToColor` (`renderDraw.cpp`) used the scissor rect as-is; now
  clamps to the smaller depth/color backing and skips the copy when empty.

Status: after the clamp, one full session reached combat (~22 FPS) and exited
normally, but a later run on the same build died at tick 139903 before the
menu with the same `ErrorDeviceLost`. The crash is intermittent and its root
cause is still open; see "Driver rollback" in the task notes before touching
TDR settings. Remaining fork-only changes are UFC 6-specific (elapsed/25 ms
timing patch, resizable-BAR readbacks — Turing has none, and the ~30 measured
menu/draw-chain A/B experiments) and were deliberately not ported.
