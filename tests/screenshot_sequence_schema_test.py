#!/usr/bin/env python3
"""Validate screenshot requests and manifest provenance with Draft 2020-12."""

import copy
import json
import pathlib
import re
import sys

from jsonschema import Draft202012Validator
from jsonschema.exceptions import ValidationError


def check_framing_requests(root: pathlib.Path) -> None:
    schema = json.loads(
        (root / "docs/development/schemas/screenshot-request-v1.schema.json").read_text(
            encoding="utf-8"
        )
    )
    Draft202012Validator.check_schema(schema)
    validator = Draft202012Validator(schema)
    request = json.loads(
        (root / "tests/data/screenshot-api/capture-request-v1.json").read_text(
            encoding="utf-8"
        )
    )
    for output in (
        {"view": "framed_left"},
        {"view": "framed_combined", "resolution": "native"},
        {"view": "framed_right", "width": 2560, "height": 1440},
        {"view": "framed_right", "resolution": "4k", "width": 3840, "height": 2160},
        {"view": "framed_right", "resolution": "4k", "width": 3840.0, "height": 2160.0},
        {"view": "framed_right", "width": 2560.0, "height": 1440.0},
        {"view": "left_eye"},
    ):
        request["capture"]["outputs"] = [output]
        validator.validate(request)
    for output in (
        {"view": "framed_left", "resolution": "native", "width": 3840},
        {"view": "framed_right", "width": 3840, "height": 1440},
        {"view": "framed_right", "width": 3840.0, "height": 1440.0},
        {"view": "framed_right", "width": 2560.0, "height": 2160.0},
        {"view": "framed_right", "width": 3840.5, "height": 2160.0},
        {"view": "framed_right", "width": 3840.0, "height": "2160"},
        {"view": "framed_right", "resolution": "4k", "width": 2560},
        {"view": "left_eye", "resolution": "4k"},
    ):
        request["capture"]["outputs"] = [output]
        if validator.is_valid(request):
            raise RuntimeError(f"invalid framing request accepted: {output}")


def check_clean_requests(root: pathlib.Path) -> None:
    public = json.loads((root / "docs/development/schemas/screenshot-request-v1.schema.json").read_text(encoding="utf-8"))
    bridge = (root / "src/ScreenshotDevBenchBridge.cpp").read_text(encoding="utf-8")
    descriptors = {
        name: json.loads(body)
        for name, body in re.findall(r'const char\* (\w+) = R"\((.*?)\)";', bridge, re.S)
    }
    capture = {"source": {"kind": "clean_scene", "fallback": "reject"}, "outputs": [{"view": "source_native"}]}
    for schema in (public, descriptors["descriptor"]["inputSchema"]):
        Draft202012Validator.check_schema(schema)
        validator = Draft202012Validator(schema)
        for sequence in (False, True):
            request = {"contractMajor": 1, "clientId": "test", "commandId": "clean", "action": "sequence_start" if sequence else "capture"}
            if sequence:
                request["sequence"] = {"frameCount": 2, "capture": copy.deepcopy(capture)}
                selected = request["sequence"]["capture"]
            else:
                request["capture"] = copy.deepcopy(capture)
                selected = request["capture"]
            validator.validate(request)
            selected["source"]["fallback"] = "desktop_mirror"
            if validator.is_valid(request):
                raise RuntimeError("clean capture accepted dirty fallback")
            selected["source"]["fallback"] = "reject"
            selected["outputs"][0]["view"] = "side_by_side"
            if validator.is_valid(request):
                raise RuntimeError("clean flat capture accepted stereo output")
    provider = descriptors["referenceDesc"]["inputSchema"]
    if provider["properties"]["excludeUi"]["default"] is not False:
        raise RuntimeError("clean capture changed provider defaults")
    validator = Draft202012Validator(provider)
    for action in ("capture", "burst"):
        request = {"action": action, "requestId": "test", "excludeUi": True}
        request.update({"outputPath": "capture.png"} if action == "capture" else {"outputDir": "captures", "prefix": "frame", "count": 2})
        validator.validate(request)
        request["excludeUi"] = "yes"
        if validator.is_valid(request):
            raise RuntimeError("provider accepted untyped UI-exclusion request")


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[1]
    check_framing_requests(root)
    check_clean_requests(root)
    schema = json.loads(
        (root / "docs/development/schemas/screenshot-sequence-manifest-v1.schema.json").read_text(
            encoding="utf-8"
        )
    )
    fixture = json.loads(
        (root / "tests/data/screenshot-api/sequence-manifest-v1.json").read_text(
            encoding="utf-8"
        )
    )

    Draft202012Validator.check_schema(schema)
    validator = Draft202012Validator(schema)
    validator.validate(fixture)

    missing_actual = copy.deepcopy(fixture)
    del missing_actual["children"][0]["artifacts"][0]["actual"]
    try:
        validator.validate(missing_actual)
    except ValidationError:
        pass
    else:
        raise RuntimeError("artifact without actual provenance unexpectedly satisfied the public schema")

    non_positive_dimensions = copy.deepcopy(fixture)
    non_positive_dimensions["children"][0]["artifacts"][0]["actual"]["width"] = 0
    try:
        validator.validate(non_positive_dimensions)
    except ValidationError:
        return 0
    raise RuntimeError("artifact with a non-positive width unexpectedly satisfied the public schema")


if __name__ == "__main__":
    sys.exit(main())
