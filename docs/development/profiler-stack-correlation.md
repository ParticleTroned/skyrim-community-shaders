# Correlating stutter recordings with CPU stacks

Enable **Record stutters** before changing feature settings. Shader-event
recording starts immediately and continues while navigating CSX pages;
gameplay stutter detection runs only while CSX menus are closed. The shared
menu warning explains this behavior, notes profiling overhead and provides
**Stop recording**. Changing recording thresholds finalizes the current
file and resumes recording once it is saved. Exclusive performance tests
and captures owned by other tools still lock settings and cannot overlap
this manual recording.

Recordings continue automatically into numbered JSONL parts of up to 256 MiB.
The first filename stays unchanged; subsequent files append `-part2`,
`-part3`, and so on. Each part has a complete header and footer. Detection
baselines, frame ordinals, incident IDs, shader-job IDs and clocks continue
across files. Analyse every part of a walk together; an incident or shader
job may span a file boundary. Footer health counters are cumulative for the
session and must not be summed across parts.

One recording is limited to eight parts, at most 2 GiB of JSONL. The writer
also preserves 5 GiB of free disk space, checking at start and rollover and
every 4 MiB or two seconds while writing. A storage limit stops recording
and finalizes the current part; `finishReason` and `storageRejectedRecords`
identify the limit and unsaved tail. Space-query or continuation-open errors
are exposed separately, including startup space-query failures. A record
exceeding the JSONL line or part bounds stops with `record_size_limit`,
preserving a readable footer for preceding data and reporting the loss.
Existing files are never deleted or overwritten.
Status exposes the current part/path, part and total byte counts, completed
parts and storage limits. All new file and space work runs on demand; no
disk polling is added to inactive gameplay.

HTML is generated one part at a time after recording stops, with links to
adjacent parts. Each HTML is bounded to 32 MiB, so eight reports add at most
256 MiB. Every HTML write also checks the free-space reserve. A report
failure leaves JSONL intact; `partial` means some reports succeeded, and
`htmlReport` points to the first successful report. Disk-space checks cannot
reserve capacity against other applications writing concurrently.

The stutter journal records NR CPU phases and existing fence waits, and
separately records the shadow-data map, copy, unmap and bind durations.
These are CPU wall times, including driver calls and waits. They overlap
their enclosing pass timings and must not be added to them. Unentered
phases remain null. Failed or unfinished evidence has a null wait total
and `cpuWaitComplete=false`; retained wait samples remain available. Collection is admitted only during a stutter recording;
ordinary profiler captures do not enable it. Stopping revokes the session
even if a frame request is already in flight. The new NR observations do
not request additional GPU queries.

Completed external GPU measurements are written as independent `external_gpu`
records, including completions outside incident frame windows. Each has a
session-local completion ID, pass label, GPU capture epoch and original source
frame. Sum `gpuMs` by pass, epoch and source frame across all recording parts;
multiple completions can contribute to one stereo frame. Arrival order is not
source-frame order. The legacy frame `externalGpu` snapshot array stays empty.
The HTML report shows the largest individual contributions, not inferred frame
totals. These times overlap D3D11 work and must not be added to it.

The recorder reuses its bounded writer queue and reports `externalGpuObserved`
and `externalGpuDropped` cumulatively in each footer. Storage rejections and
writer failures also limit coverage. Failed/unresolved queries and completions
after capture revocation are not measurements; shutdown adds no GPU wait or
extra query. Collection is inactive outside an attached recording and uses the
existing profiler capture epoch and submission lock.

With world detail enabled, InitialBatches also temporarily observes shader
technique, material and geometry setup/restoration for Lighting, Grass,
DistantTree, Effect, Water, Sky, Particle and BloodSplatter. Existing hooks are
included in these CPU wall intervals. Nested inclusive times overlap; self
times exclude observed children. Remaining NativeBatch self time includes
unobserved work, including shader calls outside the observed interfaces or
calls skipped by incomplete coverage; it cannot identify a GPU wait or asset.
The eight longest shader calls retain QPC spans, raw technique arguments and
opaque geometry/material addresses. Geometry calls use the engine pass enum;
other technique calls retain their shader-interface argument. Each retained
batch includes its own shader-stage totals. None of these observations are
stack samples, and no tracing service is started.

Observers exist only inside admitted world-detail roots; the normal shader
path gains no diagnostic branch, clock read or worker. At most 65,536 shader
scopes are timed per root. Missing/conflicting hooks, saturation and interrupted
recording make aggregate shader timings unavailable instead of zero. Observer
installation/restoration costs are reported separately but included in the
root's elapsed/unattributed time, outside NativeBatch. Restoration preserves
other hooks; installation and restoration errors are exposed in the journal.

