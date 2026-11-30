#!/usr/bin/env python3
"""Build a distributable shader disk cache for this repo.

Produces the managed layout the runtime consumes at Data/ShaderCache/:
  ShaderCache/Optimized.{A,B}.csxpack
  ShaderCache/Developer.{A,B}.csxpack
  ShaderCache/Info.ini
  ShaderCache/PackManifest.json

Packaged archives contain the raw cache variants consumed by the release AIO
FOMOD assembler. They intentionally contain no installer or runtime detection.

The default cache targets this repo's shipped distribution profile. Named
profiles can preserve a maintainer-approved tester feature set without changing
the default release behavior. Shipped SE and VR builds compile compatibility
variants into one pack; runtime selects them without an installer choice.

Usage:
  python tools/build-shader-cache.py --runtime both --package
"""

from __future__ import annotations

import argparse
import configparser
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import struct
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
from typing import Any

TOOLS_DIRECTORY = Path(__file__).resolve().parent
if str(TOOLS_DIRECTORY) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIRECTORY))

from build_provenance import (
    DEFAULT_SHADER_CONTRACT_FILES,
    canonical_bytes,
    sha256_bytes,
    shader_contract_identity,
)


from shader_cache_manifest import (
    SCHEMA_VERSION as MANIFEST_SCHEMA_VERSION,
    STAGE_EXTENSIONS,
    compile_task_defines,
    prepare_fxc_defines,
)
from shader_bytecode import validate_dxbc
import standalone_shader_cache

REPO = Path(__file__).resolve().parent.parent
CACHE_DIRECTORY = "ShaderCache"
CACHE_EXTENSIONS = frozenset(STAGE_EXTENSIONS.values())
INFO_FILE_NAME = "Info.ini"
MANIFEST_FILE_NAME = "Manifest.json"
PACK_MANIFEST_FILE_NAME = "PackManifest.json"
PACK_LANES = {
    "Optimized.A.csxpack": 1,
    "Optimized.B.csxpack": 1,
    "Developer.A.csxpack": 2,
    "Developer.B.csxpack": 2,
}
PACK_FILE_NAMES = tuple(PACK_LANES)
PACK_FORMAT_VERSION = 1
PACK_MANIFEST_SCHEMA_VERSION = 2
PACK_MAX_RECORD_SIZE = 512 * 1024 * 1024
COMPATIBILITY_VARIANTS_FILE = Path("config/shader-compatibility-variants.json")
PUBLICATION_REPLACE_ATTEMPTS = 20
PUBLICATION_REPLACE_RETRY_SECONDS = 0.5
CAPTURED_VARIANT_COUNT_KEY = "captured_shader_variants"
NORMALIZED_VARIANT_COUNT_KEY = "normalized_shader_variants"
CSX_PLUGIN_VERSION_PATTERN = re.compile(
    r"^CSX (?P<version>[0-9]+\.[0-9]+(?:\.[0-9]+)?)-(?P<runtime>SE|VR)$"
)
HORIZON_FIX_SHORT_NAME = "HorizonFix"
HORIZON_FIX_CACHE_DIRECTORY = f"{CACHE_DIRECTORY}-HorizonFix"
HORIZON_FIX_SHADER_FILE = "Water.hlsl"
HIDDEN_FEATURE_PATTERN = re.compile(
    r"IsHiddenFromUserView[^\{]*\{\s*return\s+true\s*;",
    re.DOTALL,
)
FEATURE_SHORT_NAME_PATTERN = re.compile(
    r'GetShortName[^\{]*\{\s*return\s+"([^"]+)"',
    re.DOTALL,
)
FEATURE_SHORT_NAME_CONSTANT_PATTERN = re.compile(
    r'kFeatureShortName\s*=\s*"([^"]+)"',
    re.DOTALL,
)
FEATURE_SHADER_DEFINE_PATTERN = re.compile(
    r'GetShaderDefineName[^\{]*\{\s*return\s+"([^"]+)"',
    re.DOTALL,
)
FEATURE_SHADER_ABI_PATTERN = re.compile(
    r'GetShaderCacheAbiVersion[^\{]*\{\s*return\s+"([^"]*)"',
    re.DOTALL,
)


RUNTIME_EXCLUDED_FEATURES = {
    "SE": {"VR"},
    "VR": set(),
}

# Distribution profile transforms. The source validation configs are still
# useful as compile inventories, but cache profiles select the feature state
# represented by the compiled bytecode and Info.ini metadata.
NON_SHIPPED_FEATURES = {
    "WetnessEffects": {
        "define": "WETNESS_EFFECTS",
        "package": "Wetness Effects",
    },
}
NON_SHIPPED_DEFINES = {
    feature["define"]
    for feature in NON_SHIPPED_FEATURES.values()
}
DEBUG_PROFILE_DEFINES = {
    "DEBUG",
    "_DEBUG",
    "D3D_DEBUG_INFO",
    "D3DCOMPILE_DEBUG",
    "D3DCOMPILE_SKIP_OPTIMIZATION",
}
OBSOLETE_CAPTURE_DEFINES = frozenset({"VANILLA_FRESNEL", "HDR_OUTPUT"})
NON_SHIPPED_PACKAGES = {
    feature["package"]
    for feature in NON_SHIPPED_FEATURES.values()
}

# A clean SE capture records only the permutations exercised by that load
# order. Keep separately observed SE-valid RunGrass permutations in a release
# overlay so the distributed cache remains useful across modlists. These are
# deliberately never added to the VR inventory.
CROSS_MODLIST_SHADER_VARIANTS = {
    "RunGrass.hlsl": {
        "PSHADER": {
            "Grass:Pixel:1": (),
            "Grass:Pixel:10006": ("DO_ALPHA_TEST",),
        },
        "VSHADER": {
            "Grass:Vertex:0": (),
            "Grass:Vertex:5": (),
            "Grass:Vertex:7": (),
        },
    },
}


# Lighting shares unskinned eye, hair and decal descriptors across SE/AE and VR.
SHARED_SHADER_VARIANTS = {
    "Lighting.hlsl": {
        "PSHADER": {
            "Lighting:Pixel:10000001": ("EYE",),
            "Lighting:Pixel:6108001": ("DEPTH_WRITE_DECALS", "DO_ALPHA_TEST", "HAIR"),
            "Lighting:Pixel:6108011": ("DEFERRED", "DEPTH_WRITE_DECALS", "DO_ALPHA_TEST", "HAIR"),
            "Lighting:Pixel:6118001": ("ANISO_LIGHTING", "DEPTH_WRITE_DECALS", "DO_ALPHA_TEST", "HAIR"),
            "Lighting:Pixel:6118011": ("ANISO_LIGHTING", "DEFERRED", "DEPTH_WRITE_DECALS", "DO_ALPHA_TEST", "HAIR"),
        },
    },
}


@dataclass(frozen=True)
class CacheProfile:
    name: str
    display_name: str
    supported_runtimes: frozenset[str]
    disabled_features: frozenset[str]
    excluded_defines: frozenset[str]
    global_defines: tuple[str, ...]
    file_defines: dict[str, tuple[str, ...]]


@dataclass(frozen=True)
class FeatureContract:
    short_name: str
    package_name: str
    shader_define: str | None
    shader_abi: str | None


@dataclass(frozen=True)
class DistributionProfile:
    excluded_short_names: frozenset[str]
    excluded_packages: frozenset[str]
    excluded_defines: frozenset[str]
    horizon_fix_define: str


@dataclass(frozen=True)
class CacheVariant:
    name: str
    directory: str
    horizon_fix_enabled: bool


STANDARD_CACHE_VARIANT = CacheVariant("standard", CACHE_DIRECTORY, False)
HORIZON_FIX_CACHE_VARIANT = CacheVariant(
    "horizon-fix",
    HORIZON_FIX_CACHE_DIRECTORY,
    True,
)
CACHE_VARIANTS = (
    STANDARD_CACHE_VARIANT,
    HORIZON_FIX_CACHE_VARIANT,
)


def compatibility_variant_manifest(source_root: Path) -> dict[str, dict[str, Any]]:
    path = source_root / COMPATIBILITY_VARIANTS_FILE
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise SystemExit(f"invalid shader compatibility variant manifest {path}: {exc}") from exc
    if (
        not isinstance(document, dict)
        or document.get("schema") != "csx.shader.compatibility.variants"
        or type(document.get("schemaVersion")) is not int
        or document.get("schemaVersion") != 1
        or not isinstance(document.get("variants"), list)
    ):
        raise SystemExit(f"unsupported shader compatibility variant manifest: {path}")
    variants: dict[str, dict[str, Any]] = {}
    for variant in document["variants"]:
        if not isinstance(variant, dict) or not isinstance(variant.get("id"), str):
            raise SystemExit(f"malformed shader compatibility variant in {path}")
        if variant["id"] in variants:
            raise SystemExit(f"duplicate shader compatibility variant {variant['id']!r}")
        if not isinstance(variant.get("registrations"), list) or not isinstance(
            variant.get("shaderDefinesBySource"), dict
        ):
            raise SystemExit(f"malformed shader compatibility variant {variant['id']!r}")
        identities: set[str] = set()
        for registration in variant["registrations"]:
            canonical_compatibility_registration(registration)
            identity = registration["identity"]
            if identity in identities:
                raise SystemExit(f"duplicate compatibility identity {identity!r} in {variant['id']!r}")
            identities.add(identity)
        variants[variant["id"]] = variant
    if "default" not in variants or "legacy-horizon-fix" not in variants:
        raise SystemExit("compatibility manifest must define default and legacy-horizon-fix")
    return variants


def normalize_shader_source(value: str, identity: str) -> str:
    value = value.lower().replace("\\", "/")
    if value.startswith("/") or ":" in value:
        raise SystemExit(f"shader source scope must be a relative path for {identity}")
    components = [
        component for component in value.split("/") if component not in ("", ".")
    ]
    if ".." in components:
        raise SystemExit(f"shader source scope contains traversal for {identity}")
    if components and components[0] == "data":
        components.pop(0)
    value = "/".join(components)
    if not value:
        raise SystemExit(f"shader source scope is empty for {identity}")
    return value


def canonical_compatibility_registration(registration: dict[str, Any]) -> str:
    required = (
        "identity",
        "contractMajor",
        "currentMinor",
        "minimumCompatibleMinor",
        "maximumCompatibleMinor",
        "resourceFingerprint",
        "scopes",
    )
    if not isinstance(registration, dict) or any(
        field not in registration for field in required
    ):
        raise SystemExit("compatibility registration is missing required fields")
    identity = registration["identity"]
    if (
        not isinstance(identity, str)
        or not identity
        or len(identity) > 128
        or identity.startswith(".")
        or identity.endswith(".")
        or any(character not in "abcdefghijklmnopqrstuvwxyz0123456789._-" for character in identity)
    ):
        raise SystemExit(f"invalid compatibility identity {identity!r}")
    major = registration["contractMajor"]
    current = registration["currentMinor"]
    minimum = registration["minimumCompatibleMinor"]
    maximum = registration["maximumCompatibleMinor"]
    if (
        not all(
            type(value) is int and 0 <= value <= 0xFFFFFFFF
            for value in (major, current, minimum, maximum)
        )
        or major == 0
        or not minimum <= current <= maximum
    ):
        raise SystemExit(f"invalid shader-facing version range for {identity}")
    fingerprint = registration["resourceFingerprint"]
    if (
        not isinstance(fingerprint, str)
        or len(fingerprint.encode("utf-8")) > 512
        or any(ord(character) < 0x20 or ord(character) == 0x7F for character in fingerprint)
    ):
        raise SystemExit(f"invalid compatibility resource fingerprint for {identity}")
    if not isinstance(registration["scopes"], list) or not 1 <= len(registration["scopes"]) <= 64:
        raise SystemExit(f"compatibility registration {identity} requires one to 64 scopes")
    scope_names = {
        "shader-family": (1, "family"),
        "shader-source": (2, "source"),
        "feature": (3, "feature"),
        "global": (4, "global"),
    }
    scopes: list[tuple[int, str, str]] = []
    for scope in registration["scopes"]:
        if (
            not isinstance(scope, dict)
            or not isinstance(scope.get("kind"), str)
            or scope["kind"] not in scope_names
        ):
            raise SystemExit(f"invalid compatibility scope for {identity}")
        if scope["kind"] in {"shader-source", "feature"}:
            raise SystemExit(
                f"unsupported compatibility scope for {identity}: {scope['kind']}"
            )
        order, canonical_name = scope_names[scope["kind"]]
        value = "" if scope["kind"] == "global" else scope.get("value")
        if not isinstance(value, str) or (scope["kind"] != "global" and not value):
            raise SystemExit(f"invalid compatibility scope value for {identity}")
        if (
            len(value.encode("utf-8")) > 512
            or any(ord(character) < 0x20 or ord(character) == 0x7F for character in value)
        ):
            raise SystemExit(f"invalid compatibility scope value for {identity}")
        value = value.encode("utf-8").lower().decode("utf-8")
        if scope["kind"] == "shader-source":
            value = normalize_shader_source(value, identity)
        scopes.append((order, canonical_name, value))
    if not scopes:
        raise SystemExit(f"compatibility registration {identity} has no scopes")
    scopes = sorted(set(scopes))
    lines = [
        f"identity={identity}",
        f"contract={major}.{current}",
        f"compatible={minimum}-{maximum}",
        f"resource={registration['resourceFingerprint']}",
        *(f"scope={name}:{value}" for _, name, value in scopes),
    ]
    return "\n".join(lines)


def canonical_compatibility_requirement_set(registrations: list[dict[str, Any]]) -> str:
    canonical = sorted(
        (registration["identity"], canonical_compatibility_registration(registration))
        for registration in registrations
    )
    return "".join(f"{len(value.encode('utf-8'))}:{value}\n" for _, value in canonical)


def canonical_compatibility_domain_registration(
    registration: dict[str, Any],
) -> str:
    canonical = canonical_compatibility_registration(registration)
    lines = canonical.split("\n")
    return "\n".join(
        (
            lines[0],
            f"contract-major={registration['contractMajor']}",
            *(
                line
                for line in lines
                if line.startswith("resource=") or line.startswith("scope=")
            ),
        )
    )


def canonical_compatibility_domain_set(
    registrations: list[dict[str, Any]],
) -> str:
    canonical = sorted(
        (
            registration["identity"],
            canonical_compatibility_domain_registration(registration),
        )
        for registration in registrations
    )
    return "".join(f"{len(value.encode('utf-8'))}:{value}\n" for _, value in canonical)


def compatibility_registration_applies(
    registration: dict[str, Any],
    shader_family: str,
    shader_source: str,
    features: set[str],
) -> bool:
    family = shader_family.encode("utf-8").lower().decode("utf-8")
    source = normalize_shader_source(shader_source, registration.get("identity", "provider"))
    normalized_features = {feature.lower() for feature in features}
    for scope in registration.get("scopes", []):
        kind = scope.get("kind")
        value = str(scope.get("value", "")).encode("utf-8").lower().decode("utf-8")
        if kind == "global":
            return True
        if kind == "shader-family" and value == family:
            return True
        if kind == "shader-source":
            value = normalize_shader_source(
                value, registration.get("identity", "provider")
            )
            if value == source or source.endswith("/" + value):
                return True
        if kind == "feature" and value in normalized_features:
            return True
    return False


def canonical_compatibility_requirement_for_shader(
    registrations: list[dict[str, Any]],
    shader_family: str,
    shader_source: str,
    features: set[str] | None = None,
) -> str:
    return canonical_compatibility_requirement_set(
        applicable_compatibility_registrations(
            registrations, shader_family, shader_source, features
        )
    )


def applicable_compatibility_registrations(
    registrations: list[dict[str, Any]],
    shader_family: str,
    shader_source: str,
    features: set[str] | None = None,
) -> list[dict[str, Any]]:
    return sorted(
        (
            registration
            for registration in registrations
            if compatibility_registration_applies(
                registration,
                shader_family,
                shader_source,
                features or set(),
            )
        ),
        key=lambda registration: registration["identity"],
    )


def sha256_hex(value: str) -> str:
    return hashlib.sha256(value.encode("utf-8")).hexdigest()


