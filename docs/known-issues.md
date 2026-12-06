# Known issues

Observed crashes/edge cases with repro details. Each entry lists the
build it was seen on — the fix status applies to that build.

## UFC 6 (PPSA23566) — deterministic fatal in `ShaderProgram_LightTileMinMaxDepthCS`

- Build: `cf31d88` ("Fork build SonicBSV/KytyPS5 cf31d88"), Linux x86_64.
- Game: UFC 6 (`PPSA23566`). Crash page is the fork's GPU-fault dump:
  "------ GPU Stopped Working Breadcrumb analysis follows ------",
  "Incomplete breadcrumb found on device 0, processQueue 0, frameIndex
  106, dataIndex 1, hardware queue Main". Breadcrumbs 000000–000013
  completed (depthPrePass:Foreground, mainForegroundGBuffer,
  VelocityVectorFromGeometry/VelocityVectorFromDepth,
  worldMainGeometryPassDecal); first incomplete at 000014
  `Depth_writeHalfResZ_3d`, sub-op `EmptyDispatchClear` x4 afterwards.
  Last begun renderPass `Depth_writeHalfResZ_3d`; last bound pipeline
  `ShaderProgram_LightTileMinMaxDepthCS`; last opcode `Dispatch`
  `30 x 17 x 1`. It is unknown yet whether the "GPU stopped" banner is
  the trigger or the fatal-page teardown dump — ordering in the log
  decides (see below).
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
- Root cause (identified 2026-12-06): the offending op is
  `BUFFER_STORE_DWORD v16, v0, s4, 0 ... idxen=1 formatted=0` — a raw
  32-bit indirect store whose descriptor words are selected per lane
  (`SelectU32` of divergent values). The scalar planner could not prove
  the descriptor, `GetHandle()` returned false, `CarriedBufferSource()`
  found no source, and `Collect()` aborted with the
  "not a valid runtime value" fatal. Narrowed crash signature: the
  fatal payload is the generic carried-store message; the store itself
  is the first consumer of the unprovable descriptor.
- Fix (unverified; needs rebuild + GPU test) 2026-12-06: raw,
  non-formatted, non-typed 32-bit `BUFFER_STORE_DWORD` (`StoreBufferU32`,
  `idxen=1`) stores are now reclassified as `IndirectBuffer` accesses
  instead of fataling, mirroring the load path (`StoreIndirectBuffer`,
  `IndirectBufferInBounds`, `StoreBdaDword` in the SPIR-V emitter). The
  store is bounds-checked against the descriptor's NUM_RECORDS at run
  time and stays inert for an unbound (null-format) V#. Scope is
  deliberately limited to raw 32-bit indirect stores; formatted/typed
  indirect stores still abort with a descriptive message.
- Verification: pending rebuild and `shader_recompiler_compute_tests
  --indirect-buffer-only` (runs the unit expectation flips in
  `tests/ResourceTrackingTests.cpp` and the new
  `IndirectBufferStoreGpuSelected` GPU case in
  `tests/ShaderRecompilerComputeTests.cpp`). Runtime confirmation on UFC
  6 (`PPSA23566`) is also pending. Do NOT mark fixed until both pass.
- Still open: which fires first at runtime — the recompiler `Fail()`
  or a genuine GPU fault. The breadcrumb dump reaches the fatal page
  with the recompiler message as the `--- Error ---` payload, which is
  consistent with fail-first (the emitted shader never dispatches), but
  this has not been confirmed from an ordered log dump. On the next
  failing log:
  `grep -n -iE 'b3d552591a582993|gpu stopped|device.?lost|errordevicelost' <log>`.
- Not workarounded by: FHD report, Pro/DLSS/FSR/Linear, relaxed shader
  float, shader cache, clock/dynres cheat patches, vblank.
- The IR/RDNA2 dump of this exact shader is expected in the log
  ("ShaderRecompiler compute … native IR before resource tracking:" for
  hash `b3d552591a582993`), provided shader logging is not Silent.
- Investigation path (superseded by the fix above, retained for
  context): the exact access pattern was identified — a raw 32-bit
  indirect store (`idxen=1`) whose descriptor is GPU-selected — and is
  now covered by the reclassification above. The deliberately limited
  scope (no formatted/typed indirect stores) is intentional: a blanket
  "warn and continue" is unsafe because the tracker binds real Vulkan
  descriptors, and an unbound write descriptor faults the GPU (same
  failure class `cf31d88` addressed).
- UFC 5 (PPSA03541) does not hit this shader; UFC 6 is blocked at
  whatever point this pass first renders (record when it happens: menu,
  load, or match).