With world detail enabled, `skylightingDetail.captures[].setupCpu` breaks
down the CPU call to `Precipitation::SetupMask`. The HTML report displays
the same stages under **Mask setup CPU breakdown**. Collection and append
observe the culler's virtual interfaces; accumulator start and registration
observe preparation interfaces. The property stages separate CSX geometry
filtering, old-pass cleanup and pass construction. Inclusive times overlap;
self times exclude observed children. Remaining engine time is explicitly
unattributed, not proof of either scene traversal or batch preparation.

This breakdown uses temporary observers only around a recorded setup call.
Ordinary profiling alone does not enable them, and the ordinary geometry
path contains no additional diagnostic check. The capture limits timing
to 65,536 scopes; saturation, missing or conflicting hooks and interrupted
collection remain explicit. Missing measurements are null. Hook installation
and restoration times are reported separately from the engine interval.
Geometry rejection counts describe the observed property path, not hardware
draws. QPC spans and process/thread IDs support external stack correlation;
this instrumentation does not collect stacks or create a worker.
Stopping or restarting revokes captures from the earlier recording. A frame
boundary omits any capture whose mask rendering or restoration is still in
progress; `unfinishedCaptures` reports those omissions.

Sampled stacks are correlated offline. The game does not start WPR,
suspend threads, sample stacks, load symbols or launch a tracing worker.
Use the maintained Skyrim VR automation stack/wait recorder described in
[control routing](tooling.md#skyrim-vr-control-routing) for a concurrent,
explicitly requested trace. Preserve both original files before analysis.
A JSONL recording alone cannot recover stacks that were never recorded.

Build the offline tool using the existing dependency installation:

```powershell
pwsh tools/cmake.ps1 -S tools/diagnostics -B build/stack-correlation `
  '-DCMAKE_PREFIX_PATH=<vcpkg-installed>/<triplet>'
pwsh tools/cmake.ps1 --build build/stack-correlation --config Release
```

Run the resulting `profiler-stack-correlation` executable with four
arguments: the preserved JSONL, the concurrent ETL, a new output JSONL,
and the minimum engine-update duration in milliseconds:

```text
profiler-stack-correlation recording.jsonl walk.etl correlated.jsonl 30
```

The tool requires the recording's process ID and clock anchor, and an ETL
using the same QPC frequency and overlapping wall-clock interval. Use
files from the same process session and machine. It joins sampled CPU
events to stack events using their original QPC timestamp, process and
thread, then places them in half-open engine-update intervals. Frame
arrival time is never used as a substitute for the update's own span.

The importer holds read leases on both saved inputs, rejecting files still
open for writing and preventing replacement between its passes.
Outputs are created exclusively; existing files are not overwritten.
The new JSONL retains the original records with added stack observations.
A finalized journal also produces the existing HTML report with a
sampled-stack section for its selected engine updates. Incomplete journals
remain incomplete and do not produce an HTML report. The completion summary
reports `htmlReportState`; enriched journals over the 256 MiB HTML limit
are preserved without an HTML report.

Limits and interpretation:

-   Input journals and HTML parsing are limited to 256 MiB, each JSON line
    to 2 MiB, and enriched journals to 1 GiB. Exceeded output limits report
    failure and retain the partial output.
-   At most 1,024 distinct selected updates, two stack fragments per sample
    and 192 addresses per fragment. Each update retains the earliest sample
    in each of 128 equal-duration time bins across its entire span, so long
    updates retain late execution evidence. These bounded samples are for
    attribution, not statistical CPU percentages. Omission counters count
    unretained sample events.
-   Duplicate retained samples and fragments are removed. Kernel/user fragments stay
    separate; no speculative concatenation is performed.
-   `traceTimeRangeCoverage` distinguishes updates within the trace range,
    partial overlap and updates outside the trace. These bounds use the
    UTC/QPC anchor; they do not imply loss-free sampling.
-   Addresses are preserved without guessed symbol names. Resolve them in
    the original ETL using matching binaries/PDBs. The importer supports
    ordinary StackWalk events; other stack record types and ETW losses are
    counted explicitly. No matching stack is not evidence of zero CPU work.
-   CPU samples describe observed execution. They cannot identify the
    blocking operation during a wait; consult CSwitch/ReadyThread data in
    the original trace for that distinction.

The event layouts and raw-clock rules follow Microsoft's
[StackWalk](https://learn.microsoft.com/windows/win32/etw/stackwalk-event),
[SampledProfile](https://learn.microsoft.com/windows/win32/etw/sampledprofile)
and [trace header](https://learn.microsoft.com/windows/win32/api/evntrace/ns-evntrace-trace_logfile_header)
contracts. The importer only reads saved traces; it never controls an ETW
session.
