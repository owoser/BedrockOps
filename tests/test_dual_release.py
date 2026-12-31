"""Contracts for the shared package ID, install roots and first-start catalog."""
import hashlib
import json
import runpy
import tempfile
import tomllib
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VERSION = json.loads((ROOT / "version.json").read_text(encoding="utf8"))["version"]
DIST = ROOT / "dist"
LIP = tomllib.loads((ROOT / "lip.toml").read_text(encoding="utf8"))
VERIFY = runpy.run_path(str(ROOT / "scripts/verify-payload.py"))["verify"]
RENDER = runpy.run_path(str(ROOT / "scripts/embed-shop.py"))["render"]


class DistributionContracts(unittest.TestCase):
    def test_single_id_matches_both_assets(self):
        self.assertEqual(LIP["id"], "github.com/owoser/BedrockOps")
        self.assertEqual(LIP["version"], VERSION)
        self.assertEqual(list(LIP["variants"]), [""])
        variants = LIP["variants"][""]
        self.assertCountEqual([v["side"] for v in variants], ["client", "server"])
        for v in variants:
            self.assertEqual(v["platform"], "win-x64")
            client = v["side"] == "client"
            self.assertEqual(len(v["assets"]), 1)
            asset = v["assets"][0]
            ext = "mcmod" if client else "zip"
            self.assertEqual(asset["type"], ext)
            self.assertEqual(asset["urls"][0].replace("{{id}}", LIP["id"]).replace("{{version}}", VERSION),
                             f"https://{LIP['id']}/releases/download/v{VERSION}/BedrockOps-{v['side']}-v{VERSION}.{ext}")
            if client:
                self.assertNotIn("place", asset)
            else:
                self.assertEqual(asset["place"], [{"src": "BedrockOps/", "dest": "mods/BedrockOps/"}])
            expected_dirs = {"config", "soundpacks" if client else "data"}
            self.assertTrue({f"mods/BedrockOps/{name}/" for name in expected_dirs} <=
                            {pattern.removesuffix("**") for pattern in v["preserve"]})

    def test_initial_catalog_is_embedded_verbatim(self):
        catalog = (ROOT / "resources/server/shop.json").read_bytes()
        embedded = RENDER(catalog)
        self.assertTrue(json.loads(catalog)["items"])
        self.assertEqual(bytes(int(value, 16) for value in embedded.split(b"{", 1)[1].split(b"}")[0]
                               .split(b",") if value.strip()), catalog)
        for invalid in (b'{"schemaVersion":2,"items":[]}', b'{"schemaVersion":1,"items":[],"items":[]}',
                        b'{"schemaVersion":1,"items":[{"skuId":"one"},{"skuId":"one"}]}'):
            with self.assertRaises(ValueError):
                RENDER(invalid)

    def test_no_subscription_component_in_runtime_sources(self):
        for directory in ("src-common", "src-server", "src-client"):
            for path in (ROOT / directory).rglob("*"):
                if path.is_file():
                    source = path.read_bytes().lower()
                    for marker in (b"owoser_client", b"license::", b"license.owoser.cn",
                                   b'license/license.h', b'/api/v2/activate', b'.text("license")'):
                        self.assertNotIn(marker, source, f"Unexpected subscription code in {path.name}")

    @unittest.skipUnless((DIST / "SHA256SUMS.txt").is_file(), "build release artifacts first")
    def test_archives_and_generated_hashes(self):
        checks = (DIST / "SHA256SUMS.txt").read_text(encoding="ascii").splitlines()
        self.assertEqual(len(checks), 2)
        for side, suffix, prefix in [("client", "mcmod", ""), ("server", "zip", "BedrockOps/")]:
            filename = f"BedrockOps-{side}-v{VERSION}.{suffix}"
            path = DIST / filename
            self.assertIn(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {filename}", checks)
            with zipfile.ZipFile(path) as archive:
                self.assertIsNone(archive.testzip())
                names = archive.namelist()
                self.assertEqual(len(names), len(set(name.lower() for name in names)))
                for full in names:
                    self.assertTrue(full.startswith(prefix))
                    name = full.removeprefix(prefix)
                    self.assertFalse(name.startswith(("/", "BedrockOps/", "config/", "data/")))
                    self.assertNotIn("..", name.split("/"))
                    self.assertNotIn("\\", name)
                    self.assertFalse(name.lower().endswith((".db", ".log", ".pdb", ".sqlite")))
                    self.assertNotEqual(Path(name).name.lower(), "shop.json")
                    self.assertEqual(archive.read(full), (DIST / side / "BedrockOps" / name).read_bytes())
                manifest = json.loads(archive.read(prefix + "manifest.json"))
                self.assertEqual(manifest["platform"], side)
                self.assertEqual(manifest["version"], VERSION)
                self.assertEqual([n for n in names if n.lower().endswith(".dll")], [prefix + "BedrockOps.dll"])
                self.assertEqual(archive.read(prefix + "licenses/GPL-3.0.txt"), (ROOT / "LICENSE").read_bytes())
                self.assertEqual(any("resources/client/" in name for name in names), side == "client")
                self.assertEqual(prefix + "licenses/sgpk.txt" in names, side == "server")
                self.assertEqual(prefix + "licenses/curl.txt" in names, side == "client")

    @unittest.skipUnless((ROOT / "bin/server/BedrockOps/manifest.json").is_file(), "build the server first")
    def test_packager_rejects_added_files_and_client_dll_on_server(self):
        import shutil
        with tempfile.TemporaryDirectory() as tmp:
            mod = Path(tmp) / "BedrockOps"
            shutil.copytree(ROOT / "bin/server/BedrockOps", mod)
            VERIFY("server", mod)
            for name in ("credentials.txt", "resources/lang/debug.json", "shop.json", "other.dll"):
                unwanted = mod / name
                unwanted.write_bytes(b"test")
                with self.assertRaisesRegex(ValueError, "payload files"):
                    VERIFY("server", mod)
                unwanted.unlink()
            (mod / "BedrockOps.dll").write_bytes(b"MZlibcurl")
            with self.assertRaisesRegex(ValueError, "Wrong DLL"):
                VERIFY("server", mod)
