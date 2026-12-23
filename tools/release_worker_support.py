"""Path, input and process ownership for the resumable release builder."""

from __future__ import annotations

import contextlib
import ctypes
import os
from pathlib import Path
import re
import uuid

from build_provenance import sha256_file


class AlreadyRunning(OSError):
    """Another live worker owns a required writable directory."""


def checked_path(path: Path) -> Path:
    """Reject reparse points before resolving a configured or generated path."""
    path = Path(os.path.abspath(path))
    for part in (*reversed(path.parents), path):
        if part.is_symlink() or part.is_junction():
            raise ValueError(f"Worker paths must not traverse links: {part}")
    return path.resolve()


def file_inventory(root: Path) -> dict:
    """Fingerprint exact bytes and names, including non-shader package inputs."""
    root = checked_path(root)
    result = {}
    for path in sorted(root.rglob("*")):
        if "__pycache__" in path.relative_to(root).parts:
            continue
        checked_path(path)
        if path.is_file():
            result[path.relative_to(root).as_posix()] = {"sha256": sha256_file(path), "size": path.stat().st_size}
    return result


def retain_interrupted(path: Path, state: Path, owner: Path) -> Path:
    """Preserve interrupted owned output without following links or deleting data."""
    path, state, owner = (checked_path(value) for value in (path, state, owner))
    if path == owner or not path.is_relative_to(owner) or state.is_relative_to(path):
        raise ValueError("Interrupted output must be strictly inside its owning directory")
    file_inventory(path)
    destination = checked_path(state / "displaced" / (path.name + "-" + uuid.uuid4().hex))
    destination.parent.mkdir(parents=True, exist_ok=True)
    path.replace(destination)
    return destination


def release_archive_path(config: dict) -> Path:
    """Keep the final archive separate from every configured input and directory."""
    root = checked_path(Path(config["taskRoot"]))
    archive = checked_path(root / config["package"]["archiveName"])
    protected = [Path(config[name]) for name in ("repository", "core", "state", "workspace", "output", "fxc")]
    protected.extend(Path(config[name]) for name in ("python", "pwsh") if name in config)
    protected.extend(Path(config["package"][name]) for name in ("sevenZip", "pwsh"))
    protected.extend(Path(path) for path in config.get("terrainPrewarm", []))
    if "captureManifest" in config:
        protected.append(Path(config["captureManifest"]))
    protected.extend(Path(path) for path in config.get("captureManifests", {}).values())
    if (archive.parent != root or archive in (checked_path(path) for path in protected)
            or (archive.exists() and not archive.is_file())):
        raise ValueError("Release archive overlaps an input or directory")
    return archive


