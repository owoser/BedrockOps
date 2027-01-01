#include "ui/CombatSounds.h"
#include <Windows.h>
#include <miniz/miniz.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <format>
#include <ranges>
#include <memory>
#include <span>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_MAX_CHANNELS 2
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#include <stb/stb_vorbis.c>
#pragma clang diagnostic pop

namespace gamemod_tacz::client::ui {
namespace fs = std::filesystem;
bool isLocalPackPath(fs::path const& path, bool directory) {
    auto const flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) &&
           !!(flags & FILE_ATTRIBUTE_DIRECTORY) == directory;
}
namespace {
using Bytes = std::vector<unsigned char>;
constexpr int duration = 3;
constexpr std::array keys{"hit","kill","headshot","assist","longshot"};
constexpr size_t zipLimit = 8*1024*1024;
Bytes readFile(fs::path const& file, size_t limit) {
    if (!isLocalPackPath(file,false)) return {};
    std::ifstream stream(file,std::ios::binary | std::ios::ate);
    auto const n = static_cast<std::streamoff>(stream.tellg());
    if (n <= 0 || static_cast<size_t>(n) > limit) return {};
    Bytes data(static_cast<size_t>(n));
    if (!stream.seekg(0).read(reinterpret_cast<char*>(data.data()),n)) return {};
    return data;
}

// Only an exact, flat path below sounds/ can be requested. No archive member is extracted to disk.
bool validClip(std::string const& path) {
    if (!path.starts_with("sounds/") || path.size() > 120 ||
        !(path.ends_with(".wav") || path.ends_with(".ogg"))) return false;
    auto stem = std::string_view(path).substr(7,path.size()-11);
    if (stem.empty() || stem.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
            != std::string_view::npos) return false;
    std::string base(stem);
    for (char& c : base) if (c >= 'a' && c <= 'z') c -= 'a'-'A';
    return base != "CON" && base != "AUX" && base != "PRN" && base != "NUL" &&
        !(base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")));
}
struct Source {
    fs::path path;
    Bytes data;
    mz_zip_archive zip{};
    bool opened = false;
    explicit Source(fs::path const& p) : path(p) {
        if (!isLocalPackPath(p,false)) return;
        data = readFile(p,zipLimit);
        opened = !data.empty() && mz_zip_reader_init_mem(&zip,data.data(),data.size(),0);
    }
    ~Source() { if (opened) mz_zip_reader_end(&zip); }
    Bytes read(std::string const& key, size_t cap) {
        if (!opened) {
            if (!isLocalPackPath(path,true) || (key != "pack.json" && !isLocalPackPath(path/"sounds",true))) return {};
            return readFile(path/key,cap);
        }
        auto const count = mz_zip_reader_get_num_files(&zip);
        if (count > 128) return {};
        int index = -1;
        size_t size = 0;
        for (mz_uint i=0; i<count; ++i) {
            mz_zip_archive_file_stat entry{};
            if (!mz_zip_reader_file_stat(&zip,i,&entry)) return {};
            if (key != entry.m_filename) continue;
            if (index >= 0 || entry.m_is_encrypted || entry.m_is_directory || !entry.m_uncomp_size ||
                entry.m_uncomp_size > cap || mz_zip_reader_get_filename(&zip,i,nullptr,0) != key.size()+1) return {};
            index = static_cast<int>(i);
            size = entry.m_uncomp_size;
        }
        if (index < 0) return {};
        Bytes result(size);
        if (!mz_zip_reader_extract_to_mem(&zip,index,result.data(),size,0)) return {};
        return result;
    }
};

std::vector<short> decode(Bytes const& b, bool ogg) {
    if (b.size() < 44) return {};
    int rate = 0, channels = 0;
    std::vector<short> samples;
    if (ogg) {
        if (std::memcmp(b.data(),"OggS",4)) return {};
        std::vector<char> arena(4*1024*1024);
        stb_vorbis_alloc alloc{arena.data(),static_cast<int>(arena.size())};
        std::unique_ptr<stb_vorbis,decltype(&stb_vorbis_close)> decoder(
            stb_vorbis_open_memory(b.data(),static_cast<int>(b.size()),nullptr,&alloc),stb_vorbis_close);
        if (!decoder) return {};
        auto info = stb_vorbis_get_info(decoder.get());
        rate = info.sample_rate;
        channels = info.channels;
        if (rate < 8000 || rate > 48000 || channels < 1 || channels > 2) return {};
        samples.resize((rate*duration+1)*channels);
        int n = stb_vorbis_get_samples_short_interleaved(decoder.get(),channels,samples.data(),static_cast<int>(samples.size()));
        if (n <= 0 || n > rate*duration || stb_vorbis_get_error(decoder.get())) return {};
        samples.resize(n*channels);
    } else {
        auto u16 = [&](size_t i) { return int(b[i]) | (int(b[i+1]) << 8); };
        auto u32 = [&](size_t i) { return unsigned(u16(i)) | (unsigned(u16(i+2)) << 16); };
        auto tag = [&](size_t i,char const* s) { return !std::memcmp(b.data()+i,s,4); };
        if (!tag(0,"RIFF") || !tag(8,"WAVE") || u32(4) != b.size()-8) return {};
        for (size_t i=12; i+8 <= b.size();) {
            size_t n = u32(i+4);
            if (n > b.size()-i-8) return {};
            if (tag(i,"fmt ")) {
                if (n < 16 || rate || u16(i+8)!=1 || u16(i+22)!=16) return {};
                channels = u16(i+10);
                rate = u32(i+12);
                if (rate<8000 || rate>48000 || channels<1 || channels>2 || u16(i+20)!=2*channels) return {};
            } else if (tag(i,"data")) {
                if (!rate || !n || n%(channels*2) || n > size_t(rate*duration*channels*2)) return {};
                samples.resize(n/2);
                std::memcpy(samples.data(),b.data()+i+8,n);
                break;
            }
            i += 8+n+(n&1);
        }
    }
    if (samples.empty()) return {};
    auto const frames = samples.size()/channels;
    std::vector<short> mono(frames*44100/rate);
    for (size_t i=0; i<mono.size(); ++i) {
        auto const j = i*rate/44100*channels;
        mono[i] = channels==1 ? samples[j] : (int(samples[j])+samples[j+1])/2;
    }
    return mono;
}
}

std::vector<CombatPack> discoverCombatPacks(fs::path const& modDir, std::string& selected) {
    auto const sounds = modDir/"resources/client/sounds";
    auto const included = sounds/"packs";
    std::vector<CombatPack> packs{{"",sounds/"combat",true}};
    if (isLocalPackPath(included,true)) {
        for (int i=1; i<=3; ++i) {
            auto file = included/std::format("BO-WZ{}.zip",i);
            if (isLocalPackPath(file,false)) packs.push_back({std::format("@builtin:WZ{}",i),file,true});
        }
    }
    size_t const firstLocal = packs.size();
    auto const root = modDir/"soundpacks";
    if (isLocalPackPath(root,true)) {
        std::error_code ec;
        fs::directory_iterator it(root,ec);
        for (int n=0; !ec && it!=fs::directory_iterator{} && n<256 && packs.size()<firstLocal+32; it.increment(ec),++n) {
            auto const& path = it->path();
            bool const zip = path.extension()==".zip" && isLocalPackPath(path,false);
            if (!zip && !(isLocalPackPath(path,true) && isLocalPackPath(path/"pack.json",false))) continue;
            auto name = path.filename().u8string();
            if (name.size()>128) continue;
            std::string id(reinterpret_cast<char const*>(name.data()),name.size());
            // An earlier local install may already have the exact bundled ZIP. A custom
            // pack with the same filename but different bytes must remain selectable.
            if (zip) {
                auto same = std::find_if(packs.begin()+1,packs.begin()+firstLocal,[&](auto const& pack){
                    if (path.filename()!=pack.path.filename()) return false;
                    auto local = readFile(path,zipLimit);
                    return !local.empty() && local==readFile(pack.path,zipLimit);
                });
                if (same!=packs.begin()+firstLocal) {
                    if (selected==id) selected=same->id;
                    continue;
                }
            }
            packs.push_back({std::move(id),path,false});
        }
        std::sort(packs.begin()+firstLocal,packs.end(),[](auto const& a,auto const& b){return a.id<b.id;});
    }
    return packs;
}

namespace {
bool writeNew(fs::path const& path, void const* bytes, size_t size) {
    auto file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    bool const ok=WriteFile(file,bytes,static_cast<DWORD>(size),&written,nullptr) && written==size;
    return CloseHandle(file) && ok;
}
Bytes sampleWav(std::vector<short> const& samples) {
    // Little-endian PCM16 on supported Windows targets, including a canonical 44-byte WAV header.
    auto const size=static_cast<uint32_t>(samples.size()*sizeof(short));
    Bytes data(44+size);
    std::memcpy(data.data(),"RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0",24);
    auto put=[&](size_t offset,uint32_t v){std::memcpy(data.data()+offset,&v,4);};
    put(4,36+size);
    put(24,44100);
    put(28,88200);
    put(32,2 | (16u<<16));
    std::memcpy(data.data()+36,"data",4);
    put(40,size);
    std::memcpy(data.data()+44,samples.data(),size);
    return data;
}
}

std::string CombatSounds::exportExample(fs::path const& root) const {
    if (!isLocalPackPath(root,true) ||
        std::ranges::any_of(pcm,[](auto const& clip){return clip.empty() || clip.size()>duration*44100;})) return {};
    for (int i=1; i<=999; ++i) {
        auto const name=std::format("BO-Example-{:02}",i);
        auto const dir=root/name;
        std::error_code ec;
        if (!fs::create_directory(dir,ec)) {
            if (ec && ec!=std::errc::file_exists) return {};
            continue;
        }
        if (!isLocalPackPath(dir,true) || !fs::create_directory(dir/"sounds",ec) ||
            !isLocalPackPath(dir/"sounds",true)) return {};
        nlohmann::json doc{{"format",1},{"name",std::format("我的音效包 {:02}",i)},{"version","1.0"}};
        for (size_t j=0; j<keys.size(); ++j) {
            auto file=std::format("sounds/{}.wav",keys[j]);
            auto wav=sampleWav(pcm[j]);
            if (!writeNew(dir/file,wav.data(),wav.size())) return {};
            doc["sounds"][keys[j]]=file;
        }
        // Publish the manifest last so a partial example is never discovered.
        auto const manifest=doc.dump(2)+"\n";
        return writeNew(dir/"pack.json",manifest.data(),manifest.size()) ? name : std::string{};
    }
    return {};
}

int CombatSounds::load(fs::path const& path, bool builtin) {
    Source source(path);
    nlohmann::json doc;
    if (!builtin) {
        auto bytes = source.read("pack.json",16384);
        int depth = 0;
        doc = nlohmann::json::parse(bytes.begin(),bytes.end(),
            [&](int d,auto,auto&) { depth = std::max(d,depth); return d<4; },false);
        if (depth>3 || !doc.is_object() || doc["format"] != 1 || !doc["name"].is_string() ||
            !doc["sounds"].is_object()) return -1;
        title = doc["name"].get<std::string>();
        if (title.empty() || title.size()>96 || title.find_first_of("\n\r\t\0",0,4)!=std::string::npos) return -1;
        if (doc["author"].is_string()) author = doc["author"].get<std::string>();
        if (author.size()>96 || author.find_first_of("\n\r\t\0",0,4)!=std::string::npos) author.clear();
    }
    int loaded = 0;
    for (size_t i=0; i<keys.size(); ++i) {
        auto file = std::string(keys[i])+".wav";
        if (!builtin) {
            auto const& field = doc["sounds"][keys[i]];
            if (!field.is_string()) continue;
            file = field.get<std::string>();
            if (!validClip(file)) continue;
        }
        auto bytes = builtin ? readFile(path/file,1024*1024) : source.read(file,1024*1024);
        auto decoded = decode(bytes,file.ends_with(".ogg"));
        if (decoded.empty()) continue;
        pcm[i] = std::move(decoded);
        ++loaded;
    }
    return loaded;
}
}
