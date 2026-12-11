# RenderMap GPU timing

## Scope

This extension adds a DevBench-only bridge from the existing CSX profiler into RenderMap capture artifacts.

- Existing `CS_GPU_PASS` scopes continue to use the existing profiler timestamp-query ring.
- RenderMap requests the initial profiler frame when a capture starts, then keeps capture rolling at the profiler's frame boundary while RenderMap capture remains active. This is a single DevBench-only frame-boundary request rather than an atomic request from every pass scope.
- Spot and omnidirectional native shadow-map generation receive explicit GPU pass scopes. Directional shadow generation already had one.
- Immediate-context draws and dispatches are sampled at 1/128, with at most eight accepted samples per profiler GPU frame. The budget is owned and reset by the profiler frame lifecycle, not by RenderMap's thread-local frame context. The sampler asks the profiler to open a valid GPU frame if necessary, then starts a pass only when the profiler confirms that frame is active. They are aggregated under `RenderMap::SampledDrawDispatch`; they are not individually joined to draw events.
- At RenderMap stop, the manifest receives `extensions.csx.profilerTimingSnapshot` containing the latest resolved profiler self-time sample and retained-history mean for each timer.

## Important interpretation limits

The profiler updates a reusable timing snapshot on its owner thread under a DevBench-only mutex; the DevBench request thread copies it under the same mutex. This avoids cross-thread access to live result buffers and avoids per-frame snapshot allocation. The timing snapshot is a profiler-history snapshot taken at RenderMap stop. It is explicitly marked `captureAligned: false`: the latest resolved sample may predate RenderMap stop, and the rolling mean can include profiler frames from before the structural capture window. The snapshot includes profiler frame identity, GPU/CPU frame validity, latest-frame activity flags and history sample counts. It must not be treated as per-event timing or summed across nested inclusive regions.

The profiler must already be enabled. Its timestamp-query ring has three frames of latency, so captures should span at least four frames to have a chance to include a resolved sample. RenderMap does not silently change the user's profiler-enabled setting. If profiling is disabled, or the capture stops before a resolved profiler frame is published, the manifest reports `availability: unavailable` with reason `profiler_timing_snapshot_unavailable`. Disabling profiling clears the current snapshot but does not cancel the RenderMap timing request; if profiling is re-enabled before RenderMap stops, capture resumes at the next profiler frame boundary.

The sampled draw/dispatch row is an aggregate of sparse immediate-context samples. It is useful as a signal for whether native draw/dispatch work warrants deeper investigation, not as a ranking of individual draws. Deferred-context command recording is deliberately excluded because GPU execution occurs later through command-list submission.

## Production isolation

Every new call site in `GpuPass.cpp`, `FrameAnnotations.cpp` and `D3DContextHooks.cpp` is guarded by `DEVBENCH_BRIDGE_ENABLED`. The DevBench bridge translation unit is already compiled conditionally. The production configuration contains none of the new sampled draw scopes, profiler requests or local-shadow pass scopes. The existing directional-shadow profiler scope is unchanged.

## Validation still required

A Windows DevBench build must verify:
- FXC-independent C++ compilation and link.
- Timestamp query resolution on the existing three-frame profiler ring.
- Query-capacity and disjoint-clock reporting.
- Sample budget behaviour in mono and VR.
- Correct stop-time manifest serialization.
- A production build without `DEVBENCH_BRIDGE_ENABLED`, confirming the new instrumentation is absent.
- In-game comparison of capture-on versus capture-off CPU/GPU frame time.

This extension deliberately reuses the profiler's existing query ownership. It does not create a second D3D11 timestamp-query system or synchronously wait for the GPU.
