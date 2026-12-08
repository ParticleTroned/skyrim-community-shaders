"""Exercise the hotfix workflow locally with simulated Git and no publication."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / ".github/workflows/release-hotfix.yaml"


def find_bash():
    configured = os.environ.get("CSX_TEST_BASH")
    if configured:
        return configured
    found = shutil.which("bash")
    if found:
        return found
    git = shutil.which("git")
    if git:
        candidate = Path(git).resolve().parent.parent / "bin/bash.exe"
        if candidate.is_file():
            return str(candidate)
    raise RuntimeError("Bash is required; set CSX_TEST_BASH to its executable.")


def run_block(name):
    lines = WORKFLOW.read_text(encoding="utf-8-sig").splitlines()
    start = lines.index("            - name: " + name)
    run = next(i for i in range(start, len(lines)) if lines[i] == "              run: |")
    end = next((i for i in range(run + 1, len(lines))
                if lines[i] and not lines[i].startswith("                  ")), len(lines))
    return textwrap.dedent("\n".join(lines[run + 1:end]))


GIT_STUB = r'''
git() {
  case "$1" in
    checkout) [[ "$*" == 'checkout -b staging hotfix' ]] ;;
    cherry) cat commits/cherry ;;
    log)
      [[ "$2" == '-1' && $# == 4 ]] || return 2
      case "$3" in
        --format=%s) cat "commits/$4.subject" ;;
        --format=%B) cat "commits/$4.body" ;;
        *) return 2 ;;
      esac ;;
    cherry-pick)
      [[ "$2" == '-x' && $# == 3 ]] || return 2
      printf '%s\n' "$3" >> simulated-picks ;;
    *) printf 'Unexpected git operation: %s\n' "$*" >&2; return 2 ;;
  esac
}
'''


class HotfixReleaseFilterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bash = find_bash()

    def run_selection(self, subjects, *, scope="fix+perf+chore", explicit=False,
                      bodies=None, invalid=False):
        with tempfile.TemporaryDirectory(prefix="csx-hotfix-test-") as temporary:
            folder = Path(temporary)
            (folder / "commits").mkdir()
            (folder / "tmp").mkdir()
            ids = [f"{index + 1:040x}" for index in range(len(subjects))]
            for index, (sha, subject) in enumerate(zip(ids, subjects)):
                (folder / "commits" / f"{sha}.subject").write_text(subject + "\n", encoding="utf-8")
                body = bodies[index] if bodies else ""
                (folder / "commits" / f"{sha}.body").write_text(subject + "\n\n" + body, encoding="utf-8")
            (folder / "commits/cherry").write_text("".join(f"+ {sha}\n" for sha in ids), encoding="utf-8")
            environment = dict(os.environ, SCOPE=scope,
                               EXPLICIT_COMMITS=(", ".join(ids) if explicit else ""),
                               GITHUB_OUTPUT="outputs", GITHUB_STEP_SUMMARY="summary")
            if invalid:
                environment["EXPLICIT_COMMITS"] = "missing"
            script = run_block("Build staging branch with cherry-picks")
            expressions = {
                "github.repository": "example/csx",
                "steps.plan.outputs.hotfix_branch": "hotfix",
                "steps.plan.outputs.staging_branch": "staging",
                "steps.plan.outputs.base_tag": "v1.2.3",
                "steps.ensure_hotfix.outputs.remote_exists == 'true' && 'existing' || 'new'": "existing",
            }
            script = re.sub(r"\$\{\{\s*(.*?)\s*\}\}", lambda match: expressions[match[1]], script)
            script = GIT_STUB + script.replace("/tmp/", "tmp/")
            result = subprocess.run([self.bash, "--noprofile", "--norc", "-c", script],
                                    cwd=folder, env=environment, capture_output=True, text=True, timeout=20)
            if invalid:
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((folder / "simulated-picks").exists())
                return
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            outputs = dict(line.split("=", 1) for line in (folder / "outputs").read_text().splitlines())
            summary = (folder / "summary").read_text(encoding="utf-8")
            picked = (folder / "simulated-picks").read_text().splitlines() if (folder / "simulated-picks").exists() else []

            # Only render the body; all GitHub operations lie after this boundary.
            body = run_block("Open PR against hotfix branch").split("# Best-effort:", 1)[0]
            values = dict(expressions)
            values.update({"steps.cherry.outputs." + key: value for key, value in outputs.items()})
            body = re.sub(r"\$\{\{\s*(.*?)\s*\}\}", lambda match: values[match[1]], body)
            self.assertNotIn("gh ", body)
            environment["SOURCE_DESC"] = outputs["source_desc"]
            rendered = subprocess.run([self.bash, "--noprofile", "--norc", "-c", body.replace("/tmp/", "tmp/")],
                                      cwd=folder, env=environment, capture_output=True, text=True, timeout=20)
            self.assertEqual(rendered.returncode, 0, rendered.stdout + rendered.stderr)
            return outputs, summary, (folder / "tmp/pr-body.md").read_text(encoding="utf-8"), [ids.index(sha) for sha in picked]

    def test_explicit_mixed_commits_and_reports(self):
        subjects = ["chore(release): 2.0.0 [skip ci]", "fix(water): repair bounds",
                    "chore(build): refresh lockfile", "refactor(effects): scope falloff",
                    "chore(release-notes): improve notes", "fix(vr)!: change contract",
                    "fix(shaders): incompatible change", "chore(release): 2.0.1-rc.2 [skip ci]"]
        bodies = [""] * len(subjects)
        bodies[6] = "BREAKING CHANGE: incompatible"
        outputs, summary, body, picked = self.run_selection(subjects, explicit=True, bodies=bodies)
        self.assertEqual(picked, [1, 2, 3, 4])
        self.assertEqual(outputs["skipped_release"], "2")
        self.assertEqual(outputs["skipped_breaking"], "2")
        self.assertIn("4 after release-metadata and breaking-change filters", outputs["source_desc"])
        for report in (summary, body):
            self.assertIn(subjects[0] + " — release metadata", report)
            self.assertIn(subjects[7] + " — release metadata", report)

    def test_automatic_scopes(self):
        subjects = ["chore(release): 2.0.0", "fix(water): repair bounds",
                    "perf(shaders): improve timing", "chore(build): refresh lockfile",
                    "refactor(effects): scope falloff", "chore(release-notes): improve notes"]
        for scope, expected, skipped in (("fix-only", [1], "0"), ("fix+perf", [1, 2], "0"),
                                          ("fix+perf+chore", [1, 2, 3, 5], "1")):
            with self.subTest(scope=scope):
                outputs, _, _, picked = self.run_selection(subjects, scope=scope)
                self.assertEqual(picked, expected)
                self.assertEqual(outputs["skipped_release"], skipped)

    def test_only_release_commits(self):
        for explicit in (False, True):
            with self.subTest(explicit=explicit):
                outputs, summary, body, picked = self.run_selection(["chore(release): 2.0.0"], explicit=explicit)
                self.assertEqual(picked, [])
                self.assertEqual(outputs["picked_count"], "0")
                self.assertIn("Release metadata (skipped) | 1", summary)
                self.assertIn("1 release metadata commit(s) skipped", body)

    def test_empty_discovered_queue(self):
        outputs, _, _, picked = self.run_selection([])
        self.assertEqual(picked, [])
        self.assertEqual(outputs["skipped_release"], "0")

    def test_breaking_footer_variants(self):
        for footer in ("BREAKING CHANGE: incompatible", "BREAKING-CHANGE: incompatible"):
            with self.subTest(footer=footer):
                outputs, _, _, picked = self.run_selection(["fix(water): change contract"], bodies=[footer])
                self.assertEqual(picked, [])
                self.assertEqual(outputs["skipped_breaking"], "1")

    def test_subject_shell_metacharacters_remain_data(self):
        subject = 'chore(release): $(printf EXPANDED) `printf EXPANDED` %s "quoted"'
        _, summary, body, picked = self.run_selection([subject], explicit=True)
        self.assertEqual(picked, [])
        self.assertIn(subject, summary)
        self.assertIn(subject, body)

    def test_invalid_explicit_commit_fails_before_picking(self):
        self.run_selection([], invalid=True)


if __name__ == "__main__":
    unittest.main()
