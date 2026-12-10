"""Run the real worker scripts in isolated jobs with stand-ins for Apple tools."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
import zipfile

CI = Path(__file__).resolve().parents[2] / "ci"
FIXTURE = Path(__file__).resolve().parent
PIN = dict(name="runtime", version="0.6.0", target="ios-arm64", profile="minimal",
           flavor="release", manifest="a" * 64)


class Worker(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.job = self.root / "private job"
        self.bin = self.root / "tools"
        self.bin.mkdir()
        self.job.mkdir()
        (self.job / "project").mkdir()
        (self.job / "output").mkdir()
        self.lock = self.job / "project/tureen.lock"
        shutil.copy(FIXTURE / "tureen.json", self.job / "project")
        self.index = []
        for n, asset in enumerate(("index.html", "asset.txt", "check.js")):
            file = f"input-{n}"
            shutil.copy(FIXTURE / "web" / asset, self.job / file)
            self.index.append(dict(entry=asset, file=file))
        self.profile = self.root / "profile"
        self.profile.write_text("fixture profile")
        self.env = dict(os.environ, PATH=f"{self.bin}:/usr/bin:/bin", SIGN_IDENTITY="fixture",
                        PROVISIONING_PROFILE=str(self.profile), SIGN_ENTITLEMENTS=str(self.profile),
                        BUNDLE_ID="dev.tureen.ios.fixture", IOS_RUNTIME_VERSION=PIN["version"],
                        IOS_RUNTIME_MANIFEST_BLAKE3=PIN["manifest"], TRACE=str(self.root / "trace"))
        self.tool("uname", "echo Darwin")
        self.tool("cp", 'case "$1" in -X) shift;; -RX) shift; set -- -R "$@";; esac; exec /bin/cp "$@"')
        self.tool("PlistBuddy", '''
case "$2" in
  'Print :CFBundleIdentifier') echo "$BUNDLE_ID";;
  'Print :CFBundleSupportedPlatforms:0') echo iPhoneOS;;
  'Print :TureenDevOrigin') echo http://localhost:5173;;
esac''')
        self.tool("plutil", '[[ $1 == -lint && -s $2 ]]')
        self.tool("xcodebuild", "exit 99")  # The build is project-free.
        self.tool("xcrun", '''
case "$*" in
  '--sdk iphoneos --show-sdk-path') echo /sdk;;
  '--sdk iphoneos clang++ '*)
    [[ "$*" == *"-target arm64-apple-ios15.0 "* && "$*" == *"-DTUREEN_IOS_DEV=1 "* ]]
    echo executable >"${!#}"; chmod +x "${!#}";;
  'devicectl device install app --device fixture-device Tureen.app'|\
'devicectl device process launch --device fixture-device --terminate-existing dev.tureen.ios.fixture')
    echo "$*" >>"$TRACE";;
  *) exit 1;;
esac''')
        self.tool("codesign", '''
case "$1" in
  --force)
    [[ $2 == --sign && $3 == fixture && $4 == --entitlements && $5 == "$SIGN_ENTITLEMENTS" ]]
    mkdir "${!#}/_CodeSignature"; echo fixture >"${!#}/_CodeSignature/CodeResources";;
  --verify) [[ $2 == --strict && -s "${!#}/embedded.mobileprovision" ]];;
  *) exit 1;;
esac
echo "$1" >>"$TRACE"''')

    def tool(self, name, body):
        path = self.bin / name
        path.write_text("#!/bin/bash\nset -eu\n" + body + "\n")
        path.chmod(0o755)

    def build(self, args=("ios-arm64", "minimal"), ok=True):
        (self.job / "assets.json").write_text(json.dumps(self.index))
        result = subprocess.run([CI / "ios-worker-adapter.sh", *args], cwd=self.job, env=self.env,
                                capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, ok, result.stderr)
        if not ok:
            self.assertFalse((self.job / "output/app.ipa").exists())

    def test_layout_and_lock(self):
        other = dict(PIN, target="linux-x64")
        self.lock.write_text(json.dumps(dict(lockfileVersion=1, runtimes=[other])))
        self.index[1]["entry"] = "files with spaces/icon.txt"
        (self.job / "input-90").write_text("not indexed")
        self.build(("ios-arm64", ""))
        self.assertEqual(json.loads(self.lock.read_text()), dict(lockfileVersion=1, runtimes=[other, PIN]))
        self.assertEqual([p.name for p in (self.job / "output").iterdir()], ["app.ipa"])
        with zipfile.ZipFile(self.job / "output/app.ipa") as ipa:
            base = "Payload/Tureen.app/"
            names = [s for s in ipa.namelist() if not s.endswith("/")]
            self.assertEqual(set(names), {base + s for s in (
                "Tureen", "Info.plist", "tureen.json", "embedded.mobileprovision", "_CodeSignature/CodeResources",
                "web/index.html", "web/files with spaces/icon.txt", "web/check.js")})
            self.assertEqual(ipa.read(base + "web/files with spaces/icon.txt"), (FIXTURE / "web/asset.txt").read_bytes())
            self.assertEqual(ipa.read(base + "tureen.json"), (FIXTURE / "tureen.json").read_bytes())

    def test_no_initial_lock_and_device_handoff(self):
        self.build()
        self.assertEqual(json.loads(self.lock.read_text())["runtimes"], [PIN])
        ipa = (self.job / "output/app.ipa").read_bytes()
        sha = hashlib.sha256(ipa).hexdigest()
        for digest in ("0" * 64, sha):
            p = subprocess.run([CI / "ios-device-check.sh", "--install", "fixture-device", self.env["BUNDLE_ID"],
                                "A" * 10, digest, "5173"], env=self.env, input=ipa, capture_output=True)
            self.assertEqual(p.returncode == 0, digest == sha, p.stderr)
        self.assertEqual(Path(self.env["TRACE"]).read_text().splitlines(), [
            "--force", "--verify", "--verify", "devicectl device install app --device fixture-device Tureen.app",
            "devicectl device process launch --device fixture-device --terminate-existing dev.tureen.ios.fixture"])

    def test_wrong_or_unsafe_inputs(self):
        for entry in ("../escape", "/absolute", "nested/.hidden", "x//y", "x\\y", "check.js"):
            with self.subTest(entry=entry):
                self.index[0]["entry"] = entry
                self.build(ok=False)
        self.index[0]["entry"] = "index.html"
        self.index[0]["file"] = "../profile"
        self.build(ok=False)
        self.index[0]["file"] = "input-0"
        (self.job / "input-0").rename(self.job / "original")
        (self.job / "input-0").symlink_to("original")
        self.build(ok=False)
        self.assertFalse(Path(self.env["TRACE"]).exists())

    def test_signing_policy(self):
        self.build(("ios-arm64", "full"), ok=False)
        self.build(("ios-simulator", "minimal"), ok=False)
        for key, bad in (("SIGN_IDENTITY", "-"), ("SIGN_IDENTITY", ""), ("BUNDLE_ID", ""),
                         ("SIGN_ENTITLEMENTS", "input-0"), ("PROVISIONING_PROFILE", "/missing"),
                         ("IOS_RUNTIME_MANIFEST_BLAKE3", "unknown")):
            with self.subTest(key=key, value=bad):
                old = self.env[key]
                self.env[key] = bad
                self.build(ok=False)
                self.env[key] = old
        self.assertFalse(Path(self.env["TRACE"]).exists())

    def test_lock_conflict_and_signer_failure(self):
        self.lock.write_text(json.dumps(dict(lockfileVersion=1, runtimes=[dict(PIN, target="unknown")])))
        self.build(ok=False)
        conflict = json.dumps(dict(lockfileVersion=1, runtimes=[dict(PIN, version="0.5.0")]))
        self.lock.write_text(conflict)
        self.build(ok=False)
        self.assertEqual(self.lock.read_text(), conflict)
        match = json.dumps(dict(lockfileVersion=1, runtimes=[PIN]))
        self.lock.write_text(match)
        self.tool("codesign", "exit 1")
        self.build(ok=False)
        self.assertEqual(self.lock.read_text(), match)

    def test_fixture_observer(self):
        for outcome, expected in (("fail", 1), ("pass", 0)):
            with socket.socket() as reservation:
                reservation.bind(("127.0.0.1", 0))
                port = reservation.getsockname()[1]
            nonce = "b" * 32
            ready = self.root / outcome
            proc = subprocess.Popen(["python3", "-I", CI / "ios_fixture_server.py", FIXTURE / "web",
                                     str(port), nonce, ready])
            try:
                for _ in range(100):
                    if ready.exists() or proc.poll() is not None:
                        break
                    time.sleep(.02)
                self.assertTrue(ready.exists())
                conn = http.client.HTTPConnection("localhost", port, timeout=2)
                origin = {"Origin": f"http://localhost:{port}"}
                for method, path, headers, status in (
                        ("GET", "/index.html?probe=" + nonce, {}, 200),
                        ("GET", "/check.js", {}, 200),
                        ("POST", f"/result/{nonce}/pass", {}, 403),
                        ("POST", "/result/stale/pass", origin, 403),
                        ("POST", f"/result/{nonce}/{outcome}", origin, 204)):
                    conn.request(method, path, headers=headers)
                    response = conn.getresponse()
                    self.assertEqual(response.status, status)
                    body = response.read()
                    if path == "/check.js":
                        self.assertEqual(body, (FIXTURE / "web/check.js").read_bytes())
                conn.close()
                self.assertEqual(proc.wait(timeout=2), expected)
            finally:
                proc.kill()
                proc.wait()

    def test_linux_driver_gates_install_on_signed_response_and_digest(self):
        self.tool("uname", 'exec /bin/uname "$@"')
        self.tool("tureen", '''
[[ "$*" == "build --worker $WORKER_ID --target ios-arm64 --profile minimal --sign --skip-frontend --project "* ]]
project=${11}
out=${13}
cp "$project/tureen.json" "$PROBE_MANIFEST"
printf abc >"$out/app.ipa"
printf '{"ok":true,"signed":%s,"blake3":"%s","artifact":"%s/app.ipa"}' "$SIGNED" "$DIGEST" "$out"
''')
        # Known BLAKE3 vector; the stand-in only accepts this one payload.
        digest = "6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85"
        self.tool("b3sum", f'[[ $(cat) == abc ]]; echo "{digest}  -"')
        self.tool("ssh", '''
[[ "$*" == "-T -o BatchMode=yes -o StrictHostKeyChecking=yes test-mac tureen-ios-device-check --install fixture-device $BUNDLE_ID $TEAM_ID "* ]]
[[ $(cat) == abc ]]
echo install >>"$TRACE"
python3 - "$PROBE_MANIFEST" "${!#}" <<'PY'
import http.client, json, sys
url = json.load(open(sys.argv[1]))["windows"][0]["url"]
c = http.client.HTTPConnection("localhost", int(sys.argv[2]), timeout=2)
c.request("GET", url)
assert c.getresponse().status == 200
c.close()
c.request("POST", "/result/" + url.split("probe=")[1] + "/pass", headers={"Origin": "http://localhost:" + sys.argv[2]})
assert c.getresponse().status == 204
PY''')
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        self.env.update(WORKER_ID="wrk_" + "a" * 64, MAC_SSH_ALIAS="test-mac", DEVICE_ID="fixture-device",
                        TEAM_ID="A" * 10, PROBE_MANIFEST=str(self.root / "probe.json"), DEV_PORT=str(port))
        for signed, claimed, ok in (("false", digest, False), ("true", "0" * 64, False), ("true", digest, True)):
            env = dict(self.env, SIGNED=signed, DIGEST=claimed)
            result = subprocess.run([CI / "ios-device-check.sh"], env=env, capture_output=True, timeout=10)
            self.assertEqual(result.returncode == 0, ok, result.stderr)
            self.assertEqual(Path(env["TRACE"]).exists(), ok)
            if ok:
                self.assertEqual(json.loads(result.stdout)["ipaBlake3"], digest)


if __name__ == "__main__":
    unittest.main(verbosity=2)
