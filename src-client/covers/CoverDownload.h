#pragma once

#include "covers/CoverValidation.h"

#include <functional>
#include <vector>

namespace bedrockops::covers::detail {

// Only callable by the client worker. Empty result covers every refusal, cancellation and failure.
std::vector<std::uint8_t> downloadCover(RemoteUrl const& url, std::function<bool()> const& cancelled);

} // namespace bedrockops::covers::detail
