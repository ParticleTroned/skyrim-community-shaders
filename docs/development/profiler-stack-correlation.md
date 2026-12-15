# Correlating stutter recordings with CPU stacks

Enable **Record stutters** before changing feature settings. Shader-event
recording starts immediately and continues while navigating CSX pages;
gameplay stutter detection runs only while CSX menus are closed. The shared
menu warning explains this behavior, notes profiling overhead and provides
**Stop recording**. Changing recording thresholds finalizes the current
file and resumes recording once it is saved. Exclusive performance tests
and captures owned by other tools still lock settings and cannot overlap
this manual recording.

The stutter journal records NR CPU phases and existing fence waits, and
separately records the shadow-data map, copy, unmap and bind durations.
These are CPU wall times, including driver calls and waits. They overlap
their enclosing pass timings and must not be added to them. Unentered
phases remain null. Failed or unfinished evidence has a null wait total
and `cpuWaitComplete=false`; retained wait samples remain available. Collection is admitted only during a stutter recording;
ordinary profiler captures do not enable it. Stopping revokes the session
even if a frame request is already in flight. The new NR observations do
not request additional GPU queries.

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
