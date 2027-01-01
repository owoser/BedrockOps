#include "ui/MenuAudio.h"
#include <Windows.h>
#include <xaudio2.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <vector>

namespace gamemod_tacz::client::ui {
struct MenuAudio::Mixer {
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* output = nullptr;
    std::array<IXAudio2SourceVoice*, 5> voices{};
    std::array<std::vector<BYTE>, 5> samples{};

    ~Mixer() {
        for (auto* v : voices) if (v) v->DestroyVoice();
        if (output) output->DestroyVoice();
        if (engine) engine->Release();
    }
    void start(std::filesystem::path const& dir) {
        if (FAILED(XAudio2Create(&engine)) || FAILED(engine->CreateMasteringVoice(&output))) return;
        constexpr std::array files{"tick.wav", "tap.wav", "go.wav", "back.wav", "error.wav"};
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 44100, 88200, 2, 16, 0};
        for (size_t i = 0; i < files.size(); ++i) {
            // Only our fixed, canonical mono PCM files. Never decode external assets on input.
            std::ifstream file(dir / files[i], std::ios::binary);
            std::array<char, 44> header{};
            if (!file.read(header.data(), header.size()) || std::memcmp(header.data(), "RIFF", 4) ||
                std::memcmp(header.data()+8, "WAVEfmt ", 8) || std::memcmp(header.data()+16, "\x10\0\0\0", 4) ||
                std::memcmp(header.data()+20, &format, 16) || std::memcmp(header.data()+36, "data", 4)) continue;
            uint32_t size{};
            std::memcpy(&size, header.data()+40, 4);
            if (!size || size > 44100 || size % 2) continue;
            samples[i].resize(size);
            if (!file.read(reinterpret_cast<char*>(samples[i].data()), size)) continue;
            IXAudio2SourceVoice* voice = nullptr;
            if (SUCCEEDED(engine->CreateSourceVoice(&voice, &format))) {
                voices[i] = voice;
                voice->Start();
            }
        }
    }
};
MenuAudio::MenuAudio() = default;
MenuAudio::~MenuAudio() = default;
void MenuAudio::close() { mixer.reset(); }
void MenuAudio::load(std::filesystem::path const& dir) {
    mixer = std::make_unique<Mixer>();
    mixer->start(dir / "resources" / "client" / "sounds");
}
void MenuAudio::play(Cue cue, float gain) {
    if (!mixer || !(gain > 0)) return;
    auto const i = static_cast<size_t>(cue);
    if (i >= mixer->voices.size()) return;
    auto* voice = mixer->voices[i];
    if (!voice) return;
    XAUDIO2_VOICE_STATE state{};
    voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    if (state.BuffersQueued) return;
    XAUDIO2_BUFFER buf{};
    buf.AudioBytes = static_cast<UINT32>(mixer->samples[i].size());
    buf.pAudioData = mixer->samples[i].data();
    buf.Flags = XAUDIO2_END_OF_STREAM;
    voice->SetVolume(std::clamp(gain, 0.f, 1.f));
    voice->SubmitSourceBuffer(&buf);
}
} // namespace gamemod_tacz::client::ui
