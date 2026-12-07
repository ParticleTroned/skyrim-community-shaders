# Reviewing changes from another fork

Use this procedure to find fixes carried by side branches and merge
resolutions as well as ordinary commits. It supplements [AGENTS.md](../../AGENTS.md);
it does not authorize an import, publication, or integration. Keep decisions
and detailed evidence in ignored `.local-docs/`, not in public guides.

## Fix the review boundary

Run the repository Git wrapper from the worktree root. Resolve the agreed
source base, source tip, and destination tip to full commit IDs before
reviewing. Use those IDs throughout; an advancing branch must not silently
change the review set. Confirm that the base is an ancestor of the tip:

```powershell
pwsh ./tools/git.ps1 merge-base --is-ancestor $sourceBase $sourceTip
```

Exit 0 establishes ancestry, 1 means it is not an ancestor, and another
status is an error. Resolve missing objects, shallow history, or an
incorrect boundary before claiming complete coverage. Dates and commit
subjects are navigation aids, not ancestry evidence.

Start with the complete graph, ordered with parents before descendants:

```powershell
pwsh ./tools/git.ps1 rev-list --reverse --topo-order "$sourceBase..$sourceTip"
pwsh ./tools/git.ps1 log --first-parent --oneline "$sourceBase..$sourceTip"
```

The second command is an overview only: it omits side-branch commits.
Deduplicate by exact commit ID when combining lists. Record each source
revision, its decision, the matching destination implementation when
present, and any unreviewed residue. Similar titles or patch IDs alone do
not establish equivalent behavior after local adaptations.

## Expand sync branches

For a merge `$merge`, inspect its parents and the commits introduced through
its side branches. Do not rely on a `sync` tag or a date cutoff:

```powershell
pwsh ./tools/git.ps1 rev-list --parents -n 1 $merge
pwsh ./tools/git.ps1 log --reverse --topo-order --no-merges "${merge}^1..$merge"
pwsh ./tools/git.ps1 log --reverse --topo-order --merges --format=%H "${merge}^1..$merge"
```

The complete graph list already includes these commits; expansion provides
their context without creating duplicate candidates. Review nested merges
too. A changing merge base against a pinned upstream revision can help
locate syncs, but is not proof by itself. Multiple merge bases, unusual
parent order, and octopus merges require inspecting the graph.

An optional `--not $coveredTip` exclusion is valid only when that exact
revision and its ancestry are already covered by this review or verified
in the destination. Never exclude the latest upstream branch merely
because a sync refers to it: that can hide the very fixes being imported.
Retain source changes with old dates or ordinary subjects when they first
enter the selected history through a sync.

## Review changes made during a merge

A merge can contain hand-written fixes that belong to neither parent's
commits. For a two-parent merge, compare its recorded result with Git's
automatic merge of the same parents. This writes temporary objects in the
local object database; it does not change the index, checkout, or branches.
It requires Git with `merge-tree --write-tree` support.

```powershell
$mergeOutput = @(pwsh ./tools/git.ps1 merge-tree --write-tree --name-only --no-messages "${merge}^1" "${merge}^2")
$mergeStatus = $LASTEXITCODE
if ($mergeStatus -ne 0 -and $mergeStatus -ne 1) {
    throw "Cannot reconstruct merge (Git exit $mergeStatus)."
}
if ($mergeOutput.Count -eq 0 -or $mergeOutput[0] -notmatch '^[0-9a-f]{40,64}$') {
    throw 'Missing automatic merge tree.'
}
$automaticTree = $mergeOutput[0]
pwsh ./tools/git.ps1 diff $automaticTree $merge
```

Exit 0 means the automatic merge was clean. Its diff against the recorded
merge is the merge residue to review. An empty diff means there is no
additional tree change, not that the parent commits have been reviewed.
Git version, merge strategy options, attributes, and custom merge drivers
can affect this reconstruction. If those differ from the original merge,
investigate the discrepancy rather than classifying every hunk as a fix.

Exit 1 with a valid output tree means conflicts. Some Git errors also
return 1 without a tree, so the output check above is required. With
`--no-messages --name-only`, the lines after
the tree identify conflicted paths. Treat them as human-readable output:
Git may quote unusual names. Do not split them on whitespace or feed quoted
display names back as literal paths. Automation must use `-z` and parse its
NUL-delimited output as bytes. Include all conflict-associated paths when
renames or directory/file conflicts are involved; inspect the full result
if this classification is uncertain.

