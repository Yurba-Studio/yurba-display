#pragma once

#include "backend.h"

#include <memory>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				// A BGRA texture of the backend's device, or pixels for the CPU that can only be copied into and mapped.
				class gpu_bitmap : public bitmap
				{
					public:
						gpu_bitmap(std::shared_ptr<backend> owner, texture_ptr texture, alpha mode);
						gpu_bitmap(std::shared_ptr<backend> owner, std::unique_ptr<dg::readback> pixels, alpha mode);
						~gpu_bitmap() override;

						uint32_t width() const override { return m_width; }

						uint32_t height() const override { return m_height; }

						alpha alpha_mode() const override { return m_mode; }

						bool copy_from(const point* at, bitmap& from, const rect* source) override;
						bool write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch) override;
						const uint8_t* map(uint32_t& pitch) override;
						void unmap() override;

						// null for pixels for the CPU
						const texture_ptr& texture() const { return m_texture; }

					private:
						std::shared_ptr<backend> m_owner;
						texture_ptr m_texture;
						std::unique_ptr<dg::readback> m_pixels;
						alpha m_mode = alpha::premultiplied;
						uint32_t m_width = 0;
						uint32_t m_height = 0;
				};

				// What record() drew, in pixels: the bitmap's top left at x, y of the recording's own space.
				class gpu_recording : public image
				{
					public:
						bitmap_ptr pixels;
						int x = 0;
						int y = 0;
				};

				// pixels written in, or transparent; null when the device can't make it
				bitmap_ptr make_bitmap(const std::shared_ptr<backend>& b, uint32_t width, uint32_t height, const bitmap_options& o,
				                       const void* pixels, uint32_t pitch);

				// A copy of a bitmap that the program whose device is drawn on samples.
				class gpu_shared_picture : public shared_picture
				{
					public:
						gpu_shared_picture(std::shared_ptr<backend> owner, texture_ptr texture)
							: m_owner(std::move(owner)), m_texture(std::move(texture))
						{
						}

						bool update(bitmap& from, const std::vector<rect>& parts) override;

						std::shared_ptr<dg::texture> texture() const override { return {m_texture, &m_texture->get()}; }

					private:
						std::shared_ptr<backend> m_owner;
						texture_ptr m_texture;
				};

				// Contexts of this thread with drawing not yet sent to the GPU, drawn before a bitmap is copied, written or read.
				class pending
				{
					public:
						virtual void draw_pending() = 0;

						static void add(pending* p);
						static void remove(pending* p);
						static void draw_all();
				};
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
