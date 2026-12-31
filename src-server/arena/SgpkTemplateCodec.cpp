#include "arena/SgpkTemplateCodec.h"

#include <miniz/miniz.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace gamemod_tacz {
namespace {

namespace fs = std::filesystem;

void setError(std::string* outError, std::string message) {
    if (outError != nullptr) {
        *outError = std::move(message);
    }
}

bool isSgpkPath(fs::path const& path) {
    auto ext = path.extension().u8string();
    for (auto& ch : ext) {
        if (ch >= u8'A' && ch <= u8'Z') {
            ch = static_cast<char8_t>(ch - u8'A' + u8'a');
        }
    }
    return ext == u8".sgpk";
}

std::size_t checkedVolume(std::int32_t const (&size)[3]) {
    auto const limit = std::vector<std::int32_t>{}.max_size();
    std::size_t volume = 1;
    for (auto const extent : size) {
        if (extent <= 0 || static_cast<std::size_t>(extent) > limit / volume) {
            throw std::invalid_argument("invalid SGPK structure dimensions or volume");
        }
        volume *= static_cast<std::size_t>(extent);
    }
    return volume;
}

// SGPK's upstream cursor assumes lengths fit in size_t and narrows some wire fields. Use a bounded
// cursor for BO validation before the new sections reach the reader and before NBT reaches the game.
class CheckedBytes {
public:
    explicit CheckedBytes(std::span<std::uint8_t const> bytes) : mBytes(bytes) {}

    [[nodiscard]] std::size_t remaining() const noexcept { return mBytes.size(); }

    std::span<std::uint8_t const> take(std::uint64_t length) {
        if (length > remaining()) throw std::invalid_argument("truncated SGPK or NBT payload");
        auto const count = static_cast<std::size_t>(length);
        auto const part = mBytes.first(count);
        mBytes = mBytes.subspan(count);
        return part;
    }

    template <class T>
    T little() {
        std::uint64_t value{};
        auto const bytes = take(sizeof(T));
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
        }
        return static_cast<T>(value);
    }

    std::uint64_t varint() {
        std::uint64_t value{};
        for (unsigned shift = 0; shift < 64; shift += 7) {
            auto const byte = little<std::uint8_t>();
            if (shift == 63 && byte > 1) throw std::invalid_argument("SGPK varint overflow");
            value |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0) return value;
        }
        throw std::invalid_argument("SGPK varint overflow");
    }

    std::string_view shortString() {
        auto const bytes = take(little<std::uint16_t>());
        return {reinterpret_cast<char const*>(bytes.data()), bytes.size()};
    }

private:
    std::span<std::uint8_t const> mBytes;
};

void validateNbtTag(CheckedBytes& bytes, std::uint8_t type, unsigned depth) {
    // Validate byte structure off the tick thread; native item interpretation belongs to world placement.
    if (depth > 128) throw std::invalid_argument("Bedrock NBT nesting exceeds the template limit");
    auto const readCount = [&bytes] {
        auto const count = bytes.little<std::uint32_t>();
        if (count > static_cast<std::uint32_t>((std::numeric_limits<std::int32_t>::max)())) {
            throw std::invalid_argument("negative Bedrock NBT sequence length");
        }
        return count;
    };
    switch (type) {
    case 1: bytes.take(1); return; // Byte
    case 2: bytes.take(2); return; // Short
    case 3: case 5: bytes.take(4); return; // Int, Float
    case 4: case 6: bytes.take(8); return; // Long, Double
    case 7: bytes.take(readCount()); return; // ByteArray
    case 8: bytes.shortString(); return;
    case 9: { // List
        auto const elementType = bytes.little<std::uint8_t>();
        auto const count = readCount();
        if (elementType > 12 || (elementType == 0 && count != 0) || count > bytes.remaining()) {
            throw std::invalid_argument("invalid Bedrock NBT list type or length");
        }
        for (std::uint32_t i = 0; i < count; ++i) validateNbtTag(bytes, elementType, depth + 1);
        return;
    }
    case 10: { // Compound
        std::set<std::string_view> names;
        while (auto const memberType = bytes.little<std::uint8_t>()) {
            if (!names.insert(bytes.shortString()).second) {
                throw std::invalid_argument("duplicate Bedrock NBT compound field");
            }
            validateNbtTag(bytes, memberType, depth + 1);
        }
        return;
    }
    case 11: bytes.take(std::uint64_t{4} * readCount()); return; // IntArray
    case 12: bytes.take(std::uint64_t{8} * readCount()); return; // LongArray
    default: throw std::invalid_argument("unknown Bedrock NBT tag type");
    }
}

