# Our gpu/shadps4 and gpu/shim hunks: the G1 / G2 checklist (step G0)

Made by `tools/merge/ours_hunks.py` from ours `214cb85` against the merge base `d04c7d9`, with their side from `0b07b21` (their 0.1.1 tree `07cc7e7` as a local commit on `d04c7d9`). Do not edit by hand except to tick boxes and add notes after the box; re-run the script to refresh (ticks are lost: copy them over).

**485 hunks in 89 files** (+5229 / -3107 lines). In files their tree changed: 397 hunks (merge by hand on their version); in files their tree deleted: 82 (never accept the deletion unless PLAN.md says so); in files their tree left alone: 6 (ours carries over, check it still builds).

Per hunk: our new line range, lines added/removed, the function, our `lbppc:` note, issues, switches and toggles named, and the commits that made it. Tick a box when the hunk is re-applied on their tree, or write "superseded: <their change>" or "dropped: <why>" after it. Tests are the ones naming the file.

| Their side | Files | Hunks |
|---|---|---|
| changed by them: merge | 62 | 377 |
| renamed by them: merge with the new name | 5 | 20 |
| deleted by them: keep ours | 16 | 82 |
| unchanged by them: ours carries over | 6 | 6 |

## `gpu/shadps4/common/thread.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L297-311 (+15 -0); in `std::string GetCurrentThreadName() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [10/10 lines]

## `gpu/shadps4/common/thread.h`

changed by us; changed by them: merge. No test names it.

- [x] L57-62 (+6 -0); in `std::string GetCurrentThreadName();`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [5/5 lines]

## `gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L297-306 (+10 -0); in `void PS4_SYSV_ABI sceGnmDingDong(u32 gnm_vqid, u32 next_offs_dw) {`; "LBPPC_DISPATCH_LOG also counts compute-queue submissions."; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [8/8 lines]
- [x] L2260-2262 (+3 -0); in `static inline s32 PerformSubmit(u32 count, const u32* dcb_gpu_addrs[]...`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [2/2 lines]
- [x] L2267-2269 (+3 -0); in `s32 PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(u32 count, u32* dc...`; "LBPPC_SPU_BARRIER: the frame's SPU jobs are done before it is shown."; LBPPC_SPU_BARRIER; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [3/3 lines]
- [x] L2333-2337 (+5 -0); in `s32 PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffersForWorkload(`; "LBPPC_GPU_SYNC_FLIP=1: the game continues only once the GPU processed the frame."; LBPPC_GPU_SYNC_FLIP; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [4/4 lines]

