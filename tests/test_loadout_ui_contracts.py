from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
PLAY = (ROOT / "src-client/ui/Play.inl").read_text(encoding="utf-8-sig")
DOCS = (ROOT / "docs/client/play.md").read_text(encoding="utf-8-sig")


class LoadoutUiContracts(unittest.TestCase):
    def test_two_throwable_slots_are_saved_independently_at_two_each(self):
        page = PLAY[PLAY.index("void ClientUiHost::Impl::drawLoadoutPage"):PLAY.index(
            "void ClientUiHost::Impl::gunsmith")]
        self.assertIn('"tacticalId"', page)
        self.assertIn('"tacticalId2"', page)
        self.assertIn('loadout[throwableSlot ? "tacticalId2" : "tacticalId"] = id', page)
        self.assertIn('integer(s.gunsmith, "throwableCount", 2)', page)
        self.assertIn("count * (!first.empty() + !second.empty())", page)
        self.assertNotIn("unique(throwables", page)
        self.assertIn("总数为 4 枚", DOCS)

    def test_full_color_preview_and_kill_feed_are_separate(self):
        host = (ROOT / "src-client/ui/ClientUiHost.cpp").read_text(encoding="utf-8-sig")
        feed = (ROOT / "src-client/hud/FpsHudRenderer.cpp").read_text(encoding="utf-8-sig")
        self.assertIn("r.imageFile(box, texture)", host)
        self.assertIn("r.colorGunImage(box, texture)", host)
        renderer = (ROOT / "src-client/ui/UiRenderer.cpp").read_text(encoding="utf-8-sig")
        self.assertIn("croppedIconPath(filePath, false)", renderer)
        self.assertIn("croppedIconPath(filePath, true)", renderer)
        self.assertNotIn("silhouetteImageFile", host + PLAY)
        self.assertIn("r.silhouetteImageFile(", feed)
        self.assertIn("drawGunArt(art.inset(2), id)", PLAY)
        self.assertEqual(PLAY.count("choiceCard(row, id, gunName(id)"), 2)

    def test_both_gun_slots_are_chosen_from_loadout_page(self):
        page = PLAY[PLAY.index("void ClientUiHost::Impl::drawLoadoutPage"):PLAY.index(
            "void ClientUiHost::Impl::gunsmith")]
        self.assertIn('"primaryGunId"', page)
        self.assertIn('"secondaryGunId"', page)
        self.assertIn('"primaryAttachments"', page)
        self.assertIn('"secondaryAttachments"', page)
        self.assertIn('loadout[gunKey] = id', page)
        self.assertIn('loadout[partsKey] = Json::array()', page)

    def test_gunsmith_only_lists_compatible_attachments(self):
        smith = PLAY[PLAY.index("void ClientUiHost::Impl::gunsmith"):PLAY.index("namespace {\nvoid drawPlayerAsset")]
        self.assertIn('"搜索白名单配件"', smith)
        self.assertIn('"compatibleAttachmentIds"', smith)
        self.assertNotIn("gunsmithTab", smith)
        self.assertNotIn('ClonePreset', smith)

    def test_entering_gunsmith_keeps_current_draft(self):
        page = PLAY[PLAY.index("auto drawGunCard"):PLAY.index("auto const gunCardW")]
        self.assertIn("loadoutPage = false", page)
        self.assertNotIn("gunsDirty = false", page)
        self.assertNotIn("loadout = *current", page)

    def test_heavy_weapon_can_be_cleared_and_room_rules_gate_new_choices(self):
        page = PLAY[PLAY.index("void ClientUiHost::Impl::drawLoadoutPage"):PLAY.index(
            "void ClientUiHost::Impl::gunsmith")]
        self.assertIn('"清空重型武器"', page)
        self.assertIn("allowHeavy", page)
        self.assertIn("allowThrows", page)


if __name__ == "__main__":
    unittest.main()
