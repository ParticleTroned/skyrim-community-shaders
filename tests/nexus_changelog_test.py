"""Exercise Nexus note publication with mocked APIs and local workflow data."""

import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import urllib.error

import yaml

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import nexus_changelog as nexus
from csx_release import AUDIT_START, AUDIT_END

VERSION = "3.21.1"
IDENTITY = {"data": {"id": "unique-mod", "game_scoped_id": "123456"}}
LINK = nexus.release_url("example/csx", "csx" + VERSION)


def page(rows=(), number=1, total=None):
    return {"data": list(rows), "meta": {"page": number, "page_size": 100,
                                       "total_count": len(rows) if total is None else total}}


def row(version=VERSION, entries=("Existing notes",)):
    return {"version": version, "entries": list(entries)}


def api_with(*responses):
    api = Mock()
    api.request.side_effect = responses
    return api


class NotesTests(unittest.TestCase):
    def test_explicit_notes_and_default_audit_stripping(self):
        body = f"Human notes\n{AUDIT_START}\nAudit\n{AUDIT_END}\n\n---\n\nInstall instructions"
        self.assertEqual(nexus.prepare_changelog(body, "", LINK), "Human notes\n\nInstall instructions")
        explicit = " Custom notes\n---\nKeep this section and $() `literal` "
        self.assertEqual(nexus.prepare_changelog(body, explicit, LINK), explicit)
        self.assertEqual(nexus.prepare_changelog("", " \n", LINK), "")
        with self.assertRaises(ValueError):
            nexus.prepare_changelog(AUDIT_START, "", LINK)

    def test_length_boundaries_and_supplementary_characters(self):
        for character in ("x", "\u754c", "\U0001f600"):
            for count in (0, 1, 32767, 32768, 65534, 65535, 65536, 100000):
                with self.subTest(character=character, count=count):
                    text = character * count
                    actual = nexus.prepare_changelog("", text, LINK)
                    self.assertLessEqual(nexus.text_units(actual), nexus.CHANGELOG_LIMIT)
                    actual.encode("utf-8", errors="strict")
                    if nexus.text_units(text) <= nexus.CHANGELOG_LIMIT:
                        self.assertEqual(actual, text)
                    else:
                        self.assertTrue(actual.endswith("... Full release notes: " + LINK))
        with self.assertRaises(ValueError):
            nexus.prepare_changelog("x" * 70000, "", "x" * 70000)

    def test_description_limit_preserves_fitting_text(self):
        suffix = " Full changelog: " + LINK
        description = "x" * (255 - len(suffix))
        self.assertEqual(nexus.file_description(description, LINK), description + suffix)
        with self.assertRaises(ValueError):
            nexus.file_description(description + "x", LINK)
        self.assertEqual(nexus.file_description("", LINK), "Full changelog: " + LINK)

    def test_invalid_destinations_and_versions_fail_before_requests(self):
        for game, mod, version in (("../game", "123456", VERSION), ("game", "86492", VERSION),
                                   ("game", "1/other", VERSION), ("game", "0", VERSION),
                                   ("game", "123456", "v1.2.3"), ("game", "123456", "1.2.65536")):
            api = Mock()
            with self.subTest(game=game, mod=mod, version=version), self.assertRaises(ValueError):
                nexus.publish_missing(api, game, mod, version, "notes")
            api.request.assert_not_called()
        for repo, tag in (("owner/repo/extra", "csx3.21.1"), ("owner/repo", "v3.21.1")):
            with self.assertRaises(ValueError):
                nexus.release_url(repo, tag)


