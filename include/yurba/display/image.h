#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace yurba
{
	namespace display
	{
		enum class pixel_format
		{
			gray8,
			gray16,
			rgb8,
			rgba8, // straight alpha
			bgra8, // straight alpha
			pbgra8 // premultiplied alpha: what Direct2D draws
		};

		size_t bytes_per_pixel(pixel_format format);

		// Rows top to bottom, tightly packed.
		struct image
		{
				uint32_t width = 0;
				uint32_t height = 0;
				pixel_format format = pixel_format::rgba8;
				std::vector<uint8_t> pixels;

				bool empty() const { return pixels.empty(); }

				const uint16_t* data16() const { return reinterpret_cast<const uint16_t*>(pixels.data()); }

				uint16_t* data16() { return reinterpret_cast<uint16_t*>(pixels.data()); }
		};

		struct decode_options
		{
				// larger pictures are refused: a hostile file must not exhaust memory
				uint32_t max_side = 32767;
				uint64_t max_pixels = 100000000;
		};

		// The first frame of anything Windows Imaging Component reads (PNG, JPEG, GIF, BMP, ICO, TIFF, WebP, and HEIF or
		// AVIF where their codecs are installed), converted to format. Empty if unreadable. Any thread.
		image decode_image(const void* data, size_t size, pixel_format format, const decode_options& options = {});
		image load_image(const std::wstring& path, pixel_format format, const decode_options& options = {});
		image load_image(const std::string& utf8_path, pixel_format format, const decode_options& options = {});

		// The picture's size without its pixels; false if unreadable.
		bool image_size(const void* data, size_t size, uint32_t& width, uint32_t& height);

		// Decodes into memory the caller gives once the size is known: target returns width x height pixels, tightly packed,
		// or null to stop.
		using image_target = std::function<void*(uint32_t width, uint32_t height)>;
		bool decode_image_to(const void* data, size_t size, pixel_format format, const image_target& target,
		                     const decode_options& options = {});

		// pixels (rgba8, bgra8 or pbgra8, rows stride bytes apart) scaled to new_width x new_height into out, tightly packed;
		// the Fant filter, made for shrinking. Any thread.
		bool scale_image(const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format, uint32_t new_width,
		                 uint32_t new_height, void* out);

		enum class image_container
		{
			png,
			jpeg
		};

		// format: rgb8, rgba8, bgra8 or gray8 (pbgra8 is written unpremultiplied). quality: 0..1, JPEG only.
		bool encode_image(const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format,
		                  image_container container, std::string& out, float quality = 0.92f);
		bool save_image(const std::wstring& path, const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format,
		                image_container container = image_container::png, float quality = 0.92f);
		bool save_image(const std::string& utf8_path, const void* pixels, uint32_t width, uint32_t height, size_t stride,
		                pixel_format format, image_container container = image_container::png, float quality = 0.92f);
	} // namespace display
} // namespace yurba