def validate_shader_pack(
    path: Path,
    expected_lane: int,
    expected_pack_set_id: str | None = None,
    *,
    inspect_record: Callable[[str, str, str, bytes], None] | None = None,
) -> dict[str, int | str]:
    """Validate the exact committed pack format consumed by the C++ runtime."""
    if expected_pack_set_id is not None and not valid_pack_set_id(
        expected_pack_set_id
    ):
        raise SystemExit("expected pack-set identity is invalid or reserved")
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise SystemExit(f"failed to read shader pack {path}: {exc}") from exc
    if len(data) < 80:
        raise SystemExit(f"shader pack is shorter than its file header: {path}")
    magic, version, lane, generation, pack_set_id, reserved, header_hash = struct.unpack_from(
        "<8sIIQ16sQ32s", data, 0
    )
    if (
        magic != b"CSXSPK1\0"
        or version != PACK_FORMAT_VERSION
        or lane != expected_lane
        or pack_set_id == b"\0" * 16
        or reserved
        or (
            expected_pack_set_id is not None
            and pack_set_id.hex() != expected_pack_set_id
        )
        or header_hash != hashlib.sha256(data[:48]).digest()
    ):
        raise SystemExit(f"shader pack has an invalid file header: {path}")
    offset = 80
    records = 0
    previous_sequence = 0
    while offset < len(data):
        if len(data) - offset < 128:
            raise SystemExit(f"shader pack contains an incomplete record tail: {path}")
        (
            record_magic,
            record_version,
            record_reserved,
            sequence,
            logical_size,
            exact_size,
            metadata_size,
            record_reserved2,
            bytecode_size,
            payload_hash,
        ) = struct.unpack_from("<8sIIQIIIIQ32s", data, offset)
        payload_size = logical_size + exact_size + metadata_size + bytecode_size
        total_size = 80 + payload_size + 48
        if (
            record_magic != b"CSXREC1\0"
            or record_version != PACK_FORMAT_VERSION
            or record_reserved
            or record_reserved2
            or sequence <= previous_sequence
            or sequence == 0xFFFFFFFFFFFFFFFF
            or not logical_size
            or not exact_size
            or not bytecode_size
            or payload_size > PACK_MAX_RECORD_SIZE
            or offset + total_size > len(data)
        ):
            raise SystemExit(f"shader pack has an invalid record header: {path}")
        payload = data[offset + 80 : offset + 80 + payload_size]
        trailer_magic, trailer_size, trailer_hash = struct.unpack_from(
            "<8sQ32s", data, offset + 80 + payload_size
        )
        actual_hash = hashlib.sha256(payload).digest()
        if (
            trailer_magic != b"CSXCMT1\0"
            or trailer_size != total_size
            or payload_hash != actual_hash
            or trailer_hash != actual_hash
        ):
            raise SystemExit(f"shader pack has an invalid committed record: {path}")
        if inspect_record is not None:
            exact_offset = logical_size + exact_size
            bytecode_offset = exact_offset + metadata_size
            try:
                inspect_record(
                    payload[:logical_size].decode("utf-8"),
                    payload[logical_size:exact_offset].decode("utf-8"),
                    payload[exact_offset:bytecode_offset].decode("utf-8"),
                    payload[bytecode_offset:],
                )
            except UnicodeError as exc:
                raise SystemExit(f"shader pack record text is not UTF-8: {path}") from exc
        records += 1
        previous_sequence = sequence
        offset += total_size
    return {
        "lane": lane,
        "valid": True,
        "generation": generation,
        "recordCount": records,
        "packSetId": pack_set_id.hex(),
    }


def valid_pack_set_id(value: object) -> bool:
    return (
        isinstance(value, str)
        and re.fullmatch(r"[0-9a-f]{32}", value) is not None
        and value != "0" * 32
    )


def validate_depth_variants(value: object, compatibility_variants: list[str]) -> dict:
    """Validate optional build-time coverage without changing runtime record keys."""
    if not isinstance(value, dict) or not value or not set(value) <= {"off", "on"}:
        raise SystemExit("managed cache has invalid depth variants")
    for depth, variants in value.items():
        if not isinstance(variants, dict) or set(variants) != set(compatibility_variants):
            raise SystemExit(f"managed cache depth {depth} has incomplete compatibility coverage")
        for name, keys in variants.items():
            if (not isinstance(keys, list) or not keys or
                    any(not isinstance(key, str) or not re.fullmatch(r"[0-9a-f]{64}", key) for key in keys) or
                    keys != sorted(set(keys))):
                raise SystemExit(f"managed cache depth {depth}/{name} has invalid record identities")
    return value


def validate_pack_manifest_contract(
    pack_manifest: object,
    expected_runtime: str,
    pack_stats: dict[str, dict[str, int | str]],
    *,
    expected_shader_cache_abi: str | None = None,
    required_compatibility_variants: tuple[str, ...] = (),
    required_depth_modes: tuple[str, ...] = (),
) -> dict[str, Any]:
    """Validate the canonical manifest/file contract used by all packagers."""
    if not isinstance(pack_manifest, dict):
        raise SystemExit("managed pack manifest must be an object")

    # JSON booleans and floats are not version integers even though Python's
    # ordinary equality would make True == 1 and 2.0 == 2.
    def manifest_count(value: object, label: str) -> int:
        if (
            isinstance(value, bool)
            or not isinstance(value, int)
            or value < 0
            or value > 0xFFFFFFFFFFFFFFFF
        ):
            raise SystemExit(
                f"managed pack manifest {label} must be a nonnegative integer"
            )
        return value

    pack_set_id = pack_manifest.get("packSetId")
    variants = pack_manifest.get("compatibilityVariants")
    schema_version = manifest_count(
        pack_manifest.get("schemaVersion"), "schemaVersion"
    )
    format_version = manifest_count(
        pack_manifest.get("formatVersion"), "formatVersion"
    )
    if (
        pack_manifest.get("schema") != "csx.shader-cache.pack-manifest"
        or schema_version != PACK_MANIFEST_SCHEMA_VERSION
        or format_version != PACK_FORMAT_VERSION
        or pack_manifest.get("fileStateSemantics") != "installation-baseline-v1"
        or pack_manifest.get("hashAlgorithm") != "sha256"
        or pack_manifest.get("runtime") != expected_runtime
        or not isinstance(pack_manifest.get("shaderCacheABI"), str)
        or not pack_manifest["shaderCacheABI"]
        or not valid_pack_set_id(pack_set_id)
        or not isinstance(variants, list)
        or not variants
        or any(not isinstance(value, str) or not value for value in variants)
        or len(set(variants)) != len(variants)
        or "default" not in variants
    ):
        raise SystemExit("managed pack manifest metadata is invalid")

    if (
        expected_shader_cache_abi is not None
        and pack_manifest["shaderCacheABI"] != expected_shader_cache_abi
    ):
        raise SystemExit("managed pack manifest disagrees with Info.ini ShaderCacheABI")
    if not set(required_compatibility_variants).issubset(variants):
        raise SystemExit("managed pack manifest is missing required compatibility variants")
    depths = validate_depth_variants(pack_manifest["depthVariants"], variants) if "depthVariants" in pack_manifest else {}
    if not set(required_depth_modes).issubset(depths):
        raise SystemExit("managed pack manifest is missing required depth variants")

    if set(pack_stats) != set(PACK_FILE_NAMES):
        raise SystemExit("managed pack validation requires exactly four fixed pack files")

    optimized_count = manifest_count(
        pack_manifest.get("optimizedRecordCount"), "optimizedRecordCount"
    )
    developer_count = manifest_count(
        pack_manifest.get("developerRecordCount"), "developerRecordCount"
    )
    if depths and len({key for coverage in depths.values() for keys in coverage.values() for key in keys}) != optimized_count:
        raise SystemExit("managed cache depth coverage disagrees with its optimized record baseline")
    manifest_files = pack_manifest.get("files")
    if not isinstance(manifest_files, dict) or set(manifest_files) != set(
        PACK_FILE_NAMES
    ):
        raise SystemExit(
            "managed pack manifest must describe exactly four fixed pack files"
        )
    for file_name, expected_lane in PACK_LANES.items():
        entry = manifest_files.get(file_name)
        if not isinstance(entry, dict) or set(entry) != {
            "lane",
            "generation",
            "recordCount",
        }:
            raise SystemExit(
                f"managed pack manifest has an invalid entry for {file_name}"
            )
        lane = manifest_count(entry.get("lane"), f"{file_name}.lane")
        manifest_count(entry.get("generation"), f"{file_name}.generation")
        manifest_count(entry.get("recordCount"), f"{file_name}.recordCount")
        if lane != expected_lane:
            raise SystemExit(
                f"managed pack manifest has the wrong lane for {file_name}"
            )

    def adjacent_generations(first: int, second: int) -> bool:
        return abs(first - second) == 1

    for first, second in (
        ("Optimized.A.csxpack", "Optimized.B.csxpack"),
        ("Developer.A.csxpack", "Developer.B.csxpack"),
    ):
        first_generation = manifest_count(
            manifest_files[first]["generation"], f"{first}.generation"
        )
        second_generation = manifest_count(
            manifest_files[second]["generation"], f"{second}.generation"
        )
        if not adjacent_generations(first_generation, second_generation):
            raise SystemExit(
                f"managed pack manifest has ambiguous A/B baseline generations: {first}, {second}"
            )

    if (
        optimized_count
        != sum(
            manifest_count(
                manifest_files[name]["recordCount"], f"{name}.recordCount"
            )
            for name in PACK_FILE_NAMES
            if name.startswith("Optimized")
        )
        or developer_count
        != sum(
            manifest_count(
                manifest_files[name]["recordCount"], f"{name}.recordCount"
            )
            for name in PACK_FILE_NAMES
            if name.startswith("Developer")
        )
    ):
        raise SystemExit("managed pack manifest disagrees with its pack files")
    for file_name, stats in pack_stats.items():
        expected_lane = PACK_LANES[file_name]
        actual_lane = manifest_count(
            stats.get("lane", expected_lane), f"actual {file_name}.lane"
        )
        actual_generation = manifest_count(
            stats.get("generation"), f"actual {file_name}.generation"
        )
        actual_record_count = manifest_count(
            stats.get("recordCount"), f"actual {file_name}.recordCount"
        )
        baseline = manifest_files[file_name]
        baseline_generation = manifest_count(
            baseline["generation"], f"{file_name}.generation"
        )
        baseline_record_count = manifest_count(
            baseline["recordCount"], f"{file_name}.recordCount"
        )
        if stats.get("valid", True) is not True or actual_lane != expected_lane:
            raise SystemExit("managed pack manifest disagrees with its pack files")
        if stats.get("packSetId") != pack_set_id:
            raise SystemExit("managed pack manifest disagrees with its pack files")
        if actual_generation < baseline_generation or (
            actual_generation == baseline_generation
            and actual_record_count < baseline_record_count
        ):
            raise SystemExit("managed pack manifest disagrees with its pack files")
    for first, second in (
        ("Optimized.A.csxpack", "Optimized.B.csxpack"),
        ("Developer.A.csxpack", "Developer.B.csxpack"),
    ):
        if int(pack_stats[first]["generation"]) == int(
            pack_stats[second]["generation"]
        ):
            raise SystemExit(
                f"managed cache lane has ambiguous A/B generations: {first}, {second}"
            )
    return pack_manifest


def shader_pack_record_identity(
    relative: str,
    content_contract: str,
    registrations: list[dict[str, Any]],
    source: str | None = None,
    compiled_content: dict | None = None,
) -> dict[str, str]:
    family = relative.split("/", 1)[0].lower()
    applicable = applicable_compatibility_registrations(
        registrations, family, f"Shaders/{source}" if source else f"Shaders/{family}.hlsl"
    )
    requirement = canonical_compatibility_requirement_set(applicable)
    domain = canonical_compatibility_domain_set(applicable)
    logical_key = f"{relative}|compat-domain={sha256_hex(domain)}"
    return {
        "logicalKey": logical_key,
        "exactKey": (
            f"{logical_key}|content={content_contract}|compat={sha256_hex(requirement)}"
        ),
        "metadata": json.dumps(
            {
                "schemaVersion": 3,
                "contentContract": content_contract,
                "compatibilityDomain": domain,
                "compatibilityRequirementSet": requirement,
                "compatibilityRanges": [
                    {
                        field: registration[field]
                        for field in (
                            "identity", "contractMajor", "currentMinor",
                            "minimumCompatibleMinor", "maximumCompatibleMinor",
                        )
                    }
                    for registration in applicable
                ],
                **({"contentReuse": {**compiled_content, "compatibility": sha256_hex(requirement)}}
                   if compiled_content is not None else {}),
            },
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
        ),
    }


class PackagedCompatibilityInventory:
    """Verify exported record identities and the coverage of declared variants."""

    def __init__(self, source_root: Path, declared_variants: list[str], standalone_inputs: dict | None = None,
                 depth_variants: dict | None = None) -> None:
        variants = compatibility_variant_manifest(source_root)
        if (
            not isinstance(declared_variants, list)
            or not declared_variants
            or any(not isinstance(name, str) or name not in variants for name in declared_variants)
        ):
            raise SystemExit("packaged cache declares an unknown compatibility variant")
        self.variants = {name: variants[name] for name in declared_variants}
        self.standalone_inputs = standalone_shader_cache.validate_pack_inputs(standalone_inputs if standalone_inputs is not None else {})
        self.depth_variants = validate_depth_variants(depth_variants, declared_variants) if depth_variants is not None else {}
        self.records: dict[str, dict[str, tuple[str, str, str | None, bytes]]] = {}

    def inspector(self, file_name: str) -> Callable[[str, str, str, bytes], None]:
        records = self.records.setdefault(file_name, {})

        def inspect(logical: str, exact: str, metadata_text: str, bytecode: bytes) -> None:
            error = None
            try:
                relative = logical.split("|", 1)[0]
                task = self.standalone_inputs.get(relative)
                extension = standalone_shader_cache.STAGES[task["profile"]][1] if task else Path(relative).suffix
                validate_dxbc(bytecode, extension)
                metadata = json.loads(metadata_text)
                if isinstance(metadata, dict) and "contentReuse" in metadata:
                    import shader_content_reuse
                    requirement = metadata.get("compatibilityRequirementSet")
                    if not isinstance(requirement, str):
                        raise ValueError("invalid shader compatibility requirement set")
                    shader_content_reuse.validate_record(metadata["contentReuse"], hashlib.sha256(bytecode).hexdigest(),
                        sha256_hex(requirement))
            except ValueError as exc:
                error = str(exc)
            # Only visible records participate in admission; obsolete generations can be ignored.
            records[exact] = (logical, metadata_text, error, hashlib.sha256(bytecode).digest())

        return inspect

    def identify(self, logical: str, exact: str, metadata_text: str, bytecode_error: str | None) -> tuple[set[str], tuple[str, str]]:
        relative = logical.split("|", 1)[0]
        task = self.standalone_inputs.get(relative)
        if task is None and not re.fullmatch(r"[A-Za-z0-9_-]+/[0-9A-F]{1,8}(?:_[0-9A-F]{8})?\.(?:pso|vso|cso)", relative):
            raise SystemExit(f"packaged shader record has an invalid cache path: {relative!r}")
        try:
            metadata = json.loads(metadata_text)
        except json.JSONDecodeError as exc:
            raise SystemExit(f"packaged shader record has invalid metadata: {relative}") from exc
        content = metadata.get("contentContract") if isinstance(metadata, dict) else None
        if not isinstance(content, str) or not re.fullmatch(r"[0-9a-f]{32}", content):
            raise SystemExit(f"packaged shader record has invalid content identity: {relative}")
        if bytecode_error is not None:
            raise SystemExit(f"invalid packaged shader bytecode {relative}: {bytecode_error}")
        matching = set()
        reuse = metadata.get("contentReuse")
        compiled_content = {name: reuse[name] for name in ("key", "abi", "bytecodeHash")} if isinstance(reuse, dict) and all(name in reuse for name in ("key", "abi", "bytecodeHash")) else None
        for name, variant in self.variants.items():
            expected = shader_pack_record_identity(relative, content, variant["registrations"], task["source"] if task else None, compiled_content)
            if logical == expected["logicalKey"] and exact == expected["exactKey"] and metadata_text == expected["metadata"]:
                matching.add(name)
        if not matching:
            raise SystemExit(f"packaged shader record disagrees with its canonical compatibility identity: {relative}")
        return matching, (relative, content)

    def validate(self, pack_stats: dict[str, dict[str, int | str]]) -> None:
        names = ("Optimized.A.csxpack", "Optimized.B.csxpack")
        newest = max(int(pack_stats[name]["generation"]) for name in names)
        visible = {}
        for name in sorted(names, key=lambda value: int(pack_stats[value]["generation"])):
            generation = int(pack_stats[name]["generation"])
            if generation == newest or (generation != 0 and generation + 1 == newest):
                visible.update(self.records.get(name, {}))
        identities = {
            exact: self.identify(logical, exact, metadata, error)
            for exact, (logical, metadata, error, _) in visible.items()
        }
        self.validate_coverage(visible, identities, require_all_standalone=True)
        if self.depth_variants:
            self.validate_depth_coverage(visible, identities)

    def validate_depth_coverage(self, visible: dict, identities: dict) -> None:
        by_hash = {sha256_hex(exact): exact for exact in visible}
        engine_inputs = {}
        helper_inputs = {}
        helper_paths = {}
        covered = set()
        for depth, variants in self.depth_variants.items():
            selected = {}
            matching_keys = {name: set() for name in variants}
            for name, keys in variants.items():
                for key in keys:
                    if key not in by_hash:
                        raise SystemExit(f"managed cache is missing a declared depth record: {depth}/{name}/{key}")
                    exact = by_hash[key]
                    matching, _ = identities[exact]
                    if name not in matching:
                        raise SystemExit(f"managed cache depth record has the wrong compatibility identity: {depth}/{name}")
                    selected[exact] = visible[exact]
                    covered.add(exact)
                    for compatible in matching:
                        matching_keys[compatible].add(key)
            if any(set(keys) != matching_keys[name] for name, keys in variants.items()):
                raise SystemExit(f"managed cache depth {depth} has incomplete compatibility record membership")
            coverage = self.validate_coverage(selected, identities, require_all_standalone=False)
            engine = {}
            helpers = {}
            for name, artifacts in coverage.items():
                for relative, contents in artifacts.items():
                    if task := self.standalone_inputs.get(relative):
                        if name == "default":
                            helpers.setdefault((task["source"], task["profile"]), set()).add(relative)
                    else:
                        engine[name, relative] = set(contents)
            if not engine:
                raise SystemExit(f"managed cache depth {depth} has no engine shader records")
            engine_inputs[depth] = engine
            helper_inputs[depth] = {key: len(paths) for key, paths in helpers.items()}
            helper_paths[depth] = {path for paths in helpers.values() for path in paths}
        if set(engine_inputs) == {"off", "on"}:
            standard, reverse = engine_inputs["off"], engine_inputs["on"]
            if standard.keys() != reverse.keys() or helper_inputs["off"] != helper_inputs["on"]:
                raise SystemExit("managed cache depth variants disagree on shader inventory")
            if any(standard[path] & reverse[path] for path in standard):
                raise SystemExit("managed cache depth variants reuse an unchanged engine compile identity")
            if helper_paths["off"] & helper_paths["on"]:
                raise SystemExit("managed cache depth variants reuse an unchanged standalone compile identity")
        # Appended runtime records need not belong to the immutable build inventory.
        if missing := self.standalone_inputs.keys() - {
            visible[exact][0].split("|", 1)[0] for exact in covered
        }:
            raise SystemExit(f"standalone inputs lack depth coverage: {sorted(missing)[:5]}")

    def validate_coverage(self, visible: dict, identities: dict, *, require_all_standalone: bool) -> dict:
        coverage: dict[str, dict[str, dict[str, bytes]]] = {name: {} for name in self.variants}
        exclusive = set()
        for exact, (_, _, _, digest) in visible.items():
            matching, (relative, content) = identities[exact]
            for name in matching:
                coverage[name].setdefault(relative, {})[content] = digest
            if len(matching) == 1:
                exclusive.update(matching)
        default = coverage.get("default", {})
        if not default:
            raise SystemExit("packaged cache has no default shader records")
        if require_all_standalone and (missing := self.standalone_inputs.keys() - default.keys()):
            raise SystemExit(f"standalone pack inventory has no shader records: {sorted(missing)[:5]}")
        for name, artifacts in coverage.items():
            if artifacts.keys() != default.keys() or (len(coverage) > 1 and name not in exclusive):
                raise SystemExit(
                    f"packaged cache has incomplete compatibility record coverage for {name}: "
                    f"missing={sorted(default.keys() - artifacts.keys())[:5]}, unexpected={sorted(artifacts.keys() - default.keys())[:5]}"
                )
            changed = False
            for relative, contents in artifacts.items():
                shared = contents.keys() & default[relative].keys()
                task = self.standalone_inputs.get(relative)
                source = task["source"] if task else f"{relative.split('/', 1)[0]}.hlsl"
                changes_defines = bool(self.variants[name].get("shaderDefinesBySource", {}).get(source))
                if not changes_defines and not shared:
                    raise SystemExit(f"packaged cache compatibility records disagree on content coverage: {name}/{relative}")
                if changes_defines:
                    if shared:
                        raise SystemExit(
                            f"packaged cache compatibility record does not reflect its shader defines: {name}/{relative}"
                        )
                    changed |= set(contents.values()) != set(default[relative].values())
                else:
                    changed |= any(contents[content] != default[relative][content] for content in shared)
            if name != "default" and not changed:
                raise SystemExit(f"packaged cache compatibility variant has no changed shader bytecode: {name}")
        return coverage