void validateCompoundNbt(std::span<std::uint8_t const> data) {
    CheckedBytes bytes(data);
    if (bytes.little<std::uint8_t>() != 10) throw std::invalid_argument("expected a Bedrock NBT compound");
    bytes.shortString(); // root name, generally empty
    validateNbtTag(bytes, 10, 0);
    if (bytes.remaining() != 0) throw std::invalid_argument("trailing bytes after Bedrock NBT compound");
}

constexpr std::uint64_t kMaxItemSlot = (std::numeric_limits<std::uint8_t>::max)();
constexpr std::uint16_t kMaxItemCount = (std::numeric_limits<std::uint8_t>::max)();
constexpr std::size_t kMaxItemsSectionBytes = 64u << 20; // bounds optional-section memory, not map/pack size

bool isItemId(std::string_view id) {
    auto const basic = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
    };
    if (auto const colon = id.find(':'); colon != std::string_view::npos) {
        if (colon == 0 || !std::ranges::all_of(id.substr(0, colon), basic)) return false;
        id.remove_prefix(colon + 1);
    }
    return !id.empty() && std::ranges::all_of(id, [&](char ch) { return basic(ch) || ch == '/'; });
}

void validateItemSlot(std::uint64_t slot) {
    if (slot > kMaxItemSlot) throw std::invalid_argument("SGPK container items require an explicit slot from 0 to 255");
}

void validateItem(std::uint64_t slot, std::string_view id, std::uint16_t count,
                  std::span<std::uint8_t const> data) {
    validateItemSlot(slot);
    if (!isItemId(id) || id == "air" || id == "minecraft:air" || id.size() > (std::numeric_limits<std::uint16_t>::max)()) {
        throw std::invalid_argument("invalid SGPK container item ID");
    }
    if (count == 0 || count > kMaxItemCount) throw std::invalid_argument("invalid SGPK container item count");
    if (!data.empty()) validateCompoundNbt(data);
}

// Hold the published Windows file against writes/replacement between preflight and Reader::open.
// The game serves pinned template revisions; readers may still open this same immutable file.
class TemplateReadGuard {
public:
    explicit TemplateReadGuard(fs::path const& path) {
#ifdef _WIN32
        mHandle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (mHandle == INVALID_HANDLE_VALUE) {
            auto const error = std::error_code(static_cast<int>(::GetLastError()), std::system_category());
            throw fs::filesystem_error("cannot open SGPK for reading", path, error);
        }
#else
        (void)path;
#endif
    }
    TemplateReadGuard(TemplateReadGuard const&) = delete;
    TemplateReadGuard& operator=(TemplateReadGuard const&) = delete;
    ~TemplateReadGuard() {
#ifdef _WIN32
        ::CloseHandle(mHandle);
#endif
    }

private:
#ifdef _WIN32
    HANDLE mHandle{INVALID_HANDLE_VALUE};
#endif
};

void readBytes(std::ifstream& file, std::span<std::uint8_t> bytes) {
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::invalid_argument("truncated SGPK header or section");
    }
}

std::vector<std::uint8_t> readOptionalSection(std::ifstream& file, std::uint64_t offset,
                                               unsigned storedSize, unsigned rawSize, std::uint32_t crc) {
    if (rawSize == 0 || storedSize == 0) throw std::invalid_argument("empty SGPK optional section");
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    std::vector<std::uint8_t> stored(storedSize);
    readBytes(file, stored);
    if (mz_crc32(0, stored.data(), stored.size()) != crc) {
        throw std::invalid_argument("SGPK optional section checksum mismatch");
    }
    std::vector<std::uint8_t> raw(rawSize);
    mz_stream stream{};
    if (mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
        throw std::runtime_error("cannot initialize SGPK optional section decompression");
    }
    stream.next_in = stored.data();
    stream.avail_in = storedSize;
    stream.next_out = raw.data();
    stream.avail_out = rawSize;
    auto const status = mz_inflate(&stream, MZ_FINISH);
    mz_inflateEnd(&stream);
    if (status != MZ_STREAM_END || stream.avail_in != 0 || stream.avail_out != 0) {
        throw std::invalid_argument("SGPK optional section compressed size does not match its declaration");
    }
    return raw;
}

