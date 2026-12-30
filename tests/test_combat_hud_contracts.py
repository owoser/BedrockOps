from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class CombatHudContracts(unittest.TestCase):
    def test_throwable_hud_model_behavior(self):
        compiler = shutil.which("clang++") or shutil.which("g++")
        self.assertIsNotNone(compiler, "A C++ compiler is needed for the HUD behavior test")
        with tempfile.TemporaryDirectory(prefix="bo-hud-test-") as temporary:
            executable = Path(temporary) / "combat_hud_behavior.exe"
            subprocess.run(
                [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                 "-Isrc-client", "tests/combat_hud_behavior.cpp", "-o", str(executable)],
                cwd=ROOT, check=True,
            )
            subprocess.run([str(executable)], cwd=ROOT, check=True)

    def test_throwable_hud_requires_live_hand_and_server_active_id_match(self):
        hud = (ROOT / "src-client/hud/FpsHudRenderer.cpp").read_text(encoding="utf-8-sig")
        host = (ROOT / "src-client/ui/ClientUiHost.cpp").read_text(encoding="utf-8-sig")
        self.assertIn('data::str(throwableHud, "activeId")', hud)
        self.assertIn('data::str(throwableHud, "active")', hud)
        self.assertIn("activeId, heldItemId, counts", hud)
        self.assertIn("getSelectedItem()", host)
        self.assertIn("heldItem.isNull()", host)
        self.assertIn('data::str(throwableHud, "otherId")', hud)
        self.assertIn("mThrowableId.clear()", hud)
        self.assertIn("deployLocked, deploying", host)

    def test_throwable_layout_is_transparent_and_only_draws_a_distinct_reserve(self):
        hud = (ROOT / "src-client/hud/FpsHudRenderer.cpp").read_text(encoding="utf-8-sig")
        block = hud[hud.index("auto const activeId = data::str(throwableHud"):
                     hud.index("float const targetY = p.pingRight", hud.index("auto const activeId = data::str(throwableHud"))]
        self.assertNotIn("drawPanel", block)
        self.assertIn("throwableHudCounts(activeId, activeCount, otherId, otherCount)", block)
        self.assertIn('data::integer(throwableHud, "count")', block)
        self.assertIn('data::integer(throwableHud, "otherCount")', block)
        self.assertIn("std::to_string(counts.reserve)", block)
        self.assertIn("if (counts.differentType)", block)
        self.assertIn("r.pixelCanvas()", block)
        self.assertIn("hud::throwableHudLayout(", block)
        self.assertNotIn("312.f", block)
        self.assertIn("textSize = 3.f, countSize = 5.f", block)
        for label in ("currentName", "currentText", "separator", "reserveText", "switchHint"):
            self.assertIn(f"measure({label},", block)
        self.assertIn("pixels.text(layout.name, currentName, cyan, textSize)", block)
        self.assertIn("pixels.text(layout.current, currentText, white, countSize)", block)
        self.assertIn('separator = counts.differentType ? "/" : ""', block)
        self.assertIn('measure(separator, textSize, labelHeight)', block)
        self.assertIn('counts.differentType ? std::format("[{}] {}", throwableKey, otherName)', block)
        reserve = block.split("if (counts.differentType) {", 1)[1].split("\n        }", 1)[0]
        self.assertEqual(block.count("pixels.text(layout.separator,"), 1)
        self.assertIn("pixels.text(layout.separator, separator,", reserve)
        self.assertIn("pixels.text(layout.reserve, reserveText, cyan, textSize)", reserve)
        self.assertIn("pixels.text(layout.hint, switchHint, cyan, textSize)", reserve)
        self.assertNotIn("busy", block)
        self.assertIn("silhouetteArtwork", block)
        self.assertIn("silhouetteArtwork(layout.icon, activeId, white)", block)
        self.assertNotIn('activeId + ".png"', block)
        self.assertIn("mThrowableOtherId != otherId", block)

    def test_weapon_icons_keep_pistol_scale_and_launcher_fallback(self):
        hud = (ROOT / "src-client/hud/FpsHudRenderer.cpp").read_text(encoding="utf-8-sig")
        gateway = (ROOT / "src-client/integration/ClientTaczGateway.cpp").read_text(encoding="utf-8-sig")
        self.assertIn('== "pistol"', hud)
        layout = (ROOT / "src-client/hud/CombatFeedLayout.h").read_text(encoding="utf-8-sig")
        self.assertIn('if (weaponType == "pistol") return .70f', layout)
        self.assertIn("float const markX = vx - gap - markSide", hud)
        self.assertIn("float const gun = markX - (mark ? gap : 0.f) - iconSide", hud)
        self.assertIn("Rect const box{gun, y + (15.f - iconSide) * .5f, iconSide, iconSide}", hud)
        self.assertEqual(hud.count("hud::combatFeedIconScale(item.gunId,"), 2)
        self.assertIn('category == "rpg"', gateway)
        self.assertIn('gunId.find("m320")', layout)
        self.assertIn('return "kill_explosion.png"', gateway)
        self.assertIn("resolveGunTexturePath(item.gunId)", hud)
        self.assertIn("icon(gun, iconSide,", hud)

    def test_feed_measurement_and_drawing_share_layout_contract(self):
        hud = (ROOT / "src-client/hud/FpsHudRenderer.cpp").read_text(encoding="utf-8-sig")
        layout = (ROOT / "src-client/hud/CombatFeedLayout.h").read_text(encoding="utf-8-sig")
        self.assertEqual(hud.count("hud::combatFeedLayout("), 2)
        self.assertIn("return row.requiredWidth > freeWidth", hud)
        self.assertIn("float const gap = row.gap", hud)
        self.assertNotIn("textSpace * .52f", hud)
        self.assertIn("float const textScale = totalDemand > out.textSpace", layout)
        self.assertIn("if (gunId.find(\"m320\") != std::string_view::npos) return .85f", layout)
        self.assertIn('if (weaponType == "rpg" || gunId.find("rpg7")', layout)

    def test_explosion_fallback_and_tacz_slot_texture_resolution(self):
        gateway = (ROOT / "src-client/integration/ClientTaczGateway.cpp").read_text(encoding="utf-8-sig")
        icons = ROOT / "resources/client/icons"
        self.assertTrue((icons / "kill_explosion.png").is_file())
        self.assertIn('if (category == "rpg") return "kill_explosion.png";', gateway)
        self.assertIn('if (auto const type = classifyWeaponType(gunId); !type.empty()) return iconForCategory(type);', gateway)
        self.assertIn('result.texture = texture("slot")', gateway)
        self.assertIn('result.texture = texture("hud")', gateway)


if __name__ == "__main__":
    unittest.main()
