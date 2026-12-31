#pragma once

#include "armory/LoadoutTypes.h"
#include "core/Config.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gamemod_tacz {

namespace WhitelistAuditor {

struct AuditResult {
    bool        ok = false;
    std::string error;
    std::string bakedItemNbtB64;
    TaczGunMeta meta;
};

[[nodiscard]] bool isAttachmentAllowedForWeapon(
    std::string const&             attachmentId,
    AttachmentSlot                 slot,
    ArmoryItem const&              baseWeapon,
    std::vector<ArmoryItem> const& allArmory
);

// Require the ID exposed by the SDK and the ID in the serialized template to both match the base gun.
[[nodiscard]] constexpr bool matchesTemplateGunIdentity(
    std::string_view baseId, std::string_view sdkGunId, std::string_view nbtGunId
) noexcept {
    return !baseId.empty() && baseId == sdkGunId && baseId == nbtGunId;
}

// Installed virtual OEMs, then real SDK GunData builtInAttachments.attachments/defaultAttachment candidates,
// followed by any additional virtual OEM slots/IDs from the armory template.
[[nodiscard]] std::vector<std::pair<AttachmentSlot, std::string>> extractFactoryOemAttachments(
    ArmoryItem const& base, TaczConfig const& cfg
);

// An installed VirtualOemAttachment or an exact real-SDK builtInAttachments candidate (slot/type/allow
// validated) for the same gun qualifies. Never pass a player-owned bakedItemNbtB64 as the template.
[[nodiscard]] bool isTrustedVirtualOemAttachment(
    ArmoryItem const& baseWeapon, std::string const& trustedTemplateB64, TaczConfig const& cfg,
    AttachmentSlot slot, std::string_view attachmentId
);

// Input is declarative. New attachments require enabled armory rows and both pack and live SDK checks.
// Factory OEM attachments use trusted templates or a virtual-marked live-SDK built-in attachment stack,
// never player-supplied NBT.
[[nodiscard]] AuditResult rebuildGunStack(
    ArmoryItem const& baseWeapon,
    std::array<std::string, kAttachmentSlotCount> const& targetAttachmentIds,
    std::vector<ArmoryItem> const& allArmory,
    TaczConfig const& taczCfg,
    std::string const& trustedTemplateB64 = {}
);

[[nodiscard]] bool isCompatibleAttachment(
    ArmoryItem const& attachment, AttachmentSlot slot, ArmoryItem const& baseWeapon,
    std::string const& trustedTemplateB64, TaczConfig const& cfg
);

} // namespace WhitelistAuditor

using WhitelistAuditor::AuditResult;

} // namespace gamemod_tacz
