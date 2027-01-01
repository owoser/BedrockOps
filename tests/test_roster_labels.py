from pathlib import Path
import json
import unittest


ROOT = Path(__file__).resolve().parents[1]


def source(path):
    return (ROOT / path).read_text(encoding="utf-8-sig")


class RosterLabels(unittest.TestCase):
    def test_population_labels_across_room_views(self):
        for path in (
            "src-client/ui/Play.inl",
            "src-client/ui/RoomCards.inl",
            "src-client/ui/Admin.inl",
            "src-server/admin/AdminFormMenu.cpp",
            "src-server/command/GameCommand.cpp",
        ):
            with self.subTest(path=path):
                text = source(path)
                self.assertIn("玩家 ", text)
                self.assertIn("预计 Bot", text)
                self.assertIn("观战 ", text)
                self.assertNotRegex(text, r"真人|预计 AI|(?i:ai bot)|\[机器人\]")
        shell = source("src-client/ui/Shell.inl")
        self.assertIn("在线玩家 {}（观战 {}） · Bot {}", shell)
        self.assertIn("玩家 {}（观战 {}） · Bot {}", shell)
        self.assertNotIn("真人", shell)

    def test_member_labels_and_room_messages(self):
        hud = source("src-client/hud/FpsHudRenderer.cpp")
        self.assertIn("rosterName(row.isBot, row.name)", hud)
        self.assertIn("rosterName(item.killerBot, item.killer)", hud)
        self.assertIn("rosterName(item.victimBot, item.victim)", hud)
        self.assertIn('rosterName(bot, str(m, "name"', source("src-client/ui/Play.inl"))
        self.assertNotIn("[机器人]", hud)
        self.assertIn('rosterName(boolean(*player, "bot")', source("src-client/ui/Reports.inl"))
        zh = json.loads(source("resources/lang/zh_CN.json"))
        en = json.loads(source("resources/lang/en_US.json"))
        for key in zh:
            if key.startswith(("room.", "ui.host_console.", "bot.list.")):
                with self.subTest(key=key):
                    self.assertNotRegex(zh[key], r"真人|(?i:ai bot)")
                    self.assertNotRegex(en[key], r"(?i:\bhuman\b|\bai bots?\b)")
