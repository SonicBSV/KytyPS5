# Known issues

Observed crashes/edge cases with repro details. Each entry lists the
build it was seen on — the fix status applies to that build.

## UFC 6 (PPSA23566) — deterministic fatal in `ShaderProgram_LightTileMinMaxDepthCS`

- Build: `cf31d88` ("Fork build SonicBSV/KytyPS5 cf31d88"), Linux x86_64.
- Game: UFC 6 (`PPSA23566`), in/near the lighting path: render pass
  `Depth_writeHalfResZ_3d`, pipeline
  `ShaderProgram_LightTileMinMaxDepthCS`, dispatch `30 x 17 x 1`.
- Symptom: the emulator prints a crash page with breadcrumbs. The
  stride-1 marker is a GPU-stopped-near `Depth_writeHalfResZ_3d`, then:

  ```
  --- Error ---
  shader resource tracking: hash=0xb3d552591a582993 stage=compute pc=0x000000e7c
  buffer descriptor is not a valid runtime value; GPU-selected access requires a
  scalar, raw 8/16-bit, raw DWORD x1/x2/x3/x4, or formatted DWORD load
  in /src/graphics/shader/recompiler/ir/passes/ResourceTracking.cpp:653
  ```

  (line number as printed by the running build; in this tree the message
  is emitted from `Collect()` via `CarriedBufferSource()` returning
  `UINT32_MAX` and calling `Fail()`.)
- Class: static shader analysis cannot prove the provenance of a
  GPU-selected (dynamically indexed) buffer **write** descriptor, so it
  refuses to bind it and aborts. Deterministic per shader, not a race,
  not device-lost (the `cf31d88` copy-extent clamp does not apply).
- Not workarounded by: FHD report, Pro/DLSS/FSR/Linear, relaxed shader
  float, shader cache, clock/dynres cheat patches, vblank.
- The IR/RDNA2 dump of this exact shader is expected in the log
  ("ShaderRecompiler compute … native IR before resource tracking:" for
  hash `b3d552591a582993`), provided shader logging is not Silent.
- Investigation path: capture that dump from the log, identify the exact
  access pattern (load width / carried descriptor chain), and either
  extend `ResourceTracking`'s indirect/carried descriptor handling to
  cover it, or add a deliberately limited fallback with explicit
  validation. A blanket "warn and continue" is unsafe: the tracker binds
  real Vulkan descriptors, and an unbound write descriptor faults the GPU
  (same failure class `cf31d88` addressed).
- UFC 5 (PPSA03541) does not hit this shader; UFC 6 is blocked at
  whatever point this pass first renders (record when it happens: menu,
  load, or match).
