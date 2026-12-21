# Legacy preset compatibility fixtures

These are byte-for-byte copies of the ten historical settings documents
identified in `manifest.json`. They are test inputs, not installable packages.
Keep their bytes and compatibility markers unchanged when runtime defaults or
settings revisions change. Add a separate fixture for another historical format.

`FeaturePresetCompatibilityContract` verifies the inventory and SHA-256 values.
`PresetCompatibility` checks acceptance, rejection and conversion to user-owned
settings. `LookProfiles` exercises the existing migrations and a Visuals
import/export/re-import round trip with these documents, including shallow-water
appearance and preservation of hardware choices.

Revision 34 covers the AMD and NVIDIA profiles. Revision 41 covers the unified
profiles using the shallow-water format supported by the runtime. Old source
fingerprints are provenance; loading does not require the retired generator or
a match with the current source tree.

Current performance choices are tested against the runtime policy, independently
of these historical snapshots. Full settings loads retain saved performance
choices; Visuals imports transfer their supported appearance and optional
interface settings. Explicit saves upgrade legacy settings with the existing
verified original-file backup. Unsupported future formats, wrong runtimes and
malformed settings retain their rejection checks.