def write_shader_pack(
    path: Path,
    lane: int,
    generation: int,
    entries: list[dict[str, Any]],
    pack_set_id: str,
) -> None:
    if not valid_pack_set_id(pack_set_id):
        raise SystemExit(
            "pack-set identity must be 16 nonzero lower-case hexadecimal bytes"
        )
    file_prefix = struct.pack(
        "<8sIIQ16sQ",
        b"CSXSPK1\0",
        PACK_FORMAT_VERSION,
        lane,
        generation,
        bytes.fromhex(pack_set_id),
        0,
    )
    header = file_prefix + hashlib.sha256(file_prefix).digest()
    if len(header) != 80:
        raise AssertionError("shader pack file header size drifted")
    with path.open("wb") as stream:
        stream.write(header)
        for sequence, entry in enumerate(entries, start=1):
            logical = entry["logicalKey"].encode("utf-8")
            exact = entry["exactKey"].encode("utf-8")
            metadata = entry["metadata"].encode("utf-8")
            bytecode = entry["bytecode"]
            payload = logical + exact + metadata + bytecode
            if not logical or not exact or not bytecode or len(payload) > PACK_MAX_RECORD_SIZE:
                raise SystemExit(f"shader pack record exceeds runtime format limits: {entry.get('exactKey')!r}")
            payload_hash = hashlib.sha256(payload).digest()
            record_header = struct.pack(
                "<8sIIQIIIIQ32s",
                b"CSXREC1\0",
                PACK_FORMAT_VERSION,
                0,
                sequence,
                len(logical),
                len(exact),
                len(metadata),
                0,
                len(bytecode),
                payload_hash,
            )
            total_size = len(record_header) + len(payload) + 48
            trailer = struct.pack("<8sQ32s", b"CSXCMT1\0", total_size, payload_hash)
            stream.write(record_header)
            stream.write(payload)
            stream.write(trailer)
        stream.flush()
        os.fsync(stream.fileno())


