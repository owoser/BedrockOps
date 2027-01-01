#pragma once

#include <string>
#include <string_view>

namespace gamemod_tacz::client::ui {

// Keep the sequence visible in narrow columns. Only the server's Bot flag identifies a Bot.
[[nodiscard]] inline std::string rosterName(bool bot, std::string_view name) {
    if (!bot) return std::string(name);
    constexpr std::string_view prefix = "BedrockOpsBot";
    if (name.starts_with(prefix)) {
        auto const number = name.substr(prefix.size());
        if (!number.empty() && number.find_first_not_of("0123456789") == std::string_view::npos)
            return std::string("Bot ").append(number);
    }
    return std::string("[Bot] ").append(name);
}

} // namespace gamemod_tacz::client::ui
