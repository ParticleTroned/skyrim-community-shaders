# RenderMap GPU timing

## Scope

This DevBench-only extension reuses the CSX Profiler's existing D3D11 timestamp/disjoint-query ring. It does not create a second query system and does not synchronously wait for the GPU.

- Existing `CS_GPU_PASS` scopes continue to provide named pass-level timings.
- Directional, spot and omnidirectional shadow generation retain pass-level scopes.
- Immediate-context draw and dispatch events are sampled at 1/128, with at most eight accepted samples per profiler GPU frame.
- The sampled query begins after the RenderMap draw/dispatch event has been published and ends immediately after the native D3D11 call returns. The resulting inclusive GPU interval is joined to the exact event sequence.
- `events.jsonl` adds `execution.gpuTiming` to draw and dispatch events. Other RenderMap observations have `gpuTiming: null`, because state changes, shader observations and resource bindings are not standalone GPU workloads.
- Every draw/dispatch event distinguishes an observed sample, an unavailable sample, or an event omitted by the bounded sampling policy. The manifest also contains `extensions.csx.renderMapEventGpuTimings` as an inventory of sampled event sequences and their outcomes.

## Sampling and interpretation

The sample budget is owned by the profiler's GPU-frame lifecycle, not by RenderMap's thread-local frame context. The immediate-context identity check avoids a per-draw COM `GetType()` query. Deferred-context recording is excluded: those commands execute later through command-list submission, so timing the recording call would not measure the recorded GPU work.

A reported event duration is the inclusive GPU timestamp interval surrounding that native draw/dispatch call. It is suitable for investigating sampled commands, but it is not a complete ranking of all draw calls: most events are intentionally marked `not-sampled`. Do not sum nested or overlapping pass and event intervals.

**The user's Profiler UI setting is no longer a prerequisite.** RenderMap requests a GPU-only capture from the existing profiler query ring while its capture is active. It does not change the user's profiler-enabled setting and does not enable CPU profiling.

**The structural RenderMap capture does not need to span four frames.**
Timestamp queries are asynchronous, so `stop` can return `ok: false` with
`error.code: gpu_timing_draining` and `error.retryable: true`.
`error.details` includes the `captureId`, `state: gpu-timing-draining` and
the number of unresolved `pendingEventTimings`. Continue rendering, then
retry the identical stop request, including its `clientId` and `commandId`.
An initial stop without `captureId` remains bound to its original capture
across retries. A separate stop request can also use the reported capture
ID. The pending response is not cached as a completed success.

Completed-history storage is admitted before the controller finalizes a
capture. If that allocation fails, `stop` returns retryable
`allocation_failed` while the capture remains active. Retry the same
request; prior completed captures remain retained.

The `status` action reports `gpuTimingDrain.ready` and
`pendingEventTimings`. A new capture is held off until the previous
capture's timing snapshot has been retained. That snapshot stays with its
capture across concurrent stop requests and artifact-publication failures.
Artifact write failures return a retryable `artifact_write_failed` error
and retain that snapshot. Existing artifact files are never replaced; a
partial earlier write can therefore still prevent a later write.
Clearing profiler history marks discarded event queries unavailable and
releases their pending count, so they cannot strand the drain. Successful
query completion publishes the full snapshot before reporting it drained.
If aggregate-result allocation fails after queries are consumed, the
resolved event timings remain available. The aggregate snapshot identifies
the current frame with invalid CPU/GPU flags and no aggregate timers,
then releases its pending count. A failure before query consumption leaves
the frame pending for a later polling attempt.
These transitions avoid a synchronous GPU wait while retaining the
trailing sampled events and their availability status for artifact export.

The older `extensions.csx.profilerTimingSnapshot` is retained as supplementary aggregate history. It remains explicitly `captureAligned: false` and must not be mistaken for the new event-aligned data. The authoritative per-event values are in `events.jsonl` and `extensions.csx.renderMapEventGpuTimings`.

## Production isolation

All new profiler timing state, frame-latch logic, event sampling and local-shadow scopes are guarded by `DEVBENCH_BRIDGE_ENABLED`. The DevBench bridge translation unit is conditionally compiled. The production configuration contains none of this additional RenderMap timing instrumentation.

## Validation still required

A Windows DevBench build must verify:
- C++ compilation and linking with the DevBench bridge enabled.
- Production compilation without `DEVBENCH_BRIDGE_ENABLED`.
- Timestamp query resolution and disjoint-clock handling on the existing three-frame ring.
- Event-sequence joins for immediate draw and dispatch calls.
- Stop/drain/retry behaviour, including a capture shorter than four frames.
- Query-capacity and timing-vector truncation reporting.
- Mono and VR sampling behaviour.
- In-game capture-on/capture-off CPU and GPU overhead.

The implementation reuses the profiler's existing query ownership. It does not add a second D3D11 timestamp-query system or synchronously wait for the GPU.
