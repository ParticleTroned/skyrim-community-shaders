#!/usr/bin/env python3
"""Stage the release AIO or a standalone managed shader-cache FOMOD.

The caller supplies extracted AIO and selected runtime archive roots.
Each runtime archive must contain one ``ShaderCache`` whose managed pack contains all
supported compatibility variants. The staged result installs the AIO
unconditionally and uses one manual FOMOD page to select a runtime.

The supplied package must contain a nonempty plugin DLL. Runtime selection
uses no installed game version, DLL, marker, settings file, or mod-manager state.
"""

from __future__ import annotations

import argparse
import configparser
import importlib.util
import json
import re
import shutil
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from pathlib import Path


CORE_DIRECTORY = "Core"
CACHE_DIRECTORY = "ShaderCache"
FOMOD_DIRECTORY = "fomod"
MODULE_CONFIG_FILE = "ModuleConfig.xml"
INFO_FILE = "info.xml"
CACHE_INFO_FILE = "Info.ini"
CORE_BUILD_MANIFEST = Path("SKSE/Plugins/CSX.BuildManifest.json")
PLUGIN_DLL = Path("SKSE/Plugins/CommunityShaders.dll")
SHADER_CACHE_ABI_PATTERN = re.compile(r"[0-9a-f]{64}")

RUNTIME_FLAG = "CSXRuntime"
RUNTIME_VR = "VR"
RUNTIME_SE_AE = "SE-AE"
RUNTIME_NONE = "None"

MODULE_NAME = "Community Shaders Expanded AIO"
MODULE_AUTHOR = "Community Shaders Expanded Contributors"
MODULE_WEBSITE = (
    "https://github.com/ParticleTroned/skyrim-community-shaders"
)


@dataclass(frozen=True)
class CacheVariant:
    runtime: str
    staging_directory: str


CACHE_VARIANTS = (
    CacheVariant(
        RUNTIME_VR,
        "ShaderCache-VR",
    ),
    CacheVariant(
        RUNTIME_SE_AE,
        "ShaderCache-SE-AE",
    ),
)


