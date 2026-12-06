# Known issues

Observed crashes/edge cases with repro details. Each entry lists the
build it was seen on — the fix status applies to that build.

## UFC 6 (PPSA23566) — deterministic fatal in `ShaderProgram_LightTileMinMaxDepthCS` — FIXED, verified on `537368b`

- Status: **fixed and runtime-verified on build `537368b`** (branch
  `arena/9b2df835-kytyps5`, 2026-12-06). First observed on `cf31d88`;
  re-observed on `d4e5b2a` as the same failure class at a second
  compute program.
- Game: UFC 6 (`PPSA23566`), Linux x86_64. Crashes were the fork's
  GPU-fault dump page: "------ GPU Stopped Working Breadcrumb analysis
  follows ------", "Incomplete breadcrumb found on device 0,
  processQueue 0, frameIndex 106, dataIndex 1, hardware queue Main".
  Breadcrumbs 000000-000013 completed (depthPrePass:Foreground,
  mainForegroundGBuffer, VelocityVectorFromGeometry/VelocityVectorFrom-
  Depth, worldMainGeometryPassDecal); first incomplete at 000014
  `Depth_writeHalfResZ_3d`. Last begun renderPass `Depth_writeHalfResZ_3d`;
  last bound pipeline `ShaderProgram_LightTileMinMaxDepthCS`; last opcode
  `Dispatch` `30 x 17 x 1`.
- Symptom (cf31d88): the emulator prints a crash page with breadcrumbs,
  then:

  ```
  --- Error ---
  shader resource tracking: hash=0xb3d552591a582993 stage=compute pc=0x000000e7c
  buffer descriptor is not a valid runtime value; GPU-selected access requires a
  scalar, raw 8/16-bit, raw DWORD x1/x2/x3/x4, or formatted DWORD load
  in /src/graphics/shader/recompiler/ir/passes/ResourceTracking.cpp:653
  ```

  (line number as printed by the running build; the message is emitted
  from `Collect()` via `CarriedBufferSource()` returning `UINT32_MAX` and
  calling `Fail()`.)
- Second sighting (d4e5b2a): same fatal class,
  `hash=0xa389e347cd43cbdf stage=compute pc=0x000001a4`, raw
  `BUFFER_STORE_DWORDX4` with GPU-selected descriptor in
  `Depth_writeHalfResZ_3d` (vector-width variant of the same issue).
- Root cause (identified 2026-12-06): static shader analysis cannot
  prove the provenance of a GPU-selected (dynamically indexed) buffer
  **write** descriptor, so it refused to bind it and aborted. The scalar
  planner could not prove the descriptor, `GetHandle()` returned false,
  `CarriedBufferSource()` found no source, and `Collect()` aborted with
  the "not a valid runtime value" fatal. Deterministic per shader, not a
  race, not device-lost. Confirmed fail-first: the recompiler `Fail()`
  fired before any dispatch; with the reclassification the shader
  dispatches and the pass renders.
- Fix (branch `arena/9b2df835-kytyps5`):
  - `b1a424f` — reclassify unprovable raw DWORD buffer stores as
    indirect accesses instead of fataling, mirroring the load path
    (`StoreIndirectBuffer`, `IndirectBufferInBounds`, `StoreBdaDword` in
    the SPIR-V emitter).
  - `d4e5b2a` — make raw-DWORD indirect stores runtime-safe; cover
    unprovable selector domains (all-or-nothing payload containment
    check against the descriptor record at run time).
  - `537368b` — extend the indirect path to raw unformatted DWORD
    x2/x3/x4 stores (`SupportsIndirectBufferStore`,
    `StoreIndirectBuffer`: one bounds check for the whole payload, then
    per-component stores; no partial vector writes ever land in a
    record, misaligned/unbound V#s stay inert). Also accepts raw
    `StoreBufferU32x3` in `IndirectBufferAccess` for plan-path
    consistency. Formatted/typed/subword GPU-selected stores still
    abort by design with a descriptive message.
- Verification (2026-12-06, build `537368b`, shader cache disabled):
  - `resource_tracking_tests` — passed.
  - `shader_recompiler_compute_tests` — passed.
  - UFC 6 runtime — the `Depth_writeHalfResZ_3d` fatal no longer fires;
    the game progresses into the match (fight) and renders correctly
    (confirmed by SonicBSV on `537368b`).
- Notes:
  - The flood of `shader resource specialization failed: ...` on stderr
    is the expected reject-path logging (specialization candidate
    rejected, shader falls back to the generic path); it is not an
    error and does not indicate failure.
  - GPU-selected formatted/typed/subword stores remain a hard compile
    error by design; a blanket "warn and continue" would be unsafe
    because the tracker binds real Vulkan descriptors and an unbound
    write descriptor faults the GPU (same failure class `cf31d88`
    addressed).
  - Verification used shader cache disabled, log via
    `--shader-log-direction File --shader-log-folder /tmp/...`; the IR
    dump of the exact shader appears in the log as
    "ShaderRecompiler compute ... native IR before resource tracking:"
    for hash `a389e347cd43cbdf` / `b3d552591a582993`.
- Not workarounded by: FHD report, Pro/DLSS/FSR/Linear, relaxed shader
  float, shader cache, clock/dynres cheat patches, vblank.
- UFC 5 (PPSA03541) does not hit this shader; unaffected.
