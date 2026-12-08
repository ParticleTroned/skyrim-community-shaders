# CSX release distribution

The public CSX installer is one `CSX_AIO-*.7z` archive. It contains the
production SE/AE/VR plugin, all shipped feature packages and the shader-cache
FOMOD. DevBench and Tracy are disabled. The installer offers VR, SE/AE, or
no prebuilt shader cache; both runtime caches contain standard and Horizon
Fix Water, DOF and reflection variants. Bundling an integration does not bundle its companion
plugin or remove hardware/runtime requirements.

`release-build.yaml` assembles and validates this final archive before
attestation and publication. Staging requires a nonempty
`SKSE/Plugins/CommunityShaders.dll` in both the input and copied core.
Before replacing the AIO, the workflow fully extracts the candidate with
CMake to verify its compressed payloads and requires the plugin DLL,
installer metadata, and selected caches in its archive listing. Failure
stops publication and preserves the original AIO; it never publishes a
plain-AIO fallback. Its upload and attestation patterns select
only `CSX_AIO-*.7z`. Core-only, individual-feature and standalone-cache
archives remain internal workflow artifacts. GitHub adds source ZIP and
tar.gz links automatically; those are not install packages.

Core and AIO packaging includes the repository's unchanged `COPYING`,
`COPYING.LESSER`, and `EXCEPTIONS.md` files under
`SKSE/Plugins/CommunityShaders/Licenses/`. Shader and third-party notices
retain their existing payload locations.

## Feature inventory and release notes

`tools/feature_version_audit.py` uses the same distribution profile as the
shader-cache builder. The inventory follows packaged feature INIs, excludes
hidden/unshipped packages, resolves runtime display names and includes
modules outside `src/Features`, such as True PBR. Every listed module is
part of the CSX core AIO, independent of its inherited standalone metadata.
The obsolete Wetness Effects package is excluded; Wetterness is included.

Module counts are not a count of all CSX capabilities. Visuals
and Performance Tuning are versioned modules; shader-cache management is
a built-in system and must also appear in the release description.
The main feature table lists modules and built-in systems together in
alphabetical display-name order. Performance Tuning has its own row
directly after Performance Overlay. Keep the public feature tables above
the detailed commit history.
Performance Tuning is separate from Performance Overlay and does not
require DevBench. Preserve attribution to Community Shaders, Open Shaders
and other contributors where applicable; AIO inclusion is not an authorship
claim. Do not relabel every inherited technique as exclusive to CSX.

Invisible section markers let reruns replace the feature tables without
removing the later commit history. Legacy audit headings are also handled.
The complete user-facing feature list precedes the technical component
version audit. Release publication requires a successful audit and its
downloaded artifact; missing or empty feature notes cannot be skipped.

Audit defaults select reachable stable CSX tags, including the historical
two-component `csx3.18` tag, and use `origin/main-VR` for PRs. Commit links
point to this CSX repository. Reruns remove the previous generated audit
appendix without replacing the human release notes or their selected
changelog baseline.

## Nexus destination

`nexus-upload.yaml` plans exactly one AIO from a published stable CSX
release. It rejects missing or ambiguous AIO assets and never generates
uploads from individual feature INI metadata. The upload version strips
the `csx` prefix.

Set the explicit `nexus_mod_id` and `nexus_file_group_id` inputs, or the
repository variables `CSX_NEXUS_MOD_ID` and `CSX_NEXUS_FILE_GROUP_ID`.
Both must identify the intended CSX destination; the inherited upstream
Community Shaders mod ID is rejected. With no mod ID, a dry run inspects
the AIO without scheduling an upload; a real upload requires both IDs.
Publishing the GitHub
release triggers only the existing dry run, never a Nexus upload.

Real uploads publish the optional `changelog` input, or the GitHub release
notes with the generated audit removed, through a separate official API
step. Notes exceeding 65,535 UTF-16 units retain a link to the full release.
The final file description must fit 255 units. Prepared notes travel between
jobs in an internal artifact, keeping them out of matrix outputs and the
upload process environment.

Runs for the same game and mod are serialized. Failed version lookups stop
the upload; optional files do not establish that the MAIN version exists.
After a successful upload, a missing changelog can be retried without
uploading the AIO again. Existing nonempty version notes are preserved.
Unknown or inconsistent API results stop publication, and append requests
are never automatically retried. A concurrent publisher outside this
workflow can still race the existing-entry check. A changelog failure is
reported separately from the already completed file upload.

## Validate packaging

The FidelityFX runtime component includes the binary redistribution licence
and third-party notices from the same pinned AMD SDK revision as its DLLs.
It also carries the original notices for the statically linked FidelityFX
and Anti-Lag 2 SDKs. Update both runtime notice hashes when changing the
runtime pin. The Streamline component retains its original NVIDIA notices,
including the NVAPI and Neural Rendering SDK licences.
Home credits identify these technologies; the distributed licence files
remain authoritative. Missing or unverified runtime notices block packaging.

Run the focused release suites before publishing a fork's AIO:

```text
python tests/csx_distribution_test.py
python tests/nexus_changelog_test.py
python tests/csx_release_test.py
python tests/release_fomod_workflow_test.py
```

The workflow suite requires PyYAML, CMake, PowerShell, and Bash. It uses
synthetic release assets without uploading them. Keep measured outcomes
and publication receipts in the ignored local records.
