#!/usr/bin/env python3
"""Stage the release AIO or a standalone managed shader-cache FOMOD.

The AIO always installs the VR plugin. Its optional cache page lets the user
choose between prebuilt shaders and compiling locally on first launch.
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
CACHE_ROOT = "ShaderCache-VR"
RUNTIME_NONE = "None"

MODULE_NAME = "Community Shaders Expanded AIO"
MODULE_AUTHOR = "Community Shaders Expanded Contributors"
MODULE_WEBSITE = (
    "https://github.com/ParticleTroned/skyrim-community-shaders"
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
        help="Stage only the VR shader cache, with no AIO or DLL.",
    )
    parser.add_argument(
        "--vr-cache",
        type=Path,
        help="Extracted VR archive root containing one managed cache.",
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
    if args.no_shader_cache and args.vr_cache is not None:
        parser.error("--no-shader-cache cannot be combined with cache inputs")
    if not args.no_shader_cache and args.vr_cache is None:
        parser.error("--vr-cache is required unless --no-shader-cache is set")
    return args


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
    include_vr: bool = True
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

    if not include_vr:
        ET.indent(root, space="  ")
        return ET.ElementTree(root)

    install_steps = ET.SubElement(root, "installSteps", {"order": "Explicit"})
    _, runtime_plugins = add_selection_page(
        install_steps,
        name="Choose the Skyrim VR shader cache",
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
    add_option(
        runtime_plugins,
        name="Skyrim VR",
        description="Install the prebuilt shader cache compiled for Skyrim VR. The game selects cached variants matching your Reverse Z setting.",
        flag=RUNTIME_FLAG,
        value=RUNTIME_VR,
    )

    conditional_installs = ET.SubElement(root, "conditionalFileInstalls")
    patterns = ET.SubElement(conditional_installs, "patterns")
    pattern = ET.SubElement(patterns, "pattern")
    dependencies = ET.SubElement(pattern, "dependencies", {"operator": "And"})
    ET.SubElement(
        dependencies,
        "flagDependency",
        {"flag": RUNTIME_FLAG, "value": RUNTIME_VR},
    )
    files = ET.SubElement(pattern, "files")
    ET.SubElement(
        files,
        "folder",
        {
            "source": f"{CACHE_ROOT}\\{CACHE_DIRECTORY}",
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
            "Community Shaders Expanded AIO with an optional prebuilt VR shader cache."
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
    from build_provenance import is_vr_build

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
    if not is_vr_build(manifest["identity"].get("build")):
        raise SystemExit(f"core must target Skyrim VR exclusively: {manifest_path}")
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
    if expected_runtime != RUNTIME_VR:
        raise SystemExit(f"unsupported shader cache runtime: {expected_runtime!r}")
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
    if pack_runtime != expected_runtime:
        raise SystemExit(
            f"managed shader cache runtime does not match its FOMOD slot: "
            f"{pack_manifest_path} (expected {expected_runtime!r}, "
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
            expected_runtime,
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


def validate_module_config(config_path: Path, include_vr: bool = True) -> None:
    try:
        root = ET.parse(config_path).getroot()
    except (OSError, ET.ParseError) as exc:
        raise SystemExit(f"invalid FOMOD config {config_path}: {exc}") from exc

    expected_sections = ["moduleName", "requiredInstallFiles"]
    if include_vr:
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

    if not include_vr:
        return

    steps = root.findall("./installSteps/installStep")
    if len(steps) != 1:
        raise SystemExit("FOMOD must contain exactly one manual runtime page")

    step = steps[0]
    expected_name = "Choose the Skyrim VR shader cache"
    expected_options = (
        ("No prebuilt shader cache", RUNTIME_FLAG, RUNTIME_NONE),
        ("Skyrim VR", RUNTIME_FLAG, RUNTIME_VR),
    )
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
    if len(patterns) != 1:
        raise SystemExit("FOMOD must contain exactly one cache install pattern")
    dependencies = patterns[0].find("./dependencies")
    folders = patterns[0].findall("./files/folder")
    if (dependencies is None or dependencies.get("operator") != "And"
            or flag_pairs(dependencies) != ((RUNTIME_FLAG, RUNTIME_VR),)):
        raise SystemExit("FOMOD must install the cache only when requested")
    if (len(folders) != 1 or folders[0].get("source", "").replace("\\", "/") != f"{CACHE_ROOT}/{CACHE_DIRECTORY}"
            or folders[0].get("destination") != CACHE_DIRECTORY or folders[0].get("priority") != "0"):
        raise SystemExit("FOMOD must map the managed VR cache")


def validate_staged_package(
    output: Path, version: str,
    include_vr: bool = True,
) -> None:
    core = output / CORE_DIRECTORY
    if not core.is_dir():
        raise SystemExit("staged FOMOD is missing its AIO Core directory")
    validate_core_plugin(core)
    shader_cache_abi = core_shader_cache_abi(core)
    if not include_vr:
        validate_no_shader_cache(output)
    else:
        validate_cache_source(output / CACHE_ROOT / CACHE_DIRECTORY, RUNTIME_VR, shader_cache_abi)
    if any(entry.name not in {CORE_DIRECTORY, CACHE_ROOT, FOMOD_DIRECTORY} for entry in output.iterdir()):
        raise SystemExit("staged FOMOD contains an excluded cache or unexpected payload")

    fomod_directory = output / FOMOD_DIRECTORY
    validate_module_config(fomod_directory / MODULE_CONFIG_FILE, include_vr)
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
    if any(path.name.casefold() == "shadercache" or path.name.casefold().startswith("shadercache-")
           for path in root.rglob("*")):
        raise SystemExit("no-cache FOMOD contains a shader-cache payload")


def stage_package(
    core: Path,
    vr_cache: Path | None,
    output: Path,
    version: str,
    *,
    include_vr: bool = True,
) -> None:
    if include_vr != (vr_cache is not None):
        raise SystemExit("VR cache option and cache input disagree")
    if not core.is_dir():
        raise SystemExit(f"missing extracted AIO tree: {core}")
    if not version.strip() or "\n" in version or "\r" in version:
        raise SystemExit("--version must be a nonempty single-line value")
    if path_entry_exists(output):
        raise SystemExit(f"refusing to replace existing staging path: {output}")
    for input_root in (core, vr_cache):
        if input_root is None:
            continue
        if output == input_root or output.is_relative_to(input_root):
            raise SystemExit(
                f"FOMOD staging path must not be inside an input tree: {input_root}"
            )

    validate_core_plugin(core)
    shader_cache_abi = core_shader_cache_abi(core)
    validate_no_shader_cache(core)
    if vr_cache is not None:
        validate_cache_source(vr_cache / CACHE_DIRECTORY, RUNTIME_VR, shader_cache_abi)

    output_owned = False
    try:
        output.mkdir(parents=True)
        output_owned = True
        shutil.copytree(core, output / CORE_DIRECTORY)
        if vr_cache is not None:
            shutil.copytree(vr_cache / CACHE_DIRECTORY, output / CACHE_ROOT / CACHE_DIRECTORY)

        fomod_directory = output / FOMOD_DIRECTORY
        fomod_directory.mkdir()
        write_installer_xml(
            build_module_config(include_vr),
            fomod_directory / MODULE_CONFIG_FILE,
        )
        write_installer_xml(
            build_info(version, include_vr),
            fomod_directory / INFO_FILE,
        )
        validate_staged_package(output, version, include_vr)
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


def build_cache_module_config() -> ET.ElementTree:
    tree = build_module_config(include_vr=False)
    root = tree.getroot()
    root.find("moduleName").text = CACHE_MODULE_NAME
    required = root.find("requiredInstallFiles")
    required.clear()
    ET.SubElement(required, "folder", {"source": CACHE_LICENSE_DIRECTORY,
                  "destination": CACHE_LICENSE_DESTINATION, "priority": "0"})
    ET.SubElement(required, "folder", {"source": f"{CACHE_ROOT}/{CACHE_DIRECTORY}",
                  "destination": CACHE_DIRECTORY, "priority": "0"})
    ET.indent(root, space="  ")
    return tree


def xml_signature(element: ET.Element) -> tuple:
    return (element.tag, tuple(sorted(element.attrib.items())), (element.text or "").strip(),
            tuple(xml_signature(child) for child in element))


def validate_cache_only_package(output: Path, version: str) -> None:
    """Reject core payloads, unexpected mappings, missing notices and invalid cache records."""
    expected_roots = {FOMOD_DIRECTORY, CACHE_LICENSE_DIRECTORY, CACHE_ROOT}
    if {p.name for p in output.iterdir()} != expected_roots:
        raise SystemExit("cache-only FOMOD contains unexpected or missing payloads")
    if any(p.suffix.casefold() == ".dll" or p.is_symlink() or getattr(p, "is_junction", lambda: False)() for p in output.rglob("*")):
        raise SystemExit("cache-only FOMOD must not contain DLLs or links")
    if {p.name for p in (output / FOMOD_DIRECTORY).iterdir()} != {MODULE_CONFIG_FILE, INFO_FILE}:
        raise SystemExit("cache-only FOMOD contains unexpected installer files")
    shader_cache_abi = cache_shader_abi()
    runtime_root = output / CACHE_ROOT
    if {p.name for p in runtime_root.iterdir()} != {CACHE_DIRECTORY}:
        raise SystemExit("cache-only FOMOD contains unexpected runtime files")
    validate_cache_source(runtime_root / CACHE_DIRECTORY, RUNTIME_VR, shader_cache_abi)
    expected = build_cache_module_config()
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


def stage_cache_only_package(vr_cache: Path, output: Path, version: str) -> None:
    output = output.resolve()
    vr_cache = vr_cache.resolve()
    if not version.strip() or "\n" in version or "\r" in version:
        raise SystemExit("cache-only FOMOD requires a valid version")
    if path_entry_exists(output):
        raise SystemExit(f"refusing to replace existing cache-only stage: {output}")
    if vr_cache.is_relative_to(output) or output.is_relative_to(vr_cache):
        raise SystemExit("cache-only output overlaps an input")
    validate_cache_source(vr_cache / CACHE_DIRECTORY, RUNTIME_VR, cache_shader_abi())
    notices = cache_license_sources()
    if any(not source.is_file() for source in notices.values()):
        raise SystemExit("cache-only source notices are missing")
    output_owned = False
    try:
        output.mkdir(parents=True)
        output_owned = True
        shutil.copytree(vr_cache / CACHE_DIRECTORY, output / CACHE_ROOT / CACHE_DIRECTORY)
        for relative, source in notices.items():
            target = output / CACHE_LICENSE_DIRECTORY / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        fomod = output / FOMOD_DIRECTORY
        fomod.mkdir()
        write_installer_xml(build_cache_module_config(), fomod / MODULE_CONFIG_FILE)
        info = build_info(version)
        info.getroot().find("Name").text = CACHE_MODULE_NAME
        info.getroot().find("Description").text = (
            "Prebuilt shader cache for an installed Community Shaders Expanded build with matching shader sources and features. "
            "The game selects cached records for the active Reverse Z setting.")
        write_installer_xml(info, fomod / INFO_FILE)
        validate_cache_only_package(output, version)
    except (OSError, SystemExit):
        if output_owned:
            shutil.rmtree(output, ignore_errors=True)
        raise


def main() -> int:
    args = parse_args()
    if args.cache_only:
        stage_cache_only_package(args.vr_cache, args.output, args.version)
        print(f"staged shader-cache FOMOD at {args.output.resolve()}")
        return 0
    stage_package(
        args.core.resolve(),
        args.vr_cache.resolve() if args.vr_cache is not None else None,
        args.output.resolve(),
        args.version,
        include_vr=not args.no_shader_cache,
    )
    print(f"staged AIO FOMOD at {args.output.resolve()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