def build_managed_shader_packs(
    source_root: Path,
    standard_cache: Path,
    horizon_cache: Path | None,
    runtime: str,
    shader_cache_abi: str,
    *,
    depth_inputs: dict[str, tuple[Path, Path | None]] | None = None,
) -> dict[str, int]:
    variants = compatibility_variant_manifest(source_root)
    records: dict[str, dict[str, Any]] = {}
    standalone_inputs: dict[str, dict] = {}
    variant_counts: dict[str, int] = {}
    declared_variants = ["default", *(["legacy-horizon-fix"] if horizon_cache is not None else [])]
    inputs = []
    depth_coverage: dict[str, dict[str, set[str]]] = {}
    if depth_inputs is not None:
        if not depth_inputs or not set(depth_inputs) <= {"off", "on"} or next(iter(depth_inputs.values())) != (standard_cache, horizon_cache):
            raise SystemExit("invalid depth cache inputs or primary output")
        for depth, (standard, horizon) in depth_inputs.items():
            if (horizon is None) != (horizon_cache is None):
                raise SystemExit("depth caches must cover the same Horizon Fix states")
            suffix = f"-reverse-z-{depth}" if len(depth_inputs) > 1 else ""
            inputs.append(("standard" + suffix, standard, False, depth))
            if horizon is not None:
                inputs.append(("horizon-fix" + suffix, horizon, True, depth))
            depth_coverage[depth] = {name: set() for name in declared_variants}
    else:
        inputs.append(("standard", standard_cache, False, None))
        if horizon_cache is not None:
            inputs.append(("horizon-fix", horizon_cache, True, None))
    parent = standard_cache.parent.resolve()
    paths = [path.resolve() for _, path, _, _ in inputs]
    if len(set(paths)) != len(paths) or any(path.parent != parent for path in paths):
        raise SystemExit("cache inputs must be distinct sibling staging directories")
    if any(path.is_symlink() or getattr(path, "is_junction", lambda: False)() for _, path, _, _ in inputs):
        raise SystemExit("cache inputs must not be links or junctions")
    for variant_name, cache_dir, horizon_enabled, depth in inputs:
        manifest = read_cache_manifest_entries(cache_dir, f"{runtime}/{variant_name}")
        compiled_content = json.loads((cache_dir / MANIFEST_FILE_NAME).read_text(encoding="utf-8")).get("compiledContent", {})
        if not isinstance(compiled_content, dict) or not compiled_content.keys() <= manifest.keys():
            raise SystemExit("invalid compiled shader content inventory")
        variant_inputs = read_standalone_pack_inputs(cache_dir)
        for relative, task in variant_inputs.items():
            if relative in standalone_inputs and standalone_inputs[relative] != task:
                raise SystemExit(f"standalone cache variants disagree on inputs: {relative}")
            standalone_inputs[relative] = task
        count = 0
        for blob_path in cache_blob_paths(cache_dir):
            relative = blob_path.relative_to(cache_dir).as_posix()
            content_contract = manifest.get(relative)
            if not isinstance(content_contract, str) or not re.fullmatch(r"[0-9a-f]{32}", content_contract):
                raise SystemExit(f"{runtime}/{variant_name}: invalid content contract for {relative}")
            registrations = (
                variants["legacy-horizon-fix"]["registrations"]
                if horizon_enabled
                else variants["default"]["registrations"]
            )
            task = variant_inputs.get(relative)
            bytecode = blob_path.read_bytes()
            reuse = compiled_content.get(relative)
            if reuse is not None:
                import shader_content_reuse
                shader_content_reuse.validate_record(reuse, hashlib.sha256(bytecode).hexdigest())
            identity = shader_pack_record_identity(relative, content_contract, registrations, task["source"] if task else None, reuse)
            exact_key = identity["exactKey"]
            previous = records.get(exact_key)
            if previous and previous["bytecode"] != bytecode:
                raise SystemExit(f"{runtime}: identical pack identity has differing bytecode: {relative}")
            records.setdefault(
                exact_key,
                {
                    **identity,
                    "bytecode": bytecode,
                },
            )
            if depth is not None:
                name = "legacy-horizon-fix" if horizon_enabled else "default"
                depth_coverage[depth][name].add(sha256_hex(exact_key))
            count += 1
        variant_counts[variant_name] = count

    ordered = [records[key] for key in sorted(records)]
    pack_set_material = json.dumps(
        {
            "runtime": runtime,
            "shaderCacheABI": shader_cache_abi,
            "records": [entry["exactKey"] for entry in ordered],
        },
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    )
    pack_set_id = hashlib.sha256(pack_set_material.encode("utf-8")).hexdigest()[:32]
    pack_files = {
        "Optimized.A.csxpack": (1, 1, ordered),
        "Optimized.B.csxpack": (1, 0, []),
        "Developer.A.csxpack": (2, 1, []),
        "Developer.B.csxpack": (2, 0, []),
    }
    pack_manifest = {
        "schema": "csx.shader-cache.pack-manifest",
        "schemaVersion": PACK_MANIFEST_SCHEMA_VERSION,
        "formatVersion": PACK_FORMAT_VERSION,
        "fileStateSemantics": "installation-baseline-v1",
        "hashAlgorithm": "sha256",
        "packSetId": pack_set_id,
        "runtime": runtime,
        "shaderCacheABI": shader_cache_abi,
        "optimizedRecordCount": len(ordered),
        "developerRecordCount": 0,
        "compatibilityVariants": declared_variants,
        "files": {
            file_name: {
                "lane": lane,
                "generation": generation,
                "recordCount": len(entries),
            }
            for file_name, (lane, generation, entries) in pack_files.items()
        },
    }
    if standalone_inputs:
        pack_manifest["standaloneInputs"] = standalone_inputs
    pack_stats = {
        name: {"lane": lane, "generation": generation, "recordCount": len(entries), "packSetId": pack_set_id}
        for name, (lane, generation, entries) in pack_files.items()
    }
    if depth_coverage:
        pack_manifest["depthVariants"] = {
            depth: {name: sorted(keys) for name, keys in coverage.items()}
            for depth, coverage in depth_coverage.items()
        }
        inventory = PackagedCompatibilityInventory(source_root, declared_variants, standalone_inputs,
                                                   pack_manifest["depthVariants"])
        inspect = inventory.inspector("Optimized.A.csxpack")
        for record in ordered:
            inspect(record["logicalKey"], record["exactKey"], record["metadata"], record["bytecode"])
        inventory.validate(pack_stats)
    validate_pack_manifest_contract(pack_manifest, runtime, pack_stats)
    for file_name, (lane, generation, entries) in pack_files.items():
        write_shader_pack(standard_cache / file_name, lane, generation, entries, pack_set_id)
    (standard_cache / PACK_MANIFEST_FILE_NAME).write_text(
        json.dumps(pack_manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )

    for blob_path in cache_blob_paths(standard_cache):
        blob_path.unlink()
    for directory in sorted(
        (path for path in standard_cache.rglob("*") if path.is_dir()), reverse=True
    ):
        if not any(directory.iterdir()):
            directory.rmdir()
    (standard_cache / MANIFEST_FILE_NAME).unlink(missing_ok=True)
    for _, cache_dir, _, _ in inputs:
        if cache_dir != standard_cache:
            if cache_dir.resolve().parent != parent or cache_dir.is_symlink() or getattr(cache_dir, "is_junction", lambda: False)():
                raise SystemExit("cache staging path changed before cleanup")
            shutil.rmtree(cache_dir)
    print(
        f"{runtime}: packed {len(ordered)} unique optimized records from "
        + ", ".join(f"{count} {name} blobs" for name, count in variant_counts.items())
    )
    return variant_counts


BASE_EXCLUDED_DEFINES = frozenset(
    NON_SHIPPED_DEFINES | DEBUG_PROFILE_DEFINES | OBSOLETE_CAPTURE_DEFINES
)
SHIPPED_CACHE_PROFILE = CacheProfile(
    name="shipped",
    display_name="Shipped",
    supported_runtimes=frozenset({"SE", "VR"}),
    disabled_features=frozenset({"HorizonFix"}),
    excluded_defines=BASE_EXCLUDED_DEFINES,
    global_defines=("UNIFIED_WATER",),
    file_defines={
        "Lighting.hlsl": ("WETTERNESS",),
        "Water.hlsl": ("WETTERNESS",),
        "RunGrass.hlsl": ("PBR_GRASS=1", "GRASS_OPTIMIZATIONS", "WETTERNESS"),
    },
)

# Stable VR tester profile derived from Patka's SettingsUser.json
# (SHA-256 7FB038E6F237E1A397282CF7BE3624729E361CE3E1D1D07D2A088B4C06D9063A).
# Only cache-contract inputs live here; numeric rendering preferences remain
# user settings and do not belong in a distributable shader cache profile.
PATKA_DISABLED_FEATURES = frozenset(
    {
        "CloudShadows",
        "CSEditor",
        "ExtendedTranslucency",
        "GrassCollision",
        "HairSpecular",
        "Skin",
        "HorizonFix",
        "LinearLighting",
        "PerformanceOverlay",
        "RenderDoc",
        "Screenshot",
        "TerrainBlending",
        "VolumetricShadows",
        "WeatherPicker",
        "Wetterness",
    }
)
PATKA_EXCLUDED_DEFINES = frozenset(
    {
        "CLOUD_SHADOWS",
        "CS_EDITOR",
        "CS_HAIR",
        "CS_SKIN",
        "EXTENDED_TRANSLUCENCY",
        "GRASS_COLLISION",
        "HORIZON_FIX",
        "TERRAIN_BLENDING",
        "VOLUMETRIC_SHADOWS",
        "WETTERNESS",
    }
)
PATKA_CACHE_PROFILE = CacheProfile(
    name="patka",
    display_name="Patka",
    supported_runtimes=frozenset({"VR"}),
    disabled_features=PATKA_DISABLED_FEATURES,
    excluded_defines=BASE_EXCLUDED_DEFINES | PATKA_EXCLUDED_DEFINES,
    global_defines=("UNIFIED_WATER",),
    file_defines={"RunGrass.hlsl": ("PBR_GRASS=1", "GRASS_OPTIMIZATIONS")},
)
CACHE_PROFILES = {
    profile.name: profile
    for profile in (SHIPPED_CACHE_PROFILE, PATKA_CACHE_PROFILE)
}

IMAGESPACE_DIRS = {
    (0, 0): "WorldMap",
    (1, 1): "Refraction",
    (2, 2): "ISFXAA",
    (3, 3): "DepthOfField",
    (5, 5): "RadialBlur",
    (6, 6): "FullScreenBlur",
    (7, 7): "GetHit",
    (8, 8): "Map",
    (9, 9): "Blur3",
    (10, 10): "Blur5",
    (11, 11): "Blur7",
    (12, 12): "Blur9",
    (13, 13): "Blur11",
    (14, 14): "Blur13",
    (15, 15): "Blur15",
    (16, 16): "BlurNonHDR3",
    (17, 17): "BlurNonHDR5",
    (18, 18): "BlurNonHDR7",
    (19, 19): "BlurNonHDR9",
    (20, 20): "BlurNonHDR11",
    (21, 21): "BlurNonHDR13",
    (22, 22): "BlurNonHDR15",
    (23, 23): "BlurBrightPass3",
    (24, 24): "BlurBrightPass5",
    (25, 25): "BlurBrightPass7",
    (26, 26): "BlurBrightPass9",
    (27, 27): "BlurBrightPass11",
    (28, 28): "BlurBrightPass13",
    (29, 29): "BlurBrightPass15",
    (30, 30): "HDR",
    (31, 31): "WaterDisplacement",
    (32, 32): "VolumetricLighting",
    (33, 33): "Noise",
    (34, 34): "ISCopy",
    (35, 35): "ISCopyDynamicFetchDisabled",
    (36, 36): "ISCopyScaleBias",
    (37, 37): "ISCopyCustomViewport",
    (38, 38): "ISCopyGrayScale",
    (39, 39): "ISRefraction",
    (40, 40): "ISDoubleVision",
    (41, 41): "ISCopyTextureMask",
    (42, 42): "ISMap",
    (43, 43): "ISWorldMap",
    (44, 44): "ISWorldMapNoSkyBlur",
    (45, 45): "ISDepthOfField",
    (46, 46): "ISDepthOfFieldFogged",
    (47, 47): "ISDepthOfFieldMaskedFogged",
    (49, 49): "ISDistantBlur",
    (50, 50): "ISDistantBlurFogged",
    (51, 51): "ISDistantBlurMaskedFogged",
    (52, 52): "ISRadialBlur",
    (53, 53): "ISRadialBlurMedium",
    (54, 54): "ISRadialBlurHigh",
    (55, 55): "ISHDRTonemapBlendCinematic",
    (56, 56): "ISHDRTonemapBlendCinematicFade",
    (57, 57): "ISHDRDownSample16",
    (58, 58): "ISHDRDownSample4",
    (59, 59): "ISHDRDownSample16Lum",
    (60, 60): "ISHDRDownSample4RGB2Lum",
    (61, 61): "ISHDRDownSample4LumClamp",
    (62, 62): "ISHDRDownSample4LightAdapt",
    (63, 63): "ISHDRDownSample16LumClamp",
    (64, 64): "ISHDRDownSample16LightAdapt",
    (65, 65): "ISBlur3",
    (66, 66): "ISBlur5",
    (67, 67): "ISBlur7",
    (68, 68): "ISBlur9",
    (69, 69): "ISBlur11",
    (70, 70): "ISBlur13",
    (71, 71): "ISBlur15",
    (72, 72): "ISNonHDRBlur3",
    (73, 73): "ISNonHDRBlur5",
    (74, 74): "ISNonHDRBlur7",
    (75, 75): "ISNonHDRBlur9",
    (76, 76): "ISNonHDRBlur11",
    (77, 77): "ISNonHDRBlur13",
    (78, 78): "ISNonHDRBlur15",
    (79, 79): "ISBrightPassBlur3",
    (80, 80): "ISBrightPassBlur5",
    (81, 81): "ISBrightPassBlur7",
    (82, 82): "ISBrightPassBlur9",
    (83, 83): "ISBrightPassBlur11",
    (84, 84): "ISBrightPassBlur13",
    (85, 85): "ISBrightPassBlur15",
    (86, 86): "ISWaterDisplacementClearSimulation",
    (87, 87): "ISWaterDisplacementTexOffset",
    (88, 88): "ISWaterDisplacementWadingRipple",
    (89, 89): "ISWaterDisplacementRainRipple",
    (90, 90): "ISWaterWadingHeightmap",
    (91, 91): "ISWaterRainHeightmap",
    (92, 92): "ISWaterBlendHeightmaps",
    (93, 93): "ISWaterSmoothHeightmap",
    (94, 94): "ISWaterDisplacementNormals",
    (95, 95): "ISNoiseScrollAndBlend",
    (96, 96): "ISNoiseNormalmap",
    (97, 97): "ISVolumetricLighting",
    (98, 101): "ISLocalMap",
    (99, 102): "ISAlphaBlend",
    (100, 103): "ISLensFlare",
    (101, 104): "ISLensFlareVisibility",
    (102, 105): "ISApplyReflections",
    (103, 106): "ISApplyVolumetricLighting",
    (104, 107): "ISBasicCopy",
    (105, 108): "ISBlur",
    (106, 109): "ISVolumetricLightingBlurHCS",
    (107, 110): "ISVolumetricLightingBlurVCS",
    (108, 111): "ISReflectionBlurHCS",
    (109, 112): "ISReflectionBlurVCS",
    (110, 113): "ISParallaxMaskBlurHCS",
    (111, 114): "ISParallaxMaskBlurVCS",
    (112, 115): "ISDepthOfFieldBlurHCS",
    (113, 116): "ISDepthOfFieldBlurVCS",
    (114, 117): "ISCompositeVolumetricLighting",
    (115, 118): "ISCompositeLensFlare",
    (116, 119): "ISCompositeLensFlareVolumetricLighting",
    (117, 120): "ISCopySubRegionCS",
    (118, 121): "ISDebugSnow",
    (119, 122): "ISDownsample",
    (120, 123): "ISDownsampleIgnoreBrightest",
    (121, 124): "ISDownsampleCS",
    (122, 125): "ISDownsampleIgnoreBrightestCS",
    (123, 128): "ISExp",
    (124, 130): "ISIBLensFlares",
    (125, 131): "ISLightingComposite",
    (126, 132): "ISLightingCompositeNoDirectionalLight",
    (127, 133): "ISLightingCompositeMenu",
    (128, 134): "ISPerlinNoiseCS",
    (129, 135): "ISPerlinNoise2DCS",
    (130, 145): "ReflectionsRayTracing",
    (131, 146): "ISReflectionsDebugSpecMask",
    (132, 147): "ISSAOBlurH",
    (133, 148): "ISSAOBlurV",
    (134, 149): "ISSAOBlurHCS",
    (135, 150): "ISSAOBlurVCS",
    (136, 151): "ISSAOCameraZ",
    (137, 152): "ISSAOCameraZAndMipsCS",
    (138, 153): "ISSAOCompositeSAO",
    (139, 154): "ISSAOCompositeFog",
    (140, 155): "ISSAOCompositeSAOFog",
    (141, 156): "ISMinify",
    (142, 157): "ISMinifyContrast",
    (143, 158): "ISSAORawAO",
    (144, 159): "ISSAORawAONoTemporal",
    (145, 160): "ISSAORawAOCS",
    (146, 161): "ISSILComposite",
    (147, 162): "ISSILRawInd",
    (148, 163): "ISSimpleColor",
    (149, 164): "ISDisplayDepth",
    (150, 165): "ISSnowSSS",
    (151, 166): "ISTemporalAA",
    (152, 167): "ISTemporalAA_UI",
    (153, 168): "ISTemporalAA_Water",
    (154, 169): "ISUpsampleDynamicResolution",
    (155, 170): "ISWaterBlend",
    (156, 171): "ISUnderwaterMask",
    (157, 172): "ISWaterFlow",
}


def feature_short_name_from_header(contents: str) -> str | None:
    match = FEATURE_SHORT_NAME_PATTERN.search(contents)
    if match:
        return match.group(1)

    match = FEATURE_SHORT_NAME_CONSTANT_PATTERN.search(contents)
    return match.group(1) if match else None


def packaged_feature_directories(source_root: Path) -> dict[str, str]:
    """Map feature short names to their package directories."""
    features_root = source_root / "features"
    if not features_root.is_dir():
        raise SystemExit(f"missing feature directory: {features_root}")

    packages: dict[str, str] = {}
    for ini_path in sorted(features_root.glob("*/Shaders/Features/*.ini")):
        short_name = ini_path.stem
        package_name = ini_path.parents[2].name
        previous = packages.setdefault(short_name, package_name)
        if previous != package_name:
            raise SystemExit(
                f"feature {short_name} is supplied by both {previous} and "
                f"{package_name}"
            )

    if not packages:
        raise SystemExit(f"no packaged feature metadata found under {features_root}")
    return packages


def feature_contracts(source_root: Path, *, packaged_only: bool = True) -> dict[str, FeatureContract]:
    """Read the AIO-relevant short-name and shader-define contracts."""
    packages = packaged_feature_directories(source_root)
    headers_root = source_root / "src/Features"
    if not headers_root.is_dir():
        raise SystemExit(f"missing feature header directory: {headers_root}")

    contracts: dict[str, FeatureContract] = {}
    for header in sorted([*headers_root.rglob("*.h"), source_root / "src/TruePBR.h"]):
        if not header.is_file():
            continue
        try:
            contents = header.read_text(encoding="utf-8")
        except (OSError, UnicodeError) as exc:
            raise SystemExit(f"cannot read feature header {header}: {exc}") from exc

        short_name = feature_short_name_from_header(contents)
        if not short_name or (packaged_only and short_name not in packages):
            continue

        define_match = FEATURE_SHADER_DEFINE_PATTERN.search(contents)
        shader_define = define_match.group(1) if define_match else None
        abi_match = FEATURE_SHADER_ABI_PATTERN.search(contents)
        shader_abi = abi_match.group(1) if abi_match else ("1" if shader_define else None)
        contract = FeatureContract(
            short_name, packages.get(short_name, short_name), shader_define, shader_abi
        )
        previous = contracts.setdefault(short_name, contract)
        if previous != contract:
            raise SystemExit(
                f"feature contract {short_name} is declared inconsistently in "
                f"{header}"
            )

    return contracts


def derive_distribution_profile(source_root: Path) -> DistributionProfile:
    """Mirror AIO hidden-feature exclusion and derive Horizon Fix metadata."""
    packages = packaged_feature_directories(source_root)
    contracts = feature_contracts(source_root)
    headers_root = source_root / "src/Features"

    hidden_short_names: set[str] = set()
    for header in sorted(headers_root.rglob("*.h")):
        try:
            contents = header.read_text(encoding="utf-8")
        except (OSError, UnicodeError) as exc:
            raise SystemExit(f"cannot read feature header {header}: {exc}") from exc
        if not HIDDEN_FEATURE_PATTERN.search(contents):
            continue

        short_name = feature_short_name_from_header(contents)
        if not short_name:
            raise SystemExit(
                f"cannot derive the short name of hidden feature header {header}"
            )
        if short_name not in packages:
            raise SystemExit(
                f"hidden feature {short_name} has no matching packaged feature"
            )
        hidden_short_names.add(short_name)

    horizon_fix = contracts.get(HORIZON_FIX_SHORT_NAME)
    if horizon_fix is None or not horizon_fix.shader_define:
        raise SystemExit("cannot derive the Horizon Fix shader feature contract")
    if HORIZON_FIX_SHORT_NAME in hidden_short_names:
        raise SystemExit("Horizon Fix must remain in the AIO for cache selection")

    water_source = source_root / "package/Shaders" / HORIZON_FIX_SHADER_FILE
    try:
        water_contents = water_source.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise SystemExit(f"cannot read Horizon Fix shader {water_source}: {exc}") from exc
    if horizon_fix.shader_define not in water_contents:
        raise SystemExit(
            f"{water_source} does not consume {horizon_fix.shader_define}"
        )

    missing_contracts = sorted(hidden_short_names - contracts.keys())
    if missing_contracts:
        raise SystemExit(
            "cannot derive hidden feature contracts: " + ", ".join(missing_contracts)
        )

    return DistributionProfile(
        excluded_short_names=frozenset(hidden_short_names | NON_SHIPPED_FEATURES.keys()),
        excluded_packages=frozenset(
            packages[short_name] for short_name in hidden_short_names
        ) | frozenset(NON_SHIPPED_PACKAGES),
        excluded_defines=frozenset(
            contract.shader_define
            for short_name, contract in contracts.items()
            if short_name in hidden_short_names and contract.shader_define
        ) | frozenset(NON_SHIPPED_DEFINES),
        horizon_fix_define=horizon_fix.shader_define,
    )


def shader_source_roots(source_root: Path) -> tuple[Path, ...]:
    """Return every tree that could be copied into the merged shader stage."""
    package_shaders = source_root / "package/Shaders"
    features_root = source_root / "features"
    feature_shaders = (
        tuple(
            feature_dir / "Shaders"
            for feature_dir in sorted(features_root.iterdir())
            if (feature_dir / "Shaders").is_dir()
        )
        if features_root.is_dir()
        else ()
    )
    return (package_shaders, *feature_shaders)


def configs_for(source_root: Path) -> dict[str, Path]:
    return {
        "SE": source_root / ".github/configs/shader-validation.yaml",
        "VR": source_root / ".github/configs/shader-validation-vr.yaml",
    }


def stage_merged_shaders(
    source_root: Path,
    stage: Path,
    excluded_packages: frozenset[str] | set[str] | None = None,
) -> None:
    if stage.exists():
        raise RuntimeError(f"staging directory already exists: {stage}")

    source_roots = shader_source_roots(source_root)
    package_shaders = source_roots[0]
    features_root = source_root / "features"
    if not package_shaders.is_dir():
        raise SystemExit(f"missing package shader directory: {package_shaders}")
    if not features_root.is_dir():
        raise SystemExit(f"missing feature directory: {features_root}")

    excluded_packages = (
        frozenset(NON_SHIPPED_PACKAGES)
        if excluded_packages is None
        else frozenset(excluded_packages)
    )
    ignore_tests = shutil.ignore_patterns("Tests")
    shutil.copytree(package_shaders, stage, ignore=ignore_tests)
    for shaders_dir in source_roots[1:]:
        feature_dir = shaders_dir.parent
        if feature_dir.name in excluded_packages:
            continue
        shutil.copytree(
            shaders_dir,
            stage,
            dirs_exist_ok=True,
            ignore=ignore_tests,
        )


def normalized_define_name(define: str) -> str:
    return define.split("=", 1)[0].strip().upper()


def define_names(defines: list) -> set[str]:
    """Inspect nested capture macro lists without changing their order or values."""
    existing: set[str] = set()
    pending = list(defines)
    while pending:
        value = pending.pop()
        if isinstance(value, list):
            pending.extend(value)
        elif isinstance(value, str):
            existing.add(normalized_define_name(value))
    return existing


def append_missing_defines(defines: object, names: tuple[str, ...]) -> None:
    if not isinstance(defines, list):
        return
    existing = define_names(defines)
    for name in names:
        if normalized_define_name(name) not in existing:
            defines.append(name)
            existing.add(normalized_define_name(name))


def append_declared_shader_variants(config: dict[str, object], variants: dict) -> None:
    """Merge reviewed descriptor/macro pairs without replacing captured entries."""
    shaders = config.get("shaders")
    if not isinstance(shaders, list):
        raise SystemExit("shader config shaders must be a list")

    shaders_by_file = {
        shader.get("file"): shader
        for shader in shaders
        if isinstance(shader, dict) and isinstance(shader.get("file"), str)
    }
    for file_name, stage_additions in variants.items():
        shader = shaders_by_file.get(file_name)
        if not isinstance(shader, dict):
            raise SystemExit(
                f"shader config is missing declared variant source {file_name}"
            )
        stage_configs = shader.get("configs")
        if not isinstance(stage_configs, dict):
            raise SystemExit(
                f"shader config source {file_name} has no stage configs"
            )

        for stage_name, additions in stage_additions.items():
            stage_config = stage_configs.get(stage_name)
            if not isinstance(stage_config, dict):
                raise SystemExit(
                    f"shader config source {file_name} has no {stage_name} config"
                )
            entries = stage_config.get("entries")
            if not isinstance(entries, list):
                raise SystemExit(
                    f"shader config {file_name}/{stage_name} entries must be a list"
                )

            entries_by_name: dict[str, dict[str, object]] = {}
            for entry in entries:
                if not isinstance(entry, dict) or not isinstance(
                    entry.get("entry"), str
                ):
                    raise SystemExit(
                        f"shader config {file_name}/{stage_name} contains an "
                        "invalid entry"
                    )
                entry_name = entry["entry"]
                if entry_name in entries_by_name:
                    raise SystemExit(
                        f"shader config {file_name}/{stage_name} contains "
                        f"duplicate entry {entry_name}"
                    )
                entries_by_name[entry_name] = entry

            for entry_name, defines in additions.items():
                existing = entries_by_name.get(entry_name)
                if existing is not None:
                    existing_defines = existing.get("defines")
                    if (
                        not isinstance(existing_defines, list)
                        or not all(
                            isinstance(define, str) for define in existing_defines
                        )
                        or {define.strip() for define in existing_defines}
                        != {define.strip() for define in defines}
                    ):
                        raise SystemExit(
                            f"declared variant {entry_name} conflicts with "
                            "the captured shader config"
                        )
                    continue

                entry = {"entry": entry_name, "defines": list(defines)}
                entries.append(entry)
                entries_by_name[entry_name] = entry


def append_cross_modlist_variants(config: dict[str, object]) -> None:
    """Merge known SE permutations that are absent from a single capture."""
    append_declared_shader_variants(config, CROSS_MODLIST_SHADER_VARIANTS)


def apply_cache_profile_defines(
    config: object,
    profile: CacheProfile,
    *,
    additional_excluded_defines: frozenset[str] = frozenset(),
    additional_file_defines: dict[str, tuple[str, ...]] | None = None,
    add_cross_modlist_variants: bool = False,
) -> object:
    profile_file_defines = dict(profile.file_defines)
    for file_name, defines in (additional_file_defines or {}).items():
        profile_file_defines[file_name] = (
            *profile_file_defines.get(file_name, ()),
            *defines,
        )

    # The selected profile owns these macros, including their values and source scope.
    scoped_defines = {
        define for defines in profile_file_defines.values() for define in defines
    }
    excluded_defines = {
        normalized_define_name(define)
        for define in (
            profile.excluded_defines | additional_excluded_defines | scoped_defines | set(profile.global_defines)
        )
    }

    def scrub(node: object) -> object:
        if isinstance(node, dict):
            return {key: scrub(value) for key, value in node.items()}
        if isinstance(node, list):
            return [
                scrub(value)
                for value in node
                if not (
                    isinstance(value, str)
                    and normalized_define_name(value) in excluded_defines
                )
            ]
        return node

    config = scrub(config)
    if not isinstance(config, dict):
        return config

    if add_cross_modlist_variants:
        append_cross_modlist_variants(config)

    common_defines = config.get("common_defines")
    if not isinstance(common_defines, list):
        raise SystemExit("shader config common_defines must be a list")
    append_missing_defines(common_defines, profile.global_defines)

    file_common_defines = config.get("file_common_defines")
    if isinstance(file_common_defines, dict):
        for file_name, defines_to_add in profile_file_defines.items():
            stage_defines = file_common_defines.get(file_name)
            if isinstance(stage_defines, dict):
                for defines in stage_defines.values():
                    if not isinstance(defines, list):
                        raise SystemExit(
                            f"shader config file_common_defines for {file_name} "
                            "must contain lists"
                        )
                    append_missing_defines(defines, defines_to_add)

    shaders = config.get("shaders")
    if not isinstance(shaders, list):
        raise SystemExit("shader config shaders must be a list")

    updated_files: set[str] = set()
    for shader in shaders:
        if not isinstance(shader, dict):
            continue

        file_name = shader.get("file")
        # Utility bypasses the runtime feature-macro list; other stages consume it.
        feature_defines = profile.global_defines if file_name != "Utility.hlsl" else ()
        defines_to_add = (*feature_defines, *profile_file_defines.get(file_name, ()))
        if not defines_to_add or not isinstance(file_name, str):
            continue

        stage_configs = shader.get("configs")
        if not isinstance(stage_configs, dict) or not stage_configs:
            raise SystemExit(
                f"shader config entry for {file_name} has no stage configs"
            )

        for stage_config in stage_configs.values():
            if not isinstance(stage_config, dict) or not isinstance(
                stage_config.get("common_defines"), list
            ):
                raise SystemExit(
                    f"shader config stage common_defines for {file_name} "
                    "must be a list"
                )
            append_missing_defines(
                stage_config["common_defines"],
                defines_to_add,
            )
        updated_files.add(file_name)

    missing_files = sorted(set(profile_file_defines) - updated_files)
    if missing_files:
        raise SystemExit(
            f"shader config is missing {profile.name}-profile entries for: "
            + ", ".join(missing_files)
        )

    return config


def validate_captured_variant_count(config: dict[str, object], config_path: Path) -> None:
    """Validate inventory size while retaining capture provenance after normalization."""
    expected = config.get(CAPTURED_VARIANT_COUNT_KEY)
    normalized = config.get(NORMALIZED_VARIANT_COUNT_KEY)
    if expected is None:
        if NORMALIZED_VARIANT_COUNT_KEY in config:
            raise SystemExit(f"normalized shader config requires its captured count: {config_path}")
        return
    if isinstance(expected, bool) or not isinstance(expected, int) or expected < 1:
        raise SystemExit(
            f"shader config {CAPTURED_VARIANT_COUNT_KEY} must be a positive integer: "
            f"{config_path}"
        )

    captured = expected
    if NORMALIZED_VARIANT_COUNT_KEY in config:
        if isinstance(normalized, bool) or not isinstance(normalized, int) or not 0 < normalized <= captured:
            raise SystemExit(
                f"shader config {NORMALIZED_VARIANT_COUNT_KEY} must be a positive integer "
                f"no greater than its captured count: {config_path}"
            )
        expected = normalized

    shaders = config.get("shaders")
    if not isinstance(shaders, list):
        raise SystemExit(f"shader config shaders must be a list: {config_path}")

    actual = 0
    for shader in shaders:
        if not isinstance(shader, dict):
            raise SystemExit(f"shader config contains a malformed shader entry: {config_path}")
        stage_configs = shader.get("configs")
        if not isinstance(stage_configs, dict):
            raise SystemExit(f"shader config contains malformed stage configs: {config_path}")
        for stage_config in stage_configs.values():
            if not isinstance(stage_config, dict):
                raise SystemExit(f"shader config contains a malformed stage: {config_path}")
            entries = stage_config.get("entries")
            if not isinstance(entries, list):
                raise SystemExit(f"shader config stage entries must be a list: {config_path}")
            actual += len(entries)

    if actual != expected:
        raise SystemExit(
            f"shader config inventory is incomplete: {actual} variants are present, "
            f"but its inventory metadata declares {expected}: {config_path}"
        )
    if normalized is not None:
        print(f"shader config: validated {actual} normalized variants from {captured} captured entries: {config_path}")
    else:
        print(f"shader config: validated {actual} captured variants from {config_path}")


def character_category_flags(source_root: Path) -> dict[str, int]:
    """Read reserved descriptor bits from the runtime's category accessor."""
    header = (source_root / "src/ShaderCache.h").read_text(encoding="utf-8")
    accessor = re.search(
        r"GetCharacterCategoryFlag\([^)]*\)\s*\{(.*?)\n\t\t\}",
        header,
        re.DOTALL,
    )
    if accessor is None:
        raise SystemExit("cannot locate runtime character category flags")
    flags: dict[str, int] = {}
    for cases, bit_text in re.findall(
        r"((?:\s*case RE::BSShader::Type::\w+:)+)\s*return 1u << (\d+);",
        accessor[1],
    ):
        bit = int(bit_text)
        if bit >= 32:
            raise SystemExit("character category bit exceeds shader descriptor")
        for family in re.findall(r"case RE::BSShader::Type::(\w+):", cases):
            if family in flags:
                raise SystemExit("duplicate runtime character category family")
            flags[family] = 1 << bit
    families = re.findall(r"case RE::BSShader::Type::(\w+):", accessor[1])
    if not flags or set(families) != set(flags):
        raise SystemExit("unsupported runtime character category flag layout")
    return flags


def pixel_entry_define_identity(source: str, key: str, defines: list[str]) -> dict[tuple[str, str], str]:
    """Compare captured pixel macros with the compiler's ordering and values."""
    return compile_task_defines([(
        source, "PSHADER", key,
        [value if "=" in value else value + "=" for value in defines],
    )])


def append_character_category_variants(
    config: dict[str, Any], source_root: Path
) -> int:
    """Cover both deferred output layouts without changing captured provenance."""
    flags = character_category_flags(source_root)
    added = 0
    for shader in config["shaders"]:
        source = shader["file"]
        family = "Grass" if source == "RunGrass.hlsl" else Path(source).stem
        if family not in flags:
            continue
        stage = shader["configs"].get("PSHADER")
        if stage is None:
            continue
        shared_defines = [
            *config.get("common_defines", []),
            *config.get("common_pshader_defines", []),
            *config.get("file_common_defines", {}).get(source, {}).get("PSHADER", []),
            *stage.get("common_defines", []),
        ]
        shared_names = {normalized_define_name(value) for value in shared_defines}
        if "CHARACTER_CATEGORY" in shared_names:
            raise SystemExit("character category must be scoped to a pixel entry")
        entries = stage["entries"]
        by_key = {entry["entry"]: entry for entry in entries}
        if len(by_key) != len(entries):
            raise SystemExit(f"duplicate pixel entries for {source}")
        for entry in tuple(entries):
            defines = entry.get("defines", [])
            names = {normalized_define_name(value) for value in defines}
            # Grass defines its deferred output layout inside the source.
            if family != "Grass" and "DEFERRED" not in names | shared_names:
                continue
            match = re.fullmatch(
                rf"{family}:Pixel:([0-9A-F]{{1,8}})", entry["entry"]
            )
            if match is None:
                raise SystemExit(f"invalid deferred pixel entry for {source}")
            descriptor = int(match[1], 16)
            flag = flags[family]
            if bool(descriptor & flag) != ("CHARACTER_CATEGORY" in names):
                raise SystemExit(f"category flag/macros disagree: {entry['entry']}")
            other_descriptor = descriptor ^ flag
            other_defines = [
                value for value in defines
                if normalized_define_name(value) != "CHARACTER_CATEGORY"
            ]
            if other_descriptor & flag:
                other_defines.append("CHARACTER_CATEGORY")
            other_key = f"{family}:Pixel:{other_descriptor:X}"
            existing = by_key.get(other_key)
            if existing is not None:
                if pixel_entry_define_identity(source, other_key, existing.get("defines", [])) != pixel_entry_define_identity(source, other_key, other_defines):
                    raise SystemExit(f"conflicting category variant: {other_key}")
                continue
            other = {**entry, "entry": other_key, "defines": other_defines}
            entries.append(other)
            by_key[other_key] = other
            added += 1
    return added


def lighting_detail_map_policy(source_root: Path) -> tuple[int, int, frozenset[int]]:
    """Read the runtime's forward-enabled prewarm policy, rejecting policy drift."""
    header = (source_root / "src/Features/DetailMapsPolicy.h").read_text(encoding="utf-8")
    flag_match = re.search(r"ShaderFlag = 1u << (\d+);", header)
    body_match = re.search(r"IsEligible\(uint32_t descriptor, bool allowForward\)\s*\{(.*?)\n\t\}", header, re.DOTALL)
    if flag_match is None or int(flag_match[1]) >= 32 or body_match is None:
        raise SystemExit("cannot locate runtime Detail Maps descriptor policy")
    body = re.sub(r"\s+", "", body_match[1])
    policy = re.fullmatch(
        r"constexpruint32_texcluded=(.*?);"
        r"if\(\(descriptor&excluded\)\|\|\(!allowForward&&!\(descriptor&\(1u<<4\)\)\)\)returnfalse;"
        r"switch\(\(descriptor>>24\)&0x3F\)\{((?:case\d+:)+)returntrue;default:returnfalse;\}",
        body,
    )
    if policy is None:
        raise SystemExit("unsupported runtime Detail Maps eligibility policy")
    flag = 1 << int(flag_match[1])
    excluded = 0
    for term in policy[1].split("|"):
        if term == "ShaderFlag":
            excluded |= flag
            continue
        bit = re.fullmatch(r"\(1u<<(\d+)\)", term)
        if bit is None or int(bit[1]) >= 32:
            raise SystemExit("unsupported runtime Detail Maps exclusion mask")
        excluded |= 1 << int(bit[1])
    techniques = frozenset(int(value) for value in re.findall(r"case(\d+):", policy[2]))
    if not excluded & flag or any(value >= 64 for value in techniques):
        raise SystemExit("invalid runtime Detail Maps eligibility bounds")
    return flag, excluded, techniques


def append_lighting_detail_map_variants(
    config: dict[str, Any], source_root: Path, feature_states: dict[str, bool]
) -> int:
    """Pair eligible Lighting pixels with their required Detail Maps variants."""
    flag, excluded, techniques = lighting_detail_map_policy(source_root)
    header = (source_root / "src/ShaderCache.h").read_text(encoding="utf-8")
    match = re.search(r"\bDetailMaps = 1u? << (\d+)[,;]", header)
    if match is None or int(match[1]) >= 32 or 1 << int(match[1]) != flag:
        raise SystemExit("Detail Maps feature and shader descriptor flags disagree")
    macro = "DETAIL_MAPS"
    delta = 0
    for shader in config["shaders"]:
        if shader["file"] != "Lighting.hlsl" or "PSHADER" not in shader["configs"]:
            continue
        stage = shader["configs"]["PSHADER"]
        shared = [*config.get("common_defines", []), *config.get("common_pshader_defines", []),
                  *config.get("file_common_defines", {}).get("Lighting.hlsl", {}).get("PSHADER", []),
                  *stage.get("common_defines", [])]
        if macro in define_names(shared):
            raise SystemExit("Detail Maps must be scoped to a pixel entry")
        entries: dict[str, dict[str, Any]] = {}
        for entry in stage["entries"]:
            key = re.fullmatch(r"Lighting:Pixel:([0-9A-F]{1,8})", entry["entry"])
            if key is None:
                raise SystemExit(f"invalid Lighting pixel entry: {entry['entry']}")
            descriptor = int(key[1], 16)
            defines = entry.get("defines", [])
            if bool(descriptor & flag) != (macro in define_names(defines)):
                raise SystemExit(f"Detail Maps flag/macros disagree: {entry['entry']}")
            general = [value for value in defines if normalized_define_name(value) != macro]
            base = descriptor & ~flag
            variants = [(base, general)]
            if feature_states.get("DetailMaps") and not base & excluded and (base >> 24) & 0x3F in techniques:
                variants.append((base | flag, [*general, macro]))
            for bits, values in variants:
                variant_key = f"Lighting:Pixel:{bits:X}"
                existing = entries.get(variant_key)
                if existing is not None:
                    if pixel_entry_define_identity("Lighting.hlsl", variant_key, existing.get("defines", [])) != pixel_entry_define_identity("Lighting.hlsl", variant_key, values):
                        raise SystemExit(f"conflicting Detail Maps variant: {variant_key}")
                    continue
                entries[variant_key] = {**entry, "entry": variant_key, "defines": values}
        delta += len(entries) - len(stage["entries"])
        stage["entries"] = list(entries.values())
    return delta


def effect_stage_descriptor_policy(source_root: Path) -> dict[str, tuple[int, frozenset[str]]]:
    """Read ignored bits and their macros from the runtime's Effect policy."""
    header = (source_root / "src/ShaderCache.h").read_text(encoding="utf-8")
    source = (source_root / "src/ShaderCache.cpp").read_text(encoding="utf-8")
    enum = re.search(r"enum class EffectShaderFlags\s*\{(.*?)\n\t\t\};", header, re.DOTALL)
    emitter = re.search(r"static void GetEffectShaderDefines\(.*?\n\t\t\}", source, re.DOTALL)
    if enum is None or emitter is None:
        raise SystemExit("cannot locate runtime Effect descriptor policy")
    flags: dict[str, int] = {}
    used_bits: set[int] = set()
    declarations = enum[1].strip().split(",")
    if declarations[-1].strip() == "":
        declarations.pop()
    if not declarations:
        raise SystemExit("empty runtime Effect descriptor enum")
    for declaration in declarations:
        flag = re.fullmatch(r"\s*([A-Za-z_]\w*)\s*=\s*1\s*<<\s*([0-9]+)\s*", declaration)
        if flag is None:
            raise SystemExit(f"unsupported Effect descriptor declaration: {declaration.strip()}")
        name, shift = flag.groups()
        if len(shift) > 2 or int(shift) >= 32:
            raise SystemExit(f"Effect descriptor bit is outside uint32_t: {name}")
        bit = int(shift)
        if name in flags or bit in used_bits:
            raise SystemExit(f"duplicate Effect descriptor name or bit: {name}")
        flags[name] = 1 << bit
        used_bits.add(bit)
    macros = dict(re.findall(
        r"if \(descriptor & static_cast<uint32_t>\(ShaderCache::EffectShaderFlags::(\w+)\)\)\s*\{"
        r'\s*defines\[lastIndex\+\+\] = \{ "(\w+)", nullptr \};', emitter[0],
    ))
    policy = {}
    for stage, name in (("VSHADER", "Vertex"), ("PSHADER", "Pixel")):
        mask = re.search(rf"Effect{name}IgnoredFlags\s*=([^;]+);", header)
        if mask is None:
            raise SystemExit(f"missing Effect {name} normalization mask")
        terms = re.sub(r"\s+", "", mask[1]).split("|")
        bits = 0
        ignored = set()
        for term in terms:
            flag = re.fullmatch(r"static_cast<uint32_t>\(EffectShaderFlags::(\w+)\)", term)
            if flag is None or flag[1] not in flags or flag[1] not in macros or flags[flag[1]] >= 1 << 32:
                raise SystemExit(f"unsupported Effect {name} normalization term: {term}")
            bits |= flags[flag[1]]
            ignored.add(macros[flag[1]])
        policy[stage] = bits, frozenset(ignored)
    return policy


def normalize_effect_stage_variants(config: dict[str, Any], source_root: Path) -> None:
    """Share Effect stage keys using the same masks as startup and draw lookup."""
    policy = effect_stage_descriptor_policy(source_root)
    for shader in config["shaders"]:
        if shader["file"] != "Effect.hlsl":
            continue
        for stage_name, (mask, ignored) in policy.items():
            stage = shader["configs"].get(stage_name)
            if stage is None:
                continue
            shared = [*config.get("common_defines", []),
                      *config.get(f"common_{stage_name.lower()}_defines", []),
                      *config.get("file_common_defines", {}).get("Effect.hlsl", {}).get(stage_name, []),
                      *stage.get("common_defines", [])]
            if ignored & define_names(shared):
                raise SystemExit(f"Effect material flags must be scoped to a {stage_name} entry")
            label = "Vertex" if stage_name == "VSHADER" else "Pixel"
            entries: dict[str, dict[str, Any]] = {}
            identities = {}
            for entry in stage["entries"]:
                match = re.fullmatch(rf"Effect:{label}:([0-9A-F]{{1,8}})", entry["entry"])
                if match is None:
                    raise SystemExit(f"invalid Effect {label} entry: {entry['entry']}")
                values = entry.get("defines", [])
                if not isinstance(values, list) or not all(isinstance(value, str) for value in values):
                    raise SystemExit(f"Effect entry macros must be a flat list: {entry['entry']}")
                key = f"Effect:{label}:{int(match[1], 16) & ~mask:X}"
                defines = [value for value in values if normalized_define_name(value) not in ignored]
                identity = compile_task_defines([(
                    "Effect.hlsl", stage_name, key,
                    [value if "=" in value else value + "=" for value in defines],
                )])
                if key in entries:
                    if identities[key] != identity:
                        raise SystemExit(f"conflicting Effect {label} variant: {key}")
                    continue
                identities[key] = identity
                entries[key] = {**entry, "entry": key, "defines": defines}
            stage["entries"] = list(entries.values())


def normalize_water_pixel_variants(config: dict[str, Any]) -> None:
    """Share runtime wading pixel variants while retaining vertex coordinates."""
    wading = 1 << 6
    for shader in config["shaders"]:
        if shader["file"] != "Water.hlsl":
            continue
        stage = shader["configs"].get("PSHADER")
        if stage is None:
            continue
        entries: dict[str, dict[str, Any]] = {}
        for entry in stage["entries"]:
            match = re.fullmatch(r"Water:Pixel:([0-9A-F]{1,8})", entry["entry"])
            if match is None:
                raise SystemExit(f"invalid water pixel entry: {entry['entry']}")
            key = f"Water:Pixel:{int(match[1], 16) & ~wading:X}"
            defines = [
                value for value in entry.get("defines", [])
                if normalized_define_name(value) != "WADING"
            ]
            existing = entries.get(key)
            if existing is not None:
                if pixel_entry_define_identity("Water.hlsl", key, existing["defines"]) != pixel_entry_define_identity("Water.hlsl", key, defines):
                    raise SystemExit(f"conflicting water pixel variant: {key}")
                continue
            entries[key] = {**entry, "entry": key, "defines": defines}
        stage["entries"] = list(entries.values())


def filter_profile_defines(
    config_path: Path,
    out_path: Path,
    yaml: Any,
    profile: CacheProfile,
    *,
    feature_states: dict[str, bool],
    reverse_z_enabled: bool = False,
    additional_excluded_defines: frozenset[str] = frozenset(),
    additional_file_defines: dict[str, tuple[str, ...]] | None = None,
    add_cross_modlist_variants: bool = False,
    source_root: Path = REPO,
) -> Path:
    config = yaml.safe_load(config_path.read_text(encoding="utf-8"))
    if not isinstance(config, dict):
        raise SystemExit(f"shader config must be a YAML mapping: {config_path}")

    validate_captured_variant_count(config, config_path)
    additional_file_defines = dict(additional_file_defines or {})
    # Loaded feature metadata retains its ABI even when its boot setting is off.
    if reverse_z_enabled and feature_states.get("ReverseZ", False):
        for shader in config["shaders"]:
            source = shader["file"]
            # Utility uses the runtime fallback; feature-list macros have empty values.
            depth_define = "REVERSE_Z=1" if source == "Utility.hlsl" else "REVERSE_Z"
            additional_file_defines[source] = (
                *additional_file_defines.get(source, ()), depth_define
            )
    config = apply_cache_profile_defines(
        config,
        profile,
        additional_excluded_defines=additional_excluded_defines | {"REVERSE_Z"},
        additional_file_defines=additional_file_defines,
        add_cross_modlist_variants=add_cross_modlist_variants,
    )
    append_declared_shader_variants(config, SHARED_SHADER_VARIANTS)
    normalize_water_pixel_variants(config)
    normalize_effect_stage_variants(config, source_root)
    category_count = append_character_category_variants(config, source_root)
    print(f"shader config: added {category_count} deferred character category variants")
    lighting_delta = append_lighting_detail_map_variants(config, source_root, feature_states)
    print(f"shader config: Detail Maps changed pixel variants by {lighting_delta}")
    prepare_fxc_defines(config)
    out_path.write_text(
        yaml.safe_dump(config, sort_keys=False),
        encoding="utf-8",
    )
    return out_path


def remap_imagespace_dirs(cache_dir: Path, runtime: str) -> dict[str, str]:
    """Move ImageSpace blobs to the technique directories used by the runtime.

    Return the destination-to-source mapping required when hashing those blobs.
    """
    index = 1 if runtime == "VR" else 0
    by_descriptor = {
        descriptor_pair[index]: name
        for descriptor_pair, name in IMAGESPACE_DIRS.items()
    }
    renamed: dict[str, str] = {}

    for directory in sorted(cache_dir.iterdir()):
        if not directory.is_dir() or not directory.name.startswith("IS"):
            continue

        for path in sorted(directory.iterdir()):
            if path.suffix.lower() not in CACHE_EXTENSIONS:
                continue

            try:
                descriptor = int(path.stem, 16)
            except ValueError:
                continue

            target_dir_name = by_descriptor.get(descriptor)
            if not target_dir_name or target_dir_name == directory.name:
                continue

            previous_source = renamed.get(target_dir_name)
            if previous_source and previous_source != directory.name:
                raise SystemExit(
                    f"{runtime}: ImageSpace cache directory {target_dir_name} "
                    f"maps to both {previous_source} and {directory.name}"
                )
            renamed[target_dir_name] = directory.name
            target_dir = cache_dir / target_dir_name
            target_dir.mkdir(exist_ok=True)
            target_path = target_dir / path.name
            if target_path.exists():
                raise SystemExit(
                    f"{runtime}: refusing to overwrite remapped ImageSpace blob "
                    f"{target_path}"
                )
            path.replace(target_path)

        if not any(directory.iterdir()):
            directory.rmdir()

    return renamed


def shader_cache_global_state(cache_dir: Path, runtime: str, shader_cache_abi: str) -> str:
    """Share the exact global digest input between engine and helper tasks."""
    global_defines_state = ("VR;" if runtime == "VR" else "") + (
        f"ShaderCacheABI={shader_cache_abi};"
    )
    info = configparser.ConfigParser(interpolation=None)
    try:
        with (cache_dir / INFO_FILE_NAME).open("r", encoding="utf-8-sig") as stream:
            info.read_file(stream)
    except (configparser.Error, OSError, UnicodeError) as exc:
        raise SystemExit(
            f"cannot derive feature shader ABI state from {cache_dir / INFO_FILE_NAME}: {exc}"
        ) from exc
    feature_abis = sorted(
        (section, info.get(section, "ShaderCacheABI"))
        for section in info.sections()
        if section != "Cache"
        and info.getboolean(section, "Enabled", fallback=False)
        and info.has_option(section, "ShaderCacheABI")
    )
    global_defines_state += "".join(
        f"FeatureShaderABI={name}:{abi};" for name, abi in feature_abis
    )
    return global_defines_state


def shader_content_reuse_abi(source_root: Path, runtime: str, shader_cache_abi: str) -> str:
    """Retain disabled feature ABIs, as CaptureGlobalCompileState does."""
    from hlslkit.shader_digest import hash_string, to_hex

    if runtime not in RUNTIME_EXCLUDED_FEATURES:
        raise ValueError(f"unsupported runtime: {runtime}")
    signature = ("VR;" if runtime == "VR" else "SE-AE;") + f"ShaderCacheABI={shader_cache_abi};"
    signature += "".join(f"FeatureShaderABI={name}:{contract.shader_abi};"
                         for name, contract in sorted(feature_contracts(source_root, packaged_only=False).items())
                         if contract.shader_abi and name not in RUNTIME_EXCLUDED_FEATURES[runtime])
    return to_hex(hash_string(signature))


def write_shader_cache_manifest(
    cache_dir: Path,
    shader_root: Path,
    runtime: str,
    imagespace_remap: dict[str, str],
    write_manifest: Callable[..., int],
    shader_cache_abi: str,
    compile_tasks: list[tuple[str, str, str, list[str]]],
    standalone_tasks: dict[str, dict] | None = None,
    reuse_context: tuple[Path, str, int] | None = None,
) -> int:
    """Hash source/include content and the resolved macros for every blob."""
    standalone_arguments = {"standalone_tasks": standalone_tasks} if standalone_tasks is not None else {}
    if reuse_context is not None:
        standalone_arguments["reuse_context"] = reuse_context
    count = write_manifest(
        cache_dir,
        shader_root,
        shader_cache_global_state(cache_dir, runtime, shader_cache_abi),
        cache_dir / MANIFEST_FILE_NAME,
        resolve_source_name=lambda name: imagespace_remap.get(name, name),
        compile_tasks=compile_tasks,
        **standalone_arguments,
    )
    print(
        f"{runtime}: wrote {count} content digests -> "
        f"{cache_dir / MANIFEST_FILE_NAME}"
    )
    return count


def prune_non_cache_files(cache_dir: Path) -> None:
    keep_names = {INFO_FILE_NAME, MANIFEST_FILE_NAME}

    for path in cache_dir.rglob("*"):
        if (
            path.is_file()
            and path.suffix.lower() not in CACHE_EXTENSIONS
            and path.name not in keep_names
        ):
            path.unlink()

    for directory in sorted((path for path in cache_dir.rglob("*") if path.is_dir()), reverse=True):
        if not any(directory.iterdir()):
            directory.rmdir()


def write_info_ini(
    cache_dir: Path,
    stage: Path,
    source_root: Path,
    plugin_version: str,
    runtime: str,
    profile: CacheProfile,
    shader_cache_abi: str,
    *,
    excluded_features: frozenset[str] | set[str] | None = None,
    enabled_overrides: dict[str, bool] | None = None,
) -> int:
    validate_ini_value(plugin_version, "plugin version")
    validate_ini_value(shader_cache_abi, "shader cache ABI")
    lines = [
        "[Cache]",
        f"PluginVersion = {plugin_version}",
        f"ShaderCacheABI = {shader_cache_abi}",
        "",
        "",
    ]
    count = 0
    seen_features: set[str] = set()
    excluded_features = (
        frozenset(NON_SHIPPED_FEATURES)
        if excluded_features is None
        else frozenset(excluded_features)
    )
    enabled_overrides = enabled_overrides or {}
    contracts = feature_contracts(source_root)

    for ini_path in sorted((stage / "Features").glob("*.ini")):
        stem = ini_path.stem
        if stem in RUNTIME_EXCLUDED_FEATURES[runtime] or stem in excluded_features:
            continue
        seen_features.add(stem)

        config = configparser.ConfigParser(interpolation=None)
        try:
            with ini_path.open("r", encoding="utf-8-sig") as stream:
                config.read_file(stream)
        except (configparser.Error, OSError, UnicodeError) as exc:
            raise SystemExit(f"cannot parse feature metadata {ini_path}: {exc}") from exc

        version = config.get("Info", "Version", fallback=None)
        if not version:
            raise SystemExit(f"{ini_path.name} has no Info/Version")
        validate_ini_value(version, f"{ini_path.name} feature version")

        is_enabled = enabled_overrides.get(
            stem,
            stem not in profile.disabled_features,
        )
        enabled = "true" if is_enabled else "false"
        lines += [f"[{stem}]", f"Enabled = {enabled}", f"Version = {version}"]
        if contract := contracts.get(stem):
            if contract.shader_abi:
                lines.append(f"ShaderCacheABI = {contract.shader_abi}")
        lines += ["", ""]
        count += 1

    required_features = set(profile.disabled_features) | set(enabled_overrides)
    missing_features = sorted(required_features - seen_features)
    if missing_features:
        raise SystemExit(
            f"cache profile {profile.name!r} references missing feature metadata: "
            + ", ".join(missing_features)
        )

    (cache_dir / INFO_FILE_NAME).write_bytes(
        b"\xef\xbb\xbf" + "\r\n".join(lines).encode("utf-8")
    )
    return count


def read_feature_states(cache_dir: Path) -> dict[str, bool]:
    """Read the feature enablement contract written to one cache."""
    info_path = cache_dir / INFO_FILE_NAME
    config = configparser.ConfigParser(interpolation=None)
    try:
        with info_path.open("r", encoding="utf-8-sig") as stream:
            config.read_file(stream)
    except (configparser.Error, OSError, UnicodeError) as exc:
        raise SystemExit(f"cannot read cache feature metadata {info_path}: {exc}") from exc

    states: dict[str, bool] = {}
    for section in config.sections():
        if section == "Cache":
            continue
        try:
            states[section] = config.getboolean(section, "Enabled")
        except (ValueError, configparser.Error) as exc:
            raise SystemExit(
                f"cache feature {section} has invalid Enabled metadata: {info_path}"
            ) from exc
    return states


def default_plugin_version(source_root: Path, runtime: str) -> str:
    presets_path = source_root / "CMakePresets.json"
    if not presets_path.is_file():
        raise SystemExit(
            "cannot derive plugin version from CMakePresets.json; pass --plugin-version"
        )

    try:
        presets = json.loads(presets_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise SystemExit(
            f"cannot parse {presets_path}; pass --plugin-version"
        ) from exc

    candidates = {
        # Official releases ship one ALL core binary for every supported
        # runtime, so every cache must default to that binary's identity.
        # Runtime-specific core builds remain available through the explicit
        # --plugin-version overrides.
        "SE": ["ALL", "ALL-VS2022", "AIO-Release", "FLATRIM", "SE"],
        "VR": ["ALL", "ALL-VS2022", "VR"],
    }

    by_name = {
        preset.get("name"): preset
        for preset in presets.get("configurePresets", [])
        if isinstance(preset, dict)
    }

    for preset_name in candidates[runtime]:
        preset = by_name.get(preset_name)
        if not preset:
            continue
        cache_variables = preset.get("cacheVariables", {})
        version = cache_variables.get("CSX_VERSION")
        if isinstance(version, str) and version:
            match = re.fullmatch(r"([0-9]+)\.([0-9]+)-(SE|VR)", version)
            if not match:
                raise SystemExit(f"invalid CSX_VERSION in preset {preset_name}: {version!r}")
            major, minor, suffix = match.groups()
            release = cache_variables.get("CSX_RELEASE_VERSION", "")
            if release:
                if not isinstance(release, str) or not re.fullmatch(
                    rf"{major}\.{minor}\.(0|[1-9][0-9]*)", release
                ):
                    raise SystemExit(f"invalid CSX_RELEASE_VERSION in preset {preset_name}")
                return f"CSX {release}-{suffix}"
            return f"CSX {major}.{minor}.0-{suffix}"

    raise SystemExit(
        f"cannot derive {runtime} plugin version from CMakePresets.json; pass --plugin-version"
    )


def locate_fxc(explicit: str | None) -> str:
    """Resolve fxc.exe without requiring a custom PATH."""
    if explicit:
        resolved = shutil.which(explicit)
        candidate = Path(resolved or explicit).expanduser()
        if candidate.is_file():
            return str(candidate.resolve())
        raise SystemExit(f"fxc.exe does not exist: {explicit}")

    from_path = shutil.which("fxc.exe") or shutil.which("fxc")
    if from_path:
        return str(Path(from_path).resolve())

    sdk_roots: list[Path] = []
    program_files_x86 = os.environ.get("ProgramFiles(x86)")
    if program_files_x86:
        sdk_roots.append(Path(program_files_x86) / "Windows Kits/10/bin")
    sdk_roots.append(Path(r"C:\Program Files (x86)\Windows Kits\10\bin"))

    def version_key(path: Path) -> tuple[int, ...]:
        try:
            return tuple(int(part) for part in path.name.split("."))
        except ValueError:
            return ()

    for sdk_root in dict.fromkeys(sdk_roots):
        if not sdk_root.is_dir():
            continue
        for version_dir in sorted(
            (path for path in sdk_root.iterdir() if path.is_dir()),
            key=version_key,
            reverse=True,
        ):
            candidate = version_dir / "x64/fxc.exe"
            if candidate.is_file():
                return str(candidate.resolve())

    raise SystemExit(
        "fxc.exe was not found in PATH or the Windows 10 SDK. "
        "Install the Windows SDK or pass --fxc PATH."
    )


def cache_blob_paths(cache_dir: Path) -> list[Path]:
    """Return every compiled shader blob in stable order."""
    return sorted(
        path
        for path in cache_dir.rglob("*")
        if path.is_file() and path.suffix.lower() in CACHE_EXTENSIONS
    )


def read_cache_manifest_entries(cache_dir: Path, runtime: str) -> dict[str, object]:
    """Read the supported manifest schema used to describe cache blobs."""
    manifest_path = cache_dir / MANIFEST_FILE_NAME
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise SystemExit(f"{runtime}: invalid {manifest_path}: {exc}") from exc

    if not isinstance(manifest, dict) or manifest.get(
        "schemaVersion"
    ) != MANIFEST_SCHEMA_VERSION or not isinstance(
        manifest.get("entries"), dict
    ):
        raise SystemExit(f"{runtime}: unsupported or malformed cache manifest")
    return manifest["entries"]


def read_standalone_pack_inputs(cache_dir: Path) -> dict:
    manifest = json.loads((cache_dir / MANIFEST_FILE_NAME).read_text(encoding="utf-8"))
    return standalone_shader_cache.validate_pack_inputs(manifest.get("standaloneInputs", {}))


def validate_cache(
    cache_dir: Path,
    runtime: str,
    plugin_version: str,
    shader_cache_abi: str,
) -> int:
    """Fail before packaging if the cache is incomplete or malformed."""
    info_path = cache_dir / INFO_FILE_NAME
    manifest_path = cache_dir / MANIFEST_FILE_NAME
    if not info_path.is_file():
        raise SystemExit(f"{runtime}: missing {info_path}")
    if not manifest_path.is_file():
        raise SystemExit(f"{runtime}: missing {manifest_path}")

    info = configparser.ConfigParser(interpolation=None)
    try:
        with info_path.open("r", encoding="utf-8-sig") as stream:
            info.read_file(stream)
    except (configparser.Error, OSError, UnicodeError) as exc:
        raise SystemExit(f"{runtime}: invalid {info_path}: {exc}") from exc

    actual_version = info.get("Cache", "PluginVersion", fallback=None)
    if actual_version != plugin_version:
        raise SystemExit(
            f"{runtime}: Info.ini plugin version is {actual_version!r}; "
            f"expected {plugin_version!r}"
        )
    actual_shader_cache_abi = info.get("Cache", "ShaderCacheABI", fallback=None)
    if actual_shader_cache_abi != shader_cache_abi:
        raise SystemExit(
            f"{runtime}: Info.ini shader cache ABI is {actual_shader_cache_abi!r}; "
            f"expected {shader_cache_abi!r}"
        )

    entries = read_cache_manifest_entries(cache_dir, runtime)
    standalone_inputs = read_standalone_pack_inputs(cache_dir)
    blob_paths = cache_blob_paths(cache_dir)
    if not blob_paths:
        raise SystemExit(f"{runtime}: cache contains no compiled shader blobs")

    missing_entries: list[str] = []
    invalid_entries: list[str] = []
    invalid_blobs: list[str] = []
    blob_keys: set[str] = set()
    for blob_path in blob_paths:
        relative_path = blob_path.relative_to(cache_dir).as_posix()
        blob_keys.add(relative_path)
        digest = entries.get(relative_path)
        if digest is None:
            missing_entries.append(relative_path)
        elif not isinstance(digest, str) or not re.fullmatch(
            r"[0-9a-f]{32}", digest
        ):
            invalid_entries.append(relative_path)

        try:
            task = standalone_inputs.get(relative_path)
            extension = standalone_shader_cache.STAGES[task["profile"]][1] if task else blob_path.suffix
            validate_dxbc(blob_path.read_bytes(), extension)
        except (OSError, ValueError) as exc:
            invalid_blobs.append(f"{relative_path}: {exc}")

    if missing_entries:
        raise SystemExit(
            f"{runtime}: {len(missing_entries)} blobs are absent from Manifest.json; "
            f"first: {', '.join(missing_entries[:5])}"
        )
    if invalid_entries:
        raise SystemExit(
            f"{runtime}: {len(invalid_entries)} manifest digests are invalid; "
            f"first: {', '.join(invalid_entries[:5])}"
        )
    if invalid_blobs:
        raise SystemExit(
            f"{runtime}: {len(invalid_blobs)} files are not valid DXBC containers; "
            f"first: {', '.join(invalid_blobs[:5])}"
        )

    unexpected_entries = sorted(set(entries) - blob_keys)
    if missing := standalone_inputs.keys() - blob_keys:
        raise SystemExit(f"{runtime}: standalone inventory has missing blobs: {sorted(missing)[:5]}")
    if missing := {key for key in blob_keys if key.startswith("Standalone/")} - standalone_inputs.keys():
        raise SystemExit(f"{runtime}: standalone blobs have no input inventory: {sorted(missing)[:5]}")
    if unexpected_entries:
        raise SystemExit(
            f"{runtime}: Manifest.json contains {len(unexpected_entries)} entries "
            f"without a compiled blob; first: {', '.join(unexpected_entries[:5])}"
        )

    print(
        f"{runtime}: validated {len(blob_paths)} DXBC blobs and "
        f"{len(entries)} manifest entries"
    )
    return len(blob_paths)


def safe_label(value: str) -> str:
    label = re.sub(r"[^A-Za-z0-9._-]+", "-", value).strip("-")
    return label or "cache"


def validate_ini_value(value: str, label: str) -> None:
    if (
        not value
        or value != value.strip()
        or any(ord(character) < 0x20 for character in value)
    ):
        raise SystemExit(f"{label} is empty or contains unsafe INI characters")


def positive_int(value: str) -> int:
    parsed = int(value)
    if parsed < 1:
        raise argparse.ArgumentTypeError("must be at least 1")
    return parsed


def validate_cache_profile(profile: CacheProfile, runtimes: list[str]) -> None:
    unsupported = sorted(set(runtimes) - profile.supported_runtimes)
    if unsupported:
        raise SystemExit(
            f"cache profile {profile.name!r} does not support runtime(s): "
            + ", ".join(unsupported)
        )

    noncanonical_exclusions = sorted(
        define
        for define in profile.excluded_defines
        if define != normalized_define_name(define)
    )
    if noncanonical_exclusions:
        raise SystemExit(
            f"cache profile {profile.name!r} has noncanonical exclusions: "
            + ", ".join(noncanonical_exclusions)
        )

    injected_defines = {
        normalized_define_name(define)
        for define in profile.global_defines
    }
    injected_defines.update(
        normalized_define_name(define)
        for defines in profile.file_defines.values()
        for define in defines
    )
    conflicts = sorted(injected_defines & profile.excluded_defines)
    if conflicts:
        raise SystemExit(
            f"cache profile {profile.name!r} both injects and excludes: "
            + ", ".join(conflicts)
        )


def default_package_label(profile: CacheProfile, plugin_version: str) -> str:
    if profile.name == SHIPPED_CACHE_PROFILE.name:
        return plugin_version
    return f"{plugin_version}-{profile.display_name}"


def require_compile_tools() -> tuple[tuple[str, ...], Any, Callable[..., int]]:
    try:
        import yaml
        from hlslkit import compile_shaders
        from hlslkit.shader_digest import SCHEMA_VERSION as SOURCE_DIGEST_SCHEMA
        from shader_cache_manifest import write_manifest
    except (ImportError, ModuleNotFoundError) as exc:
        raise SystemExit(
            "PyYAML and the pinned hlslkit revision are required; see "
            "tools/shader-cache-requirements.txt and "
            "docs/development/prebuilt-shader-cache.md"
        ) from exc

    if SOURCE_DIGEST_SCHEMA != 1:
        raise SystemExit(
            "shader digest schemas do not match this builder: "
            f"source={SOURCE_DIGEST_SCHEMA}, expected=1"
        )

    # Running the adapter through this interpreter guarantees the compiler and
    # manifest writer come from the same hlslkit installation. A PATH command
    # can otherwise point at a different version and silently break the digest
    # contract with the runtime.
    return (sys.executable, str(TOOLS_DIRECTORY / "shader_cache_compile.py")), yaml, write_manifest


def is_replaceable_runtime_output(path: Path) -> bool:
    """Only replace a cache layout this tool owns; never erase arbitrary output."""
    cache_path = path / CACHE_DIRECTORY
    path_is_junction = getattr(path, "is_junction", lambda: False)()
    cache_is_junction = getattr(cache_path, "is_junction", lambda: False)()
    if (
        not path.is_dir()
        or path.is_symlink()
        or path_is_junction
        or not cache_path.is_dir()
        or cache_path.is_symlink()
        or cache_is_junction
    ):
        return False

    info_path = cache_path / INFO_FILE_NAME
    if not info_path.is_file():
        return False

    parser = configparser.ConfigParser(interpolation=None)
    try:
        with info_path.open("r", encoding="utf-8-sig") as stream:
            parser.read_file(stream)
    except (configparser.Error, OSError, UnicodeError):
        return False

    return bool(parser.get("Cache", "PluginVersion", fallback="").strip())


def path_entry_exists(path: Path) -> bool:
    """Include dangling links, which Path.exists() deliberately hides."""
    return os.path.lexists(path)


def runtime_output_destination(out_root: Path, runtime: str) -> Path:
    """Validate and return one publication destination without changing it."""
    destination = out_root / runtime
    if path_entry_exists(destination) and not is_replaceable_runtime_output(destination):
        raise SystemExit(
            f"refusing to replace non-cache output directory: {destination}; "
            "choose an empty --out directory"
        )
    return destination


def archive_output_destination(out_root: Path, candidate: Path) -> Path:
    """Allow a reused archive label only when it names an ordinary file."""
    destination = out_root / candidate.name
    destination_is_junction = getattr(destination, "is_junction", lambda: False)()
    if path_entry_exists(destination) and (
        not destination.is_file()
        or destination.is_symlink()
        or destination_is_junction
    ):
        raise SystemExit(
            f"refusing to replace non-file or linked cache archive: {destination}; "
            "choose a different --package-label or --out directory"
        )
    return destination


def remove_publication_staging(path: Path) -> None:
    """Remove only a builder-owned, unpublished staging path."""
    if not path_entry_exists(path):
        return
    if path.is_symlink() or path.is_file():
        path.unlink()
    else:
        shutil.rmtree(path)


def discard_publication_staging(path: Path) -> None:
    """Best-effort cleanup that never masks the publication failure."""
    try:
        remove_publication_staging(path)
    except OSError:
        pass


def replace_publication_staging(staging: Path, destination: Path) -> None:
    """Atomically publish staged output despite short-lived Windows locks."""
    last_error: OSError | None = None
    for attempt in range(PUBLICATION_REPLACE_ATTEMPTS):
        try:
            staging.replace(destination)
            return
        except OSError as exc:
            last_error = exc
            if (
                attempt + 1 == PUBLICATION_REPLACE_ATTEMPTS
                or not path_entry_exists(staging)
                or path_entry_exists(destination)
            ):
                raise
            time.sleep(PUBLICATION_REPLACE_RETRY_SECONDS)

    raise RuntimeError("publication retry loop exhausted unexpectedly") from last_error


def copy_publication_candidate(source: Path, staging: Path, label: str) -> None:
    """Copy validated output so it inherits the destination parent's ACL.

    Python creates TemporaryDirectory workspaces with a private ACL on Windows.
    Moving a candidate out of that workspace preserves the private ACL and can
    leave an elevated build readable only from an Administrator shell. A new
    path created beneath the output root inherits the output root's ACL instead.
    """
    if path_entry_exists(staging):
        raise SystemExit(
            f"refusing to replace unexpected publication staging path: {staging}"
        )

    staging_owned = False
    try:
        if source.is_dir():
            staging.mkdir()
            staging_owned = True
            shutil.copytree(source, staging, dirs_exist_ok=True)
        else:
            with staging.open("xb"):
                staging_owned = True
            shutil.copy2(source, staging)
    except OSError as exc:
        if staging_owned:
            discard_publication_staging(staging)
        raise SystemExit(f"failed to stage {label} for publication: {staging}") from exc


def publish_runtime_cache(candidate_root: Path, out_root: Path, runtime: str) -> Path:
    """Publish a fully validated cache while preserving the previous cache on failure."""
    destination = runtime_output_destination(out_root, runtime)
    staging = out_root / f".{runtime}.publishing"
    recovery_root = out_root / f".{runtime}.previous"
    if path_entry_exists(recovery_root):
        raise SystemExit(
            f"refusing to publish while a previous {runtime} cache recovery "
            f"path exists: {recovery_root}"
        )
    copy_publication_candidate(candidate_root, staging, f"{runtime} cache")

    if not path_entry_exists(destination):
        try:
            replace_publication_staging(staging, destination)
        except OSError as exc:
            raise SystemExit(
                f"failed to publish {runtime} cache: {destination}; "
                f"validated staging retained at {staging} ({exc})"
            ) from exc
        return destination

    try:
        recovery_root.mkdir()
    except OSError as exc:
        discard_publication_staging(staging)
        raise SystemExit(
            f"could not reserve the {runtime} cache recovery path: {recovery_root}"
        ) from exc
    backup = recovery_root / runtime

    try:
        destination.replace(backup)
    except OSError as exc:
        discard_publication_staging(staging)
        discard_publication_staging(recovery_root)
        raise SystemExit(
            f"could not move the existing {runtime} cache aside: {destination}"
        ) from exc
    try:
        replace_publication_staging(staging, destination)
    except OSError as exc:
        try:
            backup.replace(destination)
        except OSError as restore_error:
            raise SystemExit(
                f"failed to publish {runtime} cache and could not restore "
                f"the previous output: {destination}; validated staging "
                f"retained at {staging}; previous cache retained at {backup}"
            ) from restore_error
        discard_publication_staging(recovery_root)
        raise SystemExit(
            f"failed to publish {runtime} cache: {destination}; "
            f"validated staging retained at {staging} ({exc})"
        ) from exc

    try:
        remove_publication_staging(recovery_root)
    except OSError as exc:
        print(
            f"warning: published {runtime} cache but could not remove previous "
            f"cache recovery path {recovery_root}: {exc}"
        )
    return destination


def cache_variants_for(profile: CacheProfile) -> tuple[CacheVariant, ...]:
    """Return the one managed install cache."""
    return (STANDARD_CACHE_VARIANT,)


def compile_variants_for(
    profile: CacheProfile, include_horizon_fix: bool = True
) -> tuple[CacheVariant, ...]:
    """Return loose variants required as inputs to the managed pack."""
    if include_horizon_fix and profile.name == SHIPPED_CACHE_PROFILE.name:
        return CACHE_VARIANTS
    return (STANDARD_CACHE_VARIANT,)


def validate_cache_archive(
    archive: Path,
    cmake: str,
    runtime: str,
    plugin_version: str,
    *,
    horizon_variants: bool | None = None,
    required_depth_modes: tuple[str, ...] = (),
    source_root: Path = REPO,
) -> None:
    """Verify the raw runtime archive preserves one complete managed cache."""
    command = [cmake, "-E", "tar", "tf", str(archive)]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(
            f"failed to inspect packaged {runtime} cache (exit {result.returncode})"
        )

    entry_list = [
        entry.strip().replace("\\", "/")
        for entry in result.stdout.splitlines()
        if entry.strip()
    ]
    entries = set(entry_list)
    variants = (STANDARD_CACHE_VARIANT,)
    required_entries = {
        *(
            f"{variant.directory}/{metadata}"
            for variant in variants
            for metadata in (INFO_FILE_NAME,)
        ),
        *(f"{CACHE_DIRECTORY}/{name}" for name in PACK_FILE_NAMES),
        f"{CACHE_DIRECTORY}/{PACK_MANIFEST_FILE_NAME}",
    }
    missing_entries = sorted(required_entries - entries)
    if missing_entries:
        raise SystemExit(
            f"packaged {runtime} cache is missing required install entries: "
            f"{', '.join(missing_entries)}"
        )

    duplicate_required_entries = sorted(
        entry for entry in required_entries if entry_list.count(entry) != 1
    )
    if duplicate_required_entries:
        raise SystemExit(
            f"packaged {runtime} cache has duplicate install metadata: "
            f"{', '.join(duplicate_required_entries)}"
        )

    unexpected_cache_files = sorted(
        entry
        for entry in entries
        if entry not in required_entries
        and entry.rstrip("/") != CACHE_DIRECTORY
    )
    if unexpected_cache_files:
        raise SystemExit(
            f"packaged {runtime} cache contains unexpected managed-cache files: "
            f"{', '.join(unexpected_cache_files)}"
        )

    with tempfile.TemporaryDirectory(
        prefix=f".shader-cache-{runtime}-archive-"
    ) as temporary:
        extract_root = Path(temporary)
        extract_result = subprocess.run(
            [cmake, "-E", "tar", "xf", str(archive)],
            cwd=extract_root,
            capture_output=True,
            text=True,
        )
        if extract_result.returncode != 0:
            raise SystemExit(
                f"failed to extract packaged {runtime} cache for validation "
                f"(exit {extract_result.returncode})"
            )

        archived_shader_abi: str | None = None
        for variant in variants:
            info = configparser.ConfigParser(interpolation=None)
            info_path = extract_root / variant.directory / INFO_FILE_NAME
            try:
                with info_path.open("r", encoding="utf-8-sig") as stream:
                    info.read_file(stream)
            except (configparser.Error, OSError, UnicodeError) as exc:
                raise SystemExit(
                    f"packaged {runtime}/{variant.name} cache has invalid "
                    f"{INFO_FILE_NAME}: {exc}"
                ) from exc
            archived_version = info.get("Cache", "PluginVersion", fallback=None)
            if archived_version != plugin_version:
                raise SystemExit(
                    f"packaged {runtime}/{variant.name} cache plugin version is "
                    f"{archived_version!r}; expected {plugin_version!r}"
                )
            variant_shader_abi = info.get("Cache", "ShaderCacheABI", fallback=None)
            if not variant_shader_abi:
                raise SystemExit(
                    f"packaged {runtime}/{variant.name} cache has no ShaderCacheABI"
                )
            if archived_shader_abi is None:
                archived_shader_abi = variant_shader_abi
            elif archived_shader_abi != variant_shader_abi:
                raise SystemExit(f"packaged {runtime} caches disagree on ShaderCacheABI")

        pack_root = extract_root / CACHE_DIRECTORY
        try:
            pack_manifest = json.loads(
                (pack_root / PACK_MANIFEST_FILE_NAME).read_text(encoding="utf-8")
            )
        except (OSError, UnicodeError, json.JSONDecodeError) as exc:
            raise SystemExit(f"packaged {runtime} cache has an invalid pack manifest") from exc
        if not isinstance(pack_manifest, dict):
            raise SystemExit(f"packaged {runtime} cache pack manifest must be an object")
        pack_set_id = pack_manifest.get("packSetId")
        inventory = PackagedCompatibilityInventory(
            source_root, pack_manifest.get("compatibilityVariants"), pack_manifest.get("standaloneInputs", {}),
            pack_manifest.get("depthVariants"),
        )
        pack_stats = {
            name: validate_shader_pack(
                pack_root / name, lane, pack_set_id,
                inspect_record=inventory.inspector(name) if lane == 1 else None,
            )
            for name, lane in PACK_LANES.items()
        }
        try:
            validate_pack_manifest_contract(
                pack_manifest,
                runtime,
                pack_stats,
                expected_shader_cache_abi=archived_shader_abi,
                required_depth_modes=required_depth_modes,
                required_compatibility_variants=(
                    ("default", "legacy-horizon-fix")
                    if horizon_variants
                    else ("default",)
                ),
            )
        except SystemExit as exc:
            raise SystemExit(
                f"packaged {runtime} cache pack manifest disagrees with its pack files: {exc}"
            ) from exc
        inventory.validate(pack_stats)
        if horizon_variants is False and "legacy-horizon-fix" in pack_manifest["compatibilityVariants"]:
            raise SystemExit("packaged cache contains excluded Horizon Fix records")


def prepare_cache_archive(
    runtime_root: Path,
    workspace: Path,
    runtime: str,
    label: str,
    plugin_version: str,
    cmake: str,
    *,
    profile: CacheProfile = SHIPPED_CACHE_PROFILE,
    source_root: Path = REPO,
    include_horizon_fix: bool = True,
    required_depth_modes: tuple[str, ...] = (),
) -> Path:
    """Create a validated candidate archive without changing published output."""
    variants = cache_variants_for(profile)
    horizon_variants = HORIZON_FIX_CACHE_VARIANT in compile_variants_for(profile, include_horizon_fix)
    archive_name = f"ShaderCache-{runtime}-{safe_label(label)}.7z"
    temporary_archive = workspace / archive_name
    command = [
        cmake,
        "-E",
        "tar",
        "cf",
        str(temporary_archive),
        "--format=7zip",
        *(variant.directory for variant in variants),
    ]
    print("run:", " ".join(command))
    result = subprocess.run(command, cwd=runtime_root)

    if (
        result.returncode != 0
        or not temporary_archive.is_file()
        or temporary_archive.stat().st_size == 0
    ):
        raise SystemExit(
            f"failed to package {runtime} cache (exit {result.returncode})"
        )

    validate_cache_archive(
        temporary_archive,
        cmake,
        runtime,
        plugin_version,
        horizon_variants=horizon_variants,
        required_depth_modes=required_depth_modes,
        source_root=source_root,
    )
    print(
        f"{runtime}: prepared {temporary_archive.name} "
        f"({temporary_archive.stat().st_size} bytes)"
    )
    return temporary_archive


def publish_cache_archive(candidate: Path, out_root: Path, runtime: str) -> Path:
    archive_path = archive_output_destination(out_root, candidate)
    staging = out_root / f".{candidate.name}.publishing"
    copy_publication_candidate(candidate, staging, f"{runtime} cache archive")
    try:
        replace_publication_staging(staging, archive_path)
    except OSError as exc:
        raise SystemExit(
            f"failed to publish {runtime} cache archive: {archive_path}; "
            f"validated staging retained at {staging} ({exc})"
        ) from exc
    print(f"{runtime}: packaged {archive_path} ({archive_path.stat().st_size} bytes)")
    return archive_path


def validate_horizon_variant_delta(
    standard_cache: Path,
    horizon_cache: Path,
    standard_feature_states: dict[str, bool],
    horizon_feature_states: dict[str, bool],
    *,
    runtime: str = "SE",
) -> None:
    """Ensure Horizon Fix changes only its state and Water artifacts."""
    expected_horizon_states = dict(standard_feature_states)
    expected_horizon_states[HORIZON_FIX_SHORT_NAME] = True
    if standard_feature_states.get(HORIZON_FIX_SHORT_NAME) is not False:
        raise SystemExit("standard cache must record Horizon Fix disabled")
    if horizon_feature_states != expected_horizon_states:
        raise SystemExit(
            "Horizon Fix cache feature metadata differs outside HorizonFix/Enabled"
        )

    def cache_blobs(cache_dir: Path) -> dict[str, Path]:
        return {
            path.relative_to(cache_dir).as_posix(): path
            for path in cache_blob_paths(cache_dir)
        }

    standard_blobs = cache_blobs(standard_cache)
    horizon_blobs = cache_blobs(horizon_cache)
    if standard_blobs.keys() != horizon_blobs.keys():
        missing = sorted(standard_blobs.keys() - horizon_blobs.keys())
        unexpected = sorted(horizon_blobs.keys() - standard_blobs.keys())
        raise SystemExit(
            "Horizon Fix cache changed the permutation inventory; "
            f"missing={missing[:5]}, unexpected={unexpected[:5]}"
        )

    changed_blobs = {
        relative_path
        for relative_path, standard_path in standard_blobs.items()
        if standard_path.read_bytes() != horizon_blobs[relative_path].read_bytes()
    }
    water_prefix = f"{Path(HORIZON_FIX_SHADER_FILE).stem}/"
    unexpected_changes = sorted(
        path for path in changed_blobs if not path.startswith(water_prefix)
    )
    if unexpected_changes:
        raise SystemExit(
            "Horizon Fix altered non-Water shader blobs; first: "
            + ", ".join(unexpected_changes[:5])
        )
    if not changed_blobs:
        raise SystemExit("Horizon Fix did not alter any compiled Water shader blobs")

    for cache_dir in (standard_cache, horizon_cache):
        manifest_entries = read_cache_manifest_entries(cache_dir, runtime)
        if set(manifest_entries) != set(standard_blobs):
            raise SystemExit(
                f"Horizon variant manifest does not match its blobs: {cache_dir}"
            )

    print(
        f"{runtime}: Horizon Fix variant changes {len(changed_blobs)} Water blobs and "
        "no unrelated shader blobs"
    )


def compile_runtime_depth(
    source_root: Path,
    stage: Path,
    workspace: Path,
    runtime: str,
    config_path: Path,
    plugin_version: str,
    jobs: int,
    fxc: str,
    compiler: tuple[str, ...],
    yaml: Any,
    write_manifest: Callable[..., int],
    profile: CacheProfile,
    shader_cache_abi: str,
    distribution_profile: DistributionProfile | None = None,
    include_horizon_fix: bool = True,
    reverse_z_enabled: bool = False,
    cache_suffix: str = "",
) -> dict[str, tuple[Path, int, int, dict[str, bool]]]:
    runtime_root = workspace / runtime
    variants = compile_variants_for(profile, include_horizon_fix)
    compatibility_variants = compatibility_variant_manifest(source_root)
    has_horizon_variant = HORIZON_FIX_CACHE_VARIANT in variants
    if has_horizon_variant and distribution_profile is None:
        raise SystemExit("shipped cache variants require the Horizon Fix contract")

    build_results: dict[str, tuple[Path, int, int, dict[str, bool]]] = {}
    for variant in variants:
        cache_dir = runtime_root / (variant.directory + cache_suffix)
        cache_dir.mkdir(parents=True, exist_ok=True)

        additional_excluded_defines = frozenset()
        additional_file_defines: dict[str, tuple[str, ...]] = {}
        excluded_features: frozenset[str] | None = None
        enabled_overrides: dict[str, bool] = {}
        add_cross_modlist = False
        if distribution_profile is not None:
            additional_excluded_defines = frozenset(
                {distribution_profile.horizon_fix_define}
            )
            enabled_overrides[HORIZON_FIX_SHORT_NAME] = bool(
                variant.horizon_fix_enabled
            )
            if runtime == "SE":
                additional_excluded_defines |= distribution_profile.excluded_defines
                excluded_features = distribution_profile.excluded_short_names
                add_cross_modlist = True
            if variant.horizon_fix_enabled:
                declared_defines = compatibility_variants["legacy-horizon-fix"][
                    "shaderDefinesBySource"
                ].get(HORIZON_FIX_SHADER_FILE)
                if not isinstance(declared_defines, list) or not declared_defines or not all(
                    isinstance(value, str) and value for value in declared_defines
                ):
                    raise SystemExit(
                        "legacy-horizon-fix compatibility contract must declare "
                        f"defines for {HORIZON_FIX_SHADER_FILE}"
                    )
                if distribution_profile.horizon_fix_define not in declared_defines:
                    raise SystemExit(
                        "distribution Horizon define disagrees with the compatibility contract"
                    )
                additional_file_defines[HORIZON_FIX_SHADER_FILE] = tuple(declared_defines)

        section_count = write_info_ini(
            cache_dir,
            stage,
            source_root,
            plugin_version,
            runtime,
            profile,
            shader_cache_abi,
            excluded_features=excluded_features,
            enabled_overrides=enabled_overrides,
        )
        feature_states = read_feature_states(cache_dir)
        if reverse_z_enabled and not feature_states.get("ReverseZ", False):
            raise SystemExit("Reverse Z cache requested, but its feature is not loaded in the profile")
        filtered_config = filter_profile_defines(
            config_path,
            workspace / f"config-{runtime}-{variant.name}{cache_suffix}.yaml",
            yaml,
            profile,
            feature_states=feature_states,
            reverse_z_enabled=reverse_z_enabled,
            additional_excluded_defines=additional_excluded_defines,
            additional_file_defines=additional_file_defines,
            add_cross_modlist_variants=add_cross_modlist,
            source_root=source_root,
        )
        from hlslkit.compile_shaders import parse_shader_configs
        compile_tasks = parse_shader_configs(str(filtered_config))
        compile_task_defines(compile_tasks)
        command = [
            *compiler,
            "--shader-dir",
            str(stage),
            "--output-dir",
            str(cache_dir),
            "--config",
            str(filtered_config),
            "--optimization-level",
            "3",
            "--suppress-warnings",
            "X1519",
            "--max-warnings",
            "999999",
            "--jobs",
            str(jobs),
            "--fxc",
            fxc,
        ]

        print("run:", " ".join(command))
        result = subprocess.run(command)
        if result.returncode != 0:
            raise SystemExit(
                f"hlslkit-compile failed for {runtime}/{variant.name} "
                f"(exit {result.returncode})"
            )

        prune_non_cache_files(cache_dir)
        imagespace_remap = remap_imagespace_dirs(cache_dir, runtime)
        standalone_tasks = standalone_shader_cache.resolve_tasks(
            runtime, feature_states,
            shader_cache_global_state(cache_dir, runtime, shader_cache_abi),
            reverse_z_enabled=reverse_z_enabled,
            engine_tasks=compile_tasks,
        )
        standalone_shader_cache.compile_tasks(standalone_tasks, stage, cache_dir, fxc, jobs)
        write_shader_cache_manifest(
            cache_dir,
            stage,
            runtime,
            imagespace_remap,
            write_manifest,
            shader_cache_abi,
            compile_tasks,
            standalone_tasks,
            (Path(fxc), shader_content_reuse_abi(source_root, runtime, shader_cache_abi), jobs),
        )
        blob_count = validate_cache(
            cache_dir,
            f"{runtime}/{variant.name}",
            plugin_version,
            shader_cache_abi,
        )
        build_results[variant.name] = (
            cache_dir,
            blob_count,
            section_count,
            feature_states,
        )

    if has_horizon_variant:
        standard_cache, _, _, standard_states = build_results["standard"]
        horizon_cache, _, _, horizon_states = build_results["horizon-fix"]
        validate_horizon_variant_delta(
            standard_cache,
            horizon_cache,
            standard_states,
            horizon_states,
            runtime=runtime,
        )
    return build_results


def build_runtime(
    source_root: Path,
    stage: Path,
    workspace: Path,
    runtime: str,
    config_path: Path,
    plugin_version: str,
    jobs: int,
    fxc: str,
    compiler: tuple[str, ...],
    yaml: Any,
    write_manifest: Callable[..., int],
    profile: CacheProfile,
    distribution_profile: DistributionProfile | None = None,
    include_horizon_fix: bool = True,
    reverse_z_enabled: bool = False,
    both_depth_conventions: bool = False,
) -> tuple[Path, dict[str, int], int]:
    if both_depth_conventions and reverse_z_enabled:
        raise SystemExit("select both depth conventions or one Reverse Z setting, not both")
    shader_cache_abi = sha256_bytes(canonical_bytes(shader_contract_identity(source_root, DEFAULT_SHADER_CONTRACT_FILES)))
    depth_inputs = {}
    section_counts = set()
    feature_states = None
    global_states = set()
    blob_counts = {}
    for reverse in ((False, True) if both_depth_conventions else (reverse_z_enabled,)):
        depth = "on" if reverse else "off"
        print(f"{runtime}: compiling Reverse Z {depth} inputs")
        results = compile_runtime_depth(
            source_root, stage, workspace, runtime, config_path, plugin_version,
            jobs, fxc, compiler, yaml, write_manifest, profile, shader_cache_abi,
            distribution_profile, include_horizon_fix, reverse,
            cache_suffix="-ReverseZ" if both_depth_conventions and reverse else "",
        )
        states = {name: result[3] for name, result in results.items()}
        if feature_states is not None and states != feature_states:
            raise SystemExit("depth caches disagree on loaded feature states")
        feature_states = states
        global_states.update(shader_cache_global_state(result[0], runtime, shader_cache_abi) for result in results.values())
        if len(global_states) != 1:
            raise SystemExit("cache variants disagree on loaded feature shader ABI state")
        depth_inputs[depth] = (results["standard"][0], results["horizon-fix"][0] if "horizon-fix" in results else None)
        section_counts.update(result[2] for result in results.values())
        blob_counts.update({
            (f"{name}-reverse-z-{depth}" if both_depth_conventions else name): result[1]
            for name, result in results.items()
        })

    if len(section_counts) != 1:
        raise SystemExit("shader-cache variants contain different feature counts")
    standard_cache, horizon_cache = next(iter(depth_inputs.values()))
    build_managed_shader_packs(source_root, standard_cache, horizon_cache, runtime, shader_cache_abi,
                               depth_inputs=depth_inputs)
    return workspace / runtime, blob_counts, section_counts.pop()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--runtime",
        choices=["SE", "VR", "both"],
        default="both",
        help="Target runtime(s).",
    )
    parser.add_argument(
        "--profile",
        type=str.lower,
        choices=sorted(CACHE_PROFILES),
        default=SHIPPED_CACHE_PROFILE.name,
        help=(
            "Cache feature profile (default: shipped). Patka is the persistent "
            "VR profile for the main tester configuration."
        ),
    )
    parser.add_argument(
        "--include-horizon-fix",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Include Horizon Fix compatibility cache records (default: included).",
    )
    depth_options = parser.add_mutually_exclusive_group()
    depth_options.add_argument(
        "--reverse-z",
        action=argparse.BooleanOptionalAction,
        default=False,
        help="Compile Reverse Z on permutations (default: off for every cache profile).",
    )
    depth_options.add_argument(
        "--both-depth-conventions",
        action="store_true",
        help="Bundle Reverse Z off/on records in one cache, including each selected Horizon Fix state.",
    )
    parser.add_argument(
        "--source-root",
        help="Repo checkout to take shaders/configs/version from (default: this repo).",
    )
    parser.add_argument(
        "--out",
        default="dist/shader-cache",
        help="Output root for validated caches and optional archives.",
    )
    parser.add_argument(
        "--plugin-version",
        help="Override the Info.ini plugin version for one selected runtime.",
    )
    parser.add_argument(
        "--plugin-version-se",
        help="Override the SE Info.ini plugin version when building both runtimes.",
    )
    parser.add_argument(
        "--plugin-version-vr",
        help="Override the VR Info.ini plugin version when building both runtimes.",
    )
    parser.add_argument(
        "--fxc",
        help="Path to fxc.exe (default: locate it in PATH or the Windows SDK).",
    )
    parser.add_argument(
        "--jobs",
        type=positive_int,
        default=os.cpu_count() or 4,
        help="Parallel compile jobs to pass to hlslkit-compile.",
    )
    parser.add_argument(
        "--package",
        action="store_true",
        help="Create raw cache .7z archives for release AIO assembly.",
    )
    parser.add_argument(
        "--package-label",
        help=(
            "Archive label (default: the runtime's plugin version; named "
            "profiles append their display name)."
        ),
    )
    args = parser.parse_args()
    if args.plugin_version and (
        args.plugin_version_se or args.plugin_version_vr
    ):
        raise SystemExit(
            "--plugin-version cannot be combined with runtime-specific overrides"
        )
    if args.runtime == "both" and args.plugin_version:
        raise SystemExit(
            "--plugin-version is only valid for one runtime; use "
            "--plugin-version-se and --plugin-version-vr instead"
        )
    if args.runtime == "SE" and args.plugin_version_vr:
        raise SystemExit("--plugin-version-vr requires --runtime VR or both")
    if args.runtime == "VR" and args.plugin_version_se:
        raise SystemExit("--plugin-version-se requires --runtime SE or both")

    source_root = Path(args.source_root).resolve() if args.source_root else REPO
    if not source_root.is_dir():
        raise SystemExit(f"source root does not exist: {source_root}")
    runtimes = ["SE", "VR"] if args.runtime == "both" else [args.runtime]
    profile = CACHE_PROFILES[args.profile]
    validate_cache_profile(profile, runtimes)
    print(f"cache profile: {profile.display_name} ({profile.name})")
    print(f"Reverse Z compile setting: {'off and on' if args.both_depth_conventions else 'on' if args.reverse_z else 'off'}")
    configs = configs_for(source_root)
    for runtime in runtimes:
        config_path = configs[runtime]
        if not config_path.is_file():
            raise SystemExit(f"missing validation config for {runtime}: {config_path}")

    distribution_profiles: dict[str, DistributionProfile] = {}
    if profile.name == SHIPPED_CACHE_PROFILE.name:
        shipped_distribution_profile = derive_distribution_profile(source_root)
        distribution_profiles = {
            runtime: shipped_distribution_profile for runtime in runtimes
        }
    if "SE" in distribution_profiles:
        hidden_features = sorted(
            distribution_profiles["SE"].excluded_short_names
        )
        print(
            "SE AIO profile: excluding hidden features "
            + (", ".join(hidden_features) if hidden_features else "(none)")
        )

    version_overrides = {
        "SE": args.plugin_version_se,
        "VR": args.plugin_version_vr,
    }
    plugin_versions: dict[str, str] = {}
    for runtime in runtimes:
        plugin_version = (
            args.plugin_version
            or version_overrides[runtime]
            or default_plugin_version(source_root, runtime)
        )
        validate_ini_value(plugin_version, f"{runtime} plugin version")
        plugin_versions[runtime] = plugin_version

    out_root = Path(args.out).resolve()
    if source_root == out_root or source_root.is_relative_to(out_root):
        raise SystemExit("--out must not be the source root or one of its parents")
    for shader_source_root in shader_source_roots(source_root):
        resolved_shader_source_root = shader_source_root.resolve()
        if out_root == resolved_shader_source_root or out_root.is_relative_to(
            resolved_shader_source_root
        ):
            raise SystemExit(
                "--out must not be inside a shader source directory: "
                f"{resolved_shader_source_root}"
            )
    out_root.mkdir(parents=True, exist_ok=True)

    compiler, yaml, write_manifest = require_compile_tools()
    cmake = shutil.which("cmake") if args.package else None
    if args.package and not cmake:
        raise SystemExit("cmake is required when --package is enabled")
    jobs = args.jobs
    fxc = locate_fxc(args.fxc)
    print(f"using fxc.exe: {fxc}")

    with tempfile.TemporaryDirectory(prefix=".shader-cache-build-", dir=out_root) as temporary:
        workspace = Path(temporary)
        prepared: list[tuple[str, Path, dict[str, int], int, Path | None]] = []
        for runtime in runtimes:
            plugin_version = plugin_versions[runtime]
            distribution_profile = distribution_profiles.get(runtime)
            stage = workspace / f"staged-shaders-{runtime}"
            stage_merged_shaders(
                source_root,
                stage,
                (
                    distribution_profile.excluded_packages
                    if runtime == "SE" and distribution_profile is not None
                    else frozenset(NON_SHIPPED_PACKAGES)
                ),
            )
            print(f"{runtime}: staged merged shader tree")

            candidate_root, blob_counts, section_count = build_runtime(
                source_root=source_root,
                stage=stage,
                workspace=workspace,
                runtime=runtime,
                config_path=configs[runtime],
                plugin_version=plugin_version,
                jobs=jobs,
                fxc=fxc,
                compiler=compiler,
                yaml=yaml,
                write_manifest=write_manifest,
                profile=profile,
                distribution_profile=distribution_profile,
                include_horizon_fix=args.include_horizon_fix,
                reverse_z_enabled=args.reverse_z,
                both_depth_conventions=args.both_depth_conventions,
            )
            archive_candidate = None
            if args.package:
                archive_candidate = prepare_cache_archive(
                    candidate_root,
                    workspace,
                    runtime,
                    args.package_label
                    or default_package_label(profile, plugin_version),
                    plugin_version,
                    cmake,
                    profile=profile,
                    source_root=source_root,
                    include_horizon_fix=args.include_horizon_fix,
                    required_depth_modes=("off", "on") if args.both_depth_conventions else ("on" if args.reverse_z else "off",),
                )
            prepared.append(
                (
                    runtime,
                    candidate_root,
                    blob_counts,
                    section_count,
                    archive_candidate,
                )
            )

        # Do not replace any prior output until every requested runtime has
        # compiled, validated, and (when requested) packaged successfully.
        for runtime, *_ in prepared:
            runtime_output_destination(out_root, runtime)
        for _, _, _, _, archive_candidate in prepared:
            if archive_candidate:
                archive_output_destination(out_root, archive_candidate)

        for runtime, candidate_root, blob_counts, section_count, archive_candidate in prepared:
            runtime_root = publish_runtime_cache(candidate_root, out_root, runtime)
            print(
                f"{runtime}: "
                + ", ".join(
                    f"{variant_name}={blob_count} cache blobs"
                    for variant_name, blob_count in blob_counts.items()
                )
                + f", each Info.ini has {section_count} feature sections -> "
                + str(runtime_root)
            )
            if archive_candidate:
                publish_cache_archive(
                    archive_candidate,
                    out_root,
                    runtime,
                )

    return 0


if __name__ == "__main__":
    sys.exit(main())
