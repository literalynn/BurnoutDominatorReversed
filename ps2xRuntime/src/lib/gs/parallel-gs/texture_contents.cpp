// SPDX-License-Identifier: LGPL-3.0+
// [Burnout] See texture_contents.hpp.

#include "texture_contents.hpp"
#include "gs_util.hpp"
#include "runtime/texture_pack.h"
#include "shaders/swizzle_utils.h"

namespace ParallelGS
{
static constexpr uint64_t Mixed = 1;

static uint64_t mix(uint64_t sum, uint64_t value)
{
	sum = (sum ^ value) * 0x9e3779b97f4a7c15ull;
	return sum ^ sum >> 32;
}

TextureContents::TextureContents(uint32_t vram_size)
	: block_mask(vram_size / PGS_BLOCK_ALIGNMENT_BYTES - 1), blocks(block_mask + 1), columns(4 * size_t(block_mask + 1)), palettes(CLUTInstances)
{
}

// The blocks of a rectangle. A game has a few dozen shapes, uploads and levels of textures together: each is worked out once.
const std::vector<TextureContents::Span> &TextureContents::spans(uint32_t psm, uint32_t stride, uint32_t x, uint32_t y,
                                                                 uint32_t width, uint32_t height)
{
	const uint64_t shape = uint64_t(psm) | uint64_t(stride) << 6 | uint64_t(x) << 12 | uint64_t(y) << 23 | uint64_t(width) << 34 | uint64_t(height) << 46;
	auto found = areas.find(shape);
	if (found != areas.end())
		return found->second;
	if (areas.size() > 4096)
		areas.clear();

	auto &area = areas[shape];
	const auto layout = get_data_structure(psm);
	const uint32_t block_width = layout.block_width, block_height = layout.block_height, column = block_height / 4;
	for (uint32_t top = y & ~(block_height - 1); top < y + height; top += block_height)
	{
		for (uint32_t left = x & ~(block_width - 1); left < x + width; left += block_width)
		{
			Span span = {};
			span.block = uint32_t(uint64_t(swizzle_PS2(left & 2047, top & 2047, 0, stride, psm, UINT32_MAX)) * get_stride_per_pixel(psm) /
			                      8 / PGS_BLOCK_ALIGNMENT_BYTES);
			const bool wide = left >= x && left + block_width <= x + width;
			for (uint32_t i = 0; i < 4; i++)
			{
				const uint32_t first = top + i * column, end = first + column;
				if (first < y + height && end > y)
					span.touched |= 1u << i;
				if (wide && first >= y && end <= y + height)
					span.covered |= 1u << i;
			}
			area.push_back(span);
		}
	}
	return area;
}

void TextureContents::upload(const CopyDescriptor &copy, const PageRect &rect)
{
	// An upload that comes in parts: the last one has it whole. A format that leaves some of a word's bits is not followed.
	const uint32_t psm = copy.bitbltbuf.desc.DPSM;
	if (copy.host_data_size < copy.host_data_size_required || copy.host_data_size_required < 16 ||
	    get_bits_per_pixel(psm) != get_stride_per_pixel(psm))
	{
		forget(rect);
		return;
	}

	const uint32_t x = copy.trxpos.desc.DSAX, y = copy.trxpos.desc.DSAY, width = copy.trxreg.desc.RRW, height = copy.trxreg.desc.RRH;
	uint64_t id = mix(ps2x::xxh3(copy.host_data, copy.host_data_size_required), psm | uint64_t(x) << 6 | uint64_t(y) << 17 | uint64_t(width) << 28);
	for (const Span &span : spans(psm, copy.bitbltbuf.desc.DBW, x, y, width, height))
	{
		const uint32_t block = (copy.bitbltbuf.desc.DBP + span.block) & block_mask;
		id += 0x9e3779b97f4a7c15ull;
		if (span.covered == 15)
		{
			blocks[block] = id;
			continue;
		}
		if (blocks[block] != Mixed)
			for (uint32_t i = 0; i < 4; i++)
				columns[4 * block + i] = blocks[block] ? mix(blocks[block], i) : 0;
		blocks[block] = Mixed;
		for (uint32_t i = 0; i < 4; i++)
			if ((span.touched >> i & 1) != 0)
				columns[4 * block + i] = (span.covered >> i & 1) != 0 ? mix(id, i) : 0;
	}
}

void TextureContents::forget(const PageRect &rect)
{
	for (uint32_t y = 0; y < rect.page_height; y++)
	{
		for (uint32_t x = 0; x < rect.page_width; x++)
		{
			uint64_t *page = &blocks[(rect.base_page + y * rect.page_stride + x) * PGS_BLOCKS_PER_PAGE & block_mask];
			for (uint32_t i = 0; i < PGS_BLOCKS_PER_PAGE; i++)
				page[i] = (rect.block_mask >> i & 1) != 0 ? 0 : page[i];
		}
	}
}

void TextureContents::forget_all()
{
	std::fill(blocks.begin(), blocks.end(), 0);
	std::fill(palettes.begin(), palettes.end(), std::array<uint64_t, 16>{});
}

// Adds what an area holds to a sum; false when it is not known.
bool TextureContents::add(uint64_t &sum, const std::vector<Span> &area, uint32_t base) const
{
	for (const Span &span : area)
	{
		const uint32_t block = (base + span.block) & block_mask;
		if (blocks[block] == 0)
			return false;
		if (blocks[block] != Mixed)
		{
			sum = mix(sum, blocks[block]);
			continue;
		}
		for (uint32_t i = 0; i < 4; i++)
		{
			if ((span.touched >> i & 1) == 0)
				continue;
			if (columns[4 * block + i] == 0)
				return false;
			sum = mix(sum, columns[4 * block + i]);
		}
	}
	return true;
}

// clut_write.comp's rows: 16 colours, or 256 from CSA's row on. 32-bit palettes in the usual layout, the only ones Burnout has.
void TextureContents::load_palette(uint32_t instance, const PaletteUploadDescriptor &desc)
{
	auto &palette = palettes[instance];
	if (desc.incoming_clut_instance != instance)
		palette = palettes[desc.incoming_clut_instance];

	const auto &tex0 = desc.tex0.desc;
	if (uint32_t(tex0.CPSM) != PSMCT32 || tex0.CSM == TEX0Bits::CSM_LAYOUT_LINE || desc.csm1_mask != 0 || tex0.CSA > 15)
	{
		palette = {};
		return;
	}
	const bool nibbles = get_bits_per_pixel(uint32_t(tex0.PSM)) == 4;
	uint64_t sum = 0;
	const bool known = add(sum, spans(PSMCT32, 1, 0, 0, nibbles ? 8 : 16, nibbles ? 2 : 16), uint32_t(tex0.CBP));
	for (uint32_t row = uint32_t(tex0.CSA); row < (nibbles ? uint32_t(tex0.CSA) + 1 : 16u); row++)
		palette[row] = known ? mix(sum, nibbles ? 0 : row) : 0;
}

uint64_t TextureContents::key(const TextureDescriptor &desc)
{
	const auto &tex0 = desc.tex0.desc;
	const uint32_t psm = uint32_t(tex0.PSM);
	if (!is_palette_format(psm) || uint32_t(tex0.CPSM) != PSMCT32 || desc.samples != 1 ||
	    desc.clamp.desc.WMS == CLAMPBits::REGION_REPEAT || desc.clamp.desc.WMT == CLAMPBits::REGION_REPEAT)
		return 0;

	uint64_t sum = mix(psm | uint64_t(desc.rect.x) << 6 | uint64_t(desc.rect.y) << 17 | uint64_t(desc.rect.levels) << 28,
	                   uint64_t(desc.rect.width) | uint64_t(desc.rect.height) << 16);
	sum = mix(sum, desc.clamp.bits);
	const bool nibbles = get_bits_per_pixel(psm) == 4;
	const auto &palette = palettes[desc.palette_bank];
	for (uint32_t row = uint32_t(tex0.CSA); row < (nibbles ? uint32_t(tex0.CSA) + 1 : 16u); row++)
	{
		if (palette[row] == 0)
			return 0;
		sum = mix(sum, palette[row]);
	}

	const uint32_t bases[] = { uint32_t(tex0.TBP0), uint32_t(desc.miptbp1_3.desc.TBP1), uint32_t(desc.miptbp1_3.desc.TBP2), uint32_t(desc.miptbp1_3.desc.TBP3),
	                           uint32_t(desc.miptbp4_6.desc.TBP1), uint32_t(desc.miptbp4_6.desc.TBP2), uint32_t(desc.miptbp4_6.desc.TBP3) };
	const uint32_t strides[] = { uint32_t(tex0.TBW), uint32_t(desc.miptbp1_3.desc.TBW1), uint32_t(desc.miptbp1_3.desc.TBW2), uint32_t(desc.miptbp1_3.desc.TBW3),
	                             uint32_t(desc.miptbp4_6.desc.TBW1), uint32_t(desc.miptbp4_6.desc.TBW2), uint32_t(desc.miptbp4_6.desc.TBW3) };
	for (uint32_t level = 0; level < desc.rect.levels; level++)
		if (!add(sum, spans(psm, strides[level], desc.rect.x >> level, desc.rect.y >> level, std::max(1u, desc.rect.width >> level),
		                    std::max(1u, desc.rect.height >> level)), bases[level]))
			return 0;
	return sum | 1;
}

Vulkan::ImageHandle TextureContents::find(uint64_t key)
{
	auto found = images.find(key);
	if (!key || found == images.end())
		return {};
	found->second.users++;
	return found->second.image;
}

void TextureContents::keep(uint64_t key, Vulkan::ImageHandle image)
{
	image_bytes += uint64_t(image->get_width()) * image->get_height() * 4;
	held[image.get()] = key;
	images[key] = { std::move(image), frame, 1 };
}

bool TextureContents::release(const Vulkan::Image &image)
{
	auto found = held.find(&image);
	if (found == held.end())
		return false;
	auto &kept = images.at(found->second);
	kept.users--;
	kept.used = frame;
	return true;
}

std::vector<Vulkan::ImageHandle> TextureContents::next_frame()
{
	std::vector<Vulkan::ImageHandle> dropped;
	// A race has about 200 textures in view, 20 MiB.
	const bool full = image_bytes > 128u * 1024 * 1024;
	if (++frame % 64 != 0 && !full)
		return dropped;
	for (auto it = images.begin(); it != images.end();)
	{
		auto &image = it->second.image;
		if (it->second.users != 0 || it->second.used + (full ? 2 : 600) >= frame)
		{
			++it;
			continue;
		}
		image_bytes -= uint64_t(image->get_width()) * image->get_height() * 4;
		held.erase(image.get());
		dropped.push_back(std::move(image));
		it = images.erase(it);
	}
	return dropped;
}
}
