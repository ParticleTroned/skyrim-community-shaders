"""Prepare and publish missing CSX release notes through the Nexus API."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import sys
import time
import urllib.error
import urllib.request

from csx_release import parse_version, strip_feature_audit


CHANGELOG_LIMIT = 65535
DESCRIPTION_LIMIT = 255
RESPONSE_LIMIT = 1024 * 1024
PAGE_SIZE = 100
MAX_PAGES = 100
REQUEST_TIMEOUT = 15
OPERATION_TIMEOUT = 120


def text_units(text: str) -> int:
    """Use UTF-16 units, including supplementary characters, for API limits."""
    return len(text.encode("utf-16-le")) // 2


def release_url(repository: str, tag: str) -> str:
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,39}/[A-Za-z0-9_.-]{1,100}", repository):
        raise ValueError("Invalid GitHub repository")
    if not tag.startswith("csx"):
        raise ValueError("A stable CSX release tag is required")
    parse_version(tag[3:])
    return f"https://github.com/{repository}/releases/tag/{tag}"


def prepare_changelog(body: str, override: str, notes_url: str) -> str:
    """Preserve explicit notes; otherwise remove only the generated audit."""
    text = override if override.strip() else strip_feature_audit(body)
    if text_units(text) <= CHANGELOG_LIMIT:
        return text
    tail = "\n\n... Full release notes: " + notes_url
    available = CHANGELOG_LIMIT - text_units(tail)
    if available < 0:
        raise ValueError("Release notes link exceeds the changelog limit")
    prefix = text.encode("utf-16-le")[:available * 2].decode("utf-16-le", errors="ignore")
    return prefix + tail


def file_description(description: str, notes_url: str) -> str:
    text = (description + " " if description else "") + "Full changelog: " + notes_url
    if text_units(text) > DESCRIPTION_LIMIT:
        raise ValueError("Nexus file description exceeds 255 characters")
    return text


def validate_destination(game: str, mod: str, version: str) -> None:
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,63}", game):
        raise ValueError("Invalid Nexus game domain")
    if not re.fullmatch(r"[1-9][0-9]{0,19}", mod) or mod == "86492":
        raise ValueError("An explicit CSX Nexus mod ID is required")
    parse_version(version)


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, request, response, code, message, headers, new_url):
        # Credentials and append requests must stay on the selected API endpoint.
        raise ValueError("Nexus API redirect refused")


class NexusAPI:
    """Bound API reads and never automatically retry an append request."""

    def __init__(self, api_key: str):
        if not api_key or any(character in api_key for character in "\r\n"):
            raise ValueError("A Nexus API key is required")
        self.api_key = api_key
        self.opener = urllib.request.build_opener(NoRedirect())
        self.deadline = time.monotonic() + OPERATION_TIMEOUT

    def request(self, path: str, body: dict | None = None) -> dict:
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise ValueError("Nexus operation deadline exceeded")
        request = urllib.request.Request(
            "https://api.nexusmods.com/" + path,
            data=json.dumps(body).encode("utf-8") if body is not None else None,
            headers={"apikey": self.api_key, "User-Agent": "csx-release/1.0",
                     "Accept": "application/json", "Content-Type": "application/json"},
        )
        try:
            with self.opener.open(request, timeout=min(REQUEST_TIMEOUT, remaining)) as response:
                if response.status != (201 if body is not None else 200):
                    raise ValueError("Unexpected Nexus response status")
                chunks, size = [], 0
                while size <= RESPONSE_LIMIT:
                    if time.monotonic() >= self.deadline:
                        raise ValueError("Nexus response deadline exceeded")
                    chunk = response.read(min(65536, RESPONSE_LIMIT + 1 - size))
                    if not chunk:
                        break
                    chunks.append(chunk)
                    size += len(chunk)
                payload = b"".join(chunks)
        except (urllib.error.URLError, OSError) as error:
            # A failed append acknowledgement does not prove the write failed.
            raise ValueError("Nexus request failed; rerun to recheck server state") from error
        if len(payload) > RESPONSE_LIMIT:
            raise ValueError("Nexus response exceeds the size limit")
        data = json.loads(payload)
        if not isinstance(data, dict):
            raise ValueError("Invalid Nexus response object")
        return data


def file_version_exists(api: NexusAPI, game: str, mod: str, version: str) -> bool:
    """Require a successful MAIN-file inventory before deciding to upload."""
    validate_destination(game, mod, version)
    files = api.request(f"v1/games/{game}/mods/{mod}/files.json").get("files")
    if not isinstance(files, list):
        raise ValueError("Nexus file inventory is unavailable")
    found = False
    for row in files:
        if not isinstance(row, dict) or not isinstance(row.get("category_name"), str):
            raise ValueError("Malformed Nexus file inventory")
        if row["category_name"] == "MAIN":
            if not isinstance(row.get("version"), str):
                raise ValueError("Malformed Nexus MAIN-file version")
            found |= row["version"] == version
    return found


def has_changelog(api: NexusAPI, unique_mod: str, version: str) -> bool:
    """Only a complete, stable page sequence proves a version has no notes."""
    expected_total = None
    seen = set()
    for page in range(1, MAX_PAGES + 1):
        result = api.request(f"v3/mods/{unique_mod}/changelogs?page={page}&page_size={PAGE_SIZE}")
        rows, meta = result.get("data"), result.get("meta")
        if not isinstance(rows, list) or not isinstance(meta, dict):
            raise ValueError("Malformed Nexus changelog page")
        if any(type(meta.get(key)) is not int for key in ("page", "page_size", "total_count")):
            raise ValueError("Malformed Nexus pagination")
        total = meta["total_count"]
        if (meta["page"] != page or meta["page_size"] != PAGE_SIZE or
                not 0 <= total <= MAX_PAGES * PAGE_SIZE or
                (expected_total is not None and total != expected_total)):
            raise ValueError("Unstable or excessive Nexus pagination")
        expected_total = total
        expected_rows = min(PAGE_SIZE, max(0, total - (page - 1) * PAGE_SIZE))
        if len(rows) != expected_rows:
            raise ValueError("Incomplete Nexus changelog page")
        found = False
        for row in rows:
            if (not isinstance(row, dict) or not isinstance(row.get("version"), str) or
                    not isinstance(row.get("entries"), list) or
                    any(not isinstance(entry, str) for entry in row["entries"])):
                raise ValueError("Malformed Nexus changelog entries")
            if row["version"] in seen:
                raise ValueError("Repeated Nexus changelog version across pages")
            seen.add(row["version"])
            found |= row["version"] == version and any(entry.strip() for entry in row["entries"])
        if found:
            return True
        if page * PAGE_SIZE >= total:
            return False
    raise ValueError("Nexus changelog page limit exceeded")


def publish_missing(api: NexusAPI, game: str, mod: str, version: str, text: str) -> str:
    """Append once only after the configured destination and absence are proven."""
    validate_destination(game, mod, version)
    if text_units(text) > CHANGELOG_LIMIT:
        raise ValueError("Nexus changelog exceeds the prepared text limit")
    if not text.strip():
        return "empty"
    data = api.request(f"v3/games/{game}/mods/{mod}").get("data")
    if (not isinstance(data, dict) or data.get("game_scoped_id") != mod or
            not isinstance(data.get("id"), str) or
            not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", data["id"])):
        raise ValueError("Nexus mod identity does not match the configured destination")
    unique_mod = data["id"]
    if has_changelog(api, unique_mod, version):
        return "already-present"
    result = api.request(f"v3/mods/{unique_mod}/changelogs", {"version": version, "changelog": text})
    receipt = result.get("data")
    if (not isinstance(receipt, dict) or receipt.get("version") != version or
            not isinstance(receipt.get("changelog"), str) or not receipt["changelog"].strip()):
        raise ValueError("Nexus append was not confirmed; rerun to recheck server state")
    return "published"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("check-version", "publish"))
    parser.add_argument("--notes", type=Path)
    args = parser.parse_args()
    try:
        game, mod, version = (os.environ[key] for key in ("GAME_ID", "MOD_ID", "VERSION"))
        api = NexusAPI(os.environ.get("API_KEY", ""))
        if args.action == "check-version":
            exists = file_version_exists(api, game, mod, version)
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
                output.write(f"should_upload={'false' if exists else 'true'}\n")
            print("CSX file version already exists." if exists else "CSX file version is absent.")
        else:
            if args.notes is None:
                raise ValueError("A prepared notes file is required")
            with args.notes.open("rb") as source:
                payload = source.read(RESPONSE_LIMIT + 1)
            if len(payload) > RESPONSE_LIMIT:
                raise ValueError("Prepared notes file exceeds the size limit")
            status = publish_missing(api, game, mod, version, payload.decode("utf-8"))
            message = {"empty": "No changelog text supplied.",
                       "already-present": "Existing Nexus changelog preserved.",
                       "published": "Missing Nexus changelog published."}[status]
            print(message)
            with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
                summary.write(f"\n### CSX Nexus changelog\n\n{message}\n")
        return 0
    except (ValueError, OSError, KeyError) as error:
        print(f"Nexus {args.action} failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