def cache_selection(config: dict) -> dict:
    """Normalize explicit build selections while retaining legacy defaults."""
    runtimes = config.get("runtimes", ["SE", "VR"])
    depths = config.get("depthModes", ["off"])
    profile = config.get("cacheProfile", "shipped")
    if (not isinstance(runtimes, list) or not 1 <= len(runtimes) <= 16
            or any(not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", value) for value in runtimes)
            or len(set(runtimes)) != len(runtimes)):
        raise ValueError("runtimes must be a nonempty list of distinct runtime names")
    if (not isinstance(depths, list) or not depths
            or any(not isinstance(value, str) or value not in ("off", "on") for value in depths)
            or len(set(depths)) != len(depths)):
        raise ValueError("depthModes must select off, on, or both without duplicates")
    if not isinstance(profile, str) or not re.fullmatch(r"[a-z0-9_-]{1,64}", profile):
        raise ValueError("cacheProfile must name a canonical cache profile")
    return {"runtimes": sorted(runtimes), "depthModes": sorted(depths),
            "cacheProfile": profile}


def package_cache_sources(config: dict) -> dict[str, Path]:
    """Combine new output with explicitly preserved, read-only runtime caches."""
    sources = {runtime: Path(config["output"]) / runtime
               for runtime in cache_selection(config)["runtimes"]}
    sources.update({runtime: Path(path) for runtime, path in
                    config.get("package", {}).get("additionalCaches", {}).items()})
    return sources


def package_selection(config: dict) -> dict:
    """Keep compilation selections separate from the final installer runtimes."""
    return {**cache_selection(config), "runtimes": sorted(package_cache_sources(config))}


def checked_capture_manifest(manifest, mutable: list[Path]) -> str:
    """Keep collected shader inputs outside all writable worker directories."""
    if not isinstance(manifest, str) or not Path(manifest).is_absolute():
        raise ValueError("captureManifest must name an absolute manifest path")
    path = checked_path(Path(manifest))
    if not path.is_file() or any(path.is_relative_to(directory) for directory in mutable):
        raise ValueError("Captured manifest must be a file outside worker output directories")
    return str(path)


def validate_config(config: dict) -> dict:
    """Validate all paths and bounds before creating directories or locking."""
    required = {"repository", "taskRoot", "workspace", "output", "state", "core", "fxc",
                "sourceCommit", "pluginVersion", "jobs"}
    optional = {"package", "python", "pwsh", "taskName", "runtimes", "depthModes",
                "cacheProfile", "terrainPrewarm", "captureManifest", "captureManifests"}
    if not isinstance(config, dict) or not required <= config.keys() or config.keys() - required - optional:
        raise ValueError("Invalid worker configuration fields; see the release worker guide")
    if type(config["jobs"]) is not int or not 1 <= config["jobs"] <= 64:
        raise ValueError("jobs must be an integer in [1, 64]")
    path_values = [config[name] for name in ("repository", "taskRoot", "workspace", "output", "state", "core", "fxc")]
    path_values.extend(config[name] for name in ("python", "pwsh") if name in config)
    if not all(isinstance(value, str) and Path(value).is_absolute() for value in path_values):
        raise ValueError("Worker paths must be absolute strings")
    if not isinstance(config["sourceCommit"], str) or not re.fullmatch(r"[0-9a-f]{40}", config["sourceCommit"]):
        raise ValueError("sourceCommit must be a complete Git commit ID")
    if not isinstance(config["pluginVersion"], str) or not re.fullmatch(r"CSX \d+\.\d+\.\d+-VR", config["pluginVersion"]):
        raise ValueError("pluginVersion must use the production CSX version format")
    paths = {name: checked_path(Path(config[name])) for name in
             ("repository", "taskRoot", "workspace", "output", "state", "core", "fxc")}
    root = paths["taskRoot"]
    for name in ("workspace", "output", "state", "core"):
        if not paths[name].is_relative_to(root) or paths[name] == root:
            raise ValueError(f"{name} must be strictly inside taskRoot")
    mutable = [paths[name] for name in ("workspace", "output", "state")]
    for index, left in enumerate(mutable):
        for right in (*mutable[index + 1:], paths["core"], paths["repository"]):
            if left.is_relative_to(right) or right.is_relative_to(left):
                raise ValueError(f"Worker input and writable directories overlap: {left}, {right}")
    for name in ("core", "repository"):
        if not paths[name].is_dir():
            raise ValueError(f"Missing {name} directory")
    if not paths["fxc"].is_file():
        raise ValueError("Missing FXC executable")
    result = {**config, **cache_selection(config), **{key: str(value) for key, value in paths.items()}}
    if "captureManifest" in config:
        if "captureManifests" in config:
            raise ValueError("Select captureManifest or captureManifests, not both")
        result["captureManifest"] = checked_capture_manifest(config["captureManifest"], mutable)
    if "captureManifests" in config:
        manifests = config["captureManifests"]
        if (not isinstance(manifests, dict) or not manifests
                or manifests.keys() - set(result["runtimes"])):
            raise ValueError("Captured manifests must select built runtimes")
        selected = {}
        for runtime, manifest in manifests.items():
            selected[runtime] = checked_capture_manifest(manifest, mutable)
        if len(set(selected.values())) != len(selected):
            raise ValueError("Captured runtime manifests must be distinct")
        result["captureManifests"] = selected
    if "terrainPrewarm" in config:
        manifests = config["terrainPrewarm"]
        if (not isinstance(manifests, list) or not 1 <= len(manifests) <= 64
                or any(not isinstance(value, str) or not Path(value).is_absolute() for value in manifests)):
            raise ValueError("terrainPrewarm must list 1 to 64 absolute manifest paths")
        manifests = [checked_path(Path(value)) for value in manifests]
        if (len(set(manifests)) != len(manifests)
                or any(not path.is_file() or any(path.is_relative_to(directory) for directory in mutable)
                       for path in manifests)):
            raise ValueError("Terrain manifests must be distinct files outside worker output directories")
        result["terrainPrewarm"] = [str(path) for path in manifests]
    if "package" in config:
        package = config["package"]
        required_package = {"version", "sevenZip", "pwsh", "archiveName"}
        if (not isinstance(package, dict) or not required_package <= package.keys()
                or package.keys() - required_package - {"additionalCaches"}):
            raise ValueError("Invalid package settings")
        version = config["pluginVersion"].removeprefix("CSX ").removesuffix("-VR")
        if package["version"] != "csx" + version:
            raise ValueError("Package and plugin versions differ")
        archive_name = package["archiveName"]
        if (not isinstance(archive_name, str) or not re.fullmatch(
                rf"CSX_AIO-{re.escape(version)}-[A-Za-z0-9][A-Za-z0-9._-]{{0,180}}\.7z", archive_name)):
            raise ValueError("Unexpected release archive name")
        result["package"] = dict(package)
        if "additionalCaches" in package:
            additional = package["additionalCaches"]
            if (not isinstance(additional, dict) or not additional
                    or additional.keys() - {"SE", "VR"}
                    or additional.keys() & set(result["runtimes"])):
                raise ValueError("Additional caches must select distinct, unbuilt runtimes")
            preserved = {}
            for runtime, path in additional.items():
                if not isinstance(path, str) or not Path(path).is_absolute():
                    raise ValueError("Additional cache paths must be absolute")
                resolved = checked_path(Path(path))
                if (not resolved.is_dir() or any(resolved.is_relative_to(directory)
                        or directory.is_relative_to(resolved) for directory in mutable)):
                    raise ValueError("Additional caches must be read-only inputs outside worker output directories")
                preserved[runtime] = str(resolved)
            if len(set(preserved.values())) != len(preserved):
                raise ValueError("Additional cache paths must be distinct")
            result["package"]["additionalCaches"] = preserved
        for name in ("sevenZip", "pwsh"):
            if not isinstance(package[name], str) or not Path(package[name]).is_absolute():
                raise ValueError("Package executable paths must be absolute")
            resolved = checked_path(Path(package[name]))
            if not resolved.is_file():
                raise ValueError(f"Missing package executable: {name}")
            result["package"][name] = str(resolved)
    for name in ("python", "pwsh"):
        if name in config and not checked_path(Path(config[name])).is_file():
            raise ValueError(f"Missing launcher executable: {name}")
        if name in config:
            result[name] = str(checked_path(Path(config[name])))
    if "package" in result:
        release_archive_path(result)
    if "taskName" in config and (not isinstance(config["taskName"], str)
                                or not re.fullmatch(r"CSX-Release-[A-Za-z0-9_.-]{1,100}", config["taskName"])):
        raise ValueError("taskName must be a simple CSX-Release-* name")
    return result


@contextlib.contextmanager
def worker_ownership(config: dict):
    """Serialize both final archives and every independently shared destination."""
    with contextlib.ExitStack() as owners:
        for directory in sorted(Path(config[name]) for name in ("taskRoot", "state", "workspace", "output")):
            owners.enter_context(exclusive_owner(directory / "owner.lock"))
        yield


@contextlib.contextmanager
def exclusive_owner(path: Path):
    """Hold an OS byte lock; process exit releases it even after termination."""
    import msvcrt
    path = checked_path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+b") as stream:
        if stream.tell() == 0:
            stream.write(b"\0")
            stream.flush()
        stream.seek(0)
        try:
            msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
        except PermissionError as error:
            raise AlreadyRunning("Another worker owns a required writable directory") from error
        try:
            yield
        finally:
            stream.seek(0)
            msvcrt.locking(stream.fileno(), msvcrt.LK_UNLCK, 1)


def own_process_job():
    """Keep compiler children in a Windows kill-on-owner-exit job."""
    from ctypes import wintypes as w

    class Basic(ctypes.Structure):
        _fields_ = [("processTime", ctypes.c_int64), ("jobTime", ctypes.c_int64),
                    ("flags", w.DWORD), ("minimum", ctypes.c_size_t),
                    ("maximum", ctypes.c_size_t), ("processes", w.DWORD),
                    ("affinity", ctypes.c_size_t), ("priority", w.DWORD),
                    ("scheduling", w.DWORD)]

    class Counters(ctypes.Structure):
        _fields_ = [(name, ctypes.c_uint64) for name in
                    ("reads", "writes", "other", "readBytes", "writeBytes", "otherBytes")]

    class Extended(ctypes.Structure):
        _fields_ = [("basic", Basic), ("io", Counters),
                    ("processMemory", ctypes.c_size_t), ("jobMemory", ctypes.c_size_t),
                    ("peakProcess", ctypes.c_size_t), ("peakJob", ctypes.c_size_t)]

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, w.LPCWSTR]
    kernel.CreateJobObjectW.restype = w.HANDLE
    kernel.CloseHandle.argtypes = [w.HANDLE]
    kernel.CloseHandle.restype = w.BOOL
    kernel.SetInformationJobObject.argtypes = [w.HANDLE, ctypes.c_int, ctypes.c_void_p, w.DWORD]
    kernel.SetInformationJobObject.restype = w.BOOL
    kernel.GetCurrentProcess.restype = w.HANDLE
    kernel.AssignProcessToJobObject.argtypes = [w.HANDLE, w.HANDLE]
    kernel.AssignProcessToJobObject.restype = w.BOOL
    handle = kernel.CreateJobObjectW(None, None)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        limits = Extended()
        limits.basic.flags = 0x2000
        if not kernel.SetInformationJobObject(handle, 9, ctypes.byref(limits), ctypes.sizeof(limits)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not kernel.AssignProcessToJobObject(handle, kernel.GetCurrentProcess()):
            raise ctypes.WinError(ctypes.get_last_error())
    except BaseException:
        kernel.CloseHandle(handle)
        raise
    # Closing this handle would terminate this process; retain it until exit.
    return handle
