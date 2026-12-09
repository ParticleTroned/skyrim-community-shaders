"""Generate stored-unit scene bounds without importing editor or renderer code."""
import argparse
import json
import math
import re
import struct
from pathlib import Path
from scene_settings_catalog import (build_entries, write_if_changed, cpp_escape, split_args,
                                    find_matching_brace, find_matching_paren, resolve_numeric_expression, source_numeric_constants,
                                    read_text, mask_cpp_source, collect_numeric_constants)


def numeric_ranges(entries):
    ranges = {}
    for entry in entries:
        if not entry["hasNumericBounds"] or entry["editorSemantic"] != "Numeric":
            continue
        path = "/" + entry["feature"] + "/"
        if entry["serializedPath"]:
            path += entry["serializedPath"] + "/"
        path += entry["serializedKey"].replace("~", "~0").replace("/", "~1")
        if entry["serializedComponent"] >= 0:
            path += "/" + str(entry["serializedComponent"])
        bounds = (entry["minimum"], entry["maximum"])
        if not all(math.isfinite(x) for x in bounds) or bounds[0] >= bounds[1]:
            raise ValueError("Invalid numeric bounds: " + path)
        if path in ranges and ranges[path] != bounds:
            raise ValueError("Ambiguous numeric bounds: " + path)
        ranges[path] = bounds
    return ranges


def add_descriptor_ranges(root, ranges):
    """Reuse the descriptor tables also consumed by CSX controls and sanitizers."""
    shared = collect_numeric_constants(read_text(root / "src/Features/VolumetricLightingTuning.h"))
    shared = {"VolumetricLightingTuning::" + name: value for name, value in shared.items()}

    def add(path, lower, upper, constants):
        def resolve(expression):
            expression = re.sub(r"\b(?:[A-Za-z_]\w*::)+[A-Za-z_]\w*\b",
                                lambda match: repr(shared[match.group()]) if match.group() in shared else match.group(), expression)
            return resolve_numeric_expression(expression, constants)
        bounds = tuple(resolve(x) for x in (lower, upper))
        if any(x is None or not math.isfinite(x) for x in bounds) or bounds[0] >= bounds[1]:
            raise ValueError("Unresolved descriptor range: " + path)
        if path in ranges and ranges[path] != bounds:
            raise ValueError("Conflicting descriptor range: " + path)
        ranges[path] = bounds

    def records(relative, kind):
        path = root / relative
        text = read_text(path)
        constants = source_numeric_constants(path)
        for match in re.finditer(r"\b" + kind + r"\s*\{", mask_cpp_source(text)):
            end = find_matching_brace(text, match.end() - 1)
            yield split_args(text[match.end():end]), constants

    for fields, constants in records("src/Features/Skin.cpp", "Number"):
        if len(fields) >= 6 and fields[0].startswith('"'):
            add("/Skin" + json.loads(fields[0]), fields[3], fields[4], constants)
    for fields, constants in records("src/Features/AdaptiveBalanceAppearance.h", "ScalarField"):
        if len(fields) == 7 and fields[0].startswith('"'):
            add("/AdaptiveBrightness/globalProfile/appearance/" + json.loads(fields[0]), fields[4], fields[5], constants)
    for fields, constants in records("src/Features/AdaptiveBalanceAppearance.h", "TintField"):
        if len(fields) == 5 and fields[0].startswith('"'):
            for component in range(3):
                add("/AdaptiveBrightness/globalProfile/appearance/" + json.loads(fields[0]) + "/" + str(component),
                    "0", fields[4], constants)
    for fields, constants in records("src/Features/AdaptiveBrightness.cpp", "LightingControl"):
        if len(fields) == 9 and fields[5].startswith("&ProfileSettings::"):
            add("/AdaptiveBrightness/globalProfile/" + fields[5].split("::")[-1], fields[7], fields[8], constants)
    path = root / "src/Features/WaterAppearance.cpp"
    text = read_text(path)
    constants = source_numeric_constants(path)
    for match in re.finditer(r"\bDrawWaterSlider\s*\(", mask_cpp_source(text)):
        end = find_matching_paren(text, match.end() - 1)
        fields = split_args(text[match.end():end])
        if len(fields) == 5 and re.fullmatch(r"a_profile\.\w+", fields[1]):
            if any("a_profile." in bound for bound in fields[2:4]):
                continue
            add("/AdaptiveBrightness/globalProfile/water/" + fields[1].split(".")[-1], fields[2], fields[3], constants)
    path = root / "src/Features/DetailMapsConfig.h"
    text = read_text(path)
    for match in re.finditer(r'\{\s*"[^"]+"\s*,\s*"[^"]+"\s*,\s*&Settings::', text):
        end = find_matching_brace(text, match.start())
        fields = split_args(text[match.start() + 1:end])
        if len(fields) == 5:
            add("/DetailMaps/" + json.loads(fields[0]), fields[3], fields[4], {})

    # These arrays use the same stored ProfileSettings type as the global layer.
    text = read_text(root / "src/Features/AdaptiveBrightness.h")
    match = re.search(r"enum class Profile\s*:[^{]+\{([^}]+)\}", text)
    if not match:
        raise ValueError("AdaptiveBrightness profile enumeration was not found")
    count = [field.strip() for field in split_args(match.group(1))].index("Count")
    for path, bounds in list(ranges.items()):
        prefix = "/AdaptiveBrightness/globalProfile/"
        if path.startswith(prefix):
            for index in range(count):
                ranges[f"/AdaptiveBrightness/profiles/{index}/" + path[len(prefix):]] = bounds


def generate(root):
    ranges = numeric_ranges(build_entries(root))
    add_descriptor_ranges(root, ranges)
    return ranges


def write_cpp(ranges, output):
    # Float controls must retain ordered, finite bounds after C++ float rounding.
    for path, bounds in ranges.items():
        rounded = [struct.unpack('f', struct.pack('f', value))[0] for value in bounds]
        if not (-2**63 < rounded[0] < rounded[1] < 2**63):
            raise ValueError("Bounds cannot safely clamp JSON integer values: " + path)
    rows = [f'    {{ "{cpp_escape(path)}", static_cast<double>(static_cast<float>({lo!r})), '
            f'static_cast<double>(static_cast<float>({hi!r})) }},' for path, (lo, hi) in sorted(ranges.items())]
    write_if_changed(output, '#include "Presets/SceneNumericRanges.h"\n#include <array>\n'
                     'namespace Presets::SceneNumericRanges {\n'
                     f'static constexpr std::array<Entry, {len(rows)}> entries = {{{{\n' + "\n".join(rows) +
                     '\n}};\nstd::span<const Entry> Entries() { return entries; }\n}\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    ranges = generate(args.source_dir)
    required = {"/CloudShadows/Opacity", "/Skylighting/MaxZenith", "/LODBlending/LODTerrainBrightness", "/SkySync/FullMoonIntensity"}
    if not required.issubset(ranges) or len(ranges) < 200:
        raise ValueError("Scene numeric range discovery lost required coverage")
    write_cpp(ranges, args.output)
    if args.json:
        write_if_changed(args.json, json.dumps(ranges, indent=2) + "\n")
    print(f"Generated {len(ranges)} stored-unit scene ranges")


if __name__ == "__main__":
    main()