def load_shader_cache_contract():
    """Load the canonical pack reader used by the cache build itself."""
    tool_path = Path(__file__).with_name("build-shader-cache.py")
    spec = importlib.util.spec_from_file_location(
        "csx_build_shader_cache_contract", tool_path
    )
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load shader cache contract: {tool_path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


SHADER_CACHE_CONTRACT = load_shader_cache_contract()
PACK_MANIFEST_FILE = SHADER_CACHE_CONTRACT.PACK_MANIFEST_FILE_NAME
PACK_FILES = SHADER_CACHE_CONTRACT.PACK_FILE_NAMES
PACK_LANES = SHADER_CACHE_CONTRACT.PACK_LANES


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", type=Path)
    parser.add_argument(
        "--cache-only", action="store_true",
        help="Stage only selected shader caches, with no AIO or DLL.",
    )
    parser.add_argument(
        "--se-cache",
        type=Path,
        help="Extracted SE archive root; required when SE/AE is included.",
    )
    parser.add_argument(
        "--vr-cache",
        type=Path,
        help="Extracted VR archive root containing one managed cache.",
    )
    parser.add_argument(
        "--include-se-ae",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Include the SE/AE cache and installer choice (default: included).",
    )
    parser.add_argument(
        "--include-vr", action=argparse.BooleanOptionalAction, default=True,
        help="Include the VR cache and installer choice (default: included).",
    )
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument(
        "--no-shader-cache", action="store_true",
        help="Install only the AIO, with no cache payload or selection page.",
    )
    args = parser.parse_args(argv)
    if args.cache_only:
        if args.core is not None or args.no_shader_cache:
            parser.error("--cache-only cannot be combined with --core or --no-shader-cache")
    elif args.core is None:
        parser.error("--core is required unless --cache-only is set")
    if args.no_shader_cache:
        if args.se_cache is not None or args.vr_cache is not None:
            parser.error("--no-shader-cache cannot be combined with cache inputs")
        args.include_se_ae = args.include_vr = False
        return args
    if args.include_se_ae and args.se_cache is None:
        parser.error("--se-cache is required unless --no-include-se-ae is set")
    if not args.include_se_ae and args.se_cache is not None:
        parser.error("--se-cache cannot be used with --no-include-se-ae")
    if args.include_vr and args.vr_cache is None:
        parser.error("--vr-cache is required unless --no-include-vr is set")
    if not args.include_vr and args.vr_cache is not None:
        parser.error("--vr-cache cannot be used with --no-include-vr")
    if not args.include_se_ae and not args.include_vr:
        parser.error("at least one runtime cache must be included")
    return args


def selected_cache_variants(include_se_ae: bool, include_vr: bool = True) -> tuple[CacheVariant, ...]:
    return tuple(
        variant for variant in CACHE_VARIANTS
        if (include_se_ae or variant.runtime != RUNTIME_SE_AE)
        and (include_vr or variant.runtime != RUNTIME_VR)
    )


def path_entry_exists(path: Path) -> bool:
    """Treat dangling links as occupied output paths."""
    return path.exists() or path.is_symlink()


def add_option(
    plugins: ET.Element,
    *,
    name: str,
    description: str,
    flag: str,
    value: str,
) -> None:
    plugin = ET.SubElement(plugins, "plugin", {"name": name})
    ET.SubElement(plugin, "description").text = description
    flags = ET.SubElement(plugin, "conditionFlags")
    ET.SubElement(flags, "flag", {"name": flag}).text = value
    type_descriptor = ET.SubElement(plugin, "typeDescriptor")
    ET.SubElement(type_descriptor, "type", {"name": "Optional"})


def add_selection_page(
    install_steps: ET.Element,
    *,
    name: str,
    group_name: str,
) -> tuple[ET.Element, ET.Element]:
    step = ET.SubElement(install_steps, "installStep", {"name": name})
    groups = ET.SubElement(step, "optionalFileGroups", {"order": "Explicit"})
    group = ET.SubElement(
        groups,
        "group",
        {"name": group_name, "type": "SelectExactlyOne"},
    )
    plugins = ET.SubElement(group, "plugins", {"order": "Explicit"})
    return step, plugins


def build_module_config(
    include_se_ae: bool = True, include_vr: bool = True
) -> ET.ElementTree:
    root = ET.Element(
        "config",
        {
            "xmlns:xsi": "http://www.w3.org/2001/XMLSchema-instance",
            "xsi:noNamespaceSchemaLocation": (
                "http://qconsulting.ca/fo3/ModConfig5.0.xsd"
            ),
        },
    )
    ET.SubElement(root, "moduleName").text = MODULE_NAME

    required_files = ET.SubElement(root, "requiredInstallFiles")
    ET.SubElement(
        required_files,
        "folder",
        {"source": CORE_DIRECTORY, "destination": ".", "priority": "0"},
    )

    if not selected_cache_variants(include_se_ae, include_vr):
        ET.indent(root, space="  ")
        return ET.ElementTree(root)

    install_steps = ET.SubElement(root, "installSteps", {"order": "Explicit"})
    _, runtime_plugins = add_selection_page(
        install_steps,
        name="Choose the Skyrim runtime",
        group_name="Prebuilt shader cache",
    )
    add_option(
        runtime_plugins,
        name="No prebuilt shader cache",
        description=(
            "Install the AIO without a cache and compile shaders locally when "
            "the game starts."
        ),
        flag=RUNTIME_FLAG,
        value=RUNTIME_NONE,
    )
    if include_se_ae:
        add_option(
            runtime_plugins,
            name="Skyrim SE/AE",
            description="Install the prebuilt shader cache compiled for Skyrim SE/AE. The game selects cached variants matching your Reverse Z setting.",
            flag=RUNTIME_FLAG,
            value=RUNTIME_SE_AE,
        )
    if include_vr:
        add_option(
            runtime_plugins,
            name="Skyrim VR",
            description="Install the prebuilt shader cache compiled for Skyrim VR. The game selects cached variants matching your Reverse Z setting.",
            flag=RUNTIME_FLAG,
            value=RUNTIME_VR,
        )

    conditional_installs = ET.SubElement(root, "conditionalFileInstalls")
    patterns = ET.SubElement(conditional_installs, "patterns")
    for variant in selected_cache_variants(include_se_ae, include_vr):
        pattern = ET.SubElement(patterns, "pattern")
        dependencies = ET.SubElement(pattern, "dependencies", {"operator": "And"})
        ET.SubElement(
            dependencies,
            "flagDependency",
            {"flag": RUNTIME_FLAG, "value": variant.runtime},
        )
        files = ET.SubElement(pattern, "files")
        ET.SubElement(
            files,
            "folder",
            {
                "source": f"{variant.staging_directory}\\{CACHE_DIRECTORY}",
                "destination": CACHE_DIRECTORY,
                "priority": "0",
            },
        )

    ET.indent(root, space="  ")
    return ET.ElementTree(root)


def build_info(version: str, include_cache: bool = True) -> ET.ElementTree:
    root = ET.Element("fomod")
    fields = (
        ("Name", MODULE_NAME),
        ("Author", MODULE_AUTHOR),
        ("Version", version),
        (
            "Description",
            "Community Shaders Expanded AIO with optional prebuilt shader caches."
            if include_cache else
            "Community Shaders Expanded AIO without a prebuilt shader cache. "
            "Shaders compile locally when the game starts.",
        ),
        ("Website", MODULE_WEBSITE),
    )
    for tag, value in fields:
        ET.SubElement(root, tag).text = value
    ET.indent(root, space="  ")
    return ET.ElementTree(root)


def write_installer_xml(tree: ET.ElementTree, path: Path) -> None:
    """Write UTF-8 XML with a declaration compatible with Vortex validation."""
    with path.open("wb") as output:
        # Vortex strips only double-quoted encodings before transcoding to UTF-16.
        output.write(b'<?xml version="1.0" encoding="utf-8"?>\n')
        tree.write(output, encoding="utf-8", xml_declaration=False)


def validate_core_plugin(core: Path) -> None:
    """Require the shipped plugin before staging and after copying the core."""
    plugin = core / PLUGIN_DLL
    try:
        if plugin.is_file() and plugin.stat().st_size > 0:
            return
    except OSError as exc:
        raise SystemExit(f"cannot inspect core plugin DLL: {plugin}") from exc
    raise SystemExit(f"missing or empty core plugin DLL: {plugin}")


def core_shader_cache_abi(core: Path) -> str:
    manifest_path = core / CORE_BUILD_MANIFEST
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        shader_cache_abi = manifest["identity"]["shaderCache"]["abiId"]
    except (KeyError, OSError, TypeError, UnicodeError, json.JSONDecodeError) as exc:
        raise SystemExit(f"invalid core build manifest: {manifest_path}") from exc
    if not isinstance(shader_cache_abi, str) or not SHADER_CACHE_ABI_PATTERN.fullmatch(
        shader_cache_abi
    ):
        raise SystemExit(
            f"invalid core shader-cache ABI in {manifest_path}: observed "
            f"{type(shader_cache_abi).__name__} {shader_cache_abi!r}; expected "
            "lowercase 64-character hexadecimal"
        )
    return shader_cache_abi


def validate_cache_source(
    cache_directory: Path,
    expected_runtime: str,
    expected_shader_cache_abi: str,
) -> None:
    pack_manifest_path = cache_directory / PACK_MANIFEST_FILE
    info_path = cache_directory / CACHE_INFO_FILE
    if not cache_directory.is_dir():
        raise SystemExit(f"missing shader cache directory: {cache_directory}")
    if not info_path.is_file():
        raise SystemExit(f"missing shader cache metadata: {info_path}")
    if not pack_manifest_path.is_file():
        raise SystemExit(f"missing managed pack manifest: {pack_manifest_path}")
    info = configparser.ConfigParser(interpolation=None)
    try:
        with info_path.open("r", encoding="utf-8-sig") as stream:
            info.read_file(stream)
    except (configparser.Error, OSError, UnicodeError) as exc:
        raise SystemExit(f"invalid shader cache metadata {info_path}: {exc}") from exc
    plugin_version = info.get("Cache", "PluginVersion", fallback=None)
    shader_cache_abi = info.get("Cache", "ShaderCacheABI", fallback=None)
    version_match = (
        SHADER_CACHE_CONTRACT.CSX_PLUGIN_VERSION_PATTERN.fullmatch(plugin_version)
        if plugin_version
        else None
    )
    contract_runtime = "SE" if expected_runtime == RUNTIME_SE_AE else "VR"
    if version_match is None:
        raise SystemExit(
            f"invalid shader cache PluginVersion in {info_path}: {plugin_version!r}"
        )
    if shader_cache_abi != expected_shader_cache_abi:
        raise SystemExit(
            f"shader cache ABI does not match the core AIO: {info_path} "
            f"(core {expected_shader_cache_abi}, cache {shader_cache_abi!r})"
        )

    try:
        pack_manifest = json.loads(pack_manifest_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise SystemExit(f"invalid managed pack manifest {pack_manifest_path}: {exc}") from exc
    if not isinstance(pack_manifest, dict):
        raise SystemExit(f"invalid managed pack manifest: {pack_manifest_path}")
    pack_runtime = pack_manifest.get("runtime")
    if pack_runtime != contract_runtime:
        raise SystemExit(
            f"managed shader cache runtime does not match its FOMOD slot: "
            f"{pack_manifest_path} (expected {contract_runtime!r}, "
            f"observed {pack_runtime!r})"
        )
    pack_shader_cache_abi = pack_manifest.get("shaderCacheABI")
    if pack_shader_cache_abi != expected_shader_cache_abi:
        raise SystemExit(
            f"managed shader cache ABI does not match the core AIO: "
            f"{pack_manifest_path} (core {expected_shader_cache_abi}, "
            f"cache {pack_shader_cache_abi!r})"
        )
    pack_set_id = pack_manifest.get("packSetId")
    if not SHADER_CACHE_CONTRACT.valid_pack_set_id(pack_set_id):
        raise SystemExit(
            f"managed pack manifest does not match its runtime metadata: "
            f"{pack_manifest_path}"
        )

    missing_packs = [
        name for name in PACK_FILES if not (cache_directory / name).is_file()
    ]
    if missing_packs:
        raise SystemExit(
            f"managed shader cache {cache_directory} is missing pack files: "
            + ", ".join(missing_packs)
        )

    allowed_root_files = {CACHE_INFO_FILE, PACK_MANIFEST_FILE, *PACK_FILES}
    unexpected_entries = sorted(
        path.name
        for path in cache_directory.iterdir()
        if path.name not in allowed_root_files or not path.is_file()
    )
    if unexpected_entries:
        raise SystemExit(
            f"managed shader cache {cache_directory} contains unexpected entries: "
            + ", ".join(unexpected_entries)
        )

    inventory = SHADER_CACHE_CONTRACT.PackagedCompatibilityInventory(
        SHADER_CACHE_CONTRACT.REPO, pack_manifest.get("compatibilityVariants"), pack_manifest.get("standaloneInputs", {}),
        pack_manifest.get("depthVariants"),
    )
    pack_stats = {
        name: SHADER_CACHE_CONTRACT.validate_shader_pack(
            cache_directory / name,
            PACK_LANES[name],
            pack_set_id,
            inspect_record=inventory.inspector(name) if PACK_LANES[name] == 1 else None,
        )
        for name in PACK_FILES
    }
    try:
        SHADER_CACHE_CONTRACT.validate_pack_manifest_contract(
            pack_manifest,
            contract_runtime,
            pack_stats,
            required_compatibility_variants=("default",),
        )
    except SystemExit as exc:
        raise SystemExit(
            f"managed pack manifest disagrees with its pack files: "
            f"{pack_manifest_path}: {exc}"
        ) from exc
    inventory.validate(pack_stats)


def flag_pairs(element: ET.Element) -> tuple[tuple[str, str], ...]:
    return tuple(
        (dependency.get("flag", ""), dependency.get("value", ""))
        for dependency in element.findall("./flagDependency")
    )


def validate_module_config(config_path: Path, include_se_ae: bool = True, include_vr: bool = True) -> None:
    try:
        root = ET.parse(config_path).getroot()
    except (OSError, ET.ParseError) as exc:
        raise SystemExit(f"invalid FOMOD config {config_path}: {exc}") from exc

    variants = selected_cache_variants(include_se_ae, include_vr)
    expected_sections = ["moduleName", "requiredInstallFiles"]
    if variants:
        expected_sections += ["installSteps", "conditionalFileInstalls"]
    if root.tag != "config" or [child.tag for child in root] != expected_sections:
        raise SystemExit("FOMOD config has an unexpected root structure")

    forbidden_tags = {
        "dependencyType",
        "fileDependency",
        "gameDependency",
        "moduleDependencies",
    }
    present_forbidden = sorted(
        {element.tag for element in root.iter() if element.tag in forbidden_tags}
    )
    if present_forbidden:
        raise SystemExit(
            "FOMOD config contains automatic detection: "
            + ", ".join(present_forbidden)
        )

    serialized = ET.tostring(root, encoding="unicode").casefold()
    forbidden_text = (
        "use_any_file",
        "mod organizer",
        "mo2",
        ".dll",
        ".marker",
        "nexus",
        "discord",
        "open shaders",
    )
    present_text = [text for text in forbidden_text if text in serialized]
    if present_text:
        raise SystemExit(
            "FOMOD config contains forbidden detection or branding text: "
            + ", ".join(present_text)
        )

    required = root.find("./requiredInstallFiles")
    required_folder = root.find("./requiredInstallFiles/folder")
    if required is None or len(required) != 1 or required_folder is None or required_folder.attrib != {
        "source": CORE_DIRECTORY,
        "destination": ".",
        "priority": "0",
    }:
        raise SystemExit("FOMOD must install the complete AIO Core directory")

    if not variants:
        return

    steps = root.findall("./installSteps/installStep")
    if len(steps) != 1:
        raise SystemExit("FOMOD must contain exactly one manual runtime page")

    expected_pages = (
        (
            "Choose the Skyrim runtime",
            tuple(
                option
                for option in (
                    ("No prebuilt shader cache", RUNTIME_FLAG, RUNTIME_NONE),
                    ("Skyrim SE/AE", RUNTIME_FLAG, RUNTIME_SE_AE),
                    ("Skyrim VR", RUNTIME_FLAG, RUNTIME_VR),
                )
                if (include_se_ae or option[2] != RUNTIME_SE_AE)
                and (include_vr or option[2] != RUNTIME_VR)
            ),
        ),
    )
    for step, (expected_name, expected_options) in zip(steps, expected_pages):
        if step.get("name") != expected_name:
            raise SystemExit(f"unexpected FOMOD page: {step.get('name')!r}")
        group = step.find("./optionalFileGroups/group")
        plugins = step.findall("./optionalFileGroups/group/plugins/plugin")
        if group is None or group.get("type") != "SelectExactlyOne":
            raise SystemExit(f"FOMOD page {expected_name!r} must require one choice")
        actual_options = []
        for plugin in plugins:
            flags = plugin.findall("./conditionFlags/flag")
            option_types = plugin.findall("./typeDescriptor/type")
            if len(flags) != 1 or len(option_types) != 1:
                raise SystemExit(
                    f"FOMOD page {expected_name!r} has malformed manual choices"
                )
            if option_types[0].get("name") != "Optional":
                raise SystemExit(
                    "manual FOMOD choices must not be auto-recommended"
                )
            actual_options.append(
                (
                    plugin.get("name", ""),
                    flags[0].get("name", ""),
                    flags[0].text or "",
                )
            )
        actual_options = tuple(actual_options)
        if actual_options != expected_options:
            raise SystemExit(f"FOMOD page {expected_name!r} has wrong choices")
        if any(plugin.find("./files") is not None for plugin in plugins):
            raise SystemExit("manual FOMOD choices must set flags, not install files")

    patterns = root.findall("./conditionalFileInstalls/patterns/pattern")
    if len(patterns) != len(variants):
        raise SystemExit(
            f"FOMOD must contain exactly {len(variants)} cache install patterns"
        )
    actual_mappings: dict[tuple[tuple[str, str], ...], tuple[str, str, str]] = {}
    for pattern in patterns:
        dependencies = pattern.find("./dependencies")
        folder = pattern.find("./files/folder")
        if dependencies is None or dependencies.get("operator") != "And":
            raise SystemExit("cache install conditions must combine manual flags")
        if folder is None:
            raise SystemExit("cache install condition is missing its folder")
        dependency_flags = flag_pairs(dependencies)
        if dependency_flags in actual_mappings:
            raise SystemExit("FOMOD repeats a cache install condition")
        actual_mappings[dependency_flags] = (
            folder.get("source", "").replace("\\", "/"),
            folder.get("destination", ""),
            folder.get("priority", ""),
        )

    expected_mappings = {
        ((RUNTIME_FLAG, variant.runtime),): (
            f"{variant.staging_directory}/{CACHE_DIRECTORY}",
            CACHE_DIRECTORY,
            "0",
        )
        for variant in variants
    }
    if actual_mappings != expected_mappings:
        raise SystemExit("FOMOD does not map the included managed runtime caches")


def validate_staged_package(
    output: Path, version: str, include_se_ae: bool = True,
    include_vr: bool = True,
) -> None:
    core = output / CORE_DIRECTORY
    if not core.is_dir():
        raise SystemExit("staged FOMOD is missing its AIO Core directory")
    validate_core_plugin(core)
    shader_cache_abi = core_shader_cache_abi(core)
    variants = selected_cache_variants(include_se_ae, include_vr)
    if not variants:
        validate_no_shader_cache(output)
    for variant in CACHE_VARIANTS:
        if variant not in variants:
            if path_entry_exists(output / variant.staging_directory):
                raise SystemExit(
                    f"staged FOMOD contains excluded cache: {variant.staging_directory}"
                )
            continue
        cache_directory = output / variant.staging_directory / CACHE_DIRECTORY
        validate_cache_source(cache_directory, variant.runtime, shader_cache_abi)

    fomod_directory = output / FOMOD_DIRECTORY
    validate_module_config(fomod_directory / MODULE_CONFIG_FILE, include_se_ae, include_vr)
    try:
        info_root = ET.parse(fomod_directory / INFO_FILE).getroot()
    except (OSError, ET.ParseError) as exc:
        raise SystemExit(f"invalid FOMOD info metadata: {exc}") from exc
    expected_info = ["Name", "Author", "Version", "Description", "Website"]
    if (
        info_root.tag != "fomod"
        or [child.tag for child in info_root] != expected_info
        or info_root.findtext("./Version") != version
        or any(not (child.text or "").strip() for child in info_root)
    ):
        raise SystemExit("FOMOD info metadata is incomplete or inconsistent")


def validate_no_shader_cache(root: Path) -> None:
    """Reject accidentally bundled caches in an explicitly cache-free installer."""
    cache_names = {CACHE_DIRECTORY.casefold()}
    cache_names.update(variant.staging_directory.casefold() for variant in CACHE_VARIANTS)
    if any(path.name.casefold() in cache_names for path in root.rglob("*")):
        raise SystemExit("no-cache FOMOD contains a shader-cache payload")


def stage_package(
    core: Path,
    se_cache: Path | None,
    vr_cache: Path | None,
    output: Path,
    version: str,
    *,
    include_se_ae: bool = True,
    include_vr: bool = True,
) -> None:
    variants = selected_cache_variants(include_se_ae, include_vr)
    if include_se_ae and se_cache is None:
        raise SystemExit("--se-cache is required unless --no-include-se-ae is set")
    if not include_se_ae and se_cache is not None:
        raise SystemExit("--se-cache cannot be used with --no-include-se-ae")
    if include_vr and vr_cache is None:
        raise SystemExit("--vr-cache is required unless --no-include-vr is set")
    if not include_vr and vr_cache is not None:
        raise SystemExit("--vr-cache cannot be used with --no-include-vr")
    if not core.is_dir():
        raise SystemExit(f"missing extracted AIO tree: {core}")
    if not version.strip() or "\n" in version or "\r" in version:
        raise SystemExit("--version must be a nonempty single-line value")
    if path_entry_exists(output):
        raise SystemExit(f"refusing to replace existing staging path: {output}")
    for input_root in (core, se_cache, vr_cache):
        if input_root is None:
            continue
        if output == input_root or output.is_relative_to(input_root):
            raise SystemExit(
                f"FOMOD staging path must not be inside an input tree: {input_root}"
            )

    runtime_roots = {RUNTIME_SE_AE: se_cache, RUNTIME_VR: vr_cache}
    validate_core_plugin(core)
    shader_cache_abi = core_shader_cache_abi(core)
    if not variants:
        validate_no_shader_cache(core)
    sources: dict[CacheVariant, Path] = {}
    for variant in variants:
        runtime_root = runtime_roots[variant.runtime]
        assert runtime_root is not None
        source = runtime_root / CACHE_DIRECTORY
        validate_cache_source(source, variant.runtime, shader_cache_abi)
        sources[variant] = source

    output_owned = False
    try:
        output.mkdir(parents=True)
        output_owned = True
        shutil.copytree(core, output / CORE_DIRECTORY)
        for variant, source in sources.items():
            shutil.copytree(
                source,
                output / variant.staging_directory / CACHE_DIRECTORY,
            )

        fomod_directory = output / FOMOD_DIRECTORY
        fomod_directory.mkdir()
        write_installer_xml(
            build_module_config(include_se_ae, include_vr),
            fomod_directory / MODULE_CONFIG_FILE,
        )
        write_installer_xml(
            build_info(version, bool(variants)),
            fomod_directory / INFO_FILE,
        )
        validate_staged_package(output, version, include_se_ae, include_vr)
    except (OSError, SystemExit):
        if output_owned:
            shutil.rmtree(output, ignore_errors=True)
        raise


CACHE_MODULE_NAME = "Community Shaders Expanded Shader Cache"
CACHE_LICENSE_DIRECTORY = "Licenses"
CACHE_LICENSE_DESTINATION = "SKSE/Plugins/CommunityShaders/Licenses/ShaderCache"


def cache_shader_abi() -> str:
    """Use the frozen source contract when no core DLL is being distributed."""
    contract = SHADER_CACHE_CONTRACT.shader_contract_identity(
        SHADER_CACHE_CONTRACT.REPO, SHADER_CACHE_CONTRACT.DEFAULT_SHADER_CONTRACT_FILES)
    return SHADER_CACHE_CONTRACT.sha256_bytes(SHADER_CACHE_CONTRACT.canonical_bytes(contract))


def cache_license_sources() -> dict[Path, Path]:
    source = SHADER_CACHE_CONTRACT.REPO
    files = {Path(name): source / name for name in ("COPYING", "COPYING.LESSER", "EXCEPTIONS.md")}
    for root in SHADER_CACHE_CONTRACT.shader_source_roots(source):
        if root.parent.name in SHADER_CACHE_CONTRACT.NON_SHIPPED_PACKAGES:
            continue
        for path in root.rglob("*"):
            relative = path.relative_to(root)
            if (path.is_file() and "Tests" not in relative.parts
                    and any(word in path.name.casefold() for word in ("license", "licence", "notice", "copying"))):
                destination = Path("Shaders") / relative
                previous = files.get(destination)
                if previous is not None and previous.read_bytes() != path.read_bytes():
                    raise SystemExit(f"conflicting shader notices: {relative}")
                files[destination] = path
    return files


def build_cache_module_config(include_se_ae: bool, include_vr: bool) -> ET.ElementTree:
    variants = selected_cache_variants(include_se_ae, include_vr)
    if not variants:
        raise SystemExit("cache-only FOMOD requires at least one runtime")
    tree = build_module_config(include_se_ae, include_vr)
    root = tree.getroot()
    root.find("moduleName").text = CACHE_MODULE_NAME
    required = root.find("requiredInstallFiles")
    required.clear()
    ET.SubElement(required, "folder", {"source": CACHE_LICENSE_DIRECTORY,
                  "destination": CACHE_LICENSE_DESTINATION, "priority": "0"})
    if len(variants) == 1:
        variant = variants[0]
        ET.SubElement(required, "folder", {"source": f"{variant.staging_directory}/{CACHE_DIRECTORY}",
                      "destination": CACHE_DIRECTORY, "priority": "0"})
        root.remove(root.find("installSteps"))
        root.remove(root.find("conditionalFileInstalls"))
    else:
        plugins = root.find("./installSteps/installStep/optionalFileGroups/group/plugins")
        for plugin in list(plugins):
            if plugin.findtext("./conditionFlags/flag") == RUNTIME_NONE:
                plugins.remove(plugin)
    ET.indent(root, space="  ")
    return tree


def xml_signature(element: ET.Element) -> tuple:
    return (element.tag, tuple(sorted(element.attrib.items())), (element.text or "").strip(),
            tuple(xml_signature(child) for child in element))


def validate_cache_only_package(output: Path, version: str, include_se_ae: bool, include_vr: bool) -> None:
    """Reject core payloads, unexpected mappings, missing notices and invalid cache records."""
    variants = selected_cache_variants(include_se_ae, include_vr)
    expected_roots = {FOMOD_DIRECTORY, CACHE_LICENSE_DIRECTORY, *(v.staging_directory for v in variants)}
    if not variants or {p.name for p in output.iterdir()} != expected_roots:
        raise SystemExit("cache-only FOMOD contains unexpected or missing payloads")
    if any(p.suffix.casefold() == ".dll" or p.is_symlink() or getattr(p, "is_junction", lambda: False)() for p in output.rglob("*")):
        raise SystemExit("cache-only FOMOD must not contain DLLs or links")
    if {p.name for p in (output / FOMOD_DIRECTORY).iterdir()} != {MODULE_CONFIG_FILE, INFO_FILE}:
        raise SystemExit("cache-only FOMOD contains unexpected installer files")
    shader_cache_abi = cache_shader_abi()
    for variant in variants:
        runtime_root = output / variant.staging_directory
        if {p.name for p in runtime_root.iterdir()} != {CACHE_DIRECTORY}:
            raise SystemExit("cache-only FOMOD contains unexpected runtime files")
        validate_cache_source(runtime_root / CACHE_DIRECTORY, variant.runtime, shader_cache_abi)
    expected = build_cache_module_config(include_se_ae, include_vr)
    expected_root = ET.fromstring(ET.tostring(expected.getroot(), encoding="utf-8"))
    try:
        actual = ET.parse(output / FOMOD_DIRECTORY / MODULE_CONFIG_FILE).getroot()
        info = ET.parse(output / FOMOD_DIRECTORY / INFO_FILE).getroot()
    except (OSError, ET.ParseError) as error:
        raise SystemExit(f"invalid cache-only installer metadata: {error}") from error
    if xml_signature(actual) != xml_signature(expected_root):
        raise SystemExit("cache-only FOMOD installer mappings were modified")
    if (info.tag != "fomod" or [child.tag for child in info] != ["Name", "Author", "Version", "Description", "Website"]
            or info.findtext("Name") != CACHE_MODULE_NAME or info.findtext("Version") != version
            or any(not (child.text or "").strip() for child in info)):
        raise SystemExit("invalid cache-only FOMOD information")
    license_root = output / CACHE_LICENSE_DIRECTORY
    expected_licenses = cache_license_sources()
    actual_licenses = {path.relative_to(license_root) for path in license_root.rglob("*") if path.is_file()}
    if actual_licenses != expected_licenses.keys():
        raise SystemExit("cache-only FOMOD notice inventory differs")
    for relative, source in expected_licenses.items():
        if (license_root / relative).read_bytes() != source.read_bytes():
            raise SystemExit(f"cache-only FOMOD notice differs: {relative}")


def stage_cache_only_package(se_cache: Path | None, vr_cache: Path | None, output: Path, version: str,
                             *, include_se_ae: bool, include_vr: bool) -> None:
    output = output.resolve()
    se_cache = se_cache.resolve() if se_cache is not None else None
    vr_cache = vr_cache.resolve() if vr_cache is not None else None
    variants = selected_cache_variants(include_se_ae, include_vr)
    roots = {RUNTIME_SE_AE: se_cache, RUNTIME_VR: vr_cache}
    if not variants or not version.strip() or "\n" in version or "\r" in version:
        raise SystemExit("cache-only FOMOD requires a runtime and valid version")
    if path_entry_exists(output):
        raise SystemExit(f"refusing to replace existing cache-only stage: {output}")
    for variant in CACHE_VARIANTS:
        root = roots[variant.runtime]
        if (root is not None) != (variant in variants):
            raise SystemExit("cache-only runtime selection and cache inputs disagree")
        if root is not None:
            if root == output or root.is_relative_to(output) or output.is_relative_to(root):
                raise SystemExit("cache-only output overlaps an input")
            validate_cache_source(root / CACHE_DIRECTORY, variant.runtime, cache_shader_abi())
    notices = cache_license_sources()
    if any(not source.is_file() for source in notices.values()):
        raise SystemExit("cache-only source notices are missing")
    output_owned = False
    try:
        output.mkdir(parents=True)
        output_owned = True
        for variant in variants:
            shutil.copytree(roots[variant.runtime] / CACHE_DIRECTORY, output / variant.staging_directory / CACHE_DIRECTORY)
        for relative, source in notices.items():
            target = output / CACHE_LICENSE_DIRECTORY / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        fomod = output / FOMOD_DIRECTORY
        fomod.mkdir()
        write_installer_xml(build_cache_module_config(include_se_ae, include_vr), fomod / MODULE_CONFIG_FILE)
        info = build_info(version)
        info.getroot().find("Name").text = CACHE_MODULE_NAME
        info.getroot().find("Description").text = (
            "Prebuilt shader cache for an installed Community Shaders Expanded build with matching shader sources and features. "
            "The game selects cached records for the active Reverse Z setting.")
        write_installer_xml(info, fomod / INFO_FILE)
        validate_cache_only_package(output, version, include_se_ae, include_vr)
    except (OSError, SystemExit):
        if output_owned:
            shutil.rmtree(output, ignore_errors=True)
        raise


def main() -> int:
    args = parse_args()
    if args.cache_only:
        stage_cache_only_package(
            args.se_cache.resolve() if args.se_cache is not None else None,
            args.vr_cache.resolve() if args.vr_cache is not None else None,
            args.output.resolve(), args.version, include_se_ae=args.include_se_ae, include_vr=args.include_vr)
        print(f"staged shader-cache FOMOD at {args.output.resolve()}")
        return 0
    stage_package(
        args.core.resolve(),
        args.se_cache.resolve() if args.se_cache is not None else None,
        args.vr_cache.resolve() if args.vr_cache is not None else None,
        args.output.resolve(),
        args.version,
        include_se_ae=args.include_se_ae,
        include_vr=args.include_vr,
    )
    print(f"staged AIO FOMOD at {args.output.resolve()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
