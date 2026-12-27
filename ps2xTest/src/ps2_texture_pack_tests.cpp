#include "MiniTest.h"
#include "runtime/texture_pack.h"
#ifdef PS2X_GS_PARALLEL
#include "gs_util.hpp"
#include "texture_contents.hpp"
#include "texture_replacement.hpp"
#include <random>
#endif

#include <chrono>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
    void writeDds(const std::filesystem::path &file, uint32_t width, uint32_t height, uint8_t fill, size_t bytes)
    {
        uint32_t header[32] = {};
        std::memcpy(&header[0], "DDS ", 4);
        header[1] = 124;
        header[3] = height;
        header[4] = width;
        header[20] = 4;
        std::memcpy(&header[21], "DXT5", 4);
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char *>(header), sizeof(header));
        out << std::string(bytes, char(fill));
    }

    ps2x::TexturePack::Loaded wait(ps2x::TexturePack &pack)
    {
        for (int tries = 0; tries < 5000; ++tries)
        {
            if (auto loaded = pack.takeLoaded(); loaded.entry)
                return loaded;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return {};
    }
}

void register_ps2_texture_pack_tests()
{
    MiniTest::Case("TexturePack", [](TestCase &tc)
    {
        tc.Run("the hash is XXH3's", [](TestCase &t)
        {
            // The buffer and the values of xxHash's own sanity check (seed 0).
            std::vector<uint8_t> data;
            for (uint64_t next = 0x9E3779B1u; data.size() < 2367; next *= 11400714785074694797ull)
                data.push_back(uint8_t(next >> 56));
            const struct { size_t size; uint64_t hash; } known[] = {
                {12, 0xA713DAF0DFBB77E7ull}, {24, 0xA3FE70BF9D3510EBull}, {48, 0x397DA259ECBA1F11ull}, {80, 0xBCDEFBBB2C47C90Aull},
                {195, 0xCD94217EE362EC3Aull}, {403, 0xCDEB804D65C6DEA4ull}, {512, 0x617E49599013CB6Bull}, {2048, 0xDD59E2C3A5F038E0ull},
                {2240, 0x6E73A90539CF2948ull}, {2367, 0xCB37AEB9E5D361EDull}};
            for (const auto &one : known)
                t.IsTrue(ps2x::xxh3(data.data(), one.size) == one.hash, "XXH3 of " + std::to_string(one.size) + " bytes");
        });

        tc.Run("the mods that are on give their images", [](TestCase &t)
        {
            const auto mods = std::filesystem::temp_directory_path() / ("bdr_mods_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            writeDds(mods / "a pack/SLUS/replacements/12-34-00005994.dds", 16, 16, 1, 256);
            writeDds(mods / "a pack/SLUS/replacements/12-34-00005994-mip1.dds", 8, 8, 2, 64);
            writeDds(mods / "a pack/ab-cd-00005994.dds", 16, 16, 1, 255); // cut
            writeDds(mods / "a pack/notes.dds", 16, 16, 1, 256);
            writeDds(mods / "a pack" / std::filesystem::path(u8"\u8eca.dds"), 16, 16, 1, 256);
            writeDds(mods / "a pack/94e30d971b37f631-94e30d971b37f631-00005994.dds", 16, 16, 1, 256); // not a picture
            writeDds(mods / "a pack/77-88-00005994.dds", 16, 16, 1, 256);
            writeDds(mods / "a pack/77-88-00005994-mip1.dds", 8, 8, 2, 64);
            writeDds(mods / "a pack/55-66-00005994.dds", 1, 1, 1, 16);
            writeDds(mods / "a pack/55-66-00005994-mip1.dds", 1, 1, 1, 16); // one too many
            writeDds(mods / "B pack/77-88-00005994.DDS", 16, 16, 9, 256); // the last mod wins
#ifdef _WIN32
            writeDds(mods / "a pack" / (std::wstring(1, wchar_t(0xD83D)) + L".dds"), 16, 16, 1, 256); // not Unicode
#endif
            writeDds(mods / "off pack/99-99-00005994.dds", 16, 16, 1, 256);
            std::ofstream(mods / "off pack/off");
            writeDds(mods / ".download/98-98-00005994.dds", 16, 16, 1, 256);
            {
                ps2x::TexturePack pack(mods);
                t.Equals(pack.size(), size_t(4), "the textures of the mods that are on");
                t.IsTrue(!pack.find({0x12, 0x35, 0x1994}) && !pack.find({0x99, 0x99, 0x1994}), "no other name is found");
                t.IsTrue(pack.has(0x1994) && !pack.has(0x1995), "the formats and sizes it has");
                if (auto *entry = pack.find({0x12, 0x34, 0x1994}))
                {
                    pack.load(*entry);
                    const auto loaded = wait(pack);
                    t.IsTrue(loaded.entry == entry && loaded.image && loaded.image->levels.size() == 3 && loaded.image->levels[1].width == 8 && loaded.image->data.size() == 336 && loaded.image->data[256] == 2,
                             "an image comes with its smaller level, and the ones it lacks");
                }
                if (auto *entry = pack.find({0xab, 0xcd, 0x1994}))
                {
                    pack.load(*entry);
                    const auto loaded = wait(pack);
                    t.IsTrue(loaded.entry == entry && !loaded.image, "a file that is cut gives nothing");
                }
                if (auto *entry = pack.find({0x55, 0x66, 0x1994}))
                {
                    pack.load(*entry);
                    const auto loaded = wait(pack);
                    t.IsTrue(loaded.image && loaded.image->levels.size() == 1, "one pixel is the last level");
                }
                if (auto *entry = pack.find({0x77, 0x88, 0x1994}))
                {
                    pack.load(*entry);
                    const auto loaded = wait(pack);
                    t.IsTrue(loaded.image && loaded.image->data[0] == 9 && loaded.image->data[256] != 2, "the last mod in alphabetical order wins, whole");
                }
            }
            std::filesystem::remove_all(mods);
        });

        tc.Run("a level is half the one before", [](TestCase &t)
        {
            ps2x::TexturePackImage image;
            const uint8_t red[16] = {0x80, 0x80, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0}; // a BC3 block
            for (int i = 0; i < 4; ++i)
                image.data.insert(image.data.end(), red, red + sizeof(red));
            image.levels = {{8, 8, 0, 64}};
            ps2x::makeLevels(image);
            t.IsTrue(image.levels.size() == 2 && image.levels[1].width == 4 && image.data.size() == 80 && std::memcmp(&image.data[64], red, sizeof(red)) == 0,
                     "one colour stays that colour");

            const uint8_t blue[16] = {0x80, 0x80, 0, 0, 0, 0, 0, 0, 0x1f, 0x00, 0x1f, 0x00, 0, 0, 0, 0};
            const uint8_t both[8] = {0x1d, 0x10, 0x02, 0xe8, 5, 5, 5, 5}; // from blue to red, the left half red
            image.levels = {{8, 8, 0, 64}};
            image.data.resize(64);
            for (const size_t right : {16, 48})
                std::memcpy(&image.data[right], blue, sizeof(blue));
            ps2x::makeLevels(image);
            t.IsTrue(image.data.size() == 80 && std::memcmp(&image.data[72], both, sizeof(both)) == 0, "red beside blue stays red and blue");

            image = {ps2x::TexturePackImage::Format::BGRA8, {{8, 8, 0, 256}}, std::vector<uint8_t>(256)};
            for (size_t i = 0; i < 256; ++i)
                image.data[i] = uint8_t(i / 4 % 2 * 200); // columns of 0 and 200
            ps2x::makeLevels(image);
            t.IsTrue(image.levels.size() == 2 && image.data.size() == 320 && image.data[256] == 100 && image.data[319] == 100, "four pixels give their mean");
        });

#ifdef PS2X_GS_PARALLEL
        tc.Run("whole columns are uploaded as pixel by pixel", [](TestCase &t)
        {
            using namespace ParallelGS;
            std::mt19937 random(1);
            std::vector<uint8_t> quick(4 << 20), slow(quick.size()), data(256 * 64 * 4);
            for (auto &byte : data)
                byte = uint8_t(random());
            int differ = 0;
            for (int i = 0; i < 400; ++i)
            {
                CopyDescriptor copy = {};
                auto &to = copy.bitbltbuf.desc;
                const bool half = (i & 2) != 0, whole = (i & 1) != 0;
                to.DPSM = half ? PSMCT16 : PSMCT32;
                to.DBP = random() % 16384;
                to.DBW = 1 + random() % 16;
                copy.trxpos.desc.DSAX = random() % 64 * (whole ? 16 : 1);
                copy.trxpos.desc.DSAY = random() % 1024 * (whole ? 2 : 1);
                copy.trxreg.desc.RRW = (1 + random() % 16) * 16;
                copy.trxreg.desc.RRH = (1 + random() % 32) * 2;
                copy.host_data = data.data();
                upload_to_host(quick.data(), copy, (4 << 20) - 1);
                (half ? vram_upload<PSMCT16> : vram_upload<PSMCT32>)(slow.data(), copy.host_data, to.DBP, to.DBW, copy.trxpos.desc.DSAX, copy.trxpos.desc.DSAY,
                                                                     copy.trxreg.desc.RRW, copy.trxreg.desc.RRH, (4 << 20) - 1);
                differ += quick != slow;
            }
            t.Equals(differ, 0, "uploads that differ");
        });

        tc.Run("a texture is known by what it holds, wherever it is", [](TestCase &t)
        {
            using namespace ParallelGS;
            TextureContents contents(4 * 1024 * 1024);
            const auto send = [&](uint32_t psm, uint32_t base, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint8_t fill) {
                const std::vector<uint8_t> data(size_t(width) * height * get_bits_per_pixel(psm) / 8, fill);
                CopyDescriptor copy = {};
                copy.bitbltbuf.desc.DBP = base;
                copy.bitbltbuf.desc.DBW = 1;
                copy.bitbltbuf.desc.DPSM = psm;
                copy.trxpos.desc.DSAX = x;
                copy.trxpos.desc.DSAY = y;
                copy.trxreg.desc.RRW = width;
                copy.trxreg.desc.RRH = height;
                copy.host_data = data.data();
                copy.host_data_size = copy.host_data_size_required = data.size();
                contents.upload(copy, {});
            };
            // A 16-colour texture of 32x32 at `base`, its palette loaded as CLUT instance 1.
            const auto key = [&](uint32_t base, uint32_t palette, uint32_t csa = 0) {
                TextureDescriptor desc = {};
                desc.tex0.desc.TBP0 = base;
                desc.tex0.desc.TBW = 1;
                desc.tex0.desc.PSM = PSMT4;
                desc.tex0.desc.CBP = palette;
                desc.tex0.desc.CSA = csa;
                desc.rect = {0, 0, 32, 32, 1};
                desc.samples = 1;
                desc.palette_bank = 1;
                PaletteUploadDescriptor load = {};
                load.tex0 = desc.tex0;
                contents.load_palette(1, load);
                return contents.key(desc);
            };
            t.IsTrue(key(64, 320) == 0, "not before it is sent");
            send(PSMT4, 64, 0, 0, 32, 32, 0x21);
            send(PSMCT32, 320, 0, 0, 8, 2, 0x40);
            const uint64_t first = key(64, 320);
            t.IsTrue(first != 0 && key(64, 320, 3) == first, "known, whichever part of the CLUT its colours go through");
            send(PSMT4, 512, 0, 0, 32, 32, 0x21);
            send(PSMCT32, 700, 0, 0, 8, 2, 0x40);
            t.IsTrue(key(512, 700) == first, "the same at other addresses");
            send(PSMCT32, 700, 0, 2, 8, 2, 0x55);
            t.IsTrue(key(512, 700) == first, "the colours beside its own do not count");
            send(PSMCT32, 700, 0, 0, 8, 2, 0x41);
            t.IsTrue(key(512, 700) != 0 && key(512, 700) != first, "other colours");
            send(PSMCT32, 700, 0, 0, 4, 2, 0x40);
            t.IsTrue(key(512, 700) == 0, "a part of a column: not known");
            send(PSMT4, 512, 0, 0, 32, 32, 0x22);
            t.IsTrue(key(512, 320) != 0 && key(512, 320) != first, "other texels");
            t.IsTrue(key(64, 320) == first, "the first is still there");
            contents.forget({0, 1, 1, 1, 1u << (64 % 32), ~0u});
            t.IsTrue(key(64, 320) == first, "another page is drawn");
            contents.forget({2, 1, 1, 1, 1u, ~0u});
            t.IsTrue(key(64, 320) == 0, "its own page is drawn");
        });
        tc.Run("what is drawn beside a texture leaves it its name", [](TestCase &t)
        {
            using namespace ParallelGS;
            // As Burnout keeps its sky: indices in the top bytes of a depth buffer's words (page 2), and their palette in
            // the right half of a page (0) whose left half is a target.
            std::vector<uint32_t> words(64 * 32), palette(256);
            std::vector<uint8_t> indices;
            for (uint32_t i = 0; i < words.size(); ++i)
                indices.push_back(uint8_t((words[i] = i * 0x01234567u) >> 24));
            std::vector<uint32_t> colours(256);
            for (uint32_t i = 0; i < 256; ++i)
                palette[((i >> 3 & 1) | (i >> 4 & 14)) * 16 + ((i & 7) | (i >> 1 & 8))] = colours[i] = i * 0x89abcdu;
            char name[64];
            constexpr uint32_t kBits = PSMT8H | 6 << 6 | 5 << 10;
            std::snprintf(name, sizeof(name), "%llx-%llx-%08x.dds", static_cast<unsigned long long>(ps2x::xxh3(indices.data(), indices.size())),
                          static_cast<unsigned long long>(ps2x::xxh3(colours.data(), 1024)), kBits);
            const auto mods = std::filesystem::temp_directory_path() / ("bdr_mods_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            writeDds(mods / "sky" / name, 16, 16, 1, 256);
            {
                ps2x::TexturePack pack(mods);
                TextureReplacement textures(pack, 4 << 20);
                const auto send = [&](uint32_t block, uint32_t width, uint32_t height, const std::vector<uint32_t> &data) {
                    CopyDescriptor copy = {};
                    copy.bitbltbuf.desc.DPSM = PSMCT32;
                    copy.bitbltbuf.desc.DBP = block;
                    copy.bitbltbuf.desc.DBW = 1;
                    copy.trxreg.desc.RRW = width;
                    copy.trxreg.desc.RRH = height;
                    copy.host_data = data.data();
                    copy.host_data_size = copy.host_data_size_required = data.size() * 4;
                    textures.upload(copy, {});
                };
                TextureDescriptor desc = {};
                desc.tex0.desc.TBP0 = 64;
                desc.tex0.desc.TBW = 1;
                desc.tex0.desc.PSM = PSMT8H;
                desc.tex0.desc.TW = 6;
                desc.tex0.desc.TH = 5;
                desc.samples = 1;
                PaletteUploadDescriptor load = {};
                load.tex0 = desc.tex0;
                load.tex0.desc.CBP = 16;
                const auto named = [&] {
                    textures.load_palette(0, load);
                    auto *entry = pack.find({ps2x::xxh3(indices.data(), indices.size()), ps2x::xxh3(colours.data(), 1024), kBits});
                    entry->requested = false;
                    textures.find(desc, 0);
                    return entry->requested;
                };
                t.IsFalse(named(), "not before it is sent");
                send(64, 64, 32, words);
                send(16, 16, 16, palette);
                t.IsTrue(named(), "as it was sent");
                textures.draw(2, 1, PSMZ24, {0, 0, 63, 31}, false);
                textures.draw(0, 1, PSMCT32, {0, 0, 31, 31}, true);
                t.IsTrue(named(), "the depth below it and the target beside its palette are drawn");
                textures.draw(0, 1, PSMCT32, {0, 0, 32, 31}, true);
                t.IsFalse(named(), "one pixel into the palette");
                send(16, 16, 16, palette);
                textures.draw(1, 1, PSMCT32, {0, 40, 5, 41}, true);
                t.IsFalse(named(), "over the sky itself");
            }
            std::filesystem::remove_all(mods);
        });
#endif
    });
}
