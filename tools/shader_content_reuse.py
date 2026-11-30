"""Bind shipped engine shaders to the runtime's preprocessed-content contract."""

from __future__ import annotations

import hashlib
import re
import struct
import subprocess
import tempfile
from pathlib import Path

from build_provenance import windows_file_version
from standalone_shader_cache import RELEASE_FLAGS


def compiler_identity(fxc: Path) -> str:
    """FXC imports its adjacent compiler DLL; missing identity fails packaging."""
    compiler = fxc.resolve().with_name("d3dcompiler_47.dll")
    if not compiler.is_file():
        raise ValueError(f"FXC requires an adjacent compiler DLL: {compiler}")
    return "d3dcompiler_47.dll:" + windows_file_version(compiler)


def content_key(preprocessed: bytes, profile: str, compiler: str) -> str:
    """Mirror CompileDedupe::MakeKey and its optimized text normalization."""
    from hlslkit.shader_digest import combine_hashes, hash_bytes, hash_string, to_hex

    lines = re.findall(rb"[^\n]*\n|[^\n]+$", preprocessed)
    text = b"".join(line for line in lines if line.strip(b" \t\r\n") and not line.startswith(b"#line"))
    digest = hash_bytes(text)
    for value in (hash_string("main"), hash_string(profile),
                  hash_bytes(struct.pack("<Q", RELEASE_FLAGS)), hash_string(compiler)):
        digest = combine_hashes(digest, value)
    return to_hex(digest)


def compiled_content(fxc: Path, shader_root: Path, task: tuple, abi: str, compiler: str, blob: Path) -> dict:
    """Preprocess frozen compiler inputs and bind their key to the output bytes."""
    source, stage, _, defines = task
    profile = {"PSHADER": "ps_5_0", "VSHADER": "vs_5_0", "CSHADER": "cs_5_0"}[stage.upper()]
    with tempfile.TemporaryDirectory(prefix="csx-preprocess-") as temporary:
        output = Path(temporary) / "source.hlsl"
        command = [str(fxc), "/nologo", "/P", str(output),
                   "/I", str(shader_root.resolve()), Path(source).name]
        for define in defines:
            command.extend(["/D", define + " " if define.endswith("=") else define])
        result = subprocess.run(command, cwd=shader_root, capture_output=True)
        if result.returncode:
            raise ValueError(f"shader preprocessing failed for {source}: " +
                             (result.stdout + result.stderr).decode("utf-8", errors="replace"))
        # FXC writes D3DPreprocess's terminated blob through a Windows text stream.
        preprocessed = output.read_bytes().removesuffix(b"\0").replace(b"\r\n", b"\n")
        key = content_key(preprocessed, profile, compiler)
    return {"key": key, "abi": abi, "bytecodeHash": hashlib.sha256(blob.read_bytes()).hexdigest()}


def validate_record(record: dict, bytecode_hash: str, compatibility: str | None = None) -> None:
    """Reject malformed or stale bindings without weakening the pack contract."""
    fields = {"key": 32, "abi": 32, "bytecodeHash": 64}
    if compatibility is not None:
        fields["compatibility"] = 64
    if (not isinstance(record, dict) or set(record) != set(fields) or
            any(not isinstance(record[name], str) or not re.fullmatch(f"[0-9a-f]{{{size}}}", record[name])
                for name, size in fields.items()) or record["bytecodeHash"] != bytecode_hash or
            (compatibility is not None and record["compatibility"] != compatibility)):
        raise ValueError("invalid shader content reuse binding")