void preflightEdition(CheckedBytes& bytes) {
    auto const edition = bytes.little<std::uint8_t>();
    if (edition == static_cast<std::uint8_t>(sgpk::Edition::Java)) {
        throw std::invalid_argument("Java SGPK templates cannot be placed in a Bedrock world");
    }
    auto const flags = bytes.little<std::uint8_t>();
    if (edition > static_cast<std::uint8_t>(sgpk::Edition::Bedrock) || (flags & ~0x03u) != 0u) {
        throw std::invalid_argument("invalid SGPK edition or flags");
    }
    if ((flags & 1u) != 0u && bytes.little<std::uint32_t>() == 0) {
        throw std::invalid_argument("SGPK edition version is zero; omit unknown versions");
    }
    if ((flags & 2u) != 0u) {
        auto const sourcePack = bytes.shortString();
        if (sourcePack.empty() || std::ranges::any_of(sourcePack, [](unsigned char ch) { return ch < 32 || ch == 127; })) {
            throw std::invalid_argument("invalid SGPK source pack");
        }
        // shortstring is defined as UTF-8. Strict JSON string serialization rejects malformed UTF-8,
        // while preserving valid non-ASCII foreign source names without treating them as an allowlist.
        static_cast<void>(nlohmann::json(std::string(sourcePack)).dump());
    }
}

void preflightItems(CheckedBytes& bytes) {
    auto const containers = bytes.little<std::uint32_t>();
    if (containers > bytes.remaining() / 5) throw std::invalid_argument("invalid SGPK container count");
    for (std::uint32_t c = 0; c < containers; ++c) {
        bytes.varint(); // cell is uint64 on the wire and in the Reader result
        auto const items = bytes.little<std::uint32_t>();
        if (items > kMaxItemSlot + 1 || items > bytes.remaining() / 8) {
            throw std::invalid_argument("invalid SGPK container item count");
        }
        for (std::uint32_t i = 0; i < items; ++i) {
            validateItemSlot(bytes.varint());
            bytes.shortString(); // ID
            bytes.take(4); // count + damage (u16 each)
            bytes.take(bytes.varint()); // native attachment length must not overflow the upstream cursor
        }
    }
}

