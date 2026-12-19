#pragma once

#include "backend.h"
#include "../glyphs.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				// How the system blends text: Direct2D's gamma and contrast, which the atlas leaves to the shader.
				struct text_params
				{
						float gamma_curve[4] = {};
						float cleartype_contrast = 0;
						float grayscale_contrast = 0;
				};

				const text_params& system_text_params();

				// Glyph coverage from DirectWrite in one texture, at each phase Direct2D places glyphs at: red, green and blue per
				// subpixel with ClearType, alpha otherwise. Used while the drawing device's lock is held.
				class glyph_atlas
				{
					public:
						enum class mode : uint8_t
						{
							grayscale,
							cleartype,
							aliased
						};

						struct key
						{
								IDWriteFontFace* face = nullptr;
								float em = 0;
								// the device scale along each axis
								float sx = 1;
								float sy = 1;
								uint16_t glyph = 0;
								uint8_t phase_x = 0;
								uint8_t phase_y = 0;
								mode m = mode::grayscale;

								bool operator==(const key&) const = default;
						};

						// texels at (x, y), drawn at the glyph's whole pixel plus (left, top); empty for a blank glyph
						struct entry
						{
								int x = 0;
								int y = 0;
								int w = 0;
								int h = 0;
								int left = 0;
								int top = 0;
						};

						explicit glyph_atlas(backend& owner) : m_owner(owner) {}

						~glyph_atlas();

						// the entries of keys, drawn first where missing; false if they don't fit even in an empty atlas
						bool find(const std::vector<key>& keys, std::vector<entry>& out);

						const texture_ptr& texture() const { return m_texture; }

					private:
						struct key_hash
						{
								size_t operator()(const key& k) const;
						};

						struct shelf
						{
								int y = 0;
								int h = 0;
								int x = 0;
						};

						bool make(int size);
						bool place(int w, int h, int& x, int& y);
						bool draw(const std::vector<key>& keys, const std::vector<size_t>& missing, std::vector<entry>& out);
						void upload(const glyph_mask& g, const entry& e);

						backend& m_owner;
						int m_size = 0;
						texture_ptr m_texture;
						std::vector<shelf> m_shelves;
						std::unordered_map<key, entry, key_hash> m_entries;
						// the faces keys point at stay alive while their glyphs are here
						std::unordered_map<IDWriteFontFace*, ComPtr<IDWriteFontFace>> m_faces;
				};
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
