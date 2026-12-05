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

## Required DLSS models

KytyPS5 does not download NVIDIA models. You need a folder with the NGX
model (`nvngx_dlss.dll` on Windows / `libnvidia-ngx-dlss.so.*` on Linux).
Set it as **DLSS model folder**. If missing or unsupported, DLSS init fails
cleanly and the game falls back to linear upscaling.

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