// Before delegating to the unmodified upstream Reader, check only the v1.2 optional records that
// may truncate wire values or allocate from unchecked counts. Do not decompress core blocks twice.
void preflightOptionalSections(fs::path const& path, bool includeContainerItems) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::invalid_argument("cannot open SGPK for optional section validation");
    auto const fileLength = fs::file_size(path);
    std::array<std::uint8_t, sgpk::kHeaderSize> headerData{};
    readBytes(file, headerData);
    CheckedBytes header(headerData);
    if (!std::ranges::equal(header.take(4), sgpk::kMagic) || header.little<std::uint16_t>() != sgpk::kVersionMajor) {
        throw std::invalid_argument("expected SGPK format major 1");
    }
    header.take(2); // any minor version is acceptable; inspect actual section types
    if (header.little<std::uint32_t>() != sgpk::kHeaderSize) throw std::invalid_argument("invalid SGPK header size");
    header.take(4); // flags
    if (header.little<std::uint64_t>() != fileLength) throw std::invalid_argument("invalid SGPK file size");
    auto const sectionCount = header.little<std::uint32_t>();
    auto const tableEnd = sgpk::kHeaderSize + static_cast<std::uint64_t>(sectionCount) * sgpk::kSectionEntrySize;
    if (tableEnd > fileLength) throw std::invalid_argument("invalid SGPK section table size");
    header.take(20); // reserved and informational manifest coordinates
    auto const headerCrc = header.little<std::uint32_t>();
    constexpr std::size_t kHeaderCrcOffset = 48;
    std::fill_n(headerData.begin() + kHeaderCrcOffset, 4, std::uint8_t{});
    if (mz_crc32(0, headerData.data(), 60) != headerCrc) throw std::invalid_argument("SGPK header checksum mismatch");

    bool haveEdition = false;
    bool haveItems = false;
    for (std::uint32_t index = 0; index < sectionCount; ++index) {
        auto const entryPos = sgpk::kHeaderSize + static_cast<std::uint64_t>(index) * sgpk::kSectionEntrySize;
        std::array<std::uint8_t, sgpk::kSectionEntrySize> entryData{};
        readBytes(file, entryData);
        CheckedBytes entry(entryData);
        auto const type = static_cast<sgpk::SectionType>(entry.little<std::uint32_t>());
        if (type != sgpk::SectionType::Edition && type != sgpk::SectionType::Items) continue;
        bool& seen = type == sgpk::SectionType::Edition ? haveEdition : haveItems;
        if (std::exchange(seen, true)) throw std::invalid_argument("duplicate SGPK optional section");
        entry.take(4); // flags
        auto const offset = entry.little<std::uint64_t>();
        auto const stored = entry.little<std::uint64_t>();
        auto const raw = entry.little<std::uint64_t>();
        auto const crc = entry.little<std::uint32_t>();
        constexpr auto maxOffset = static_cast<std::uint64_t>((std::numeric_limits<std::streamoff>::max)());
        if (offset < tableEnd || offset > fileLength || offset > maxOffset || stored > fileLength - offset) {
            throw std::invalid_argument("SGPK optional section exceeds file bounds");
        }
        // Edition is one 2-byte header + optional u32 + optional short string. Cap stored data too,
        // allowing redundant valid deflate overhead; upstream inflates Items even with its mask off.
        auto const rawLimit = type == sgpk::SectionType::Edition
                                  ? 8u + (std::numeric_limits<std::uint16_t>::max)() : kMaxItemsSectionBytes;
        if (raw > rawLimit || stored > rawLimit + (64u << 10)) {
            throw std::invalid_argument("SGPK optional section exceeds the BedrockOps size limit");
        }
        if (type == sgpk::SectionType::Items && !includeContainerItems) continue;
        auto const data = readOptionalSection(file, offset, static_cast<unsigned>(stored), static_cast<unsigned>(raw), crc);
        CheckedBytes bytes(data);
        if (type == sgpk::SectionType::Edition) preflightEdition(bytes);
        else preflightItems(bytes);
        if (bytes.remaining() != 0) throw std::invalid_argument("unexpected data after SGPK optional section record");
        file.seekg(static_cast<std::streamoff>(entryPos + sgpk::kSectionEntrySize), std::ios::beg);
    }
}

TemplateBlockPos fromZyx(std::size_t cell, int sizeY, int sizeZ) noexcept {
    auto const sy = static_cast<std::size_t>(sizeY);
    auto const sz = static_cast<std::size_t>(sizeZ);
    auto const xy = cell / sz;
    return {static_cast<int>(xy / sy), static_cast<int>(xy % sy), static_cast<int>(cell % sz)};
}

MacroTileCoord tileAt(TemplateBlockPos p) noexcept {
    return {p.x / kArenaMacroTileSize, p.z / kArenaMacroTileSize, p.y / kArenaMacroTileSize};
}

bool isAirBlock(std::string_view name) noexcept {
    return name == "minecraft:air" || name == "air";
}

bool isVanillaContainer(std::string_view name) noexcept {
    constexpr std::string_view ns = "minecraft:";
    if (name.starts_with(ns)) {
        name.remove_prefix(ns.size());
    } else if (name.contains(':')) {
        return false;
    }
    // Include Bedrock variant IDs. This is a vanilla palette-name index, not a scan of
    // live inventories; cleanup must still check for a BlockActor and Container.
    if (name.ends_with("_shulker_box") || name.ends_with("_shelf") || name.ends_with("_copper_chest")) {
        return true;
    }
    constexpr std::string_view names[]{
        "chest", "trapped_chest", "copper_chest", "barrel", "shulker_box", "hopper", "dispenser", "dropper",
        "furnace", "lit_furnace", "blast_furnace", "lit_blast_furnace", "smoker", "lit_smoker",
        "brewing_stand", "chiseled_bookshelf", "decorated_pot", "crafter", "jukebox", "campfire", "soul_campfire",
    };
    return std::ranges::find(names, name) != std::end(names);
}

// Only one writer at a time may use a given .tmp name in this process. Readers open the final file independently.
std::mutex& saveMutex() {
    static std::mutex mutex;
    return mutex;
}

