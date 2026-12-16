#include "ui/CombatAudio.h"
#include "ui/CombatSounds.h"
#include "hud/FpsHudRenderer.h"
#include <Windows.h>
#include <shellapi.h>
#include <xaudio2.h>
#include <algorithm>
#include <format>

namespace gamemod_tacz::client::ui {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
struct CombatAudio::Mixer {
    CombatSounds bank;
    IXAudio2* engine{};
    IXAudio2MasteringVoice* output{};
    std::array<IXAudio2SourceVoice*,6> voices{};
    ClientClock::time_point lastHit{};
    Mixer() {
        if (FAILED(XAudio2Create(&engine)) || FAILED(engine->CreateMasteringVoice(&output))) return;
        WAVEFORMATEX fmt{WAVE_FORMAT_PCM,1,44100,88200,2,16,0};
        for (auto& voice : voices)
            if (SUCCEEDED(engine->CreateSourceVoice(&voice,&fmt))) voice->Start();
    }
    ~Mixer() {
        for (auto* voice : voices) if (voice) voice->DestroyVoice();
        if (output) output->DestroyVoice();
        if (engine) engine->Release();
    }
    void play(CombatSounds::Slot slot, float volume) {
        auto const& clip = bank.pcm[slot];
        if (clip.empty() || volume<=0) return;
        bool const hit = slot==CombatSounds::Hit;
        auto const now = ClientClock::now();
        if (hit && now-lastHit<55ms) return;
        for (size_t i=hit?0:2; i<(hit?2:voices.size()); ++i) {
            auto* v = voices[i];
            if (!v) continue;
            XAUDIO2_VOICE_STATE state{};
            v->GetState(&state,XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (state.BuffersQueued) continue;
            XAUDIO2_BUFFER b{};
            b.AudioBytes = static_cast<UINT32>(clip.size()*sizeof(short));
            b.pAudioData = reinterpret_cast<BYTE const*>(clip.data());
            b.Flags = XAUDIO2_END_OF_STREAM;
            v->SetVolume(volume);
            if (SUCCEEDED(v->SubmitSourceBuffer(&b)) && hit) lastHit=now;
            break;
        }
    }
};

CombatAudio::CombatAudio() = default;
CombatAudio::~CombatAudio() = default;
void CombatAudio::close() { mixer.reset(); lastSerial=0; }
void CombatAudio::load(fs::path const& modDir) {
    root = modDir/"soundpacks";
    reload();
}
void CombatAudio::reload() {
    packs = {""};
    std::error_code ec;
    fs::create_directory(root,ec);
    if (isLocalPackPath(root,true)) {
        fs::directory_iterator it(root,ec);
        for (int n=0; !ec && it!=fs::directory_iterator{} && n<256 && packs.size()<=32; it.increment(ec),++n) {
            auto const& path = it->path();
            if (!(isLocalPackPath(path,true) && isLocalPackPath(path/"pack.json",false)) &&
                !(path.extension()==".zip" && isLocalPackPath(path,false))) continue;
            auto id = path.filename().u8string();
            if (id.size()<=128) packs.emplace_back(reinterpret_cast<char const*>(id.data()),id.size());
        }
    }
    std::sort(packs.begin()+1,packs.end());
    step(0);
}
void CombatAudio::step(int direction) {
    auto pos = std::find(packs.begin(),packs.end(),selected);
    int const count = static_cast<int>(packs.size());
    int const idx = pos==packs.end() ? 0 : static_cast<int>(pos-packs.begin());
    bool const missing = !direction && pos==packs.end();
    if (direction) selected = pos==packs.end() ? "" : packs[(idx+direction+count)%count];
    mixer = std::make_unique<Mixer>();
    auto& bank = mixer->bank;
    int const defaults = bank.load(root.parent_path()/"resources/client/sounds/combat",true);
    title = "C1 · 硬币落袋";
    status = missing ? "未找到上次选择，暂用 C1" : "内置音效  ·  本机生效";
    if (!missing && !selected.empty() && isLocalPackPath(root,true)) {
        auto const name = fs::path(std::u8string(selected.begin(),selected.end()));
        int loaded = -1;
        try { loaded = bank.load(root/name); } catch (std::exception const&) {}
        if (loaded<0) {
            title = selected;
            status = "无法读取音效包，已使用 C1";
        } else {
            title = bank.title;
            status = std::format("{} / 5 已加载",loaded);
            if (loaded<5) status += "  ·  其余使用 C1";
            if (!bank.author.empty()) status += "  ·  "+bank.author;
        }
    }
    if (defaults!=CombatSounds::Count) status = "内置音效不完整，请检查安装";
    if (!mixer->output) status = "音频设备不可用";
}
void CombatAudio::openFolder() {
    if (!isLocalPackPath(root,true) || reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr,L"open",root.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
        status = "无法打开目录，请检查 soundpacks 文件夹";
}
void CombatAudio::consume(ClientSnapshot const& s, CombatPreferences const& p) {
    using Bank = CombatSounds;
    int priority = 0;
    Bank::Slot slot = Bank::Hit;
    auto const now = ClientClock::now();
    for (auto const& e : s.combat) {
        if (e.serial<=lastSerial) continue;
        lastSerial = e.serial;
        if (!mixer || !s.accepted || !p.sound || now-e.received>400ms ||
            !(e.kill ? p.kills : e.assist ? p.assists : p.hits)) continue;
        int const rank = e.kill ? (e.headshot?5:e.longshot()?4:3) : e.assist?2:1;
        if (rank<=priority) continue;
        priority=rank;
        slot = e.kill ? (e.headshot?Bank::Head:e.longshot()?Bank::Far:Bank::Kill) : e.assist?Bank::Assist:Bank::Hit;
    }
    if (priority) mixer->play(slot,p.volume*.01f);
}
}
