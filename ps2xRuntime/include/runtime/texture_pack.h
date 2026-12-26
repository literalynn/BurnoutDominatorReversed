#pragma once

#include <array>
#include <bitset>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ps2x
{
    // Texture packs in the format of PCSX2's: a folder of .dds images, each named after the texture it replaces,
    // <hash of its texels>-<hash of its palette>-<format and size>[-mipN].dds. Both engines ask here.
    // shortcut: whole textures with a palette alone, all that Burnout's pack holds. The rest has other names (no
    // palette, a TEXA, a region).
    struct TexturePackKey
    {
        uint64_t texture = 0; // XXH3 of the texture's 256-byte GS blocks, line by line; of its indices, a byte each,
                              // where it is smaller than a block or shares its words (PSMT8H, PSMT4HL, PSMT4HH)
        uint64_t palette = 0; // XXH3 of its 16 or 256 colours (32 bits each)
        uint32_t bits = 0;    // PSM | TW << 6 | TH << 10
        bool operator==(const TexturePackKey &) const = default;
    };

    struct TexturePackImage
    {
        enum class Format
        {
            BC1,
            BC3,
            BC7,
            RGBA8,
            BGRA8
        };
        struct Level
        {
            uint32_t width, height;
            size_t offset, size;
        };
        static constexpr size_t kMostLevels = 8;
        Format format = Format::BC3;
        std::vector<Level> levels; // each half the one before
        std::vector<uint8_t> data; // alpha as on the GS: 0x80 is opaque
    };

    // Where the mods are; none before the program says so. Both engines take them from there when they start.
    std::filesystem::path &modsFolder();

    uint64_t xxh3(const void *data, size_t size); // of 16 bytes or more

    // Reads one file into image (a level more when it already has some). Files come from the Internet: every size
    // is checked against the file's.
    bool readDds(const std::filesystem::path &file, TexturePackImage &image);
    // Halves the last level down to 4 pixels: without them an image shimmers wherever it is drawn smaller than it is.
    void makeLevels(TexturePackImage &image);

    // The names are read once; the images when a texture first needs them, on a thread of their own.
    class TexturePack
    {
    public:
        struct Entry
        {
            std::array<std::filesystem::path, 7> levels; // [0], then -mip1 to -mip6
            bool requested = false, unusable = false;    // the caller's: load() was called; it gave nothing
        };

        // Every mod that is on: the folders in this one, but those with a file named "off" or whose name starts with a
        // dot. The last one in alphabetical order wins.
        explicit TexturePack(const std::filesystem::path &mods);
        ~TexturePack();
        size_t size() const { return entries.size(); }
        // Whether there are images for textures of this format and size: the others need no hash.
        bool has(uint32_t bits) const { return wanted[bits & 0x3fff]; }
        Entry *find(const TexturePackKey &key);

        void load(Entry &entry);
        // The next image read, if any; none in it when its file is unusable.
        struct Loaded
        {
            Entry *entry = nullptr;
            std::unique_ptr<TexturePackImage> image;
        };
        Loaded takeLoaded();

    private:
        struct KeyHash
        {
            size_t operator()(const TexturePackKey &key) const { return size_t(key.texture ^ key.palette * 31 ^ key.bits); }
        };
        void run();

        std::unordered_map<TexturePackKey, Entry, KeyHash> entries;
        std::bitset<1 << 14> wanted;
        std::thread loader;
        std::mutex mutex;
        std::condition_variable wake;
        std::vector<Entry *> requests; // the latest first: what the game shows now
        std::vector<Loaded> loaded;
        bool stop = false;
    };
}
