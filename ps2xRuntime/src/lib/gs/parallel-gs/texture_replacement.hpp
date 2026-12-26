// SPDX-License-Identifier: LGPL-3.0+
// [Burnout] Texture packs (ps2x::TexturePack). A pack names an image after the hashes of a texture's GS blocks and of
// its palette. GS memory is the GPU's here, and the copy in host memory is left stale (page_tracker.cpp), so the front
// end keeps a copy of its own of what the game uploads, and of the palettes loaded from it: no readback, and what the
// GPU drew is not in it, so no render target is ever replaced. Only made when there is a pack.

#pragma once

#include "gs_renderer.hpp"
#include "runtime/texture_pack.h"
#include <unordered_map>

namespace ParallelGS
{
class TextureReplacement
{
public:
	TextureReplacement(ps2x::TexturePack &pack, uint32_t vram_size);

	// GS memory written by the game (rect: the blocks) or by the GPU.
	void upload(const CopyDescriptor &copy, const PageRect &rect);
	void write(const void *vram, size_t offset, size_t size);
	void forget(const PageRect &rect);
	// Drawn on, box's corners included. By the block: the game keeps palettes in the part of a page that its targets
	// leave free. top_byte: the high 8 bits of the words too.
	void draw(uint32_t base_page, uint32_t page_stride, uint32_t psm, const ivec4 &box, bool top_byte);
	void load_palette(uint32_t instance, const PaletteUploadDescriptor &desc);

	// The image that replaces this texture, if the pack has one and it is read. Otherwise it is asked for,
	// and cached (the texture's key in the cache) is handed to take_loaded's caller once it is there.
	Vulkan::ImageHandle find(const TextureDescriptor &desc, Util::Hash cached);

	// Once a frame: makes the images read since (some, the rest next frame); on_ready gets the cached textures to forget.
	template <typename OnReady>
	void take_loaded(GSRenderer &renderer, const OnReady &on_ready)
	{
		constexpr size_t MaxBytesPerFrame = 4 * 1024 * 1024;
		for (size_t bytes = 0; bytes < MaxBytesPerFrame;)
		{
			auto loaded = pack.takeLoaded();
			if (!loaded.entry)
				break;
			auto wait = waiting.find(loaded.entry);
			const size_t size = loaded.image ? loaded.image->data.size() : 0;
			keep(*loaded.entry, loaded.image ? renderer.create_replacement_texture(*loaded.image) : Vulkan::ImageHandle(),
			     size, renderer.get_replacement_budget());
			bytes += size;
			if (wait != waiting.end() && !loaded.entry->unusable)
				for (auto hash : wait->second)
					on_ready(hash);
			if (wait != waiting.end())
				waiting.erase(wait);
		}
		if (++frame % 600 == 0) // there may be room by now for the images that found none
		{
			for (auto *entry : refused)
				entry->unusable = entry->requested = false;
			refused.clear();
		}
	}

private:
	struct Palette
	{
		uint16_t entries[512]; // laid out as clut_write.comp does: low halves, then high halves
		uint32_t known;        // a bit for each 16 entries
	};
	struct Image
	{
		Vulkan::ImageHandle image;
		size_t bytes;
		uint64_t used;
	};

	bool make_key(const TextureDescriptor &desc, ps2x::TexturePackKey &key);
	void keep(ps2x::TexturePack::Entry &entry, Vulkan::ImageHandle image, size_t bytes, size_t budget);

	ps2x::TexturePack &pack;
	uint32_t vram_mask;
	std::vector<uint8_t> vram;
	std::vector<uint32_t> known;     // a bit for each block of a page: vram holds it
	std::vector<uint32_t> known_top; // the same for the top byte of its words, where a depth buffer has room for the sky
	std::vector<Palette> palettes; // one for each CLUT instance
	std::vector<uint8_t> texels;
	std::unordered_map<ps2x::TexturePack::Entry *, Image> images;
	std::unordered_map<ps2x::TexturePack::Entry *, std::vector<Util::Hash>> waiting;
	std::vector<ps2x::TexturePack::Entry *> refused; // unusable until there may be room for them
	size_t image_bytes = 0;
	uint64_t frame = 0;
};

// Writes a whole upload into a copy of GS memory; false for a format it does not know.
bool upload_to_host(void *vram, const CopyDescriptor &copy, uint32_t vram_mask);
}
