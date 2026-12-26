// SPDX-License-Identifier: LGPL-3.0+
// [Burnout] See texture_replacement.hpp.

#include "texture_replacement.hpp"
#include "gs_util.hpp"
#include "shaders/swizzle_utils.h"

namespace ParallelGS
{

// vram_upload for the uploads Burnout makes: 32 or 16-bit colours over whole columns, 8 or 16 by 2 pixels in 64 bytes.
template <uint32_t PSM, typename Pixel>
static void upload_columns(uint8_t *vram, const CopyDescriptor &copy, uint32_t vram_mask)
{
	constexpr uint32_t Step = 32 / sizeof(Pixel);
	const uint32_t width = copy.trxreg.desc.RRW, height = copy.trxreg.desc.RRH;
	const auto *pixels = static_cast<const Pixel *>(copy.host_data);
	for (uint32_t y = 0; y < height; y += 2)
	{
		for (uint32_t x = 0; x < width; x += Step)
		{
			uint8_t *column = vram + sizeof(Pixel) * swizzle_PS2((x + copy.trxpos.desc.DSAX) & 2047, (y + copy.trxpos.desc.DSAY) & 2047,
			                                                     copy.bitbltbuf.desc.DBP, copy.bitbltbuf.desc.DBW, PSM, vram_mask);
			for (uint32_t line = 0; line < 2; line++)
			{
				const Pixel *row = pixels + size_t(y + line) * width + x;
				uint32_t words[8]; // a 16-bit pixel shares its word with the one 8 to its right
				for (uint32_t i = 0; i < 8; i++)
					words[i] = sizeof(Pixel) == 4 ? uint32_t(row[i]) : uint32_t(row[i]) | uint32_t(row[i + Step / 2]) << 16;
				for (uint32_t pair = 0; pair < 4; pair++)
					memcpy(column + 16 * pair + 8 * line, words + 2 * pair, 8);
			}
		}
	}
}

bool upload_to_host(void *vram, const CopyDescriptor &copy, uint32_t vram_mask)
{
	const uint32_t edges = copy.trxpos.desc.DSAX | copy.trxreg.desc.RRW, lines = copy.trxpos.desc.DSAY | copy.trxreg.desc.RRH;
	if (copy.bitbltbuf.desc.DPSM == PSMCT32 && edges % 8 == 0 && lines % 2 == 0)
	{
		upload_columns<PSMCT32, uint32_t>(static_cast<uint8_t *>(vram), copy, vram_mask);
		return true;
	}
	if (copy.bitbltbuf.desc.DPSM == PSMCT16 && edges % 16 == 0 && lines % 2 == 0)
	{
		upload_columns<PSMCT16, uint16_t>(static_cast<uint8_t *>(vram), copy, vram_mask);
		return true;
	}
	switch (copy.bitbltbuf.desc.DPSM)
	{
#define PSM_DISPATCH(psm) \
	case psm: \
		vram_upload<psm>(vram, copy.host_data, copy.bitbltbuf.desc.DBP, copy.bitbltbuf.desc.DBW, \
		                 copy.trxpos.desc.DSAX, copy.trxpos.desc.DSAY, \
		                 copy.trxreg.desc.RRW, copy.trxreg.desc.RRH, vram_mask); \
		return true
	PSM_DISPATCH(PSMT4);
	PSM_DISPATCH(PSMT4HL);
	PSM_DISPATCH(PSMT4HH);
	PSM_DISPATCH(PSMT8);
	PSM_DISPATCH(PSMT8H);
	PSM_DISPATCH(PSMCT16);
	PSM_DISPATCH(PSMCT16S);
	PSM_DISPATCH(PSMZ16);
	PSM_DISPATCH(PSMZ16S);
	PSM_DISPATCH(PSMCT32);
	PSM_DISPATCH(PSMZ32);
	PSM_DISPATCH(PSMCT24);
	PSM_DISPATCH(PSMZ24);
#undef PSM_DISPATCH
	default:
		return false;
	}
}

TextureReplacement::TextureReplacement(ps2x::TexturePack &pack_, uint32_t vram_size)
	: pack(pack_), vram_mask(vram_size - 1), vram(vram_size), known(vram_size / PageSize), known_top(vram_size / PageSize), palettes(CLUTInstances)
{
}

template <typename Func>
static void for_each_page(const PageRect &rect, uint32_t num_pages, const Func &func)
{
	for (uint32_t y = 0; y < rect.page_height; y++)
		for (uint32_t x = 0; x < rect.page_width; x++)
			func((rect.base_page + y * rect.page_stride + x) & (num_pages - 1));
}

void TextureReplacement::forget(const PageRect &rect)
{
	for_each_page(rect, uint32_t(known.size()), [&](uint32_t page) {
		known[page] &= ~rect.block_mask;
		known_top[page] &= ~rect.block_mask;
	});
}

void TextureReplacement::draw(uint32_t base_page, uint32_t page_stride, uint32_t psm, const ivec4 &box, bool top_byte)
{
	const auto layout = get_data_structure(psm);
	const int page_width = int(layout.page_width), page_height = int(layout.page_height);
	const int block_width = int(layout.block_width), block_height = int(layout.block_height);
	for (int top = box.y & -page_height; top <= box.w; top += page_height)
	{
		for (int left = box.x & -page_width; left <= box.z; left += page_width)
		{
			uint32_t blocks = 0;
			if (left >= box.x && top >= box.y && left + page_width - 1 <= box.z && top + page_height - 1 <= box.w)
				blocks = UINT32_MAX;
			else
				for (int y = 0; y < page_height; y += block_height)
					for (int x = 0; x < page_width; x += block_width)
						if (left + x <= box.z && left + x + block_width > box.x && top + y <= box.w && top + y + block_height > box.y)
							blocks |= 1u << swizzle_PS2(x, y, 0, 1, psm, vram_mask) * get_stride_per_pixel(psm) / 8 / PGS_BLOCK_ALIGNMENT_BYTES;
			const uint32_t page = uint32_t(int(base_page) + left / page_width + top / page_height * int(page_stride)) & uint32_t(known.size() - 1);
			known[page] &= ~blocks;
			if (top_byte)
				known_top[page] &= ~blocks;
		}
	}
}

void TextureReplacement::upload(const CopyDescriptor &copy, const PageRect &rect)
{
	// The rest of an upload that comes in parts follows; its last part has it whole.
	if (copy.host_data_size < copy.host_data_size_required)
	{
		forget(rect);
		return;
	}
	if (!upload_to_host(vram.data(), copy, vram_mask))
	{
		forget(rect);
		return;
	}
	// Whole blocks are known from here on (not all of rect's: its mask is for all its pages); one written in part
	// stays as it was. shortcut: a block that the GPU drew on and that uploads then cover bit by bit stays unknown.
	const uint32_t psm = copy.bitbltbuf.desc.DPSM, unit = get_stride_per_pixel(psm);
	const uint32_t left = copy.trxpos.desc.DSAX, top = copy.trxpos.desc.DSAY, width = copy.trxreg.desc.RRW, height = copy.trxreg.desc.RRH;
	const auto layout = get_data_structure(psm);
	if (get_bits_per_pixel(psm) == unit && (left | width) % layout.block_width == 0 && (top | height) % layout.block_height == 0)
		for (uint32_t y = 0; y < height; y += layout.block_height)
			for (uint32_t x = 0; x < width; x += layout.block_width)
			{
				const uint32_t block = uint32_t(uint64_t(swizzle_PS2((left + x) & 2047, (top + y) & 2047, copy.bitbltbuf.desc.DBP, copy.bitbltbuf.desc.DBW,
				                                                     psm, vram_mask)) * unit / 8 / PGS_BLOCK_ALIGNMENT_BYTES);
				known[block / PGS_BLOCKS_PER_PAGE] |= 1u << block % PGS_BLOCKS_PER_PAGE;
				known_top[block / PGS_BLOCKS_PER_PAGE] |= 1u << block % PGS_BLOCKS_PER_PAGE;
			}
}

void TextureReplacement::write(const void *data, size_t offset, size_t size)
{
	memcpy(vram.data() + offset, data, size);
	for (size_t page = offset / PageSize; page <= (offset + size - 1) / PageSize; page++)
		known[page] = known_top[page] = UINT32_MAX;
}

// clut_write.comp on the host copy.
void TextureReplacement::load_palette(uint32_t instance, const PaletteUploadDescriptor &desc)
{
	auto &palette = palettes[instance];
	if (desc.incoming_clut_instance != instance)
		palette = palettes[desc.incoming_clut_instance];

	const auto &tex0 = desc.tex0.desc;
	const bool wide = uint32_t(tex0.CPSM) == PSMCT32, line = tex0.CSM == TEX0Bits::CSM_LAYOUT_LINE;
	const uint32_t first = uint32_t(tex0.CSA) * 16;
	const uint32_t count = get_bits_per_pixel(uint32_t(tex0.PSM)) == 4 ? 16 : line ? 256 : (wide ? 256 : 512) - first;
	for (uint32_t i = 0; i < std::min(count, 256u); i++)
	{
		if (first + i >= 512)
			break;
		// 8-bit CSM1: CSA only skips the first entries.
		const uint32_t read = count > 16 && !line ? first + i : i;
		uint32_t x, y;
		if (line)
		{
			x = uint32_t(float(read) * desc.csm2_x_scale + 1.0f / 256.0f) + desc.csm2_x_bias + uint32_t(desc.texclut.desc.COU) * 16;
			y = uint32_t(desc.texclut.desc.COV);
		}
		else
		{
			x = (read & 7) | (read >> 1 & 8);
			y = (read >> 3 & 1) | (read >> 4 & 14);
		}
		const uint32_t width = line ? uint32_t(desc.texclut.desc.CBW) : 0;
		const uint32_t address = swizzle_PS2(x, y, uint32_t(tex0.CBP), width, uint32_t(tex0.CPSM), vram_mask) * (wide ? 4 : 2);
		const bool here = desc.csm1_mask == 0 && (known[address / PageSize] >> (address / PGS_BLOCK_ALIGNMENT_BYTES % PGS_BLOCKS_PER_PAGE) & 1) != 0;
		const uint32_t row = 1u << (first + i) / 16, rows = wide ? row | row << 16 : row;
		if (i % 16 == 0)
			palette.known |= rows;
		if (!here)
			palette.known &= ~rows;
		memcpy(&palette.entries[first + i], &vram[address], 2);
		if (wide && first + i < 256)
			memcpy(&palette.entries[first + i + 256], &vram[address + 2], 2);
	}
}

bool TextureReplacement::make_key(const TextureDescriptor &desc, ps2x::TexturePackKey &key)
{
	const auto &tex0 = desc.tex0.desc;
	const uint32_t psm = uint32_t(tex0.PSM), base = uint32_t(tex0.TBP0), stride = uint32_t(tex0.TBW);
	key.bits = psm | uint32_t(tex0.TW) << 6 | uint32_t(tex0.TH) << 10;
	if (!is_palette_format(psm) || uint32_t(tex0.CPSM) != PSMCT32 || tex0.CSA > 15 || !pack.has(key.bits))
		return false;
	if (desc.samples != 1 || desc.clamp.desc.has_horizontal_region() || desc.clamp.desc.has_vertical_region() || tex0.TW > 10 || tex0.TH > 10)
		return false;
	const uint32_t width = 1u << uint32_t(tex0.TW), height = 1u << uint32_t(tex0.TH);

	const bool nibbles = get_bits_per_pixel(psm) == 4;
	const uint32_t colors = nibbles ? 16 : 256, first = uint32_t(tex0.CSA) * 16;
	const auto &palette = palettes[desc.palette_bank];
	const uint32_t rows = nibbles ? 1u << tex0.CSA : 0xffffu;
	if (!nibbles && first != 0)
		return false;
	if ((palette.known & (rows | rows << 16)) != (rows | rows << 16))
		return false;
	uint32_t rgba[256];
	for (uint32_t i = 0; i < colors; i++)
		rgba[i] = palette.entries[first + i] | uint32_t(palette.entries[first + i + 256]) << 16;

	const auto layout = get_data_structure(psm);
	const uint32_t unit = get_stride_per_pixel(psm); // bits an address counts
	const auto &held = unit == 32 ? known_top : known;
	const auto block_known = [&](uint32_t block) {
		return (held[block / PGS_BLOCKS_PER_PAGE] >> (block % PGS_BLOCKS_PER_PAGE) & 1) != 0;
	};
	texels.clear();
	if (width >= layout.block_width && height >= layout.block_height && get_bits_per_pixel(psm) == unit)
	{
		for (uint32_t y = 0; y < height; y += layout.block_height)
		{
			for (uint32_t x = 0; x < width; x += layout.block_width)
			{
				const uint32_t block = uint32_t(uint64_t(swizzle_PS2(x, y, base, stride, psm, vram_mask)) * unit / 8 / PGS_BLOCK_ALIGNMENT_BYTES);
				if (!block_known(block))
					return false;
				const uint8_t *bytes = &vram[block * PGS_BLOCK_ALIGNMENT_BYTES];
				texels.insert(texels.end(), bytes, bytes + PGS_BLOCK_ALIGNMENT_BYTES);
			}
		}
	}
	else
	{
		// A texture that does not fill its blocks: one byte a texel.
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const uint32_t address = swizzle_PS2(x, y, base, stride, psm, vram_mask);
				const uint32_t byte = uint32_t(uint64_t(address) * unit / 8) + (unit == 32 ? 3 : 0);
				if (!block_known(byte / PGS_BLOCK_ALIGNMENT_BYTES))
					return false;
				const bool high = psm == PSMT4 ? (address & 1) != 0 : psm == PSMT4HH;
				texels.push_back(!nibbles ? vram[byte] : high ? vram[byte] >> 4 : vram[byte] & 15);
			}
		}
	}
	if (texels.size() < 16)
		return false;
	key.texture = ps2x::xxh3(texels.data(), texels.size());
	key.palette = ps2x::xxh3(rgba, colors * sizeof(uint32_t));
	return true;
}

