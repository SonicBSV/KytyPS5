# KytyPS5: UFC 5 / UFC 6 on an i9-13900K + RTX 4090 (4K @ 144 Hz)

High-end counterpart to `docs/performance-rtx2080s.md`. Target machine:
Intel Core i9-13900K (24 cores / 32 threads), 32 GB DDR5, NVIDIA GeForce
RTX 4090 (Ada Lovelace), **3840x2160 @ 144 Hz** output.

Hardware notes:

- CPU is not the bottleneck on this part; the loader's Intel-patch stays
  on (the guest is Zen 2), it costs nothing measurable.
- RTX 4090 = Ada with FP8 tensor cores. DLSS second-generation
  transformer presets are fine here; the recommended mode is the model
  default (`dlss_preset = 0`, i.e. do not pass `--dlss-preset`).
- 144 Hz output does **not** change the game's 60 fps pacing. The virtual
  vblank stays at 60. If you want the guest to *see* a 120 Hz-class
  display (games with a 120 fps mode), set the vblank frequency to 120;
  the video-out then reports 119.88 Hz. 144 is not a PS5 mode and is
  clamped to 119.88 Hz by the reporting code anyway.

## The "like on PS5 Pro" configuration (this is the profile)

The PS5 Pro path is the only way to get the Pro behaviour on real
hardware, and it is what this profile reproduces:

- **PS5 Pro / Trinity: on** — the game takes its Pro tier (higher
  internal resolution, PSSR upscaled to 2160p).
- **PSSR upscaler: DLSS** — Kyty emulates the Pro's PSSR with the host
  SDK (DLSS on Ada; FSR if your system lacks DLSS models; XeSS is not
  supported by this build). DLSS needs the model folder; without it the
  game falls back to plain linear upscaling.
  Fetch the Linux model with `packaging/download-dlss-linux.sh` (see
  `docs/performance-rtx2080s.md` for why the file is not bundled in the
  repo or in release tarballs — NVIDIA RTX SDKs LICENSE).
- **Window 3840x2160, Mailbox, vblank 60** — like a 4K TV with a 60 Hz
  game. FHD reporting is **off** (it is a no-op at 2160p anyway).
- **Relaxed shader float + shader cache** — same cheap wins as on Turing.
- **Tessellation / occlusion queries / native RT: off** — defaults; see
  the RT note below.

Import `docs/game-configs/ufc-rtx4090.json` (Global settings -> Import
game configs) or set it per game. Set **DLSS model folder** afterwards;
it is machine-specific.

## The honesty section: what "same as on console" can and cannot mean

Kyty never renders at a fixed native 1080p/4K — **the game always picks
its own internal resolution**, exactly like on the console. The levers
you have are:

| Goal | Configuration | What you get |
| --- | --- | --- |
| Base PS5, 60 fps, fast | 1920x1080 + FHD report | game takes its FHD/perf tier (~720p-class internal, dynamic), upscaled to the window — what a performance mode does |
| Base PS5, quality | 1920x1080, no report | games that pin 4K render 4K internally and are downscaled into the window — sharp, very heavy |
| PS5 Pro, the profile above | 3840x2160 + Trinity + DLSS/FSR | game's Pro tier internal + PSSR to 2160p — what the Pro actually does (the console itself does not render native 4K either) |

There is no "exact native pixel at 1080p/2160p" switch; output pixel
density = internal_guest_res scaled to window, as on the console.

## RT AO (UFC 6)

UFC 6's Pro mode uses RT ambient occlusion. `native_rt = false` in the
profile; you can try `native_rt = true` on this GPU and watch the frame
time and the F2 overlay. It is experimental and game-dependent; keep it
off if anything destabilises.

## HDR

An HDR10 display can be flagged with the **HDR** checkbox (or `--hdr`).
The game decides whether to emit HDR based on its own capability check.

## Shader cache

Identical protocol to the 2080S guide: 2-3 warm runs (menu -> fight ->
replay, quit normally) after every emulator rebuild; keep relaxed-float
and window settings identical between runs, or the store rebuilds from
scratch. Warm launches log `Shader cache: loaded ... pipelines in ... ms`.
