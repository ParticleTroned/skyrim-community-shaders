# RenderMap GPU timing

## Overview

RenderMap GPU timing reuses the existing CSX D3D11 profiler timestamp-query ring. It does not create a second query manager and never waits synchronously for the GPU.

When a RenderMap capture is active, existing `CS_GPU_PASS` scopes register their existing `PassTimingCapture` handle with the capture. The profiler resolves timestamps asynchronously using its existing disjoint-query and frame-latency handling. The completed capture writes `gpu-timings.jsonl` alongside `events.jsonl`.

Each timing row includes the pass name, CPU frame/eye context, CPU and GPU inclusive/self milliseconds, and explicit state/reason fields. Missing, failed, disjoint, and unavailable measurements are not serialized as zero.

## Native shadow regions

The existing directional-shadow scope remains. DevBench builds additionally instrument spot and omnidirectional shadow-map generation as `SharedScene::SpotShadows` and `SharedScene::OmnidirectionalShadows`. These measure generation, not receiver-side shadow sampling in world/deferred shading.

## Optional draw/dispatch samples

Pass capture is automatic. Individual immediate-context draw/dispatch timing is opt-in on the RenderMap `start` action:

```json
{
  "gpuCommandTiming": true,
  "maxGpuCommandTimingsPerFrame": 8
}
```

The budget must be between 1 and 32. The first eligible immediate-context operations in each known CPU frame are sampled, up to the configured budget. Deferred-context command recording/execution is not individually GPU-timed. Samples are named `RenderMap::DrawSample` or `RenderMap::DispatchSample`; they are not a per-shader attribution mechanism.

## Stop and asynchronous drain

The `stop` action first stops admitting new GPU timing handles. If existing profiler queries have not resolved, it returns the existing `draining` status. Retry `stop` with the same `captureId` after a few rendered frames. Finalization occurs only after all retained handles leave the pending state.

The capture retains at most 8,192 timing observations. Overflow is reported in manifest extensions as `csx.gpuTimingDroppedCount`. Profiler query exhaustion and disjoint timestamps retain their explicit unavailable/failed reasons.

## Production isolation

All new timing integration, state, sampled D3D11 hook scopes, shadow scopes, and artifact fields are guarded by `DEVBENCH_BRIDGE_ENABLED`. In non-DevBench builds there are no new query allocations, capture objects, timing callbacks, hook-side branches, or shadow timing scopes.

## Interpretation

GPU timestamp intervals measure elapsed GPU queue time between timestamp commands; they do not isolate shader execution cycles. Nested inclusive intervals overlap and must not be summed. Use self time for non-overlapping attribution, and compare with whole-frame GPU timing. Draw/dispatch samples are bounded diagnostics and should not be treated as representative totals unless sampling coverage is considered.