struct TempFile {
    fs::path path;
    bool committed{};
    ~TempFile() {
        if (!committed) {
            std::error_code error;
            fs::remove(path, error);
        }
    }
};

void replaceFile(fs::path const& from, fs::path const& to) {
#ifdef _WIN32
    if (!::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        auto const error = std::error_code(static_cast<int>(::GetLastError()), std::system_category());
        throw fs::filesystem_error("cannot replace SGPK file", from, to, error);
    }
#else
    fs::rename(from, to);
#endif
}

void validateContainers(sgpk::StructureInput const& input, std::size_t volume) {
    std::set<std::uint64_t> cells;
    std::size_t bytes = 4; // section's u32 container count
    auto const add = [&bytes](std::size_t size) {
        if (size > kMaxItemsSectionBytes - bytes) throw std::invalid_argument("SGPK Items section exceeds 64 MiB");
        bytes += size;
    };
    auto const varintBytes = [](std::uint64_t value) {
        std::size_t size = 1;
        while ((value >>= 7) != 0) ++size;
        return size;
    };
    for (auto const& container : input.containers) {
        if (container.cell >= volume || !cells.insert(container.cell).second) {
            throw std::invalid_argument("SGPK has an out-of-bounds or duplicate container position");
        }
        if (container.items.size() > kMaxItemSlot + 1) throw std::invalid_argument("invalid SGPK container item count");
        add(varintBytes(container.cell) + 4);
        std::array<bool, kMaxItemSlot + 1> slots{};
        for (auto const& item : container.items) {
            add(varintBytes(item.slot) + 6 + varintBytes(item.data.size()));
            add(item.id.size());
            add(item.data.size());
            validateItem(item.slot, item.id, item.count, item.data);
            if (std::exchange(slots[item.slot], true)) throw std::invalid_argument("duplicate SGPK container item slot");
        }
    }
}

void validateForSave(sgpk::StructureInput const& input) {
    auto const volume = checkedVolume(input.size);
    constexpr auto maxShort = (std::numeric_limits<std::uint16_t>::max)();
    constexpr auto minInt = (std::numeric_limits<std::int32_t>::min)();
    constexpr auto maxInt = (std::numeric_limits<std::int32_t>::max)();
    if (input.grid.size() != volume || input.palette.empty() || input.palette.size() > maxShort
        || input.name.size() > maxShort) {
        throw std::invalid_argument("SGPK structure grid, palette or name is invalid");
    }
    for (std::size_t axis = 0; axis < 3; ++axis) {
        auto const end = static_cast<std::int64_t>(input.min[axis]) + input.size[axis];
        // The upstream chunk encoder uses signed 32-bit base/extent arithmetic and floorDiv16.
        if (input.min[axis] < minInt + sgpk::kChunkSize || input.size[axis] > maxInt - sgpk::kChunkSize
            || end > maxInt) {
            throw std::invalid_argument("SGPK structure origin or extent exceeds encoder range");
        }
    }
    for (auto const& item : input.palette) {
        if (item.name.empty() || item.name.size() > maxShort || item.states.size() > maxShort) {
            throw std::invalid_argument("invalid SGPK palette item name or state count");
        }
        for (auto const& state : item.states) {
            if (state.key.size() > maxShort || state.value.size() > maxShort) {
                throw std::invalid_argument("SGPK palette state exceeds the wire format length");
            }
        }
    }
    for (auto const id : input.grid) {
        if (id < -1 || (id >= 0 && static_cast<std::size_t>(id) >= input.palette.size())) {
            throw std::invalid_argument("SGPK structure has an invalid grid palette ID");
        }
    }
    constexpr auto maxCount = (std::numeric_limits<std::uint32_t>::max)();
    if (input.liquids.size() > maxCount || input.blockEntities.size() > maxCount) {
        throw std::invalid_argument("SGPK auxiliary entry count exceeds the wire format limit");
    }
    // sgpk::writeSgpk checks auxiliary cell/palette bounds; no duplicate BE writes at one position.
    std::set<std::uint64_t> entityCells;
    for (auto const& entity : input.blockEntities) {
        if (!entityCells.insert(entity.cell).second) throw std::invalid_argument("duplicate SGPK block entity position");
    }
    validateContainers(input, volume);
}

} // namespace

std::shared_ptr<CompactBuildPlan const>
loadAndCompileBuildPlan(fs::path const& sgpkPath, std::string* outError) {
    return loadAndCompileBuildPlan(sgpkPath, true, outError);
}

