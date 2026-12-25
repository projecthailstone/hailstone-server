import io
import json
import os
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import release_summaries as rs


def response(**data):
    return patch("urllib.request.urlopen", return_value=io.BytesIO(json.dumps(data).encode()))


class ReleaseSummariesTest(unittest.TestCase):
    def test_latest_tag(self):
        with response(tag_name="v1", draft=False, prerelease=False):
            self.assertEqual(rs.latest_tag(), "v1")
        good = dict(tag_name="v1", draft=False, prerelease=False)
        for change in ({"draft": True}, {"prerelease": True}, {"draft": None}, {"prerelease": 0}):
            with response(**{**good, **change}), self.assertRaisesRegex(RuntimeError, "must both be false"):
                rs.latest_tag()
        with response(**{**good, "tag_name": "-bad"}), self.assertRaisesRegex(RuntimeError, "invalid release tag"):
            rs.latest_tag()

    def test_summaries(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.addCleanup(os.chdir, os.getcwd())
        env = patch.dict(os.environ, {
            "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_AUTHOR_NAME": "Test", "GIT_AUTHOR_EMAIL": "test@example.invalid",
            "GIT_COMMITTER_NAME": "Test", "GIT_COMMITTER_EMAIL": "test@example.invalid"})
        env.start()
        self.addCleanup(env.stop)
        for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"):
            os.environ.pop(name, None)
        os.chdir(temp.name)

        def git(*args):
            return subprocess.check_output(["git", *args], text=True, stderr=subprocess.PIPE).strip()

        def commit(subject):
            git("commit", "--allow-empty", "-m", subject)
            return git("rev-parse", "HEAD")

        git("init")
        commit("base")
        git("tag", "v1")
        self.assertEqual(rs.summaries("v1"), "")
        first, second = commit("feat one"), commit("fix two")
        rows = [line.split("\t") for line in rs.summaries("v1").splitlines()]
        self.assertEqual([row[2] for row in rows], ["fix two", "feat one"])
        self.assertTrue(second.startswith(rows[0][1]) and len(rows[0][1]) >= 12)
        explicit = rs.summaries("v1", first)
        self.assertEqual([line.split("\t")[2] for line in explicit.splitlines()], ["feat one"])
        for target, message in (("HEAD~1", "target must be"), (git("rev-parse", "HEAD^{tree}"), "not a commit")):
            with self.assertRaisesRegex(RuntimeError, message):
                rs.summaries("v1", target)
        git("tag", "side", git("commit-tree", "HEAD^{tree}", "-m", "unrelated"))
        for tag, target, step in (("missing", "HEAD", "rev-parse"), ("side", "HEAD", "merge-base"),
                                  ("v1", "0" * 40, "cat-file")):
            with self.assertRaises(subprocess.CalledProcessError) as caught:
                rs.summaries(tag, target)
            self.assertEqual(caught.exception.cmd[1], step)
        commit("fix\tbug")
        with self.assertRaisesRegex(RuntimeError, "malformed commit row"):
            rs.summaries("v1")


if __name__ == "__main__":
    unittest.main()
