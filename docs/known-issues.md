# Known issues

Observed crashes/edge cases with repro details. Each entry lists the
build it was seen on — the fix status applies to that build.

## UFC 6 (PPSA23566) — ShaderProgram_LightTileMinMaxDepthCS-class compute shader — NOT FIXED (dispatch skipped, GPU faults, intro hang)

- Status: **not fixed; game does not reach gameplay with enhancer flags.**
  The deterministic fork abort (fatal) in the recompiler is eliminated as of
  `4adcd80`, but the shader itself is still not compiled:
  `PrepareShaderSource` marks it unsupported and the dispatch is skipped
  ("TEMPORARY COMPUTE DISPATCH SKIP ... unsupported GPU-selected callable
  target; rendering is incomplete"). The light-tile depth classification
  never runs.
- Blocker (confirmed by decoding the captured shader dump
  `CS_71576779c438bc01.bin`, md5 6faf6879418d1588445f57bca7bc5247): the
  shader contains two `S_SWAPPC_B64 s14, s14` call sites (pc `0x03e8` and
  `0x08e8`) whose 64-bit targets are loaded from a buffer
  (`S_BUFFER_LOAD_DWORDX4 s16, s0, vcc_lo` with `V_READFIRSTLANE_B32`
  index), i.e. the call target is selected on the GPU. The recompiler
  implements no GPU-selected callable support, so the shader cannot be
  linked; the dispatch is skipped by design. Fixing this is a feature
  (a spec-per-target recompilation path for S_SWAPPC), not a bugfix.
- Runtime evidence (branch `b9e750c`, CLI `--trinity --pssr-upscaler dlss
  --dlss-folder /mnt/storage/DLSS-Models --dlss-preset K --video-out-fhd
  --relaxed-shader-float --shader-cache --graphics-debug-dump
  --shader-log-direction File --shader-log-folder /tmp/ufc6-cfg`): the
  process survives; 100+ shaders compile; DLSS engages; then the GPU
  stops working (4x "------ GPU Stopped Working Breadcrumb analysis
  follows ------" pages: frameIndex 100, 105, 106, 107; the frameIndex 107
  dump points at `Depth_writeHalfResZ_3d` / pipeline
  `ShaderProgram_LightTileMinMaxDepthCS`, dispatch `30 x 17 x 1`); the game
  hangs at the intro splash and never reaches the match.
- Flag-dependent behavior (reported 2026-12-06): UFC 6 reportedly launches
  and runs without the enhancer flags (FHD / DLSS / debug dumps / shader
  log), and hangs only with them. The flag that causes this is not
  identified; the LightTileMinMaxDepthCS skip itself is not flag-dependent.
- History correction (2026-12-06): this entry previously claimed "FIXED,
  verified on `537368b`, the game progresses into the match and renders
  correctly". That was never reproduced; the only observation was the
  initial splash followed by an arbitrary close of the window. The
  `537368b` binary also deterministically EXITed in `DecodeProgram` on the
  same dump ("shader decode reached the code boundary before S_ENDPGM";
  the shader contains no S_ENDPGM at all), so no gameplay pass including
  this shader could have run on that build.
- The fix for the original fork-abort class (`b1a424f`, `d4e5b2a`,
  `537368b`) remains valid; GPU-selected formatted/typed/subword stores
  remain a hard compile error by design.
- UFC 5 (PPSA03541) does not hit this shader; unaffected.
