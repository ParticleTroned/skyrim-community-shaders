"""Export exact terrain permutations from a saved CSX recording, without running the game."""

import argparse
import json
from pathlib import Path

MAX_FILE = 256 * 1024 * 1024
MAX_LINE = 8 * 1024 * 1024
MAX_OUTPUT = 1024 * 1024
MAX_RECORDS = 256
SHADERS = {
    "TerrainLighting.hlsl", "TerrainUtility.hlsl",
    "TerrainDecalLighting.hlsl", "TerrainDecalUtility.hlsl",
}
STAGES = {"vs_5_0": "TerrainVS", "hs_5_0": "TerrainHS", "ds_5_0": "TerrainDS"}


def decode_defines(encoded):
    """Decode byte lengths used by ShaderDefines::Serialize, preserving duplicate order."""
    if not isinstance(encoded, str):
        raise ValueError("Missing recorded macro identity")
    data = encoded.encode("utf-8")
    if len(data) > 65536:
        raise ValueError("Recorded macro identity exceeds its limit")
    fields = []
    pos = 0
    while pos < len(data):
        end = data.find(b":", pos, pos + 8)
        if end == -1 or not data[pos:end].isdigit():
            raise ValueError("Invalid macro length prefix")
        size = int(data[pos:end])
        pos = end + 1
        if size > len(data) - pos:
            raise ValueError("Truncated recorded macro")
        fields.append(data[pos:pos + size].decode("utf-8"))
        pos += size
    if len(fields) % 2 or len(fields) > 512:
        raise ValueError("Invalid recorded macro count")
    result = list(zip(fields[::2], fields[1::2]))
    for name, value in result:
        if (not name or len(name) > 128 or not name.isascii()
                or not all(c.isalnum() or c == "_" for c in name)
                or len(value.encode("utf-8")) > 4096 or "\0" in value):
            raise ValueError("Invalid recorded macro")
    return result


def preparation_rows(row):
    if row.get("kind") == "shader_job" and isinstance(row.get("preparation"), dict):
        yield row["preparation"]
    runtime = row.get("runtimeDetail")
    if isinstance(runtime, dict):
        preparation = runtime.get("shaderPreparation")
        if isinstance(preparation, dict):
            yield from preparation.get("requestsDetail", [])


def export_recording(path):
    if path.stat().st_size > MAX_FILE:
        raise ValueError("Recording exceeds 256 MiB")
    records = {}
    incomplete = 0
    total = 0
    with path.open("rb") as stream:
        while line := stream.readline(MAX_LINE + 1):
            total += len(line)
            if len(line) > MAX_LINE or total > MAX_FILE:
                raise ValueError("Recording exceeds bounded input limits")
            row = json.loads(line)
            if not isinstance(row, dict):
                raise ValueError("Recording row must be an object")
            for work in preparation_rows(row):
                if not isinstance(work, dict):
                    raise ValueError("Preparation record must be an object")
                source = work.get("source", "")
                if not isinstance(source, str):
                    continue
                source = source.replace("\\", "/")
                shader = source.removeprefix("Data/Shaders/TerrainTessellation/")
                if shader not in SHADERS or shader == source:
                    continue
                if work.get("metadataFailed") or work.get("inputContract", ""):
                    incomplete += 1
                    continue
                profile = work.get("profile")
                if profile not in STAGES or work.get("entryPoint") != STAGES[profile]:
                    raise ValueError("Invalid recorded terrain stage")
                flags = work.get("flags")
                if type(flags) is not int or not 0 <= flags <= 0xFFFFFFFF:
                    raise ValueError("Invalid recorded compiler flags")
                record = {"shader": shader, "profile": profile, "entryPoint": STAGES[profile],
                          "flags": flags, "defines": decode_defines(work.get("defines"))}
                records[json.dumps(record, separators=(",", ":"))] = record
                if len(records) > MAX_RECORDS:
                    raise ValueError("Recording exceeds 256 unique terrain permutations")
    result = {"version": 1, "permutations": list(records.values())}
    if len(json.dumps(result).encode("utf-8")) > MAX_OUTPUT:
        raise ValueError("Manifest exceeds 1 MiB")
    return result, incomplete


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result, incomplete = export_recording(args.recording)
    if not result["permutations"]:
        parser.error("No complete terrain permutations found; no manifest written")
    # Exclusive creation preserves both the recording and earlier exports.
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(result, stream, separators=(",", ":"))
        stream.write("\n")
    print(f"Exported {len(result['permutations'])} permutations; skipped {incomplete} incomplete inputs")


if __name__ == "__main__":
    main()
