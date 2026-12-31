#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
namespace gamemod_tacz::throws {
struct Stock {
    std::string id;
    int count{}, capacity{};
};
inline std::vector<Stock> allocate(std::vector<std::string> const& slots, int multiplier,
                                   std::vector<Stock> const& old, bool refill) {
    std::vector<Stock> result;
    int const each = std::clamp(multiplier, 0, 8);
    if (!each) return result;
    for (size_t i = 0; i < slots.size() && i < 2; ++i) {
        if (slots[i].empty()) continue;
        if (!result.empty() && result.front().id == slots[i]) result.front().capacity += each;
        else result.push_back({slots[i], 0, each});
    }
    for (auto& s : result) {
        auto it = std::ranges::find(old, s.id, &Stock::id);
        s.count = refill ? s.capacity : it == old.end() ? 0 : std::min(s.capacity, it->count);
    }
    if (result.size() == 2 && !result.front().count && result.back().count)
        std::swap(result.front(), result.back());
    return result;
}
// The counter belongs to one binding. A regression is a lost binding,
// never a credit or a reason to charge the newly selected stack.
inline bool reconcile(std::vector<Stock>& items, uint64_t& spent, uint64_t consumed) {
    if (consumed < spent) return false;
    if (consumed == spent) return true;
    if (items.empty() || consumed - spent > static_cast<uint64_t>(items.front().count)) return false;
    items.front().count -= static_cast<int>(consumed - spent);
    spent = consumed;
    return true;
}
inline bool advance(std::vector<Stock>& stocks, bool cycle) {
    if (stocks.size() != 2 || !stocks.back().count || (!cycle && stocks.front().count)) return false;
    std::swap(stocks.front(), stocks.back());
    return true;
}
}
