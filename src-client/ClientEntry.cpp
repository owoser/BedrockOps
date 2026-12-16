#define LL_MEMORY_OPERATORS
#include "ll/api/memory/MemoryOperators.h"

#include "ClientEntry.h"
#include "covers/CoverCache.h"
#include "integration/ClientTaczGateway.h"
#include "net/GamePackets.h"

#include "ll/api/Versions.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/io/Logger.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"

namespace gamemod_tacz::client {
namespace {
bool isSupportedLoaderVersion(ll::data::Version const& v) {
    return v.major > 26 || (v.major == 26 && (v.minor > 60 || (v.minor == 60 && v.patch >= 14)));
}
} // namespace

ClientEntry& ClientEntry::getInstance() {
    static ClientEntry instance;
    return instance;
}
ClientEntry::ClientEntry() : mSelf(*ll::mod::NativeMod::current()), mUi(mSession, mHud) {}

bool ClientEntry::load() {
    auto const version = ll::getLoaderVersion();
    if (!isSupportedLoaderVersion(version)) {
        mSelf.getLogger().error("BedrockOps (client) requires LeviLamina >=26.60.14, got {}", version.to_string());
        return false;
    }
    if (!ClientTaczGateway::getInstance().supportsInstalledSdk()) {
        mSelf.getLogger().error("BedrockOps (client) requires official tacz >=1.2.0-beta.3 <2.0.0");
        return false;
    }
    net::ensureAllGamePacketsRegistered();
    mSelf.getLogger().info("BedrockOps (client) loaded (LeviLamina {})", version.to_string());
    return true;
}
bool ClientEntry::enable() {
    if (mEnabled) return true;
    auto const& version = mSelf.getManifest().version;
    if (!mSession.enable(version ? version->to_string() : "unknown", ClientTaczGateway::getInstance().available())) {
        mSelf.getLogger().error("BedrockOps (client) could not register the custom packet handlers");
        return false;
    }
    if (!mUi.enable(mSelf.getModDir())) {
        mSession.disable();
        mSelf.getLogger().error("BedrockOps (client) could not enable its native UI");
        return false;
    }
    auto& cache = bedrockops::covers::coverCache();
    cache.setLocalRequester([this](std::string_view sha256) { return mSession.requestLocalCover(sha256); });
    auto const join = [this] {
        mSession.exit(); // invalidate old packet interest before starting a new cache generation
        mUi.reset();
        bedrockops::covers::coverCache().beginSession(mSelf.getDataDir() / "cover-cache-v1");
        mSession.join();
    };
    auto& bus = ll::event::EventBus::getInstance();
    mJoinListener = bus.emplaceListener<ll::event::client::ClientJoinLevelEvent>([join](auto&) { join(); });
    mExitListener = bus.emplaceListener<ll::event::client::ClientExitLevelEvent>([this](auto&) {
        mSession.exit();
        bedrockops::covers::coverCache().endSession();
        mUi.reset();
        ClientTaczGateway::getInstance().clearPackCache();
    });
    mTickListener = bus.emplaceListener<ll::event::world::ClientLevelTickEvent>([this](auto&) { mSession.tick(); mUi.tickAvatar(); });
    mEnabled = true;
    if (auto ci = ll::service::bedrock::getClientInstance(); ci && ci->getLocalPlayer()) join();
    mSelf.getLogger().info("BedrockOps (client) enabled");
    return true;
}
bool ClientEntry::disable() {
    if (!mEnabled) return true;
    mEnabled = false;
    auto& bus = ll::event::EventBus::getInstance();
    for (auto* listener : {&mJoinListener, &mExitListener, &mTickListener})
        if (*listener) {
            bus.removeListener(*listener);
            listener->reset();
        }
    mUi.disable();
    mSession.disable();
    auto& cache = bedrockops::covers::coverCache();
    cache.setLocalRequester({});
    cache.shutdown();
    ClientTaczGateway::getInstance().clearPackCache();
    return true;
}
bool ClientEntry::unload() {
    return disable();
}
} // namespace gamemod_tacz::client

LL_REGISTER_MOD(gamemod_tacz::client::ClientEntry, gamemod_tacz::client::ClientEntry::getInstance());
