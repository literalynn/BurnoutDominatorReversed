#include "runtime/texture_pack.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace ps2x
{
    namespace texture_pack
    {
        // XXH3, 64 bits, seed 0, default secret, written from its specification (Yann Collet, BSD-2-Clause).
        constexpr uint8_t kSecret[192] = {
            0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c, 0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb,
            0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f, 0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
            0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c, 0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb,
            0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3, 0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
            0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d, 0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31,
            0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64, 0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
            0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e, 0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc,
            0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce, 0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e};
        constexpr uint64_t P32_1 = 0x9E3779B1u, P32_2 = 0x85EBCA77u, P32_3 = 0xC2B2AE3Du;
        constexpr uint64_t P64_1 = 0x9E3779B185EBCA87ull, P64_2 = 0xC2B2AE3D27D4EB4Full, P64_3 = 0x165667B19E3779F9ull,
                           P64_4 = 0x85EBCA77C2B2AE63ull, P64_5 = 0x27D4EB2F165667C5ull;

        uint32_t le32(const uint8_t *p)
        {
            uint32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }
        uint64_t le64(const uint8_t *p)
        {
            uint64_t v;
            std::memcpy(&v, p, 8);
            return v;
        }
        uint64_t foldedProduct(uint64_t a, uint64_t b)
        {
#if defined(_MSC_VER) && !defined(__clang__)
            uint64_t high;
            const uint64_t low = _umul128(a, b, &high);
            return low ^ high;
#else
            const unsigned __int128 product = static_cast<unsigned __int128>(a) * b;
            return uint64_t(product) ^ uint64_t(product >> 64);
#endif
        }
        uint64_t rotate(uint64_t v, int n) { return v << n | v >> (64 - n); }
        uint64_t avalanche(uint64_t h)
        {
            h ^= h >> 37;
            h *= 0x165667919E3779F9ull;
            return h ^ h >> 32;
        }
        uint64_t mix16(const uint8_t *p, const uint8_t *secret)
        {
            return foldedProduct(le64(p) ^ le64(secret), le64(p + 8) ^ le64(secret + 8));
        }
        void accumulate(uint64_t (&acc)[8], const uint8_t *p, const uint8_t *secret)
        {
            for (int i = 0; i < 8; ++i)
            {
                const uint64_t value = le64(p + 8 * i), key = value ^ le64(secret + 8 * i);
                acc[i ^ 1] += value;
                acc[i] += (key & 0xffffffffu) * (key >> 32);
            }
        }

        // Of a texture's or palette's sizes: 16 bytes or more.
        uint64_t hash(const uint8_t *p, size_t size)
        {
            if (size <= 16)
            {
                const uint64_t low = le64(p) ^ (le64(kSecret + 24) ^ le64(kSecret + 32));
                const uint64_t high = le64(p + size - 8) ^ (le64(kSecret + 40) ^ le64(kSecret + 48));
                uint64_t swapped = 0;
                for (int i = 0; i < 8; ++i)
                    swapped |= (low >> 8 * i & 0xff) << (56 - 8 * i);
                return avalanche(size + swapped + high + foldedProduct(low, high));
            }
            if (size <= 128)
            {
                uint64_t acc = size * P64_1;
                for (size_t i = (size - 1) / 32 + 1; i--;)
                    acc += mix16(p + 16 * i, kSecret + 32 * i) + mix16(p + size - 16 * (i + 1), kSecret + 32 * i + 16);
                return avalanche(acc);
            }
            if (size <= 240)
            {
                uint64_t acc = size * P64_1;
                for (size_t i = 0; i < 8; ++i)
                    acc += mix16(p + 16 * i, kSecret + 16 * i);
                acc = avalanche(acc);
                for (size_t i = 8; i < size / 16; ++i)
                    acc += mix16(p + 16 * i, kSecret + 16 * (i - 8) + 3);
                return avalanche(acc + mix16(p + size - 16, kSecret + 136 - 17));
            }
            uint64_t acc[8] = {P32_3, P64_1, P64_2, P64_3, P64_4, P32_2, P64_5, P32_1};
            const size_t blocks = (size - 1) / 1024;
            for (size_t block = 0; block <= blocks; ++block)
            {
                const uint8_t *at = p + block * 1024;
                const size_t stripes = block < blocks ? 16 : (size - 1 - block * 1024) / 64;
                for (size_t i = 0; i < stripes; ++i)
                    accumulate(acc, at + 64 * i, kSecret + 8 * i);
                if (block < blocks)
                    for (int i = 0; i < 8; ++i)
                        acc[i] = (acc[i] ^ acc[i] >> 47 ^ le64(kSecret + 128 + 8 * i)) * P32_1;
            }
            accumulate(acc, p + size - 64, kSecret + 192 - 64 - 7);
            uint64_t result = size * P64_1;
            for (int i = 0; i < 4; ++i)
                result += foldedProduct(acc[2 * i] ^ le64(kSecret + 11 + 16 * i), acc[2 * i + 1] ^ le64(kSecret + 19 + 16 * i));
            return avalanche(result);
        }

        using Format = TexturePackImage::Format;
        size_t levelSize(Format format, uint32_t width, uint32_t height)
        {
            const size_t blocks = size_t((width + 3) / 4) * ((height + 3) / 4);
            return format == Format::BC1                             ? blocks * 8
                   : format == Format::BC3 || format == Format::BC7 ? blocks * 16
                                                                     : size_t(width) * height * 4;
        }

        // The DDS format as one of ours: legacy FourCC, DX10 or 32-bit masks.
        bool ddsFormat(const uint8_t *header, size_t size, Format &format, size_t &start)
        {
            const uint32_t flags = le32(header + 80), code = le32(header + 84);
            const auto fourcc = [](const char *name) { return le32(reinterpret_cast<const uint8_t *>(name)); };
            start = 128;
            if (flags & 4)
            {
                uint32_t dxgi = code == fourcc("DXT1") ? 71 : code == fourcc("DXT5") ? 77 : 0;
                if (code == fourcc("DX10") && size >= 148)
                {
                    dxgi = le32(header + 128);
                    start = 148;
                }
                switch (dxgi)
                {
                case 71: case 72: format = Format::BC1; return true;
                case 77: case 78: format = Format::BC3; return true;
                case 98: case 99: format = Format::BC7; return true;
                case 28: case 29: format = Format::RGBA8; return true;
                case 87: case 91: format = Format::BGRA8; return true;
                }
                return false;
            }
            if (le32(header + 88) != 32 || le32(header + 104) != 0xff000000u)
                return false;
            format = le32(header + 92) == 0xff ? Format::RGBA8 : Format::BGRA8;
            return le32(header + 92) == 0xff || le32(header + 92) == 0xff0000;
        }

        void from565(uint32_t c, int *bgra)
        {
            bgra[2] = int(c >> 11 & 31) * 255 / 31;
            bgra[1] = int(c >> 5 & 63) * 255 / 63;
            bgra[0] = int(c & 31) * 255 / 31;
        }

        // A BC3 level's pixels, BGRA.
        std::vector<uint32_t> decodeBc3(const uint8_t *block, uint32_t width, uint32_t height)
        {
            std::vector<uint32_t> pixels(size_t(width) * height);
            for (uint32_t y = 0; y < height; y += 4)
                for (uint32_t x = 0; x < width; x += 4, block += 16)
                {
                    const uint32_t a0 = block[0], a1 = block[1], ends = le32(block + 8), steps = a0 > a1 ? 7 : 5;
                    uint32_t alpha[8] = {a0, a1, 0, 0, 0, 0, 0, 255}, colour[4];
                    for (uint32_t i = 1; i < steps; ++i)
                        alpha[i + 1] = ((steps - i) * a0 + i * a1) / steps;
                    int c[4][3];
                    from565(ends & 0xffff, c[0]);
                    from565(ends >> 16, c[1]);
                    for (int k = 0; k < 3; ++k)
                    {
                        c[2][k] = (2 * c[0][k] + c[1][k]) / 3;
                        c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
                    }
                    for (int i = 0; i < 4; ++i)
                        colour[i] = uint32_t(c[i][0]) | uint32_t(c[i][1]) << 8 | uint32_t(c[i][2]) << 16;
                    const uint64_t alphas = le64(block) >> 16;
                    const uint32_t colours = le32(block + 12);
                    for (uint32_t i = 0; i < 16; ++i)
                        if (x + i % 4 < width && y + i / 4 < height)
                            pixels[size_t(y + i / 4) * width + x + i % 4] = colour[colours >> 2 * i & 3] | alpha[alphas >> 3 * i & 7] << 24;
                }
            return pixels;
        }

        // 16 pixels as a BC3 block: colours between the corners of the box around them, a little smaller; alphas between
        // the largest and the smallest.
        void encodeBc3(const uint32_t *tile, uint8_t *out)
        {
            int low[4] = {255, 255, 255, 255}, high[4] = {};
            for (int i = 0; i < 16; ++i)
                for (int k = 0; k < 4; ++k)
                {
                    const int value = int(tile[i] >> (8 * k) & 255);
                    low[k] = std::min(low[k], value);
                    high[k] = std::max(high[k], value);
                }
            uint64_t alphas = 0;
            const int range = high[3] - low[3];
            for (int i = 0; i < 16 && range; ++i)
            {
                const int step = ((int(tile[i] >> 24) - low[3]) * 14 + range) / (2 * range);
                alphas |= uint64_t(step == 7 ? 0 : step == 0 ? 1 : 8 - step) << (3 * i);
            }
            alphas = alphas << 16 | uint64_t(low[3]) << 8 | uint64_t(high[3]);
            for (int k = 0; k < 3; ++k)
            {
                const int inset = (high[k] - low[k]) / 16;
                low[k] += inset;
                high[k] -= inset;
            }
            // A colour that falls where the widest one rises goes the other way along the box: red and blue, not two purples.
            const auto value = [&](int i, int k) { return int(tile[i] >> (8 * k) & 255); };
            int widest = 0, sum[3] = {};
            for (int k = 0; k < 3; ++k)
            {
                if (high[k] - low[k] > high[widest] - low[widest])
                    widest = k;
                for (int i = 0; i < 16; ++i)
                    sum[k] += value(i, k);
            }
            for (int k = 0; k < 3; ++k)
            {
                int together = 0;
                for (int i = 0; i < 16; ++i)
                    together += (value(i, k) * 16 - sum[k]) * (value(i, widest) * 16 - sum[widest]);
                if (together < 0)
                    std::swap(low[k], high[k]);
            }
            const auto to565 = [](const int *c) {
                return uint32_t((c[2] * 31 + 127) / 255) << 11 | uint32_t((c[1] * 63 + 127) / 255) << 5 | uint32_t((c[0] * 31 + 127) / 255);
            };
            const uint32_t ends = to565(high) | to565(low) << 16;
            int first[3], last[3], length = 0;
            from565(ends & 0xffff, first);
            from565(ends >> 16, last);
            for (int k = 0; k < 3; ++k)
                length += (first[k] - last[k]) * (first[k] - last[k]);
            uint32_t colours = 0;
            for (int i = 0; i < 16 && length; ++i)
            {
                int along = 0;
                for (int k = 0; k < 3; ++k)
                    along += (int(tile[i] >> (8 * k) & 255) - last[k]) * (first[k] - last[k]);
                constexpr uint32_t kOrder[4] = {1, 3, 2, 0};
                colours |= kOrder[std::clamp((along * 6 + length) / (2 * length), 0, 3)] << (2 * i);
            }
            std::memcpy(out, &alphas, 8);
            std::memcpy(out + 8, &ends, 4);
            std::memcpy(out + 12, &colours, 4);
        }

        // Names of Burnout Dominator's pack that are not pictures: the grey ramps, of 256 and 16 colours, through
        // which the game copies a sky's or a reflection's indices (a replacement would change the indices), and
        // textures of nothing but zeros, read before the game had drawn them.
        bool isPicture(const TexturePackKey &key)
        {
            return key.palette != 0x94e30d971b37f631 && key.palette != 0x573cb2eb2c5da29f && key.texture != 0x620797930ab0991a &&
                   key.texture != 0x93d76fe148c689ba && key.texture != 0xb7ce04b81707a4d0;
        }

        // Neither path::string(), which throws for a name that the system's code page lacks, nor u8string(), for half a
        // pair of UTF-16.
        std::string ascii(const std::filesystem::path &name)
        {
            std::string text;
            for (const auto c : name.native())
                text += c > 0 && c < 128 ? char(c) : '?';
            return text;
        }

        std::filesystem::path lower(const std::filesystem::path &name)
        {
            auto text = name.native();
            for (auto &c : text)
                if (c >= 'A' && c <= 'Z')
                    c += 'a' - 'A';
            return text;
        }

        // <16 hex>-<16 hex>-<8 hex>[-mipN]: PCSX2 writes the hashes without leading zeros.
        bool parseName(const std::string &name, TexturePackKey &key, unsigned &mip)
        {
            unsigned long long texture = 0, palette = 0;
            unsigned bits = 0;
            int used = 0;
            mip = 0;
            if (std::sscanf(name.c_str(), "%16llx-%16llx-%8x%n", &texture, &palette, &bits, &used) != 3)
                return false;
            const std::string rest = name.substr(size_t(used));
            if (!rest.empty() && (rest.size() != 5 || rest.compare(0, 4, "-mip") != 0 || rest[4] < '1' || rest[4] > '6'))
                return false;
            if (!rest.empty())
                mip = unsigned(rest[4] - '0');
            key = {texture, palette, bits & 0x3fff}; // without TCC: whether the draw uses its alpha
            return true;
        }
    }
    using namespace texture_pack;

    uint64_t xxh3(const void *data, size_t size)
    {
        return hash(static_cast<const uint8_t *>(data), size);
    }

    bool readDds(const std::filesystem::path &file, TexturePackImage &image)
    {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        const std::streamoff length = in ? std::streamoff(in.tellg()) : 0;
        if (length < 128 || length > (256 << 20))
            return false;
        std::vector<uint8_t> bytes(static_cast<size_t>(length));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char *>(bytes.data()), length) || std::memcmp(bytes.data(), "DDS ", 4) != 0)
            return false;
        Format format;
        size_t at;
        uint32_t height = le32(&bytes[12]), width = le32(&bytes[16]);
        const uint32_t count = std::max(1u, le32(&bytes[28]));
        if (!ddsFormat(bytes.data(), bytes.size(), format, at) || !width || !height || width > 8192 || height > 8192)
            return false;
        if (image.levels.empty())
            image.format = format;
        else if (format != image.format || (image.levels.back().width == 1 && image.levels.back().height == 1) || width != std::max(1u, image.levels.back().width / 2) || height != std::max(1u, image.levels.back().height / 2))
            return false;
        for (uint32_t level = 0; level < count && image.levels.size() < TexturePackImage::kMostLevels; ++level)
        {
            const size_t size = levelSize(format, width, height);
            if (size > bytes.size() - at)
                return level > 0;
            image.levels.push_back({width, height, image.data.size(), size});
            image.data.insert(image.data.end(), bytes.begin() + at, bytes.begin() + at + size);
            at += size;
            if (width == 1 && height == 1)
                break;
            width = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
        return true;
    }

    // shortcut: BC3 and 32-bit images, all that Burnout's pack holds; the others keep the levels they came with.
    void makeLevels(TexturePackImage &image)
    {
        if (image.format == Format::BC1 || image.format == Format::BC7)
            return;
        uint32_t width = image.levels.back().width, height = image.levels.back().height;
        if (std::min(width, height) < 8 || image.levels.size() >= image.kMostLevels)
            return;
        const uint8_t *last = &image.data[image.levels.back().offset];
        std::vector<uint32_t> pixels;
        if (image.format == Format::BC3)
            pixels = decodeBc3(last, width, height);
        else
        {
            pixels.resize(size_t(width) * height);
            std::memcpy(pixels.data(), last, pixels.size() * 4);
        }
        while (image.levels.size() < image.kMostLevels && std::min(width, height) >= 8)
        {
            const uint32_t half = width / 2;
            height /= 2;
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < half; ++x) // in place: a pixel goes no further than the first of its four
                {
                    const uint32_t *p = &pixels[size_t(y) * 2 * width + x * 2];
                    uint32_t even = 0x00020002, odd = 0x00020002;
                    for (const uint32_t pixel : {p[0], p[1], p[width], p[width + 1]})
                        even += pixel & 0xff00ff, odd += pixel >> 8 & 0xff00ff;
                    pixels[size_t(y) * half + x] = (even >> 2 & 0xff00ff) | (odd >> 2 & 0xff00ff) << 8;
                }
            width = half;
            const size_t at = image.data.size(), size = levelSize(image.format, width, height);
            image.levels.push_back({width, height, at, size});
            image.data.resize(at + size);
            uint8_t *out = &image.data[at];
            if (image.format != Format::BC3)
            {
                std::memcpy(out, pixels.data(), size);
                continue;
            }
            uint32_t tile[16];
            for (uint32_t y = 0; y < height; y += 4)
                for (uint32_t x = 0; x < width; x += 4, out += 16)
                {
                    for (uint32_t i = 0; i < 16; ++i)
                        tile[i] = pixels[size_t(std::min(height - 1, y + i / 4)) * width + std::min(width - 1, x + i % 4)];
                    encodeBc3(tile, out);
                }
        }
    }

    TexturePack::~TexturePack()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        wake.notify_one();
        if (loader.joinable())
            loader.join();
    }

    std::filesystem::path &modsFolder()
    {
        static std::filesystem::path folder;
        return folder;
    }

    TexturePack::TexturePack(const std::filesystem::path &mods)
    {
        std::vector<std::filesystem::path> folders;
        std::error_code error;
        for (std::filesystem::directory_iterator it(mods, error), end; !error && it != end; it.increment(error))
            if (it->is_directory(error) && it->path().filename().native()[0] != '.' && !std::filesystem::exists(it->path() / "off", error))
                folders.push_back(it->path());
        // The last one first; the launcher lists them in this order (launcher_mods.py).
        std::sort(folders.begin(), folders.end(), [](const auto &a, const auto &b) {
            const auto x = lower(a.filename()), y = lower(b.filename());
            return x != y ? x > y : a > b;
        });
        for (const auto &folder : folders)
        {
            decltype(entries) found;
            for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
            {
                TexturePackKey key;
                unsigned mip;
                if (lower(it->path().extension()) == ".dds" && parseName(ascii(it->path().stem()), key, mip) && isPicture(key))
                    if (auto &place = found[key].levels[mip]; place.empty())
                        place = it->path();
            }
            for (auto &[key, entry] : found)
                if (!entry.levels[0].empty() && entries.try_emplace(key, std::move(entry)).second)
                    wanted.set(key.bits);
        }
        if (!folders.empty())
            std::printf("[mods] %zu on, %zu textures\n", folders.size(), entries.size());
    }

    TexturePack::Entry *TexturePack::find(const TexturePackKey &key)
    {
        const auto it = entries.find(key);
        return it == entries.end() ? nullptr : &it->second;
    }

    void TexturePack::load(Entry &entry)
    {
        entry.requested = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            requests.push_back(&entry);
        }
        if (!loader.joinable())
            loader = std::thread([this] { run(); });
        wake.notify_one();
    }

    TexturePack::Loaded TexturePack::takeLoaded()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (loaded.empty())
            return {};
        Loaded next = std::move(loaded.front());
        loaded.erase(loaded.begin());
        return next;
    }

    void TexturePack::run()
    {
        for (;;)
        {
            Entry *entry;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this] { return stop || !requests.empty(); });
                if (stop)
                    return;
                entry = requests.back();
                requests.pop_back();
            }
            auto image = std::make_unique<TexturePackImage>();
            if (!readDds(entry->levels[0], *image))
            {
                std::printf("[mods] unusable texture: %s\n", ascii(entry->levels[0].filename()).c_str());
                image.reset();
            }
            // The pack's own smaller levels, as far as they go; then the missing ones.
            for (size_t level = 1; image && image->levels.size() == level && level < entry->levels.size() && !entry->levels[level].empty(); ++level)
                if (!readDds(entry->levels[level], *image))
                    break;
            if (image)
                makeLevels(*image);
            std::lock_guard<std::mutex> lock(mutex);
            loaded.push_back({entry, std::move(image)});
        }
    }
}
