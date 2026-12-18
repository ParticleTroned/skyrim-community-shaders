"""Bounded production inputs collected from preserved runtime shader requests."""

from __future__ import annotations

import json
from pathlib import Path
import re

import standalone_shader_cache as standalone
import terrain_shader_cache as terrain

MAX_BYTES = 16 * 1024 * 1024
MAX_RECORDS = 20000
ENGINE_STAGES = {"vs_5_0": "VSHADER", "ps_5_0": "PSHADER", "cs_5_0": "CSHADER"}


def depth_defines(source, defines, reverse_z_enabled, *, engine=False):
    """Match feature-factory macros and the Utility/standalone depth fallback."""
    result = [(name, value) for name, value in defines if name != "REVERSE_Z"]
    if reverse_z_enabled:
        value = terrain.reverse_z_value(Path(source).name) if source.startswith("TerrainTessellation/") else (
            "" if engine and source != "Utility.hlsl" else "1")
        result.append(("REVERSE_Z", value))
    return result


def load_manifest(path):
    """Validate complete captured identities without changing their macro order."""
    if path is None:
        return None
    with Path(path).open("rb") as stream:
        raw = stream.read(MAX_BYTES + 1)
    if len(raw) > MAX_BYTES:
        raise ValueError("Captured shader inventory exceeds 16 MiB")
    def unique_pairs(pairs):
        result = {}
        for name, value in pairs:
            if name in result:
                raise ValueError("Duplicate captured inventory field")
            result[name] = value
        return result
    data = json.loads(raw, object_pairs_hook=unique_pairs)
    if (not isinstance(data, dict) or set(data) != {"version", "runtime", "engine", "standalone"}
            or type(data["version"]) is not int or data["version"] != 1 or data["runtime"] not in {"VR", "SE"}
            or not isinstance(data["engine"], list) or not isinstance(data["standalone"], list)
            or not 0 < len(data["engine"]) + len(data["standalone"]) <= MAX_RECORDS):
        raise ValueError("Invalid captured shader inventory")
    for engine, records in ((True, data["engine"]), (False, data["standalone"])):
        for record in records:
            fields = {"source", "profile", "entry", "defines"} | (set() if engine else {"flags"})
            if not isinstance(record, dict) or set(record) != fields:
                raise ValueError("Invalid captured shader request")
            standalone.validate_source(record["source"])
            if record["profile"] not in (ENGINE_STAGES if engine else standalone.STAGES):
                raise ValueError("Invalid captured shader stage")
            if engine:
                stage = {"vs_5_0": "Vertex", "ps_5_0": "Pixel", "cs_5_0": "Compute"}[record["profile"]]
                if not isinstance(record["entry"], str) or not re.fullmatch(r"[A-Za-z0-9_]+:" + stage + r":[0-9A-F]{1,8}", record["entry"]):
                    raise ValueError("Invalid captured engine descriptor")
            elif (record["flags"] != standalone.RELEASE_FLAGS or type(record["flags"]) is not int
                  or not isinstance(record["entry"], str)
                  or record["entry"] not in {"main", "VS_Main", "PS_Main", "TerrainVS", "TerrainHS", "TerrainDS"}):
                raise ValueError("Invalid captured standalone compiler policy")
            defines = record["defines"]
            if not isinstance(defines, list) or not 0 < len(defines) <= 256:
                raise ValueError("Invalid captured shader macros")
            for pair in defines:
                if (not isinstance(pair, list) or len(pair) != 2 or not isinstance(pair[0], str)
                        or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,127}", pair[0]) or pair[0].startswith("D3DCOMPILE_")
                        or not isinstance(pair[1], str) or len(pair[1].encode("utf-8")) > 4096 or "\0" in pair[1]):
                    raise ValueError("Invalid captured production macro")
            if sum(len(n) + len(v.encode("utf-8")) for n, v in defines) > 16000:
                raise ValueError("Captured shader command exceeds its macro bound")
            names = {name for name, _ in defines}
            stage = ENGINE_STAGES[record["profile"]] if engine else standalone.STAGES[record["profile"]][0]
            all_stages = set(ENGINE_STAGES.values()) | {value[0] for value in standalone.STAGES.values()}
            if names & all_stages != {stage} or any(name == "VR" and value not in {"", "1"} for name, value in defines):
                raise ValueError("Captured macros do not match their stage")
            if any(name == "VR" for name, _ in defines) != (data["runtime"] == "VR"):
                raise ValueError("Captured shader runtime does not match its inventory")
    return data


def helper_requests(data, runtime, *, reverse_z_enabled):
    if not data or data["runtime"] != runtime:
        return []
    return [{**record, "defines": depth_defines(record["source"], record["defines"], reverse_z_enabled)}
            for record in data["standalone"]]


def engine_batches(data, runtime, baseline_tasks, *, reverse_z_enabled):
    """Keep every distinct compiler identity while separating filename collisions."""
    if not data or data["runtime"] != runtime:
        return []
    known = set()
    for source, stage, entry, definitions in baseline_tasks:
        pairs = [(token.split("=", 1)[0], token.split("=", 1)[1] if "=" in token else "1") for token in definitions]
        known.add((source, entry, standalone.serialize_defines(pairs)))
    batches = []
    for record in data["engine"]:
        defines = depth_defines(record["source"], record["defines"], reverse_z_enabled, engine=True)
        identity = (record["source"], record["entry"], standalone.serialize_defines(defines))
        if identity in known:
            continue
        known.add(identity)
        key = (record["source"], record["entry"])
        for batch in batches:
            if key not in batch:
                break
        else:
            batch = {}
            batches.append(batch)
        batch[key] = {**record, "defines": defines}
    result = []
    for batch in batches:
        files = {}
        for (source, entry), record in batch.items():
            shader = files.setdefault(source, {"file": source, "configs": {}})
            stage = shader["configs"].setdefault(ENGINE_STAGES[record["profile"]], {"common_defines": [], "entries": []})
            stage["entries"].append({"entry": entry, "defines": [name + "=" + value for name, value in record["defines"]]})
        result.append({"common_defines": [], "file_common_defines": {}, "common_pshader_defines": [],
                       "common_vshader_defines": [], "common_cshader_defines": [], "shaders": list(files.values())})
    return result