## `gpu/shadps4/core/libraries/kernel/equeue.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L24-29 (+6 -0); in `extern void KernelSignalRequest();`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/6 lines]
- [x] L33-43 (+11 -0); in `static constexpr auto HrTimerSpinlockThresholdNs = 1200000u;`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/7 lines]
- [x] L45-46 (+2 -4); in `EqueueInternal* GetEqueue(OrbisKernelEqueue eq) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L49-51 (+3 -0); in `EqueueInternal* GetEqueue(OrbisKernelEqueue eq) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [0/3 lines]
- [x] L53-55 (+3 -2); in `static void HrTimerCallback(OrbisKernelEqueue eq, const OrbisKernelEv...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [2/3 lines]
- [x] L60-63 (+4 -2); in `static void TimerCallback(OrbisKernelEqueue eq, const OrbisKernelEven...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [3/4 lines]
- [x] L66 (+1 -1); in `static void TimerCallback(OrbisKernelEqueue eq, const OrbisKernelEven...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]
- [x] L164-165 (+2 -0); in `bool EqueueInternal::ScheduleEvent(u64 id, s16 filter,`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: adapted (P3.1f handler takes the handle, re-applied on their ScheduleEvent) [0/2 lines]
- [x] L167-168 (+2 -1); in `bool EqueueInternal::ScheduleEvent(u64 id, s16 filter,`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: adapted (P3.1f handler takes the handle, re-applied on their ScheduleEvent) [2/2 lines]
- [x] L178 (+1 -1); in `bool EqueueInternal::ScheduleEvent(u64 id, s16 filter,`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: adapted (P3.1f handler takes the handle, re-applied on their ScheduleEvent) [1/1 lines]
- [x] L358 (+1 -1); in `s32 PS4_SYSV_ABI posix_kqueue() {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [0/1 lines]
- [x] L381-382 (+2 -1); in `s32 PS4_SYSV_ABI posix_kevent(s32 handle, OrbisKernelEvent* changelis...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] after L385 (deleted base L361-361) (+0 -1); in `s32 PS4_SYSV_ABI posix_kevent(s32 handle, OrbisKernelEvent* changelis...` — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [deleted lines still gone]
- [x] L469 (+1 -1); in `int PS4_SYSV_ABI sceKernelCreateEqueue(OrbisKernelEqueue* eq, const c...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [0/1 lines]
- [x] L476-484 (+9 -2); in `int PS4_SYSV_ABI sceKernelDeleteEqueue(OrbisKernelEqueue eq) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [3/7 lines]
- [x] L486-487 (+2 -3); in `int PS4_SYSV_ABI sceKernelDeleteEqueue(OrbisKernelEqueue eq) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [0/2 lines]
- [x] L494-495 (+2 -1); in `int PS4_SYSV_ABI sceKernelWaitEqueue(OrbisKernelEqueue eq, OrbisKerne...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] after L498 (deleted base L468-469) (+0 -2); in `int PS4_SYSV_ABI sceKernelWaitEqueue(OrbisKernelEqueue eq, OrbisKerne...` — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [deleted lines still gone]
- [x] L522-523 (+2 -1); in `s32 PS4_SYSV_ABI sceKernelAddHRTimerEvent(OrbisKernelEqueue eq, int i...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] after L545 (deleted base L516-516) (+0 -1); in `s32 PS4_SYSV_ABI sceKernelAddHRTimerEvent(OrbisKernelEqueue eq, int i...` — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [deleted lines still gone]
- [x] L557-558 (+2 -1); in `int PS4_SYSV_ABI sceKernelDeleteHRTimerEvent(OrbisKernelEqueue eq, in...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] after L561 (deleted base L532-532) (+0 -1); in `int PS4_SYSV_ABI sceKernelDeleteHRTimerEvent(OrbisKernelEqueue eq, in...` — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [deleted lines still gone]
- [x] L573-574 (+2 -1); in `int PS4_SYSV_ABI sceKernelAddTimerEvent(OrbisKernelEqueue eq, int id,...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] after L585 (deleted base L556-556) (+0 -1); in `int PS4_SYSV_ABI sceKernelAddTimerEvent(OrbisKernelEqueue eq, int id,...` — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [deleted lines still gone]
- [x] L593-594 (+2 -1); in `int PS4_SYSV_ABI sceKernelDeleteTimerEvent(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L598 (+1 -1); in `int PS4_SYSV_ABI sceKernelDeleteTimerEvent(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]
- [x] L604-605 (+2 -1); in `int PS4_SYSV_ABI sceKernelAddUserEvent(OrbisKernelEqueue eq, int id) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L617 (+1 -1); in `int PS4_SYSV_ABI sceKernelAddUserEvent(OrbisKernelEqueue eq, int id) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]
- [x] L621-622 (+2 -1); in `int PS4_SYSV_ABI sceKernelAddUserEventEdge(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L634 (+1 -1); in `int PS4_SYSV_ABI sceKernelAddUserEventEdge(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]
- [x] L647-648 (+2 -1); in `int PS4_SYSV_ABI sceKernelTriggerUserEvent(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L652 (+1 -1); in `int PS4_SYSV_ABI sceKernelTriggerUserEvent(OrbisKernelEqueue eq, int ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]
- [x] L659-660 (+2 -1); in `int PS4_SYSV_ABI sceKernelDeleteUserEvent(OrbisKernelEqueue eq, int i...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/2 lines]
- [x] L664 (+1 -1); in `int PS4_SYSV_ABI sceKernelDeleteUserEvent(OrbisKernelEqueue eq, int i...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 17: their kqueues_mutex + shared_ptr queues (sgdc3 403d8d4) replace our lock; our handler-captures-handle fix (P3.1f) re-applied on theirs) [1/1 lines]

## `gpu/shadps4/core/libraries/videoout/driver.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L15 (+1 -0); commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L31-32 (+2 -0); commits 8c4bdfb (Input: mouse support off for 0.1.0) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L305-306 (+2 -0); in `void VideoOutDriver::Flip(const Request& req) {`; "the mouse as the touchpad moves once a game frame"; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...), 8c4bdfb (Input: mouse support off for 0.1.0) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L321-346 (+26 -25); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [25/25 lines]
- [x] L348-352 (+5 -10); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]
- [x] L358-365 (+8 -17); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [8/8 lines]
- [x] L367-420 (+54 -15); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [49/49 lines]
- [x] L422-426 (+5 -12); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]
- [x] L428 (+1 -15); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L430 (+1 -3); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L440-444 (+5 -9); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]
- [x] L455-457 (+3 -3); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [3/3 lines]
- [x] L459-460 (+2 -2); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L483 (+1 -0); in `void VideoOutDriver::Flip(const Request& req) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]

## `gpu/shadps4/core/libraries/videoout/video_out.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L148-153 (+6 -0); in `s32 PS4_SYSV_ABI sceVideoOutSetFlipRate(s32 handle, s32 rate) {`; "LBPPC_FLIP_RATE overrides the game's flip rate (0 = every vblank, 1 = every other)."; LBPPC_FLIP_RATE; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]
- [x] L544-552 (+9 -0); in `void RegisterLib(Core::Loader::SymbolsResolver* sym) {`; "the main port's flip rate set by the loader (LBPPC_UNCAP_TRIGGER: 60 FPS after a level loaded)."; LBPPC_UNCAP_TRIGGER; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]

## `gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv.cpp`

changed by us; changed by them: merge. Tests naming it: test_motion_shaders.cpp.

- [x] L4 (+1 -0); commits 47f90da (Geometry shaders within NVIDIA's limits: no more device lost) — G1: kept [1/1 lines]
- [x] L439-448 (+10 -4); in `void DefineEntryPoint(const Info& info, EmitContext& ctx, Id main) {`; "within maxGeometryTotalOutputComponents (EmitContext::DefineInputs: a larger"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...), 47f90da (Geometry shaders within NVIDIA's limits: no more device lost) — G1: kept [9/9 lines]

## `gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_special.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L239-268 (+30 -0); in `void EmitEmitVertex(EmitContext& ctx) {`; "a geometry shader split over invocations (EmitContext::DefineInputs): this invocation"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [27/27 lines]
- [x] L270-273 (+4 -0); in `void EmitEmitVertex(EmitContext& ctx) {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [4/4 lines]
- [x] L278-280 (+3 -0); in `void EmitEmitPrimitive(EmitContext& ctx) {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [2/2 lines]

## `gpu/shadps4/shader_recompiler/backend/spirv/spirv_emit_context.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L526-532 (+7 -0); in `void EmitContext::DefineInputs() {`; "only the parameters the shader reads. All of them (31 for an LBP3 shader) went"; commits 47f90da (Geometry shaders within NVIDIA's limits: no more device lost) — G1: kept [6/6 lines]
- [x] L534-537 (+4 -0); in `void EmitContext::DefineInputs() {`; commits 47f90da (Geometry shaders within NVIDIA's limits: no more device lost) — G1: kept [2/2 lines]
- [x] L544-575 (+32 -0); in `void EmitContext::DefineInputs() {`; "maxGeometryTotalOutputComponents is 1024 on NVIDIA (the least Vulkan guarantees);"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [30/30 lines]

## `gpu/shadps4/shader_recompiler/backend/spirv/spirv_emit_context.h`

changed by us; changed by them: merge. No test names it.

- [x] L293-301 (+9 -0); in `public:`; "a geometry shader over maxGeometryTotalOutputComponents runs as gs_invocations"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [9/9 lines]

## `gpu/shadps4/shader_recompiler/frontend/fetch_shader.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L56-58 (+3 -0); in `std::optional<FetchShaderData> ParseFetchShader(const Shader::Info& i...`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: adapted [1/2 lines]

## `gpu/shadps4/shader_recompiler/frontend/fetch_shader.h`

changed by us; changed by them: merge. No test names it.

- [x] L6-7 (+2 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [2/2 lines]
- [x] L9 (+1 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L42-47 (+6 -2); in `struct VertexAttribute {`; "the V# as the game's memory holds it, or, while the first-start shader build"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: adapted [3/5 lines]
- [x] L82-105 (+24 -0); in `std::optional<FetchShaderData> ParseFetchShader(const Shader::Info& i...`; "the first-start shader build (vk_pipeline_serialization.cpp) translates a recorded shader"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [16/16 lines]

## `gpu/shadps4/shader_recompiler/info.h`

changed by us; changed by them: merge. Tests naming it: test_srt_walker.cpp.

- [x] L256-260 (+5 -0); in `struct Info : InfoPersistent {`; "set while the first-start shader build translates a recorded shader: no game memory"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [4/4 lines]
- [x] L262-268 (+7 -0); in `struct Info : InfoPersistent {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [5/5 lines]

## `gpu/shadps4/shader_recompiler/recompiler.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L80-106 (+27 -0); in `IR::Program TranslateProgram(const std::span<const u32>& code, Pools&...`; "LBPPC_OP_CENSUS=<file of program hashes> prints, for each listed program as it is"; #43; LBPPC_OP_CENSUS; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [21/21 lines]

## `gpu/shadps4/video_core/amdgpu/liverpool.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L4 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]
- [x] L32-38 (+7 -0); "LBPPC_PARTICLE_LOG: how deep the graphics stream is in debug-marker scopes whose name"; #43; LBPPC_PARTICLE_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [6/6 lines]
- [x] L354-397 (+44 -0); in `void RunWriteData(Vulkan::Rasterizer& rasterizer, const u8* data) {`; "LBPPC_KNOB_FILE names a text file read twice a second while the game runs: "zpass_step=<hex>" sets"; #9 #32; LBPPC_KNOB_FILE; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [34/34 lines]
- [x] L876-894 (+19 -0); in `Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [17/17 lines]
- [x] L915-920 (+6 -0); in `Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [4/4 lines]
- [x] L1240-1247 (+8 -1); in `Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, ...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [7/7 lines]
- [x] L1468 (+1 -1); in `Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, ...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [1/1 lines]
- [x] L1478-1482 (+5 -0); in `Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, ...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [5/5 lines]
- [x] L1548-1571 (+24 -0); in `Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u...`; "LBPPC_DISPATCH_LOG: the compute queue's packets (opcode numbers), the first 300"; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [18/18 lines]
- [x] L1577-1601 (+25 -0); in `Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u...`; "a long NOP in a compute IB: what the same words hold 2 IBs later."; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [20/20 lines]
- [x] L1719-1731 (+13 -0); in `Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u...`; "LBPPC_DISPATCH_LOG counts the compute queue's dispatches."; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [10/10 lines]
- [x] L1792-1805 (+14 -0); in `Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u...`; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [11/11 lines]

## `gpu/shadps4/video_core/amdgpu/pm4_cmds.h`

changed by us; changed by them: merge. No test names it.

- [x] L6-7 (+2 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L346-359 (+14 -1); in `static u64 GetGpuClock64() {`; "LBPPC_GPU_CLOCK_MHZ=<n>: the end-of-pipe timestamp (select 3) counts at"; #43; LBPPC_GPU_CLOCK_MHZ; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [13/13 lines]
- [x] L498-502 (+5 -0); in `struct PM4CmdEventWriteEop {`; "said once, where the game asks for GPU timestamps."; #43; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [4/4 lines]
- [x] L507-510 (+4 -0); in `struct PM4CmdEventWriteEop {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [3/3 lines]
- [x] L990-993 (+4 -0); in `struct PM4CmdReleaseMem {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [3/3 lines]
- [x] L998-1001 (+4 -0); in `struct PM4CmdReleaseMem {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [3/3 lines]

## `gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L205-256 (+52 -0); in `void BufferCache::ExtendWriteFault(VAddr device_addr) {`; "every 5 s, the guest writes and reads that had to wait for GPU-written data to be"; LBPPC_PROFILE; commits 01f3b88 (GPU readbacks for guest writes: logged, and skipped with a ...) — G1: kept [43/43 lines]
- [x] L259 (+1 -0); in `void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_wri...`; commits 01f3b88 (GPU readbacks for guest writes: logged, and skipped with a ...) — G1: kept [1/1 lines]
- [x] L272-285 (+14 -1); in `void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_wri...`; "LBPPC_WRITE_FAULT_NO_READBACK=1 (test): a guest write into GPU-written memory takes the"; LBPPC_WRITE_FAULT_NO_READBACK; commits 01f3b88 (GPU readbacks for guest writes: logged, and skipped with a ...) — G1: kept [11/12 lines]
- [x] L289-292 (+4 -0); in `void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_wri...`; commits 01f3b88 (GPU readbacks for guest writes: logged, and skipped with a ...) — G1: kept [4/4 lines]
- [x] L297-298 (+2 -0); in `void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_wri...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [2/2 lines]
- [x] L335-344 (+10 -0); in `void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_ad...`; "LBPPC_NO_DOWNLOAD=1 keeps GPU-written data out of guest memory."; LBPPC_NO_DOWNLOAD; commits 47f90da (Geometry shaders within NVIDIA's limits: no more device lost) — G1: kept [8/8 lines]
- [x] L804-815 (+12 -0); in `bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAd...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [9/9 lines]
- [x] L822 (+1 -1); in `bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAd...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L839-846 (+8 -2); in `bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAd...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [6/6 lines]
- [x] L848-849 (+2 -0); in `bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAd...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [2/2 lines]
- [x] L851-871 (+21 -2); in `bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAd...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [16/16 lines]

## `gpu/shadps4/video_core/buffer_cache/buffer_cache.h`

changed by us; changed by them: merge. No test names it.

- [x] L40 (+1 -0); in `class TextureCache;`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L136-140 (+5 -0); in `public:`; ":BufferWriteImageSync): before a shader writes [device_addr, +size) as a buffer,"; toggles BufferWriteImageSync; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [4/4 lines]
- [x] L142-145 (+4 -0); in `private:`; "copies of each mip of the image for TileImage / DownloadImage, at offsets from its start."; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [3/3 lines]

## `gpu/shadps4/video_core/cache_storage.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L405-425 (+21 -0); in `void DataBase::Clear() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [13/13 lines]

## `gpu/shadps4/video_core/cache_storage.h`

changed by us; changed by them: merge. No test names it.

- [x] L46-49 (+4 -0); in `public:`; "waits until every Save so far is written (the first-start shader build saves"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [3/3 lines]

## `gpu/shadps4/video_core/page_manager.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L118 (+1 -1); in `struct PageManager::Impl {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/liverpool_to_vk.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L128-136 (+9 -0); in `vk::PrimitiveTopology PrimitiveType(AmdGpu::PrimitiveType type) {`; #74; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: theirs (row 18: their LineLoop as LineStrip (same mapping, no warning)) [2/8 lines]
- [x] after L866 (deleted base L858-858) (+0 -1); in `vk::ClearValue ColorBufferClearValue(const AmdGpu::ColorBuffer& color...` — G1: kept [deleted lines still gone]
- [x] L868-871 (+4 -0); in `vk::ClearValue ColorBufferClearValue(const AmdGpu::ColorBuffer& color...`; "CB_COLORn_CLEAR_WORD is already in memory layout, like fragment exports and CPU"; commits dc5468e (VideoCore: Stop swizzling the colour-buffer clear value) — G1: kept [4/4 lines]

## `gpu/shadps4/video_core/renderer_vulkan/ui_composition.h`

changed by us; changed by them: merge. Tests naming it: test_ui_composition.cpp, test_ui_composition_sharp.cpp.

- [x] L42 (+1 -1); in `inline bool ViewportIs(float width, float height, float target_width,...`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (ours (Sharp UI, GPL-3.0 Lantern Engine part) kept; they removed Sharp UI) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_camera_motion.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L227-228 (+2 -1); in `float CameraMotion::FarPlane(float fallback) const noexcept {`; "LBP3's zs is slightly above 1 (near 20, far 100000); zo / (1 - zs) holds as well."; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [2/2 lines]
- [x] L324-342 (+19 -0); in `void CameraMotion::OnConstants(const float* data) {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [15/15 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_camera_motion.h`

changed by us; changed by them: merge. No test names it.

- [x] L83-88 (+6 -0); in `public:`; "a camera found another way (LbpCamera): world to view and back (3x4 rows), the"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [5/5 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_compute_pipeline.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L6 (+1 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L110-111 (+2 -0); in `ComputePipeline::ComputePipeline(const Instance& instance, Scheduler&...`; "named in the log if the driver's compiler crashes during this call (BbCompileLog)."; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L114 (+1 -0); in `ComputePipeline::ComputePipeline(const Instance& instance, Scheduler&...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_dlss.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L33-34 (+2 -1); in `namespace {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L116-118 (+3 -0); in `Dlss::Dlss() : impl{std::make_unique<Impl>()} {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L125 (+1 -1); in `Dlss::Dlss() : impl{std::make_unique<Impl>()} {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L201 (+1 -1); in `void Dlss::Initialize(vk::Instance instance, vk::PhysicalDevice physi...`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L268-271 (+4 -0); in `bool Dlss::HasFrameGen(const FrameGenDesc& desc) const {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L366-368 (+3 -0); in `bool Dlss::HasFrameGen(const FrameGenDesc&) const {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_dlss.h`

changed by us; changed by them: merge. No test names it.

- [x] L5 (+1 -1); commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L94-95 (+2 -0); in `public:`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_frame_capture.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L22 (+1 -0); in `struct Target {`; #9 #32; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]
- [x] L61-62 (+2 -1); in `Target ToTarget(const VideoCore::ImageInfo& info) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [2/2 lines]
- [x] L69-73 (+5 -1); in `std::string Describe(const Target& t) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [4/4 lines]
- [x] L192-205 (+14 -0); in `void FrameCapture::BeginPass(const VideoCore::ImageInfo* const* color...`; "LBPPC_CAPTURE_SPAN=n records across n display buffer passes (LBP3 draws into the"; LBPPC_CAPTURE_SPAN; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [12/12 lines]
- [x] L207 (+1 -0); in `void FrameCapture::BeginPass(const VideoCore::ImageInfo* const* color...`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_frame_generation.cpp`

changed by us; changed by them: merge. Tests naming it: test_fg401_bridge.cpp.

- [x] L30-42 (+13 -0); in `namespace {`; "FSR 3.1 interpolates with its own optical flow alone: the motion vectors rebuilt from"; LBPPC_FSR3_GAME_MOTION; commits 611b2ce (FSR 3.1 frame generation: interpolate with its own optical ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [11/11 lines]
- [x] L147 (+1 -1); in `FrameGenerator::FrameGenerator(const Instance& instance_, Scheduler& ...`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L217 (+1 -0); in `void FrameGenerator::Release() {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L232-234 (+3 -0); in `void FrameGenerator::Release() {`; "NGX may wait for the device or use a queue; never while another thread submits or presents"; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [3/3 lines]
- [x] L247 (+1 -0); in `void FrameGenerator::Release() {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L483 (+1 -1); in `vk::ImageView FrameGenerator::Hudless(vk::Format format, vk::Extent2D...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L580-582 (+3 -0); in `u32 FrameGenerator::Generate(vk::CommandBuffer& cmdbuf, vk::Image col...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L685 (+1 -0); in `void FrameGenerator::DestroyFsr3() {`; "as for NGX in Release"; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L854-855 (+2 -2); in `u32 FrameGenerator::GenerateFsr3(vk::CommandBuffer cmdbuf, vk::Image ...`; commits 611b2ce (FSR 3.1 frame generation: interpolate with its own optical ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L918-922 (+5 -1); in `u32 FrameGenerator::GenerateDlss(vk::CommandBuffer cmdbuf, vk::Image ...`; "as in Release, NGX is not called while another thread submits or presents."; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...), 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]
- [x] L924-927 (+4 -1); in `u32 FrameGenerator::GenerateDlss(vk::CommandBuffer cmdbuf, vk::Image ...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...), 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]
- [x] L931-934 (+4 -0); in `u32 FrameGenerator::GenerateDlss(vk::CommandBuffer cmdbuf, vk::Image ...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_frame_generation.h`

changed by us; changed by them: merge. Tests naming it: test_fg401_bridge.cpp.

- [x] L64-69 (+6 -0); in `public:`; "a provider's context (DLSS Frame Generation, FSR 3.1) may exist: from the first frame generated"; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]
- [x] L171 (+1 -0); in `private:`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L8 (+1 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L107 (+1 -0); in `GraphicsPipeline::GraphicsPipeline(`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L455-456 (+2 -0); in `void GraphicsPipeline::Build(vk::PipelineCache pipeline_cache, const ...`; "named in the log if the driver's compiler crashes during this call (BbCompileLog)."; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L459-461 (+3 -0); in `void GraphicsPipeline::Build(vk::PipelineCache pipeline_cache, const ...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [3/3 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.h`

changed by us; changed by them: merge. No test names it.

- [x] L139-146 (+8 -0); in `private:`; "how it was made (bit 0: preloaded/listed, bit 1: built in the background),"; #68; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [7/7 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp`

changed by us; changed by them: merge. Tests naming it: test_camera_motion.cpp, test_fg401_bridge.cpp, test_fg401_stress.cpp, test_fg401_ui.cpp, test_fsr411_compare.cpp, test_fsr4vk.cpp, test_object_motion_cache.cpp, test_scene_resolution.cpp, test_taa_shader.cpp.

- [x] after L28 (deleted base L29-29) (+0 -1) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 deleted lines back]
- [x] L30 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_object_motion.cpp`

changed by us; changed by them: merge. Tests naming it: test_object_motion_cache.cpp.

- [x] L58 (+1 -1); in `ObjectMotion::ObjectMotion(const Instance& instance_, Scheduler& sche...`; BB_OBJECT_MOTION; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L5 (+1 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L7-8 (+2 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L293-295 (+3 -0); in `struct PipelineCache::BuildWorkers {`; "told after each build, for the GPU thread's short wait (WaitForBuild)."; #76; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [3/3 lines]
- [x] L302 (+1 -1); in `struct PipelineCache::BuildWorkers {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L316-317 (+2 -0); in `struct PipelineCache::BuildWorkers {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L324-326 (+3 -1); in `struct PipelineCache::BuildWorkers {`; "a pipeline the game is drawing with goes before the shader list's (built ahead of"; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [3/3 lines]
- [x] L329-333 (+5 -1); in `struct PipelineCache::BuildWorkers {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [3/3 lines]
- [x] L418-420 (+3 -0); in `bool AsyncPipelines() {`; "on unless BB_ASYNC_PIPELINES=0 (the launcher's setting). A cold first level froze for"; BB_ASYNC_PIPELINES; commits 951fb8d (0.1.3: sign-in codes, a verified server connection, connect...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [3/3 lines]
- [x] L423 (+1 -1); in `bool AsyncPipelines() {`; commits 951fb8d (0.1.3: sign-in codes, a verified server connection, connect...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L434-488 (+55 -0); in `const GraphicsPipeline* Usable(const GraphicsPipeline* pipeline) {`; "up to this much waiting per 33 ms (one game frame); 0: no waiting (skipped"; #76; LBPPC_PIPELINE_WAIT_MS; commits 06851b1 (Shader list recording: every player's game records what a s...), 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [42/42 lines]
- [x] L576 (+1 -1); in `void PipelineCache::CreateDriverCache() {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L681-683 (+3 -0); in `const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const Draw...`; "the shader list's pipelines a new program completed"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L694-717 (+24 -0); in `const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const Draw...`; "a pipeline kept unusable (empty, or built without a driver pipeline) skips its"; #68; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [22/22 lines]
- [x] L734 (+1 -1); in `const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const Draw...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L736-741 (+6 -0); in `const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const Draw...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [4/4 lines]
- [x] L766-823 (+58 -1); in `const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const Draw...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [43/43 lines]
- [x] L1184-1270 (+87 -0); in `bool PipelineCache::RefreshComputeKey() {`; #39; LBPPC_CONST_SCAN, LBPPC_RENDER_RES, LBPPC_SCREEN_CONSTANTS; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [68/68 lines]
- [x] L1280-1284 (+5 -0); in `vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Sha...`; "programs reading the GPU clock (s_memtime), by hash."; #43; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [4/4 lines]
- [x] L1296-1297 (+2 -1); in `vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Sha...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [2/2 lines]
- [x] L1357-1386 (+30 -0); in `PipelineCache::Result PipelineCache::GetProgram(PipelineSelection& se...`; "LBPPC_CONST_SCAN=1: each new program holding words equal to a 1080p screen"; LBPPC_CONST_SCAN; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...), 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [24/24 lines]
- [x] L1396 (+1 -0); in `PipelineCache::Result PipelineCache::GetProgram(PipelineSelection& se...`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L1438 (+1 -0); in `PipelineCache::Result PipelineCache::GetProgram(PipelineSelection& se...`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.h`

changed by us; changed by them: merge. No test names it.

- [x] L7 (+1 -0); commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L12 (+1 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L17 (+1 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [1/1 lines]
- [x] L85-91 (+7 -0); in `struct DrawIndirectParams {`; "some of LBP3's screen passes have the 1080p screen size (or the quarter-size"; #39; LBPPC_RENDER_RES; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [6/6 lines]
- [x] L226-248 (+23 -0); in `private:`; "the shader list shipped with LBPPC (pipelines recorded in play: their state and"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [21/21 lines]
- [x] L268-286 (+19 -0); in `private:`; "a pass whose pipeline stays unusable (building, or refused by the driver) is"; #68 #76; LBPPC_PIPELINE_WAIT_MS; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [18/18 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L9-10 (+2 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [2/2 lines]
- [x] L12-15 (+4 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [3/3 lines]
- [x] L19 (+1 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L22-23 (+2 -0); commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [2/2 lines]
- [x] L36 (+1 -1); in `namespace Serialization {`; "14, geometry shaders split over invocations"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: adapted (cache version bump: ShaderBinaryVersion 21, meta 10, key 8 (above both trees)) [0/1 lines]
- [x] L122-145 (+24 -0); in `void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_...`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [19/19 lines]
- [x] L176-182 (+7 -1); in `bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,`; "the stages of a pipeline are loaded in turn into one fetch shader slot, and the"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [5/6 lines]
- [x] L404-405 (+2 -0); in `bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, siz...`; "ScaleScreenConstants"; #39; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L409 (+1 -1); in `bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, siz...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [1/1 lines]
- [x] L427 (+1 -1); in `bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, siz...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [1/1 lines]
- [x] L438-1107 (+670 -0); in `bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, siz...`; "the shader list (tools/shader_list.py writes it), little-endian:"; BB_APP0, BB_APP0_UPDATE, BB_SHADER_LIST, BB_SHADER_LIST_DEBUG; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [511/514 lines]
- [x] L1135-1137 (+3 -0); in `void PipelineCache::WarmUp() {`; "a new cache (or one rebuilt below) no longer starts empty: the shader list fills it"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [3/3 lines]
- [x] L1141 (+1 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L1143 (+1 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L1151 (+1 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L1158 (+1 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L1163 (+1 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [1/1 lines]
- [x] L1171-1176 (+6 -1); in `void PipelineCache::WarmUp() {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [5/5 lines]
- [x] L1230-1251 (+22 -0); in `void PipelineCache::WarmUp() {`; "the shader list's permutations of programs the preload loaded go in at their"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [16/16 lines]
- [x] L1269-1273 (+5 -0); in `u32 PipelineCache::BuildPreloaded(std::vector<PreloadJob>& jobs) {`; "the launcher shows "Preparing shaders" from these lines (a fresh install builds"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [5/5 lines]
- [x] L1276-1279 (+4 -0); in `u32 PipelineCache::BuildPreloaded(std::vector<PreloadJob>& jobs) {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [3/3 lines]
- [x] L1319-1320 (+2 -0); in `u32 PipelineCache::BuildPreloaded(std::vector<PreloadJob>& jobs) {`; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept [2/2 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.h`

changed by us; changed by them: merge. No test names it.

- [x] L20-24 (+5 -0); in `void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_...`; "a vertex shader's attribute V#s as its translation read them from the game's memory,"; commits 06851b1 (Shader list recording: every player's game records what a s...) — G1: kept (file kept as ours for G1; their async compiler waits for A4) [5/5 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_platform.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L69-70 (+2 -0); in `vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::W...`; "the module's handle, as Vulkan requires (VUID-VkWin32SurfaceCreateInfoKHR-"; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [2/2 lines]
- [x] L72 (+1 -1); in `vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::W...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L130-137 (+8 -0); in `static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swa...`; "the whole frame into the 16:9 area its picture was laid out for, centred in the swapchain."; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [6/6 lines]
- [x] L693-707 (+15 -0); in `Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttri...`; "LBPPC_PILLARBOX=1 shows a frame without a 3D scene (movies, loading and boot screens) in a centred"; LBPPC_PILLARBOX, LBPPC_PILLARBOX_LOG; commits 69c780c (Ultrawide: no 16:9 squeeze of frames without a 3D scene by ...), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [14/14 lines]
- [x] L716 (+1 -0); in `Frame* Presenter::PrepareBlankFrame(bool present_thread) {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L810-836 (+27 -1); in `void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_...`; "LBPPC_FG_CYCLE=<seconds>: frame generation switched as from the menu every that many seconds,"; LBPPC_FG_CYCLE; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [24/24 lines]
- [x] L840-843 (+4 -0); in `void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_...`; "the old swapchain is destroyed after vkDeviceWaitIdle, which must not run while another thread"; #43; LBPPC_FG_CYCLE; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]
- [x] L1041-1044 (+4 -1); in `bool Presenter::PresentImage(Frame* frame, vk::Image image, bool last...`; "as for the frame generation switch"; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L1119-1122 (+4 -1); in `bool Presenter::PresentImage(Frame* frame, vk::Image image, bool last...`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_presenter.h`

changed by us; changed by them: merge. No test names it.

- [x] L57 (+1 -0); in `struct Frame {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L8 (+1 -0); commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]
- [x] L12 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]
- [x] L34-36 (+3 -0); #43; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L39-85 (+47 -0); in `namespace Vulkan {`; "LBPPC_DISPATCH_LOG=1 names each compute program's buffers ('b') and images ('i')"; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [37/37 lines]
- [x] L984-1001 (+18 -0); in `void Rasterizer::Draw(bool is_indexed, u32 index_offset, const Prepar...`; "LBPPC_DISPATCH_LOG also counts particle draws (non-indexed quad lists) every 10 s."; #43; LBPPC_DISPATCH_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [15/15 lines]
- [x] L1029-1070 (+42 -0); in `void Rasterizer::Draw(bool is_indexed, u32 index_offset, const Prepar...`; "LBPPC_SKIP_STAGES=tess,gs skips draws with tessellation or geometry stages."; LBPPC_SKIP_SHADERS, LBPPC_SKIP_STAGES; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...), 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [30/30 lines]
- [x] L1080 (+1 -0); in `void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const P...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L1086-1142 (+57 -0); in `void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const P...`; "LBPPC_PARTICLE_LOG (with BB_DRAW_PIPE=0, so the marker depth is this draw's): each"; #43; BB_DRAW_PIPE, LBPPC_PARTICLE_LOG; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [45/45 lines]
- [x] L1145 (+1 -1); in `void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const P...`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]
- [x] L1324-1371 (+48 -0); in `void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const P...`; "shader variants and clip state of the draw."; #9 #32; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [41/41 lines]
- [x] L1393-1395 (+3 -0); in `void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L1426 (+1 -0); in `void Rasterizer::DrawIndirectRecord(const GraphicsPipeline* pipeline,...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L1537 (+1 -0); in `void Rasterizer::DispatchRecord(const ComputePipeline* pipeline) {`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L1576-1578 (+3 -0); in `void Rasterizer::DispatchRecord(const ComputePipeline* pipeline) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L1613 (+1 -0); in `void Rasterizer::DispatchIndirectRecord(const ComputePipeline* pipeli...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L2035-2069 (+35 -0); in `void Rasterizer::ResolveVertexBuffers(const GraphicsPipeline* pipelin...`; "every draw's vertex streams, with their first values as guest memory holds them."; #9 #32; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [27/28 lines]
- [x] L2354-2437 (+84 -0); in `bool Rasterizer::IsComputeImageClear(const Pipeline* pipeline) {`; "a 4x4 perspective projection, in rows (row 3 is"; LBPPC_CAMERA_SCAN; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [62/62 lines]
- [x] L2452-2460 (+9 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; LBPPC_CAMERA_SCAN; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [7/7 lines]
- [x] L2522-2561 (+40 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; "LBPPC_CAMERA_SCAN=1 logs vertex shader constant buffers holding a"; LBPPC_CAMERA_SCAN, LBPPC_CONST_SCAN; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...), 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [34/34 lines]
- [x] L2580-2584 (+5 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [4/4 lines]
- [x] L2593-2600 (+8 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; "a write over images' memory reaches them (BbToggle::BufferWriteImageSync): what"; toggles BufferWriteImageSync, Disabled; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [7/7 lines]
- [x] L2603-2606 (+4 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [3/3 lines]
- [x] L2616-2634 (+19 -1); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; "LBP3 overwrites render targets' memory with a compute shader that binds no images (run.py)."; LBPPC_NO_BUFFER_IMAGE_INVALIDATE; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...), 0b30953 (Fix orange flares: apply LBP3's compute clears to additive ...), 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [16/16 lines]
- [x] L2653-2673 (+21 -0); in `void Rasterizer::BindBuffers(const Shader::Info& stage, const Prepare...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [17/17 lines]
- [x] L2783-2808 (+26 -0); in `void Rasterizer::BindTextures(const Shader::Info& stage, const Prepar...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [23/23 lines]
- [x] L2824-2833 (+10 -0); in `void Rasterizer::BindTextures(const Shader::Info& stage, const Prepar...`; "with BB_SCENE_DEBUG_ALL, every image each pass reads (size, address)."; BB_SCENE_DEBUG_ALL; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [9/9 lines]
- [x] L3260-3262 (+3 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; "BB_SCENE_DEBUG_ALL=1 lists every pass of that frame (the UI's too), with its viewport."; BB_SCENE_DEBUG_ALL; commits c684b5d (Pass log: BB_SCENE_DEBUG_ALL=1 lists every pass of the fram...) — G1: kept [3/3 lines]
- [x] L3265-3267 (+3 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits c684b5d (Pass log: BB_SCENE_DEBUG_ALL=1 lists every pass of the fram...) — G1: kept [3/3 lines]
- [x] L3271-3273 (+3 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits c684b5d (Pass log: BB_SCENE_DEBUG_ALL=1 lists every pass of the fram...) — G1: kept [3/3 lines]
- [x] L3296 (+1 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [1/1 lines]
- [x] L3298-3299 (+2 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L3348-3421 (+74 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; "a compute clear counts only for a target whose next draw adds to it, where a lost clear piles up"; #43; LBPPC_WATCH_ADDR; toggles Disabled, TargetClears; commits 0b30953 (Fix orange flares: apply LBP3's compute clears to additive ...), 9676ef3 (Rendering: buffer writes reach the images in that memory, a...), 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [65/65 lines]
- [x] L3452 (+1 -1); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits 0b30953 (Fix orange flares: apply LBP3's compute clears to additive ...) — G1: kept [1/1 lines]
- [x] L3526 (+1 -0); in `RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pi...`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.h`

changed by us; changed by them: merge. No test names it.

- [x] L7-9 (+3 -0); commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...), 0b30953 (Fix orange flares: apply LBP3's compute clears to additive ...) — G1: kept [3/3 lines]
- [x] L16 (+1 -0); commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]
- [x] L170-175 (+6 -0); in `public:`; "whether a pass with a depth buffer (a 3D scene) was drawn since the last call. LBP3's movies,"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [4/4 lines]
- [x] L266 (+1 -0); in `private:`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [1/1 lines]
- [x] L357-360 (+4 -0); in `private:`; "LBP3's camera (lbp_camera.h)"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [4/4 lines]
- [x] L525-542 (+18 -0); in `private:`; "render targets a compute shader wrote over, by address: the shader and the size it wrote."; toggles BufferWriteImageSync; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [15/15 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp`

changed by us; changed by them: merge. Tests naming it: test_scene_resolution.cpp.

- [x] L14 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]
- [x] L259 (+1 -1); in `void Runtime::UploadImage(VideoCore::Image* dst, const VideoCore::Buf...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L390 (+1 -0); in `void Runtime::CopyImage(VideoCore::Image* src, VideoCore::Image* dst)...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L453 (+1 -0); in `void Runtime::CopyImageWithBuffer(VideoCore::Image* src, VideoCore::I...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L508-572 (+65 -0); in `void Runtime::CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...), d04c7d9 (), c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [52/52 lines]
- [x] L653 (+1 -0); in `void Runtime::CopyDepthStencil(VideoCore::Image* src, VideoCore::Imag...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L725 (+1 -0); in `void Runtime::ResolveImage(VideoCore::Image* src, VideoCore::Image* d...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L753 (+1 -0); in `void Runtime::ClearImage(VideoCore::Image* dst, const VideoCore::Subr...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_runtime.h`

changed by us; changed by them: merge. Tests naming it: test_scene_resolution.cpp.

- [x] L78-82 (+5 -0); in `public:`; "the whole of src (one mip, one layer) into dst's first mip and layer, starting at row dst_y."; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [5/5 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp`

changed by us; changed by them: merge. Tests naming it: test_camera_motion.cpp, test_fg401_bridge.cpp, test_fg401_stress.cpp, test_fg401_ui.cpp, test_fsr411_compare.cpp, test_fsr4vk.cpp, test_object_motion_cache.cpp, test_scene_resolution.cpp, test_taa_shader.cpp.

- [x] L341 (+1 -1); in `void Scheduler::Flush() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location waits; our BB_FRAME_STATS wait sites fed from it) [0/1 lines]
- [x] L346 (+1 -1); in `void Scheduler::Finish() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location waits; our BB_FRAME_STATS wait sites fed from it) [0/1 lines]
- [x] L349 (+1 -1); in `void Scheduler::Finish() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location waits; our BB_FRAME_STATS wait sites fed from it) [0/1 lines]
- [x] L352 (+1 -1); in `void Scheduler::WaitSubmitted() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location waits; our BB_FRAME_STATS wait sites fed from it) [0/1 lines]
- [x] L356 (+1 -1); in `void Scheduler::WaitSubmitted() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location waits; our BB_FRAME_STATS wait sites fed from it) [0/1 lines]
- [x] L363-367 (+5 -0); in `void Scheduler::Wait(u64 tick) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted [1/3 lines]
- [x] L369-372 (+4 -0); in `void Scheduler::Wait(u64 tick) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted [2/4 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h`

changed by us; changed by them: merge. Tests naming it: test_camera_motion.cpp, test_fg401_bridge.cpp, test_fg401_stress.cpp, test_fg401_ui.cpp, test_fsr411_compare.cpp, test_fsr4vk.cpp, test_object_motion_cache.cpp, test_scene_resolution.cpp, test_taa_shader.cpp.

- [x] L687 (+1 -1); in `public:`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location signature) [0/1 lines]
- [x] L699 (+1 -1); in `public:`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted (their source_location signature) [0/1 lines]
- [x] L701-703 (+3 -2); in `public:`; BB_FRAME_STATS; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: adapted [1/3 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L6 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L8 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L18 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L20-26 (+7 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [7/7 lines]
- [x] L35-190 (+156 -0); in `static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {`; "presenting without a Vulkan swapchain (Swapchain::StartHostPresent, below)."; LBPPC_DXGI_MODEL, LBPPC_SWAPCHAIN_REFUSE; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [127/127 lines]
- [x] L202-205 (+4 -1); in `Swapchain::~Swapchain() {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [3/3 lines]
- [x] L215-226 (+12 -0); in `void Swapchain::Create(u32 width_, u32 height_) {`; "LBPPC_PRESENT=dxgi or gdi (test): present without a Vulkan swapchain from the start."; LBPPC_PRESENT; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [7/7 lines]
- [x] L259-271 (+13 -3); in `void Swapchain::Create(u32 width_, u32 height_) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [9/9 lines]
- [x] L277-382 (+106 -0); in `void Swapchain::Create(u32 width_, u32 height_) {`; "the semaphores are per image of this swapchain. Frame generation switched off takes it from 4 images"; #43; LBPPC_FG_CYCLE, LBPPC_SWAPCHAIN_REFUSE; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...), d04c7d9 (), c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [87/87 lines]
- [x] L392 (+1 -1); in `void Swapchain::SetHDR(bool hdr) {`; "no HDR without a Vulkan swapchain"; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L409-411 (+3 -0); in `bool Swapchain::AcquireNextImage() {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L437-439 (+3 -0); in `bool Swapchain::Present(vk::Queue queue, u64 present_id) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L503-514 (+12 -0); in `void Swapchain::FindPresentFormat() {`; "a plain sRGB colour space first. With VK_EXT_swapchain_colorspace a driver also lists"; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [8/8 lines]
- [x] L616-618 (+3 -0); in `void Swapchain::Destroy() {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L695-944 (+250 -0); in `void Swapchain::SetupImages() {`; "presenting without a Vulkan swapchain. AMD's Windows 10 driver refused every swapchain on some PCs"; LBPPC_PRESENT; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [208/208 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.h`

changed by us; changed by them: merge. No test names it.

- [x] L6 (+1 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L114-124 (+11 -0); in `private:`; "a swapchain the driver accepts after it refused 'info' (more conservative ones in turn)"; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [10/10 lines]
- [x] L157 (+1 -0); in `private:`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_temporal_upscaler.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L173 (+1 -1); in `TemporalUpscaler::TemporalUpscaler(const Instance& instance_, Schedul...`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L318 (+1 -1); in `bool TemporalUpscaler::OnFrameStart() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [1/1 lines]
- [x] L320-321 (+2 -0); in `bool TemporalUpscaler::OnFrameStart() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L1348-1357 (+10 -0); in `void TemporalUpscaler::Run() {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [5/5 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_temporal_upscaler.h`

changed by us; changed by them: merge. No test names it.

- [x] L75-79 (+5 -0); in `public:`; "frame generation's inputs for a game without the upscaler's trigger (LBP3): the"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]

## `gpu/shadps4/video_core/texture_cache/image.cpp`

changed by us; changed by them: merge. Tests naming it: test_camera_motion.cpp, test_fg401_bridge.cpp, test_fg401_stress.cpp, test_fg401_ui.cpp, test_fsr411_compare.cpp, test_fsr4vk.cpp, test_taa_shader.cpp.

- [x] L365-369 (+5 -0); in `void Image::GetBarriers(Barriers& barriers, vk::ImageLayout dst_layou...`; "a volume has one array layer; a range from a 2D array view of its depth slices would"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [4/4 lines]

## `gpu/shadps4/video_core/texture_cache/image.h`

changed by us; changed by them: merge. Tests naming it: test_camera_motion.cpp, test_fg401_bridge.cpp, test_fg401_stress.cpp, test_fg401_ui.cpp, test_fsr411_compare.cpp, test_fsr4vk.cpp, test_taa_shader.cpp.

- [x] L5 (+1 -0); commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L38-40 (+3 -0); in `enum ImageFlagBits : u32 {`; "the GPU has drawn into the image since its data was last in the buffer cache"; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: adapted [1/3 lines]
- [x] L42-43 (+2 -0); in `enum ImageFlagBits : u32 {`; "uploads of images marked GpuDirty (reloads after buffer writes), for the Image sync log."; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [2/2 lines]
- [x] L127-134 (+8 -0); in `struct Image {`; "the GPU writes the image from now on (target, storage image, copy, clear): its data is no"; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [6/6 lines]
- [x] L185-187 (+3 -0); in `public:`; "order of the last binding that let the GPU write the image (NotInBuffer), so images"; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [3/3 lines]

## `gpu/shadps4/video_core/texture_cache/image_view.cpp`

changed by us; changed by them: merge. No test names it.

- [x] L92-100 (+9 -0); in `ImageViewInfo::ImageViewInfo(const AmdGpu::DepthBuffer& depth_buffer,...`; BB_MODULE_BASE; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...), 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [9/9 lines]
- [x] L128-145 (+18 -0); in `ImageView::ImageView(const Vulkan::Instance& instance, const ImageVie...`; "a colour format over a depth image that reached here anyway (the texture cache"; BB_MODULE_BASE; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...), c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [15/15 lines]

## `gpu/shadps4/video_core/texture_cache/texture_cache.cpp`

changed by us; changed by them: merge. Tests naming it: test_vram_warning.cpp.

- [x] L6 (+1 -0); commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)) — G1: kept [1/1 lines]
- [x] L8-10 (+3 -0); commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [3/3 lines]
- [x] after L14 (deleted base L11-11) (+0 -1) — G1: kept [deleted lines still gone]
- [x] L26-27 (+2 -0); commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)), 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [2/2 lines]
- [x] L36-38 (+3 -0); #43; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [2/2 lines]
- [x] L50-51 (+2 -1); in `TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan:...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: adapted [1/2 lines]
- [x] L138-177 (+40 -0); in `void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {`; "LBPPC_DISPATCH_LOG: a downloaded volume's bytes (zero count, channel means)."; #43; BB_WATCH_ADDR, BB_WATCH_RW, LBPPC_DISPATCH_LOG, LBPPC_VOLUME_TRAP, LBPPC_VOLUME_WATCH, LBPPC_WIND_TEST; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: kept [35/35 lines]
- [x] L252-281 (+30 -0); in `void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [17/17 lines]
- [x] L313-318 (+6 -0); in `ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_...`; "a colour texture over a depth image in a format no depth or stencil view can take"; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [6/6 lines]
- [x] L397-418 (+22 -0); in `std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const Imag...`; "a 2D colour target at a volume's address renders into its depth slices (LBP3's"; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [19/19 lines]
- [x] L624-644 (+21 -0); in `std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const Imag...`; "LBPPC_WATCH_ADDR=<hex>: each distinct use of an image at that address (by image"; #9 #32; LBPPC_WATCH_ADDR; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [15/15 lines]
- [x] L673-681 (+9 -1); in `static void ClampViewRange(TextureCache::ImageDesc& desc, const Image...`; "a 2D view of a volume (a render target drawn into one depth slice, as LBP3's"; #9 #32; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [9/9 lines]
- [x] L738-740 (+3 -0); in `ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {`; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [2/2 lines]
- [x] L778-784 (+7 -0); in `ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {`; "a depth image is no match for a colour format that no depth or stencil view can"; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [5/5 lines]
- [x] L812-831 (+20 -1); in `ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {`; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: theirs (their F44 VolumeServesSliceTargets + stale volume rebuild decide the 3D-vs-2D overlap; our resolve log dropped; our ClampViewRange kept (LBPPC_VIEW_CLAMP=0 for A3)) [2/19 lines]
- [x] L845-848 (+4 -0); in `ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {`; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [3/3 lines]
- [x] L909-965 (+57 -0); in `ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, ...`; "LBP3 draws its lights into 16 colour targets of 512x256, back to back in memory, and then samples that"; #9 #32; toggles Disabled, StackedTargets; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [39/39 lines]
- [x] L969-977 (+9 -0); in `ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDes...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...), 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [7/7 lines]
- [x] L979-985 (+7 -0); in `ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDes...`; LBPPC_TEX_LOG; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [6/6 lines]
- [x] L987 (+1 -0); in `ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDes...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L989 (+1 -0); in `ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDes...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [1/1 lines]
- [x] L997-1050 (+54 -0); in `ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDes...`; "the file LBPPC_TEX_DUMP_TRIGGER names what to dump: hex addresses (comma or space separated),"; BB_DUMP_DIR, LBPPC_TEX_DUMP_TRIGGER; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [46/46 lines]
- [x] L1070-1085 (+16 -0); in `ImageView& TextureCache::FindRenderTarget(ImageId image_id, const Ima...`; "LBPPC_TEX_LOG: each render target the first time it is bound."; LBPPC_TEX_LOG; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...), 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: kept [13/13 lines]
- [x] L1087-1089 (+3 -1); in `ImageView& TextureCache::FindRenderTarget(ImageId image_id, const Ima...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...), c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [3/3 lines]
- [x] L1115 (+1 -0); in `ImageView& TextureCache::FindDepthTarget(ImageId image_id, const Imag...`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [1/1 lines]
- [x] L1128 (+1 -1); in `ImageView& TextureCache::FindDepthTarget(ImageId image_id, const Imag...`; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...) — G1: theirs (their AssociateStencil + stencil alias colour copies (sgdc3) replace our 8-bit stencil plane rule; R1 checks the 270k-image and device-lost cases) [0/1 lines]
- [x] L1130-1135 (+6 -0); in `ImageView& TextureCache::FindDepthTarget(ImageId image_id, const Imag...`; "only an 8-bit image at a stencil address of its own is a stencil plane. LBP3's"; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: theirs (their AssociateStencil + stencil alias colour copies (sgdc3) replace our 8-bit stencil plane rule; R1 checks the 270k-image and device-lost cases) [0/6 lines]
- [x] L1138-1141 (+4 -1); in `ImageView& TextureCache::FindDepthTarget(ImageId image_id, const Imag...`; commits 181ad0e (LBP3's depth buffer read as colour: a copy, not an invalid ...), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: theirs (their AssociateStencil (re-looks the depth image up after Insert)) [0/4 lines]
- [x] after L1171 (deleted base L846-850) (+0 -5); in `void TextureCache::RefreshImage(Image& image) {` — G1: kept [deleted lines still gone]
- [x] L1188-1191 (+4 -0); in `void TextureCache::RefreshImage(Image& image) {`; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [3/3 lines]
- [x] L1218-1221 (+4 -1); in `void TextureCache::RefreshImage(Image& image) {`; "not for a reload from the buffer cache (GpuDirty): the GPU's write left guest"; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [4/4 lines]
- [x] L1251-1319 (+69 -0); in `void TextureCache::RefreshImage(Image& image) {`; "LBPPC_TEX_SKIP=WxH:format: textures of that size and format are not uploaded (they stay"; LBPPC_TEX_LOG, LBPPC_TEX_SKIP; commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)), 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept [55/55 lines]
- [x] L1330-1364 (+35 -0); in `void TextureCache::RefreshImage(Image& image) {`; "LBPPC_KEY_DUMP_DIR=dir: each icon sheet's first mip as uploaded (untiled BC3), to"; LBPPC_KEY_DUMP_DIR; commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)) — G1: kept [30/30 lines]
- [x] L1899-1910 (+12 -0); in `ImageId TextureCache::InsertImage(const ImageInfo& info) {`; "LBPPC_IMAGE_LOG=1 logs created images (every 500th after the first 50), =2 all of them."; LBPPC_IMAGE_LOG; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: dropped (InsertImage is gone with their slot_images.Insert and Image without allocation_failed; LBPPC_IMAGE_LOG diagnostic not re-added) [0/11 lines]
- [x] L1912 (+1 -0); in `ImageId TextureCache::InsertImage(const ImageInfo& info) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: adapted (WatchImage created moved to FindImage's insert) [0/1 lines]
- [x] L1987 (+1 -0); in `void TextureCache::DeleteImage(ImageId image_id, bool now) {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: adapted (WatchImage deleted in their DeleteImage) [0/1 lines]

## `gpu/shadps4/video_core/texture_cache/texture_cache.h`

changed by us; changed by them: merge. Tests naming it: test_vram_warning.cpp.

- [x] L114-127 (+14 -0); in `public:`; ":BufferWriteImageSync): images in [address, address + size) that a shader's"; toggles BufferWriteImageSync; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...) — G1: kept [11/12 lines]
- [x] L212-214 (+3 -0); in `public:`; "colour targets stacked back to back in the memory of a taller sampled image, copied into its rows."; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [2/2 lines]
- [x] L460-464 (+5 -0); in `private:`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: kept [4/4 lines]

## `gpu/shim/common/logging/log.cpp`

changed by us; changed by them: merge. No test names it.

- [ ] L20-30 (+11 -1); in `static Level threshold() {`; BB_ONLINE_LOG; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...), 672de31 (Online: two players can join and stay in sync) — G1: G2 (step G2 (gpu/shim)) [9/9 lines]

## `gpu/shim/common/logging/log.h`

changed by us; changed by them: merge. No test names it.

- [ ] L2-3 (+2 -1); BB_GPU_LOG, BB_ONLINE_LOG; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L28 (+1 -1); in `using Level = spdlog::level;`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L36 (+1 -1); in `inline void Flush() {}`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]

## `gpu/shim/core/emulator_settings.h`

changed by us; changed by them: merge. No test names it.

- [ ] L92-103 (+12 -1); in `public:`; "linear GPU images copied back to guest memory, where the CPU reads them: LBP3's photos (640x360) and"; #14 #29; BB_READBACK_LINEAR; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [11/11 lines]

## `gpu/shim/sdl_window.h`

changed by us; changed by them: merge. No test names it.

- [ ] L56-58 (+3 -0); in `public:`; "ends the text entry as if Enter (accept) or Escape was pressed: the pad reader calls it for Cross or"; #19; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] L64-71 (+8 -0); in `public:`; commits 8c4bdfb (Input: mouse support off for 0.1.0) — G1: G2 (step G2 (gpu/shim)) [7/7 lines]
- [ ] L85 (+1 -1); in `private:`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L98 (+1 -0); in `private:`; commits 8c4bdfb (Input: mouse support off for 0.1.0) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L128 (deleted base L117-120) (+0 -4); in `private:` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]

## `gpu/shim/window.cpp`

changed by us; changed by them: merge. No test names it.

- [ ] after L11 (deleted base L12-12) (+0 -1) — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L13 (+1 -2); commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L16 (deleted base L19-35) (+0 -17); in `namespace Frontend {` — G1: G2 (step G2 (gpu/shim)) [1/14 deleted lines back]
- [ ] L70-84 (+15 -0); in `WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : wi...`; "the logo on the title bar and taskbar button: LBPPC_ICON names a 128x128 RGBA file (run.py)."; LBPPC_ICON; commits 9d23215 (Quit Game in the pause menu, ultrawide online, archived lev...) — G1: G2 (step G2 (gpu/shim)) [11/11 lines]
- [ ] after L112 (deleted base L117-117) (+0 -1); in `WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : wi...` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L115 (deleted base L121-122) (+0 -2); in `WindowSDL::~WindowSDL() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L127-134 (+8 -0); in `void WindowSDL::BeginTextInput(const std::string& initial, const std:...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [6/6 lines]
- [ ] L157-162 (+6 -0); in `bool WindowSDL::PollEvents() {`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [5/5 lines]
- [ ] L174-175 (+2 -2); in `bool WindowSDL::PollEvents() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] after L176 (deleted base L170-172) (+0 -3); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L195 (deleted base L192-192) (+0 -1); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L207 (+1 -2); in `bool WindowSDL::PollEvents() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L208 (deleted base L207-207) (+0 -1); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L211 (deleted base L211-211) (+0 -1); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L250 (deleted base L251-254) (+0 -4); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L253 (+1 -1); in `bool WindowSDL::PollEvents() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L257-258 (+2 -0); in `bool WindowSDL::PollEvents() {`; commits 9d23215 (Quit Game in the pause menu, ultrawide online, archived lev...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L267-270 (+4 -0); in `bool WindowSDL::PollEvents() {`; commits 9d23215 (Quit Game in the pause menu, ultrawide online, archived lev...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L304-313 (+10 -0); in `bool WindowSDL::PollEvents() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...), 5909142 (Online: co-op guests stay in the session after the Pod; fri...) — G1: G2 (step G2 (gpu/shim)) [8/8 lines]
- [ ] after L339 (deleted base L328-328) (+0 -1); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L340 (deleted base L330-330) (+0 -1); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L347 (deleted base L338-339) (+0 -2); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L350 (deleted base L343-359) (+0 -17); in `bool WindowSDL::PollEvents() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L415-426 (+12 -0); in `void WindowSDL::TakeMouseInput(MouseInput& out) {`; commits 9d23215 (Quit Game in the pause menu, ultrawide online, archived lev...) — G1: G2 (step G2 (gpu/shim)) [8/8 lines]

## `gpu/shim/bbgpu.cpp`

changed by us; renamed by them: merge with the new name as `gpu/shim/lbp3gpu.cpp`. Tests naming it: test_pad.c.

- [ ] L6 (+1 -0); commits 9e0f34c (Online: the game's invitation prompt joins; server ping loo...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L32 (deleted base L32-32) (+0 -1) — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L215 (+1 -1); in `void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermis...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L301 (+1 -1); in `extern "C" int bbgpu_init(const BbGpuConfig* config) {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L307-309 (+3 -1); in `extern "C" int bbgpu_init(const BbGpuConfig* config) {`; "a size of its own from the host (LBPPC_RENDER_RES, the game rendering at it) comes first."; LBPPC_RENDER_RES; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] L427-430 (+4 -0); in `extern "C" int bbgpu_overlay_captures_input(void) {`; commits 9e0f34c (Online: the game's invitation prompt joins; server ping loo...), 5909142 (Online: co-op guests stay in the session after the Pod; fri...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L441-444 (+4 -0); in `extern "C" int bbgpu_text_input_begin(const char* initial, const char...`; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L467-486 (+20 -2); in `extern "C" void bbgpu_mouse_take(BbMouseInput* out) {`; commits d04c7d9 (), 9d23215 (Quit Game in the pause menu, ultrawide online, archived lev...) — G1: G2 (step G2 (gpu/shim)) [14/14 lines]
- [ ] after L497 (deleted base L470-473) (+0 -4); in `extern "C" int bbgpu_input_reload_requested(void) {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]

## `gpu/shim/bbport_copy.cpp`

changed by us; renamed by them: merge with the new name as `gpu/shim/lbp3_copy.cpp`. No test names it.

- [ ] L27-30 (+4 -3); in `public:`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [4/4 lines]

## `gpu/shim/bbport_toggles.h`

changed by us; renamed by them: merge with the new name as `gpu/shim/lbp3_toggles.h`. Tests naming it: test_gpu_runtime_stubs.cpp.

- [ ] L9 (+1 -0); commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L73-76 (+4 -0); in `enum : std::uint64_t {`; "render targets stacked back to back in memory and sampled as one taller texture reach it"; #9 #32; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [4/4 lines]
- [ ] L82-93 (+12 -0); in `enum : std::uint64_t {`; "the orange flare fix (vk_rasterizer.cpp): a compute shader's write over a render target taken as a"; LBPPC_NO_BUFFER_IMAGE_INVALIDATE; commits 9676ef3 (Rendering: buffer writes reach the images in that memory, a...), 5909142 (Online: co-op guests stay in the session after the Pod; fri...) — G1: G2 (step G2 (gpu/shim)) [12/12 lines]
- [ ] L115-117 (+3 -2); in `inline std::atomic<std::uint64_t> t_resident{0}, t_protect{0}, t_imag...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] L137-157 (+21 -0); in `struct Timer {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [16/16 lines]
- [ ] L175-203 (+29 -0); in `struct WaitTimer {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [21/21 lines]

## `gpu/shim/bbport_write_log.cpp`

changed by us; renamed by them: merge with the new name as `gpu/shim/lbp3_write_log.cpp`. No test names it.

- [ ] L9 (+1 -0); commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L59-80 (+22 -0); in `void Note(std::uint64_t address, const void* data, std::uint64_t size...`; "LBPPC_IO_WATCH=address: GPU-side writes (fences, labels, backing writes) covering it."; LBPPC_IO_WATCH; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: G2 (step G2 (gpu/shim)) [20/20 lines]
- [ ] L188-244 (+57 -0); in `extern "C" void bbgpu_dump_guest_writes(void* ucontext) {`; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: G2 (step G2 (gpu/shim)) [43/43 lines]

## `gpu/shim/bbport_write_log.h`

changed by us; renamed by them: merge with the new name as `gpu/shim/lbp3_write_log.h`. No test names it.

- [ ] L20-29 (+10 -0); in `extern "C" void bbgpu_dump_guest_writes(void* ucontext);`; "the pipelines the driver is compiling right now (vkCreate*Pipelines), printed when the"; #53 #66; commits 76e2a5f (0.1.6-beta1: support-ticket fixes, crash fixes, file check ...) — G1: G2 (step G2 (gpu/shim)) [8/8 lines]

## `gpu/shadps4/video_core/renderer_vulkan/vk_low_latency.cpp`

changed by us; deleted by them: keep ours. No test names it.

- [x] L64-65 (+2 -0); in `struct State {`; "the previous frame's present and start, for the "Slow frame" lines (state.log)."; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [2/2 lines]
- [x] L206-211 (+6 -0); in `bool Wanted() {`; "the frame limit changed while the game runs (LBPPC_UNCAP_TRIGGER: 30 FPS at the start, 60 once the world"; LBPPC_UNCAP_TRIGGER; commits f1a2be4 (Native 60 FPS research, shelved behind test switches) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]
- [x] L405-409 (+5 -0); in `void PresentStart(u64 id) {`; "set by the runtime's profiler (LBPPC_PROFILE=1) to hear of each slow frame: its length and how long ago"; LBPPC_PROFILE; commits 8f1e1de (Diagnostics for slow frames and the climbing teleports) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [4/4 lines]
- [x] L429-451 (+23 -0); in `void PresentEnd(u64 id) {`; "a frame shown more than 40 ms after the one before (a missed 30 FPS frame), with"; BB_SLOW_FRAME_MS; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...), 261a5ea (Slow frame lines: BB_SLOW_FRAME_MS sets the threshold (40 m...), 8f1e1de (Diagnostics for slow frames and the climbing teleports) — G1: kept (file kept as ours for G1; their version waits for G3/S2) [20/20 lines]

## `gpu/shim/bbport_mouse.cpp`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (133 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_mouse.h`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (16 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_overlay.cpp`

changed by us; deleted by them: keep ours. Tests naming it: test_shared_graphics_overlay.cpp.

- [ ] L3 (+1 -0); commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L21 (+1 -0); commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L61 (+1 -1); in `extern "C" const unsigned char bb_font_ttf_end[];`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L159-160 (+2 -2); in `void SampleCpu() {`; commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L184-186 (+3 -0); in `float QueryGpuLoad() {`; "the busiest engine, as Task Manager's GPU column. Not the 3D engine alone: NVIDIA's"; commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] L188 (+1 -1); in `float QueryGpuLoad() {`; commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L190 (+1 -2); in `float QueryGpuLoad() {`; commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L193-197 (+5 -1); in `float QueryGpuLoad() {`; commits 8d81a10 (Overlay: GPU usage from the busiest engine, as Task Manager) — G1: G2 (step G2 (gpu/shim)) [4/4 lines]
- [ ] L239-244 (+6 -0); in `size_t frame_history_next = 0;`; "the game's own frames for the graph (NoteGameFrame, on the GPU thread). Read by the present"; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [6/6 lines]
- [ ] L398-417 (+20 -0); in `void Hint(const char* text) {`; "the size LBP3 draws at (LBPPC_RENDER_RES, run.py; 1920x1080 without it) and whether FSR 1 scales it"; BB_FSR1, LBPPC_RENDER_RES; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [17/17 lines]
- [ ] L517 (+1 -1); in `void Menu() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L524-543 (+20 -0); in `void Menu() {`; "the temporal upscalers (FSR 3/4, DLSS, TAA) need a frame layout they know (Bloodborne's); none works"; LBPPC_UPSCALER_MENU; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [16/16 lines]
- [ ] L742-743 (+2 -0); in `void Menu() {`; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [0/0 lines]
- [ ] L752-754 (+3 -0); in `void Menu() {`; "not offered (the launcher's choices: off, FSR 3.1, DLSS)"; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L772 (+1 -1); in `void Menu() {`; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L815-816 (+2 -71); in `void Menu() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L842 (+1 -0); in `void Menu() {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L844 (deleted base L854-863) (+0 -10); in `void Menu() {` — G1: G2 (step G2 (gpu/shim)) [1/8 deleted lines back]
- [ ] L869 (+1 -1); in `void Menu() {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L900-923 (+24 -0); in `void TextEntryBox() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [20/20 lines]
- [ ] L992-993 (+2 -1); in `void Label(const char* text, float column) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L997-1000 (+4 -6); in `void FrameTimeGraph(float average_ms) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [4/4 lines]
- [ ] L1002-1003 (+2 -2); in `void FrameTimeGraph(float average_ms) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L1067 (+1 -1); in `void FrameTimeGraph(float average_ms) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1070 (+1 -1); in `void FrameTimeGraph(float average_ms) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1074-1075 (+2 -2); in `void FrameTimeGraph(float average_ms) {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]
- [ ] L1107-1112 (+6 -4); in `void FpsCounter() {`; "the size the game draws at; the window's after it when that differs (scaled up)."; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [6/6 lines]
- [ ] L1114-1117 (+4 -2); in `void FpsCounter() {`; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] L1210-1221 (+12 -2); in `void FpsCounter() {`; "the game's own frames when asked (the default) and the game has flipped; otherwise every"; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [10/10 lines]
- [ ] L1227 (+1 -1); in `void FpsCounter() {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1230 (+1 -1); in `void FpsCounter() {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1232 (+1 -1); in `void FpsCounter() {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1302 (+1 -1); in `void Init(const Vulkan::Instance& instance, vk::Format format, u32 im...`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1489 (+1 -1); in `bool Visible() {`; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1493 (+1 -1); in `bool CapturesInput() {`; commits 26f1e4a (0.1.0: upscaling, Debug page switches, security hardening, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L1520-1537 (+18 -0); in `void SetVramUsage(u64 used_bytes, u64 limit_bytes, u64 pressure_bytes...`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [15/15 lines]
- [ ] L1615-1617 (+3 -0); in `void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2...`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]

## `gpu/shim/bbport_overlay.h`

changed by us; deleted by them: keep ours. Tests naming it: test_shared_graphics_overlay.cpp.

- [ ] L37-38 (+2 -0); in `void NotePresent();`; "every frame the game itself finishes (its flip, GPU thread), for the graph of game frames."; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]

## `gpu/shim/bbport_pc_menu.cpp`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (567 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_prompt_icons.cpp`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (647 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_prompt_icons.h`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (78 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_prompts.cpp`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (346 lines); BB_PROMPT_TRACE — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_prompts.h`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (45 lines); BB_PROMPT_TRACE — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_settings.cpp`

changed by us; deleted by them: keep ours. Tests naming it: test_fg401_bridge.cpp, test_fg401_preferences.cpp, test_fsr411_compare.cpp, test_fsr_driver.cpp, test_object_motion_cache.cpp, test_shared_graphics.cpp, test_upscaler_support.cpp.

- [ ] L8 (+1 -0); commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L18-30 (+13 -1); in `const char* Path() {`; "the settings file was bbport.ini (the Bloodborne port's name) before 0.1.1: renamed once, settings kept."; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [11/11 lines]
- [ ] L51 (+1 -0); in `constexpr Readout Readouts[] = {`; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L107-111 (+5 -1); in `void Set(Values& v, const std::string& key, const std::string& value)...`; "a debug view (motion vectors) lasts only while the game runs. Saved, it came back on every start:"; #24; commits c333f27 (0.1.4: European edition, save files, photos, lights, Radeon...) — G1: G2 (step G2 (gpu/shim)) [5/5 lines]
- [ ] after L113 (deleted base L96-101) (+0 -6); in `void Set(Values& v, const std::string& key, const std::string& value)...` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L117 (deleted base L106-111) (+0 -6); in `void Set(Values& v, const std::string& key, const std::string& value)...` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L119 (deleted base L114-121) (+0 -8); in `void Set(Values& v, const std::string& key, const std::string& value)...` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L125 (deleted base L128-133) (+0 -6); in `void Set(Values& v, const std::string& key, const std::string& value)...` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L148 (deleted base L157-163) (+0 -7); in `void Load() {`; BB_FPS, BB_FPS_LIMIT — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L203 (deleted base L219-222) (+0 -4); in `void Load() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L204 (deleted base L224-228) (+0 -5); in `void Load() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L276 (+1 -1); in `void ConfigureDlssSupport(bool available, const char* problem) {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L296 (deleted base L321-321) (+0 -1); in `bool ResolutionNeedsRestart() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L337 (deleted base L363-366) (+0 -4); in `void Save() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L341 (+1 -2); in `void Save() {`; commits c72c619 (Remove the remaining Bloodborne-only code; frame timing dia...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L342 (deleted base L373-377) (+0 -5); in `void Save() {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L343 (deleted base L379-390) (+0 -12); in `void Save() {`; BB_FPS_LIMIT — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]

## `gpu/shim/bbport_settings.h`

changed by us; deleted by them: keep ours. Tests naming it: test_fg401_bridge.cpp, test_fg401_preferences.cpp, test_fsr411_compare.cpp, test_fsr_driver.cpp, test_object_motion_cache.cpp, test_shared_graphics.cpp, test_upscaler_support.cpp.

- [ ] L3 (+1 -1); BB_CONFIG; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] after L31 (deleted base L32-66) (+0 -35); in `enum Fsr411Backend : int { Fsr411Vulkan = 0, Fsr411Dx12 = 1 };` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L42 (deleted base L78-95) (+0 -18); in `inline bool Ultrawide(int output) {`; BB_FPS_LIMIT — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] L70 (+1 -1); in `struct Values {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L75 (+1 -1); in `struct Values {`; commits 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [1/1 lines]
- [ ] L83-85 (+3 -0); in `struct Values {`; "the graph plots the game's own frames (its flips: 30 a second in LBP3) instead of every"; commits 9bc6e98 (Launcher: a Debug page; the frame time graph shows the game...), 3674640 (0.1.1: setup wizard, updates, DLC, languages, save import, ...) — G1: G2 (step G2 (gpu/shim)) [3/3 lines]
- [ ] after L87 (deleted base L138-139) (+0 -2); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L91 (deleted base L144-146) (+0 -3); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L92 (deleted base L148-150) (+0 -3); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L95 (deleted base L154-161) (+0 -8); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L157 (deleted base L224-225) (+0 -2); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]
- [ ] after L158 (deleted base L227-231) (+0 -5); in `struct Values {` — G1: G2 (step G2 (gpu/shim)) [deleted lines still gone]

## `gpu/shim/bloodborne_cam.cpp`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (575 lines); #3 — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bloodborne_cam.h`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (91 lines); #3 — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/core/bloodborne_re.h`

deleted by us; deleted by them: keep ours. No test names it.

- [ ] whole file (14 lines) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/core/user_manager.h`

changed by us; deleted by them: keep ours. No test names it.

- [ ] L38-39 (+2 -1); in `public:`; BB_SHADNET_NPID, BB_USER_NAME; commits 60edb90 (Player name: the LBPPC online name instead of Bloodborne's ...) — G1: G2 (step G2 (gpu/shim)) [2/2 lines]

## `gpu/shadps4/video_core/renderer_vulkan/lbp_camera.cpp`

added by us; unchanged by them: ours carries over. No test names it.

- [x] whole file (241 lines); "LittleBigPlanet 3's camera from its draws' world-view-projections (lbp_camera.h)."; LBPPC_LBP_CAMERA, LBPPC_LBP_CAMERA_LOG; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (our file, unchanged)

## `gpu/shadps4/video_core/renderer_vulkan/lbp_camera.h`

added by us; unchanged by them: ours carries over. No test names it.

- [x] whole file (59 lines); "the camera of LittleBigPlanet 3's frames, for frame generation (CameraMotion). LBP3 has"; LBPPC_LBP_CAMERA, LBPPC_LBP_CAMERA_LOG; commits 4519424 (Graphics: frame generation camera, ultrawide presentation, ...) — G1: kept (our file, unchanged)

## `gpu/shadps4/video_core/texture_cache/key_prompts.cpp`

added by us; unchanged by them: ours carries over. No test names it.

- [x] whole file (312 lines); LBPPC_KEY_DUMP_DIR, LBPPC_KEY_LABELS, LBPPC_KEY_PROMPTS; commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)) — G1: kept (our file, unchanged)

## `gpu/shadps4/video_core/texture_cache/key_prompts.h`

added by us; unchanged by them: ours carries over. No test names it.

- [x] whole file (24 lines); "keyboard button prompts (unfinished, off: not offered in the launcher). LBP3 draws the face"; LBPPC_KEY_LABELS, LBPPC_KEY_PROMPTS; commits 23f09c5 (Keyboard button prompts: face buttons (unfinished, off)) — G1: kept (our file, unchanged)

## `gpu/shim/bbport_invite.cpp`

added by us; unchanged by them: ours carries over. No test names it.

- [ ] whole file (86 lines); "invitations waiting for the player's answer (bbport_invite.h)."; LBPPC_INVITE_BOX; commits 39c15cd (Online: invitations, accounts, server configuration), 5909142 (Online: co-op guests stay in the session after the Pod; fri...) — G1: G2 (step G2 (gpu/shim))

## `gpu/shim/bbport_invite.h`

added by us; unchanged by them: ours carries over. No test names it.

- [ ] whole file (28 lines); "the PS4 system's "X invited you to play" notification, which LBP3 relies on: the player answers here"; LBPPC_INVITE_BOX; commits 39c15cd (Online: invitations, accounts, server configuration), 5909142 (Online: co-op guests stay in the session after the Pod; fri...) — G1: G2 (step G2 (gpu/shim))

