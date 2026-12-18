"""Bounded recorded terrain inputs for the existing standalone release cache."""

from __future__ import annotations

import json
from pathlib import Path
import re

from build_provenance import sha256_bytes
from standalone_shader_cache import EXACT_INPUT_FLAGS, MAX_TASKS, RELEASE_FLAGS, STAGES as SHADER_STAGES, serialize_defines

MAX_BYTES = 1024 * 1024
MAX_RECORDS = 256
MAX_MANIFESTS = 64
SHADERS = {
    "TerrainLighting.hlsl", "TerrainUtility.hlsl",
    "TerrainDecalLighting.hlsl", "TerrainDecalUtility.hlsl",
}
STAGES = {"vs_5_0": "TerrainVS", "hs_5_0": "TerrainHS", "ds_5_0": "TerrainDS"}


def reverse_z_value(shader: str) -> str:
    """Lighting inherits feature-factory macros; Utility uses the numeric fallback."""
    return "1" if "Utility" in shader else ""


def parse_manifest(manifest: object) -> list[dict]:
    """Accept production inputs in the runtime's version-one prewarm format."""
    if (not isinstance(manifest, dict) or set(manifest) != {"version", "permutations"}
            or type(manifest["version"]) is not int or manifest["version"] != 1
            or not isinstance(manifest["permutations"], list)
            or not 0 < len(manifest["permutations"]) <= MAX_RECORDS):
        raise ValueError("Invalid terrain prewarm manifest")
    for record in manifest["permutations"]:
        if (not isinstance(record, dict)
                or set(record) != {"shader", "profile", "entryPoint", "flags", "defines"}
                or not isinstance(record["shader"], str) or record["shader"] not in SHADERS
                or not isinstance(record["profile"], str) or record["profile"] not in STAGES
                or record["entryPoint"] != STAGES[record["profile"]]):
            raise ValueError("Invalid terrain prewarm source or stage")
        if type(record["flags"]) is not int or record["flags"] not in (RELEASE_FLAGS, EXACT_INPUT_FLAGS):
            raise ValueError("Terrain release inputs require production compiler flags")
        defines = record["defines"]
        if not isinstance(defines, list) or len(defines) > 256:
            raise ValueError("Invalid terrain prewarm macros")
        size = 0
        for pair in defines:
            if (not isinstance(pair, list) or len(pair) != 2
                    or not isinstance(pair[0], str) or not re.fullmatch(r"[A-Za-z0-9_]{1,128}", pair[0])
                    or not isinstance(pair[1], str) or "\0" in pair[1]
                    or len(pair[1].encode("utf-8")) > 4096):
                raise ValueError("Invalid terrain prewarm macro pair")
            size += len(pair[0]) + len(pair[1].encode("utf-8"))
        if size > 65536:
            raise ValueError("Terrain prewarm macros exceed their byte limit")
        names = {name for name, _ in defines}
        stage = SHADER_STAGES[record["profile"]][0]
        if (not {stage, "WINPC", "DX11"} <= names
                or names & {value[0] for value in SHADER_STAGES.values()} != {stage}
                or any(name.startswith("D3DCOMPILE_") for name in names)):
            raise ValueError("Terrain prewarm macros do not match a production stage")
        for name, value in defines:
            if (name in {stage, "WINPC", "DX11", "VR"} and value != ""
                    or name == "REVERSE_Z" and value != reverse_z_value(record["shader"])):
                raise ValueError("Terrain prewarm runtime or depth macro is noncanonical")
    return manifest["permutations"]


def unique_fields(pairs) -> dict:
    """Reject ambiguous JSON fields instead of silently choosing a compiler input."""
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate terrain manifest field: {key}")
        result[key] = value
    return result


def read_manifest(path: Path) -> bytes:
    """Bound every read, including fingerprint checks on changed worker inputs."""
    with path.open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES:
        raise ValueError(f"Terrain prewarm manifest exceeds 1 MiB: {path}")
    return data


def manifest_fingerprints(paths) -> dict[str, str]:
    """Hash bounded exports for immutable worker checks."""
    return {str(path): sha256_bytes(read_manifest(Path(path))) for path in paths}


def load_manifests(paths, *, expected_fingerprints=None) -> list[dict]:
    """Read and merge exports without changing them or starting a compiler."""
    if len(paths) > MAX_MANIFESTS:
        raise ValueError("Too many terrain prewarm manifests")
    records = {}
    for path in paths:
        data = read_manifest(Path(path))
        if expected_fingerprints is not None and expected_fingerprints.get(str(path)) != sha256_bytes(data):
            raise ValueError(f"Terrain manifest changed before parsing: {path}")
        try:
            parsed = parse_manifest(json.loads(data, object_pairs_hook=unique_fields))
        except (ValueError, RecursionError) as error:
            raise ValueError(f"Invalid terrain manifest {path}: {error}") from error
        for record in parsed:
            key = (record["shader"], record["profile"], record["entryPoint"], record["flags"],
                   serialize_defines(record["defines"]))
            records.setdefault(key, record)
            if len(records) > MAX_TASKS:
                raise ValueError("Too many terrain release permutations")
    return list(records.values())


def release_requests(records, runtime: str, features: dict[str, bool], *, reverse_z_enabled: bool) -> list[dict]:
    """Keep recorded inputs, selecting the runtime and projecting the chosen depth mode."""
    if runtime not in {"SE", "VR"}:
        raise ValueError(f"invalid runtime: {runtime}")
    if not records or not features.get("TerrainTessellation", False):
        return []
    if reverse_z_enabled and not features.get("ReverseZ", False):
        raise ValueError("Terrain Reverse Z inputs require the loaded Reverse Z feature")
    requests = []
    for record in records:
        if any(name == "VR" for name, _ in record["defines"]) != (runtime == "VR"):
            continue
        defines = [(name, value) for name, value in record["defines"] if name != "REVERSE_Z"]
        if reverse_z_enabled:
            defines.append(("REVERSE_Z", reverse_z_value(record["shader"])))
        requests.append({"source": "TerrainTessellation/" + record["shader"],
                         "profile": record["profile"], "entry": record["entryPoint"],
                         "flags": record["flags"], "defines": defines})
    return requests
