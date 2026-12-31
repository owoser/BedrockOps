"""Compare the packer's output against this checkout before building a release."""
import json
import re
import sys
from pathlib import Path
from string import Template

ROOT = Path(__file__).resolve().parent.parent


def verify(side: str, mod: Path) -> None:
    if side not in {"client", "server"}:
        raise ValueError("Unknown platform")
    release = json.loads((ROOT / "version.json").read_text(encoding="utf8"))
    template = Template((ROOT / f"manifest-{side}.json").read_text(encoding="utf8"))
    expected = json.loads(template.substitute(
        modName="BedrockOps", modFile="BedrockOps.dll", modVersion=release["version"],
        modBuildLoaderVersion=release["leviLaminaVersion"],
    ))
    if json.loads((mod / "manifest.json").read_text(encoding="utf8")) != expected:
        raise ValueError(f"Stale {side} manifest")

    paths = {
        "resources/lang": "lang",
        "behavior_packs/bedrockops_bp": "packs/bedrockops_bp",
        "resource_packs/bedrockops_rp": "packs/bedrockops_rp",
    }
    allowed = {".lang", ".json", ".png"}
    if side == "client":
        allowed.update({".txt", ".wav"})
        for name in ("icons", "sounds", "branding"):
            paths[f"resources/client/{name}"] = f"client/{name}"
    required = {}
    for destination, folder in paths.items():
        src = ROOT / "resources" / folder
        if not src.is_dir():
            raise ValueError(f"Missing release resources: {folder}")
        for f in src.rglob("*"):
            if not f.is_file():
                continue
            if f.suffix.lower() not in allowed or f.is_symlink():
                raise ValueError(f"Unexpected resource: {f.name}")
            required[f"{destination}/{f.relative_to(src).as_posix()}"] = f
    if side == "client":
        required["licenses/curl.txt"] = ROOT / "third_party/curl/COPYING"

    actual = {f.relative_to(mod).as_posix() for f in mod.rglob("*") if f.is_file()}
    actual.discard("BedrockOps.pdb")  # This local build artifact is skipped when staging.
    mismatch = actual ^ (required.keys() | {"manifest.json", "BedrockOps.dll"})
    if mismatch:
        raise ValueError(f"Unexpected or missing {side} payload files: {sorted(mismatch)}")
    for name, original in required.items():
        if (mod / name).read_bytes() != original.read_bytes():
            raise ValueError(f"Stale {side} resource: {name}")

    dll = (mod / "BedrockOps.dll").read_bytes().lower()
    if not dll.startswith(b"mz"):
        raise ValueError("Expected a native Windows library")
    if (b"sqlite3" in dll) != (side == "server") or (b"libcurl" in dll) != (side == "client"):
        raise ValueError(f"Wrong DLL for {side}")
    for marker in ("license.owoser.cn", "owoser_client", "owoser-sdk/", "/api/v2/activate", "data/license"):
        if marker.encode() in dll or marker.encode("utf-16le") in dll:
            raise ValueError(f"Unexpected entitlement component in {side} binary")
    if re.search(rb"[a-z]:[\\/][^\x00\r\n]{1,1024}\.pdb", dll):
        raise ValueError(f"Absolute debug path in {side} binary")


if __name__ == "__main__":
    verify(sys.argv[1], Path(sys.argv[2]))