std::shared_ptr<CompactBuildPlan const>
loadAndCompileBuildPlan(fs::path const& sgpkPath, bool includeContainerItems, std::string* outError) {
    setError(outError, {});
    try {
        if (!isSgpkPath(sgpkPath) || !fs::is_regular_file(sgpkPath)) {
            throw std::invalid_argument("expected a regular .sgpk template file");
        }
        sgpk::Reader reader;
        {
            TemplateReadGuard guard(sgpkPath);
            preflightOptionalSections(sgpkPath, includeContainerItems);
            if (auto error = reader.open(sgpkPath, sgpk::ReadOptions{.mask = templateContentMask(includeContainerItems)});
                !error.ok()) {
                setError(outError, std::move(error.message));
                return nullptr;
            }
        }
        if (reader.structureCount() != 1) {
            throw std::invalid_argument("an arena template SGPK must contain exactly one structure");
        }
        if (reader.edition(0) == sgpk::Edition::Java) {
            throw std::invalid_argument("Java SGPK templates cannot be placed in a Bedrock world");
        }
        auto const info = reader.structure(0);
        auto const volume = checkedVolume(info.size);
        if (info.cells > volume) {
            throw std::invalid_argument("SGPK declared non-default cell count exceeds structure volume");
        }
        auto plan = std::make_shared<CompactBuildPlan>();
        plan->sizeX = info.size[0];
        plan->sizeY = info.size[1];
        plan->sizeZ = info.size[2];
        plan->edition = reader.edition(0);
        plan->editionVersion = reader.editionVersion(0);
        plan->sourcePack = reader.sourcePack(0);
        plan->contentMask = reader.contentMask();
        plan->includeContainerItems = includeContainerItems;
        std::vector<bool> airByPaletteId;
        std::vector<bool> containerByPaletteId;
        for (std::size_t id = 0; auto const* item = reader.paletteItem(0, id); ++id) {
            if (item->name.empty() || id >= (std::numeric_limits<std::uint16_t>::max)()) {
                throw std::invalid_argument("invalid arena SGPK palette");
            }
            plan->palette.push_back(*item);
            airByPaletteId.push_back(id == 0 || isAirBlock(item->name));
            containerByPaletteId.push_back(isVanillaContainer(item->name));
        }
        if (plan->palette.empty()) {
            throw std::invalid_argument("SGPK structure palette is empty");
        }
        std::vector<std::int32_t> grid;
        if (auto error = reader.decode(0, grid); !error.ok()) {
            setError(outError, std::move(error.message));
            return nullptr;
        }
        if (grid.size() != volume) {
            throw std::invalid_argument("decoded SGPK grid dimensions do not match manifest");
        }

        std::map<MacroTileCoord, MacroTilePlan> tiles;
        auto const getTile = [&tiles](TemplateBlockPos point) -> MacroTilePlan& {
            auto const coord = tileAt(point);
            return tiles.try_emplace(coord, MacroTilePlan{coord, {}, {}, {}, {}}).first->second;
        };
        for (int x = 0; x < plan->sizeX; ++x) {
            for (int y = 0; y < plan->sizeY; ++y) {
                auto const row = zyxIndex(x, y, 0, plan->sizeY, plan->sizeZ);
                MacroTilePlan* tile = nullptr;
                int lastTileZ = -1;
                for (int z = 0; z < plan->sizeZ; ++z) {
                    auto const id = grid[row + static_cast<std::size_t>(z)];
                    if (id == -1) {
                        continue;
                    }
                    if (id < 0 || static_cast<std::size_t>(id) >= plan->palette.size()) {
                        throw std::invalid_argument("SGPK grid references an invalid palette ID");
                    }
                    auto const index = static_cast<std::size_t>(id);
                    if (airByPaletteId[index]) {
                        continue;
                    }
                    if (int const tz = z / kArenaMacroTileSize; tz != lastTileZ) {
                        lastTileZ = tz;
                        tile = &getTile({x, y, z});
                    }
                    tile->blocks.push_back({x, y, z, static_cast<std::uint32_t>(id)});
                    if (containerByPaletteId[index]) {
                        plan->containerRelPositions.push_back({x, y, z});
                    }
                    ++plan->totalNonAirBlocks;
                }
            }
        }
        // An otherwise-air tile can still contain an auxiliary layer record; never drop those payloads.
        for (std::size_t i = 0; i < reader.liquidCount(0); ++i) {
            auto const liquid = reader.liquidAt(0, i);
            if (liquid.cell >= volume || liquid.paletteId >= plan->palette.size()) {
                throw std::invalid_argument("SGPK liquid references an invalid cell or palette ID");
            }
            if (!airByPaletteId[liquid.paletteId]) {
                auto const point = fromZyx(liquid.cell, plan->sizeY, plan->sizeZ);
                getTile(point).liquids.push_back({point.x, point.y, point.z, liquid.paletteId});
            }
        }
        std::set<std::uint64_t> entityCells;
        for (std::size_t i = 0; i < reader.blockEntityCount(0); ++i) {
            auto const entity = reader.blockEntityAt(0, i);
            if (entity.cell >= volume || !entityCells.insert(entity.cell).second) {
                throw std::invalid_argument("SGPK has an out-of-bounds or duplicate block entity position");
            }
            auto const point = fromZyx(static_cast<std::size_t>(entity.cell), plan->sizeY, plan->sizeZ);
            getTile(point).blockEntities.push_back({point.x, point.y, point.z, {entity.nbt.begin(), entity.nbt.end()}});
        }
        std::set<std::uint64_t> containerCells;
        for (std::size_t i = 0; i < reader.containerCount(0); ++i) {
            auto const* container = reader.containerAt(0, i);
            if (container == nullptr || container->cell >= volume || !containerCells.insert(container->cell).second) {
                throw std::invalid_argument("SGPK has an out-of-bounds or duplicate container position");
            }
            std::array<bool, kMaxItemSlot + 1> slots{};
            for (auto const& item : container->items) {
                validateItem(item.slot, item.id, item.count, item.data);
                if (std::exchange(slots[item.slot], true)) throw std::invalid_argument("duplicate SGPK container item slot");
            }
            auto const point = fromZyx(static_cast<std::size_t>(container->cell), plan->sizeY, plan->sizeZ);
            getTile(point).containers.push_back({point.x, point.y, point.z, container->items});
            plan->containerRelPositions.push_back(point);
        }
        std::ranges::sort(plan->containerRelPositions);
        auto const duplicates = std::ranges::unique(plan->containerRelPositions);
        plan->containerRelPositions.erase(duplicates.begin(), duplicates.end());
        plan->macroTiles.reserve(tiles.size());
        auto const position = [](auto const& entry) { return TemplateBlockPos{entry.dx, entry.dy, entry.dz}; };
        for (auto& [coord, tile] : tiles) {
            std::ranges::sort(tile.blockEntities, {}, position);
            std::ranges::sort(tile.containers, {}, position);
            plan->macroTiles.push_back(std::move(tile));
        }
        return plan;
    } catch (std::exception const& ex) {
        setError(outError, ex.what());
        return nullptr;
    }
}

