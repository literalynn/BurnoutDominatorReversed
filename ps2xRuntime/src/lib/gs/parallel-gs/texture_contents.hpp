// SPDX-License-Identifier: LGPL-3.0+
// [Burnout] The game streams its textures: it uploads the ones a frame draws with again every frame, in turn into the
// same part of GS memory, and each came out of the texture cache only to be decoded again. Here every block of GS memory
// has a number that stands for its content, made from a hash of the upload that wrote it. A texture whose blocks and
// palette have the numbers of one decoded before gets that image, and the GPU decodes nothing.

#pragma once

#include "gs_renderer.hpp"
#include <unordered_map>

namespace ParallelGS
{
class TextureContents
{
public:
	explicit TextureContents(uint32_t vram_size);

	// GS memory written by the game, and by anything whose content is not known here.
	void upload(const CopyDescriptor &copy, const PageRect &rect);
	void forget(const PageRect &rect);
	void forget_all();
	void load_palette(uint32_t instance, const PaletteUploadDescriptor &desc);

	// 0: not known. Only textures with a palette count: what else the game uploads are the frames of its videos.
	uint64_t key(const TextureDescriptor &desc);
	Vulkan::ImageHandle find(uint64_t key);
	void keep(uint64_t key, Vulkan::ImageHandle image);
	// The page tracker is done with an image it got from one of these two. False: the image is not from here.
	bool release(const Vulkan::Image &image);
	// The images to recycle: a pass still to be recorded may read them, so they are not destroyed here.
	std::vector<Vulkan::ImageHandle> next_frame();

private:
	struct Span
	{
		uint32_t block;           // from the base address
		uint8_t touched, covered; // the block's four columns, a bit each
	};
	struct Image
	{
		Vulkan::ImageHandle image;
		uint64_t used;
		uint32_t users; // in the page tracker: two addresses can hold the same texture
	};

	const std::vector<Span> &spans(uint32_t psm, uint32_t stride, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
	bool add(uint64_t &sum, const std::vector<Span> &area, uint32_t base) const;

	uint32_t block_mask;
	std::vector<uint64_t> blocks;  // 0: not known, Mixed: see columns
	std::vector<uint64_t> columns; // four a block
	std::vector<std::array<uint64_t, 16>> palettes; // for each CLUT instance, its rows of 16 colours
	std::unordered_map<uint64_t, std::vector<Span>> areas;
	std::unordered_map<uint64_t, Image> images;
	std::unordered_map<const Vulkan::Image *, uint64_t> held;
	uint64_t image_bytes = 0, frame = 0;
};
}