Outside those paths, the diff still identifies candidate residue. Inside
them, the automatic tree can contain conflict markers and is not a valid
patch source. Review the final file and compare it with **both** parents:

```powershell
pwsh ./tools/git.ps1 diff "${merge}^1" $merge -- $conflictedPath
pwsh ./tools/git.ps1 diff "${merge}^2" $merge -- $conflictedPath
```

Manually adapt only the useful final changes. Do not import a residue
candidate with the whole first-parent patch or `cherry-pick -m 1`: those
also carry the side branch. For octopus merges or an unavailable original
merge strategy, review all parents and the final files manually; a
two-parent reconstruction does not establish full coverage.

For an ordinary merge being reviewed as a whole change, explicitly use
its first-parent diff. Default `git show` uses a combined diff that can
omit changes inherited cleanly from one parent:

```powershell
pwsh ./tools/git.ps1 diff "${merge}^1" $merge
```

## Recover squashed sync history

A single-parent sync may have discarded its branch topology. When a
verified source PR is known, try fetching its head into a fresh local
review ref, without checking it out or moving an existing branch:

```powershell
pwsh ./tools/git.ps1 fetch $sourceRemote "pull/${prNumber}/head:refs/csx-review/${reviewId}/pr${prNumber}"
```

Choose a unique `$reviewId`; record the fetched full ID as `$recoveredTip`.
Verify that this is the relevant PR head: a ref can be missing or have
changed since landing. Enumerate its non-merge and merge commits using
the expansion commands above, excluding the squash commit's first parent
and only other ancestry whose coverage has already been established.
Review nested merge residue as well.

Compare the recovered branch's result with the actual squash result.
Account for integration changes and edits made while squashing; do not
port superseded branch code just because it appears in the recovered
history. If the branch diverged from the squash parent, reconstruct its
merge onto that parent before comparing, with the same conflict caveats.

If the head cannot be recovered but the sync identifies an exact upstream
commit `$upstreamCommit`, verify that it belongs to the pinned upstream
snapshot before using it:

```powershell
pwsh ./tools/git.ps1 merge-base --is-ancestor $upstreamCommit $upstreamTip
```

Then reconstruct the merge of the squash parent and `$upstreamCommit`
using the procedure above and compare it with the squash result. This
isolates candidate residue; it does not review the upstream changes
themselves. If the source commit is unknown, ancestry is unverified, or
the reconstructed result is unexplained, review the entire squash by
hand. Never guess the incorporated upstream commit from timestamps or
substitute a neighboring commit just to obtain a smaller diff.

## Establish coverage and prepare the adaptation

Search destination history and current code for each candidate and its
follow-up fixes. Check the original source, relevant forks including
their VR implementation, and the final behavior in SE, AE, and VR. Review
ownership, threading, failure paths, resource bindings, and production
CPU/GPU work; an existing similar mechanism is not evidence that it is
better. Separate measured performance from source-based estimates.

A nonempty patch that passes `apply --reverse --check` is evidence that
its textual hunks are present, not proof of complete behavioral coverage.
An empty patch proves nothing. A residue patch restricted to nonconflicted
paths says nothing about conflicted files, even when the reverse check
succeeds. Check every remaining change and required follow-up before
marking a candidate already implemented. Preserve a safe partial
implementation and identify its missing work explicitly.

Keep the exact selected commit list. Group commits only when adjacent in
the original first-parent history and part of the same change; a skipped
commit or merge ends a group. Do not replace a filtered list with a broad
`first^..last` range that can include rejected work. Adapt side-branch and
merge-residue candidates separately when their ancestry is not linear.

Implement approved changes on an isolated work branch. Preserve CSX's
runtime safeguards and user-defined scope, validate in proportion to
risk, and record tests actually run. Use the configured destination Git
identity and the required `Rationale:` and `Implementation:` commit body;
credit external authors and exact source revisions in prose according to
[AGENTS.md](../../AGENTS.md). Mention incorporated follow-up PR numbers
so later reviews can check their coverage.

Commit locally before publication. Explicit authorization must name the
repository and base branch before creating any PR, including a draft.
Publishing or merging requires its own applicable authorization. Keep
`main-VR` linear; retain source merge ancestry on a separate integration
branch only when the agreed integration contract permits it. Reviewing a
sync never authorizes switching, merging into, or rewriting `main-VR`.