bool saveTemplateSgpk(fs::path const& sgpkPath, sgpk::StructureInput const& input, std::string* outError) {
    try {
        return saveTemplateSgpk(sgpkPath, input, true, outError);
    } catch (std::exception const& ex) {
        setError(outError, ex.what());
        return false;
    }
}

bool saveTemplateSgpk(fs::path const& sgpkPath, sgpk::StructureInput input, bool includeContainerItems,
                      std::string* outError) {
    setError(outError, {});
    try {
        if (!isSgpkPath(sgpkPath)) {
            throw std::invalid_argument("expected a .sgpk destination path");
        }
        if (input.edition != sgpk::Edition::Unknown && input.edition != sgpk::Edition::Bedrock) {
            throw std::invalid_argument("cannot export a non-Bedrock SGPK template as Bedrock");
        }
        input.edition = sgpk::Edition::Bedrock;
        input.sourcePack = "BedrockOps";
        // The upstream writer encodes extras before masking them, so omit excluded data at source too.
        if (!includeContainerItems) input.containers.clear();
        validateForSave(input);
        std::lock_guard lock(saveMutex());
        if (auto const parent = sgpkPath.parent_path(); !parent.empty()) {
            fs::create_directories(parent);
        }
        auto const tmpPath = fs::path(sgpkPath).concat(".tmp");
        // Never follow a stale temp-file symlink (or truncate its target). Refuse directories too.
        auto const type = fs::symlink_status(tmpPath).type();
        if (type != fs::file_type::not_found && type != fs::file_type::regular) {
            throw std::invalid_argument("SGPK temporary path is not a regular file");
        }
        if (type == fs::file_type::regular) {
            fs::remove(tmpPath);
        }
        TempFile temp{tmpPath};
        std::size_t written{};
        sgpk::WriteOptions const options{.packTarget = 1u << 20, .mask = templateContentMask(includeContainerItems)};
        auto error = sgpk::writeSgpk(temp.path, std::span{&input, std::size_t{1}}, options, &written);
        if (!error.ok()) {
            setError(outError, std::move(error.message));
            return false;
        }
        if (fs::file_size(temp.path) != written) {
            throw std::runtime_error("SGPK temporary file is incomplete");
        }
        replaceFile(temp.path, sgpkPath);
        temp.committed = true;
        return true;
    } catch (std::exception const& ex) {
        setError(outError, ex.what());
        return false;
    }
}

