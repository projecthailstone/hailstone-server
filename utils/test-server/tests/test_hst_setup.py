"""Run hst-setup in a disposable directory with fake server binaries and no database."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "hst-setup"


def executable(path, body=":"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("#!/bin/bash\n" + body + "\n")
    path.chmod(0o700)


class SetupTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.runtime = root / "server"
        self.tools = root / "tools"
        self.tools.mkdir()
        for command in ("mkdir", "readlink", "ln", "install", "jq", "mktemp", "cat",
                        "wc", "sed", "seq", "grep", "touch", "sleep"):
            (self.tools / command).symlink_to(shutil.which(command))
        # PATH deliberately excludes system directories. No real pkill, database,
        # installation, zone, network or credential handling is available.
        executable(self.tools / "uname", "echo x86_64")
        executable(self.tools / "pkill")
        executable(self.tools / "rm")
        executable(self.tools / "timeout", "echo 'Entering sleep mode'")
        executable(self.tools / "mariadb", """
echo db >> calls
case "$*" in
    *"show tables"*) echo login_accounts ;;
    *"select count"*) echo 0 ;;
esac""")
        self.bin = root / "src/build/bin"
        for name in ("world", "hs-node", "zonehost", "hs-control", "shared_memory", "loginserver"):
            executable(self.bin / name, 'echo "${0##*/} $1" >> calls')
        web = self.bin / "hs-control-web"
        web.mkdir()
        (web / "index.html").write_text("fixture")
        (web / "manifest.json").write_text("{}")
        login = root / "src/loginserver/login_util/login.json"
        login.parent.mkdir(parents=True)
        login.write_text("{}")
        (self.runtime / "quests/.git").mkdir(parents=True)
        (self.runtime / "maps/base").mkdir(parents=True)
        self.spire = root / "downloads/spire/spire-linux-amd64"
        self.script = root / "setup"
        script = SCRIPT.read_text().replace("cd /server\n", 'cd "$FIXTURE/server"\n')
        self.assertIn('cd "$FIXTURE/server"', script)
        self.script.write_text(script.replace("/src/", str(root / "src") + "/")
                               .replace("/downloads/", str(root / "downloads") + "/"))
        self.env = dict(PATH=str(self.tools), FIXTURE=str(root), TMPDIR=str(root),
                        DB_USER="fixture", DB_PASSWORD="fixture", DB_NAME="fixture",
                        SERVER_ADDRESS="192.0.2.1", SERVER_LONGNAME="Fixture",
                        SERVER_SHORTNAME="fixture", WORLD_KEY="fixture",
                        TEST_ACCOUNT="fixture", TEST_PASSWORD="fixture")

    def setup_script(self, success=True, **env):
        result = subprocess.run(["/bin/bash", self.script], cwd=self.runtime,
                                env={**self.env, **env}, timeout=10,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result

    def test_missing_gui(self):
        (self.bin / "hs-control-web/manifest.json").unlink()
        self.assertIn("hs_control_web", self.setup_script(success=False, HST_CONTROL_ONLY="1").stderr)
        self.assertFalse((self.runtime / ".setup-done").exists())
        self.assertFalse((self.runtime / "calls").exists())

    def test_control_only_and_repeat(self):
        table = self.runtime / "hailstorm.json"
        table.write_text('{"database":{"content":{"db":"fixture"}}}')
        self.setup_script(HST_CONTROL_ONLY="1")
        config = json.loads((self.runtime / "eqemu_config.json").read_text())
        self.assertNotIn("spire", config)
        self.assertNotIn("web-admin", config)
        self.assertFalse((self.runtime / "spire").exists())
        self.assertTrue((self.runtime / ".setup-done").exists())
        self.assertTrue((self.runtime / ".hst-control-only").exists())
        self.assertIn("loginserver login-user:create", (self.runtime / "calls").read_text())
        saved = table.read_text()
        hs = json.loads(saved)
        self.assertTrue(hs["control"]["allow_non_loopback_listen"])
        self.assertEqual(hs["control"]["web_root"], "bin/hs-control-web")
        self.assertEqual(hs["database"]["content"]["db"], "fixture")
        self.assertEqual([p["name"] for p in hs["node"]["processes"]],
                         ["login", "world", "ucs", "hs-control", "zonehost-1", "zonehost-2"])
        self.setup_script(HST_CONTROL_ONLY="1")
        self.assertEqual(table.read_text(), saved)
        self.assertIn("requires HST_CONTROL_ONLY=1", self.setup_script(success=False).stderr)
        hs["node"]["processes"].append({"name": "legacy", "bin": "bin/spire"})
        table.write_text(json.dumps(hs))
        calls = (self.runtime / "calls").read_text()
        self.setup_script(success=False, HST_CONTROL_ONLY="1")
        self.assertEqual((self.runtime / "calls").read_text(), calls)

    def test_marker_does_not_override_spire_config(self):
        (self.runtime / ".hst-control-only").touch()
        config = self.runtime / "eqemu_config.json"
        for key in ("spire", "web-admin"):
            config.write_text(json.dumps({key: {}}))
            self.setup_script(success=False, HST_CONTROL_ONLY="1")
            self.assertFalse((self.runtime / "bin").exists())

    def test_legacy_default_and_refuse_conversion(self):
        executable(self.spire, 'echo "$1" >> calls')
        legacy = dict(SPIRE_ADMIN_USER="fixture", SPIRE_ADMIN_PASSWORD="fixture")
        self.setup_script(**legacy)
        self.setup_script(HST_CONTROL_ONLY="0", **legacy)
        self.assertIn("spire:init", (self.runtime / "calls").read_text())
        self.assertFalse(json.loads((self.runtime / "eqemu_config.json").read_text())["spire"]["launcher_start"])
        table = self.runtime / "hailstorm.json"
        self.assertEqual(json.loads(table.read_text())["node"]["processes"][-1]["name"], "spire")
        saved = table.read_text()
        self.setup_script(success=False, HST_CONTROL_ONLY="1")
        self.assertEqual(saved, table.read_text())
        self.assertFalse((self.runtime / ".hst-control-only").exists())

    def test_refusals_before_writes(self):
        self.setup_script(success=False, HST_CONTROL_ONLY="yes")
        self.setup_script(success=False, HST_CONTROL_ONLY="")
        self.setup_script(success=False, SPIRE_ADMIN_USER="fixture", SPIRE_ADMIN_PASSWORD="fixture")
        for name, data in (("eqemu_config.json", '{"spire":{}}'),
                           ("hailstorm.json", '{"node":{"processes":[]}}'),
                           ("hailstorm.json", "invalid"),
                           ("spire-restart-schedules.json", "{}"),
                           ("login.json", "{}"), (".setup-done", ""), ("spire", "")):
            with self.subTest(file=name):
                path = self.runtime / name
                path.write_text(data)
                self.setup_script(success=False, HST_CONTROL_ONLY="1")
                self.assertEqual(path.read_text(), data)
                self.assertFalse((self.runtime / ".hst-control-only").exists())
                self.assertFalse((self.runtime / "bin").exists())
                self.assertFalse((self.runtime / "calls").exists())
                path.unlink()


if __name__ == "__main__":
    unittest.main()
