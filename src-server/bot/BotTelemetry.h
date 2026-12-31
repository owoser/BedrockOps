#pragma once

#include "bot/BotPolicy.h"
#include <nlohmann/json_fwd.hpp>

class Level;

namespace gamemod_tacz::bot_metrics {
void enable();
void disable();
void levelTick();
void scheduler(double elapsedMs);
void lifecycle(bool created, double elapsedMs);
bot_policy::Load load();
bot_policy::Load workPressure();
nlohmann::json snapshot(Level& level);
} // namespace gamemod_tacz::bot_metrics