Vulkan::ImageHandle TextureReplacement::find(const TextureDescriptor &desc, Util::Hash cached)
{
	ps2x::TexturePackKey key;
	if (!make_key(desc, key))
		return {};
	auto *entry = pack.find(key);
	if (!entry || entry->unusable)
		return {};
	auto it = images.find(entry);
	if (it != images.end())
	{
		it->second.used = frame;
		return it->second.image;
	}
	auto &wait = waiting[entry];
	if (std::find(wait.begin(), wait.end(), cached) == wait.end())
		wait.push_back(cached);
	if (!entry->requested)
		pack.load(*entry);
	return {};
}

void TextureReplacement::keep(ps2x::TexturePack::Entry &entry, Vulkan::ImageHandle image, size_t bytes, size_t budget)
{
	entry.unusable = !image; // its file, or a format the GPU does not have: not asked for again
	if (!image)
		return;
	// A whole pack can be over 1 GB: the images used longest ago go first.
	image_bytes += bytes;
	while (image_bytes > budget && !images.empty())
	{
		auto oldest = images.begin();
		for (auto it = images.begin(); it != images.end(); ++it)
			if (it->second.used < oldest->second.used)
				oldest = it;
		if (oldest->second.used + 2 > frame) // all drawn now: this one waits, or they would take each other's place for ever
		{
			image_bytes -= bytes;
			entry.unusable = true;
			refused.push_back(&entry);
			return;
		}
		image_bytes -= oldest->second.bytes;
		oldest->first->requested = false; // read again when the game shows it again
		images.erase(oldest);
	}
	images[&entry] = { std::move(image), bytes, frame };
}

}