class PublishingTests(unittest.TestCase):
    def publish(self, api, text="New notes"):
        return nexus.publish_missing(api, "skyrimspecialedition", "123456", VERSION, text)

    def assert_no_post(self, api):
        self.assertTrue(all(len(call.args) == 1 for call in api.request.call_args_list))

    def test_fresh_version_appends_once(self):
        api = api_with(IDENTITY, page(), {"data": {"version": VERSION, "changelog": "New notes"}})
        self.assertEqual(self.publish(api), "published")
        self.assertEqual(api.request.call_count, 3)
        self.assertEqual(api.request.call_args.args,
                         ("v3/mods/unique-mod/changelogs", {"version": VERSION, "changelog": "New notes"}))

    def test_existing_version_notes_are_preserved(self):
        api = api_with(IDENTITY, page([row()]))
        self.assertEqual(self.publish(api), "already-present")
        self.assert_no_post(api)

    def test_empty_notes_need_no_api(self):
        api = Mock()
        self.assertEqual(self.publish(api, " \n"), "empty")
        api.request.assert_not_called()

    def test_existing_empty_entries_can_be_repaired(self):
        api = api_with(IDENTITY, page([row(entries=("", " \n"))]),
                       {"data": {"version": VERSION, "changelog": "New notes"}})
        self.assertEqual(self.publish(api), "published")

    def test_existing_notes_on_second_page(self):
        first = [row(f"old-{n}") for n in range(100)]
        api = api_with(IDENTITY, page(first, total=101), page([row()], number=2, total=101))
        self.assertEqual(self.publish(api), "already-present")
        self.assertEqual(api.request.call_count, 3)
        self.assert_no_post(api)

    def test_post_failure_is_not_retried_and_rerun_checks_notes(self):
        api = api_with(IDENTITY, page(), ValueError("reply lost"))
        with self.assertRaisesRegex(ValueError, "reply lost"):
            self.publish(api)
        self.assertEqual(api.request.call_count, 3)
        retry = api_with(IDENTITY, page([row(entries=("New notes",))]))
        self.assertEqual(self.publish(retry), "already-present")
        self.assert_no_post(retry)

    def test_bad_lookup_or_identity_never_appends(self):
        for identity in ({}, {"data": []}, {"data": {"id": "../../other", "game_scoped_id": "123456"}},
                         {"data": {"id": "unique-mod", "game_scoped_id": "999999"}}, ValueError("403")):
            api = api_with(identity)
            with self.subTest(identity=identity), self.assertRaises(ValueError):
                self.publish(api)
            self.assert_no_post(api)

    def test_malformed_and_incomplete_pages_never_append(self):
        bad_pages = [{}, {"data": [], "meta": None}, page([row()], total=2), page(total=10001),
                     page(number=2), page([{"version": VERSION, "entries": "text"}]),
                     page([row(), row()]), page([row(entries=(None,))])]
        wrong_size = page(); wrong_size["meta"]["page_size"] = 50; bad_pages.append(wrong_size)
        wrong_type = page(); wrong_type["meta"]["total_count"] = False; bad_pages.append(wrong_type)
        for response in bad_pages:
            api = api_with(IDENTITY, response)
            with self.subTest(response=response), self.assertRaises(ValueError):
                self.publish(api)
            self.assert_no_post(api)

    def test_changed_total_repeated_page_or_page_failure_never_append(self):
        first = [row(f"old-{n}") for n in range(100)]
        for second in (page([row()], number=2, total=102), page([first[0]], number=2, total=101),
                       page([], number=2, total=101), ValueError("timeout")):
            api = api_with(IDENTITY, page(first, total=101), second)
            with self.subTest(second=second), self.assertRaises(ValueError):
                self.publish(api)
            self.assert_no_post(api)

    def test_unconfirmed_append_fails(self):
        for receipt in ({}, {"data": {"version": "other", "changelog": "notes"}},
                        {"data": {"version": VERSION, "changelog": ""}}):
            api = api_with(IDENTITY, page(), receipt)
            with self.assertRaisesRegex(ValueError, "not confirmed"):
                self.publish(api)
            self.assertEqual(api.request.call_count, 3)

    def test_only_main_file_versions_count(self):
        for files, expected in (([], False), ([{"category_name": "OPTIONAL", "version": VERSION}], False),
                                ([{"category_name": "MAIN", "version": VERSION}], True)):
            self.assertEqual(nexus.file_version_exists(api_with({"files": files}), "game", "123456", VERSION), expected)
        for response in ({}, {"files": [None]}, {"files": [{"category_name": "MAIN"}]}, ValueError("401")):
            with self.assertRaises(ValueError):
                nexus.file_version_exists(api_with(response), "game", "123456", VERSION)


