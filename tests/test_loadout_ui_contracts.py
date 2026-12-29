from pathlib import Path
import json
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

    def test_waiting_and_deployment_previews_render_all_five_slots(self):
        preview = PLAY[PLAY.index("void ClientUiHost::Impl::drawWaitingLoadout"):
                       PLAY.index("void ClientUiHost::Impl::deployment")]
        for slot in ('"primaryGunId"', '"secondaryGunId"', '"tacticalId"',
                     '"tacticalId2"', '"heavyGunId"'):
            self.assertIn(slot, preview)
        self.assertIn('loadout_preview::layout({a.x, a.y, a.w, previewH}, deploy)', preview)
        helper = (ROOT / "src-client/ui/LoadoutPreview.h").read_text(encoding="utf-8-sig")
        self.assertIn('inline FiveSlots layout(Rect area, bool deployment)', helper)
        self.assertIn('drawGun(0, slots.primary)', preview)
        self.assertIn('drawThrow(0, slots.throwableA)', preview)
        self.assertIn('str(v, "id") == id || str(v, "itemId") == id', preview)
        self.assertIn('str(v, "taczEntityId") == id', preview)
        self.assertIn('integer(s.gunsmith, "throwableCount", 2)', preview)
        self.assertIn('count == 0 ? "×0"', helper)
        self.assertIn('id.empty() ? -1 : count', preview)
        self.assertIn('"未装备"', helper)
        self.assertIn('"本房禁用"', preview)
        self.assertIn('!boolean(*entry, "unlocked", true)', preview)
        self.assertIn('preset != presets.end()', preview)
        self.assertIn('(isPreset || (entry != weapons.end() && boolean(*entry, "unlocked", true)))', preview)
        self.assertIn('(selectedPreset || (heavy != weapons.end() && boolean(*heavy, "unlocked", true)))', preview)
        self.assertIn('auto const& throwables = list(s.gunsmith, "throwables")', preview)
        self.assertNotIn('"locked"', preview)
        self.assertNotIn('"primaryAvailable"', preview)
        self.assertIn('attachments(kit, i == 0 ? "primaryAttachments" : "secondaryAttachments")', preview)
        self.assertIn('"ui_lock.png"', helper)
        self.assertIn('loadoutPage = true', preview)
        self.assertIn('selectedLoadoutSlot(latest->waiting)', preview)
        self.assertIn('gunsDirty && loadout.is_object()', preview)
        self.assertIn('slot = previewSlot', preview)
        self.assertIn('请先保存或放弃草稿', preview)
        self.assertNotIn('openWaitingGunsmith(*latest)', preview)
        self.assertIn('throwableEntity(itemView, s.gunsmith, id)', preview)
        self.assertIn('if (b.w < 24.f || b.h < 24.f)', helper)
        self.assertIn('gateway.resolveDisplayName(id', preview)
        self.assertIn('count == 0 ? "×0" : "×" + std::to_string(count)', helper)
        self.assertIn('b.w >= 84.f && b.h >= 16.f', helper)
        self.assertIn('float const labelW = std::max(1.f, tw - lockW - countW)', helper)
        self.assertIn('r.text({tx, b.y + 14.f, std::max(1.f, tw - lockW)', helper)
        self.assertIn('"打开战备调整装备"', preview)
        self.assertIn('r.fill({x, b.y + 1.f, std::min(4.f, b.x + b.w - 4.f - x), 1.f}, Muted)', helper)
        self.assertEqual(preview.count('drawGun(0, slots.primary)'), 1)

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
        self.assertIn('"清空重武器"', page)
        self.assertIn("allowHeavy", page)
        self.assertIn("allowThrows", page)

    def test_shop_categories_and_artwork_contract(self):
        host = (ROOT / "src-client/ui/ClientUiHost.cpp").read_text(encoding="utf-8-sig")
        admin = (ROOT / "src-client/ui/Admin.inl").read_text(encoding="utf-8-sig")
        self.assertIn('categories{"primary", "secondary", "heavy", "throwable", "melee"', host)
        self.assertIn('category == "heavy" || category == "rpg"', host)
        self.assertIn('if (entity.starts_with("bedrock_throw:") && r.artwork(box, entity)) return;', host)
        self.assertIn('if (entity.starts_with(prefix)) return entity;', host)
        self.assertIn('if (id.starts_with(prefix)) return std::string(id);', host)
        self.assertIn('list(gunsmith, "throwables")', host)
        self.assertIn('category == "throwable") drawThrowablePreview', host)
        self.assertIn('category == "heavy" || type == "heavy") return 7', admin)
        self.assertIn('category == "throwable" || type == "throwable") return 11', admin)
        self.assertIn('adminArmoryCategory = adminCategory(*found);', admin)
        self.assertNotIn("adminArmoryCategory = 11;", admin)
        self.assertIn("drawThrowablePreview(r, box.inset(1.5f), item, gunsmith, itemId);", admin)
        self.assertIn("drawThrowablePreview(r, thumb.inset(3), buyItem, s.gunsmith, id);", host)
        self.assertIn("drawThrowablePreview(r, b, item, gunsmith, id);", PLAY)
        self.assertIn("drawThrowablePreview(r, box, *item, s.gunsmith, id);", PLAY)
        self.assertIn('if (id.starts_with("bedrock_throw:")) {', PLAY)
        self.assertIn("drawThrowablePreview(r, box, id);", PLAY)
        self.assertNotIn("icons.raw(itemId)", PLAY)

    def test_heavy_weapon_visible_copy_uses_consistent_label(self):
        sources = "\n".join(
            (ROOT / f"src-client/ui/{name}").read_text(encoding="utf-8-sig")
            for name in ("Play.inl", "Admin.inl", "AdminReserve.inl")
        )
        self.assertIn('pickerLabels{"主武器", "副武器", "投掷物", "重武器"}', sources)
        self.assertIn('"允许重武器"', sources)
        self.assertIn('"清空重武器"', sources)
        self.assertNotIn("重型", sources)

    def test_heavy_and_throwable_shop_translations_exist(self):
        for locale, heavy, throwable in (
            ("zh_CN", "重武器", "投掷物"),
            ("en_US", "Heavy Weapons", "Throwables"),
        ):
            translations = json.loads((ROOT / f"resources/lang/{locale}.json").read_text(encoding="utf-8-sig"))
            self.assertEqual(translations["ui.shop.category.heavy"], heavy)
            self.assertEqual(translations["ui.shop.category.throwable"], throwable)


if __name__ == "__main__":
    unittest.main()