TemplatePlanCache::FileStamp TemplatePlanCache::statFile(fs::path const& path) {
    return {fs::last_write_time(path), fs::file_size(path)};
}

std::shared_ptr<CompactBuildPlan const>
TemplatePlanCache::getOrLoad(std::string_view templateId, fs::path const& sgpkPath, std::string* outError) {
    return getOrLoad(templateId, sgpkPath, true, outError);
}

std::shared_ptr<CompactBuildPlan const> TemplatePlanCache::getOrLoad(
    std::string_view templateId, fs::path const& sgpkPath, bool includeContainerItems, std::string* outError
) {
    setError(outError, {});
    try {
        if (mCapacity == 0) {
            return loadAndCompileBuildPlan(sgpkPath, includeContainerItems, outError);
        }
        std::string key(templateId);
        key.push_back(includeContainerItems ? '1' : '0');
        auto const path = fs::absolute(sgpkPath).lexically_normal();
        for (int attempt = 0; attempt < 2; ++attempt) {
            FileStamp stamp;
            std::uint64_t generation{};
            {
                std::lock_guard lock(mMutex);
                auto const it = mById.find(key);
                try {
                    stamp = statFile(path);
                } catch (fs::filesystem_error const&) {
                    if (it != mById.end() && it->second->path == path) {
                        mLru.erase(it->second);
                        mById.erase(it);
                    }
                    throw;
                }
                if (it != mById.end()) {
                    if (it->second->path == path && it->second->stamp == stamp) {
                        mLru.splice(mLru.begin(), mLru, it->second);
                        return mLru.front().plan;
                    }
                    mLru.erase(it->second);
                    mById.erase(it);
                }
                generation = mGeneration;
            }

            // A cache miss must not hold the mutex across SGPK disk reads, decompression or compilation.
            auto plan = loadAndCompileBuildPlan(path, includeContainerItems, outError);
            std::lock_guard lock(mMutex);
            if (!(statFile(path) == stamp)) {
                setError(outError, {});
                continue; // file was replaced during the read; retry once with the new stamp
            }
            if (!plan || generation != mGeneration) {
                return plan;
            }
            if (auto const it = mById.find(key); it != mById.end()) {
                if (it->second->path == path && it->second->stamp == stamp) {
                    mLru.splice(mLru.begin(), mLru, it->second);
                    return mLru.front().plan;
                }
                return plan; // another thread has already cached this ID from a different path
            }
            mLru.push_front({key, path, stamp, plan});
            try {
                mById.emplace(mLru.front().cacheKey, mLru.begin());
            } catch (...) {
                mLru.pop_front();
                throw;
            }
            if (mLru.size() > mCapacity) {
                mById.erase(mLru.back().cacheKey);
                mLru.pop_back();
            }
            return plan;
        }
        setError(outError, "SGPK file changed repeatedly while loading the template");
        return nullptr;
    } catch (std::exception const& ex) {
        setError(outError, ex.what());
        return nullptr;
    }
}

void TemplatePlanCache::clear() {
    std::lock_guard lock(mMutex);
    ++mGeneration;
    mById.clear();
    mLru.clear();
}

std::size_t TemplatePlanCache::size() const {
    std::lock_guard lock(mMutex);
    return mLru.size();
}

} // namespace gamemod_tacz