class TransportTests(unittest.TestCase):
    def test_append_uses_json_post_and_requires_created_receipt(self):
        api = nexus.NexusAPI("test-key")
        body = {"version": VERSION, "changelog": "Unicode \u754c\nnotes"}
        for status in (200, 201):
            response = io.BytesIO(json.dumps({"data": body}).encode("utf-8"))
            response.status = status
            api.opener = Mock(); api.opener.open.return_value = response
            if status == 201:
                self.assertEqual(api.request("v3/mods/test/changelogs", body), {"data": body})
            else:
                with self.assertRaises(ValueError):
                    api.request("v3/mods/test/changelogs", body)
            request = api.opener.open.call_args.args[0]
            self.assertEqual(request.get_method(), "POST")
            self.assertEqual(json.loads(request.data), body)
            self.assertEqual(request.get_header("Apikey"), "test-key")
            self.assertEqual(api.opener.open.call_count, 1)

    def test_bounded_json_and_expected_status(self):
        api = nexus.NexusAPI("test-key")
        for payload, status, succeeds in ((b'{"data": []}', 200, True), (b'[]', 200, False),
                                          (b'broken', 200, False), (b'{}', 202, False),
                                          (b'x' * (nexus.RESPONSE_LIMIT + 1), 200, False)):
            response = io.BytesIO(payload); response.status = status
            api.opener = Mock(); api.opener.open.return_value = response
            with self.subTest(size=len(payload), status=status):
                if succeeds:
                    self.assertEqual(api.request("v3/mods/test"), {"data": []})
                else:
                    with self.assertRaises(ValueError):
                        api.request("v3/mods/test")
                self.assertEqual(api.opener.open.call_count, 1)
                request = api.opener.open.call_args.args[0]
                self.assertTrue(request.full_url.startswith("https://api.nexusmods.com/"))
                self.assertLessEqual(api.opener.open.call_args.kwargs["timeout"], 15)

    def test_timeout_and_redirect_do_not_retry(self):
        api = nexus.NexusAPI("test-key"); api.opener = Mock()
        api.opener.open.side_effect = urllib.error.URLError("timeout")
        with self.assertRaisesRegex(ValueError, "recheck server state"):
            api.request("v3/mods/test/changelogs", {"changelog": "text"})
        self.assertEqual(api.opener.open.call_count, 1)
        with self.assertRaisesRegex(ValueError, "redirect refused"):
            nexus.NoRedirect().redirect_request(None, None, 307, "redirect", {}, "https://elsewhere.invalid/")
        api.opener.reset_mock(); api.deadline = 0
        with self.assertRaisesRegex(ValueError, "deadline"):
            api.request("v3/mods/test")
        api.opener.open.assert_not_called()


class WorkflowTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workflow = yaml.safe_load((ROOT / ".github/workflows/nexus-upload.yaml").read_text(encoding="utf-8"))

    def test_preparation_executes_actual_workflow_python(self):
        steps = self.workflow["jobs"]["prepare-nexus-matrix"]["steps"]
        step = next(s for s in steps if s["name"] == "Generate Nexus upload matrix")
        script = step["run"].split('python -c "\n', 1)[1].split('\n"', 1)[0]
        for override in ("", "Explicit\nnotes", "\u754c" * 70000):
            with self.subTest(override_length=len(override)), tempfile.TemporaryDirectory() as temporary:
                folder = Path(temporary)
                release = {"body": "User notes", "assets": [{"name": "CSX_AIO-3.21.1.7z"}]}
                matrix = [{"artifact_pattern": "CSX_AIO-*.7z", "file_description": "Complete CSX AIO.",
                           "auto_upload": True, "changelog": ""}]
                (folder / "release.json").write_text(json.dumps(release), encoding="utf-8")
                (folder / "nexus-matrix-raw.json").write_text(json.dumps(matrix), encoding="utf-8")
                previous = Path.cwd()
                try:
                    os.chdir(folder)
                    with patch.object(os, "environ", dict(os.environ, GITHUB_REPOSITORY="example/csx",
                                                          RELEASE_TAG="csx" + VERSION, INPUT_CHANGELOG=override)):
                        exec(compile(script, "workflow-matrix", "exec"), {})
                finally:
                    os.chdir(previous)
                notes = (folder / "nexus-changelog.txt").read_text(encoding="utf-8")
                self.assertEqual(notes, nexus.prepare_changelog("User notes", override, LINK))
                output = json.loads((folder / "nexus-upload-matrix.json").read_text())
                self.assertTrue(output["include"][0]["has_changelog"])
                self.assertLess(len(json.dumps(output)), 1000)
                self.assertEqual(output["include"][0]["file_description"], "Complete CSX AIO. Full changelog: " + LINK)

    def test_publication_gates_and_failed_job_retry_artifact(self):
        job = self.workflow["jobs"]["upload-to-nexus"]
        self.assertIn("dry_run != 'true'", job["if"])
        self.assertIn("matrix.nexus_mod_id", job["concurrency"]["group"])
        self.assertFalse(job["concurrency"]["cancel-in-progress"])
        step = next(s for s in job["steps"] if s.get("id") == "changelog")
        for has_notes in (True, False):
            for upload in ("success", "failure", "skipped"):
                for should_upload in ("true", "false", ""):
                    expression = step["if"].replace("matrix.has_changelog", str(has_notes))
                    expression = expression.replace("steps.upload.outcome", repr(upload))
                    expression = expression.replace("steps.version-check.outputs.should_upload", repr(should_upload))
                    actual = eval(expression.replace("&&", "and").replace("||", "or"), {"__builtins__": {}}, {})
                    self.assertEqual(actual, has_notes and (upload == "success" or should_upload == "false"))
        source = next(s for s in self.workflow["jobs"]["prepare-nexus-matrix"]["steps"]
                      if s["name"] == "Retain prepared changelog")
        target = next(s for s in job["steps"] if s["name"] == "Download prepared changelog")
        self.assertEqual(source["with"]["name"], target["with"]["name"])
        self.assertNotIn("run_attempt", target["with"]["name"])
        self.assertTrue(source["with"]["overwrite"])
        self.assertNotIn("CHANGELOG", step["env"])

    def test_cli_failure_has_no_upload_permission_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "outputs"
            with patch.dict(os.environ, GAME_ID="game", MOD_ID="123456", VERSION=VERSION,
                            API_KEY="test-key", GITHUB_OUTPUT=str(output)), \
                    patch.object(sys, "argv", ["nexus_changelog.py", "check-version"]), \
                    patch.object(nexus, "NexusAPI", return_value=api_with(ValueError("API unavailable"))), \
                    patch("sys.stderr", new_callable=io.StringIO):
                self.assertEqual(nexus.main(), 1)
            self.assertFalse(output.exists())

    def test_cli_publish_and_retry_preserve_notes_and_report_status(self):
        with tempfile.TemporaryDirectory() as temporary:
            notes = Path(temporary) / "notes.txt"
            summary = Path(temporary) / "summary.txt"
            text = "Unicode \u754c\nnotes"
            notes.write_bytes(text.encode("utf-8"))
            for existing in (False, True):
                api = api_with(IDENTITY, page([row()] if existing else []),
                               {"data": {"version": VERSION, "changelog": text}})
                with patch.dict(os.environ, GAME_ID="game", MOD_ID="123456", VERSION=VERSION,
                                API_KEY="test-key", GITHUB_STEP_SUMMARY=str(summary)), \
                        patch.object(sys, "argv", ["nexus_changelog.py", "publish", "--notes", str(notes)]), \
                        patch.object(nexus, "NexusAPI", return_value=api), \
                        patch("sys.stdout", new_callable=io.StringIO):
                    self.assertEqual(nexus.main(), 0)
                if existing:
                    self.assertEqual(api.request.call_count, 2)
                else:
                    self.assertEqual(api.request.call_args.args[1]["changelog"], text)
            messages = summary.read_text(encoding="utf-8")
            self.assertIn("Missing Nexus changelog published.", messages)
            self.assertIn("Existing Nexus changelog preserved.", messages)


if __name__ == "__main__":
    unittest.main()
