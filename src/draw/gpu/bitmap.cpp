#include "bitmap.h"

#include <algorithm>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				namespace
				{
					thread_local std::vector<pending*> t_pending;
				} // namespace

				void pending::add(pending* p)
				{
					if(std::find(t_pending.begin(), t_pending.end(), p) == t_pending.end()) t_pending.push_back(p);
				}

				void pending::remove(pending* p)
				{
					std::erase(t_pending, p);
				}

				void pending::draw_all()
				{
					// drawing removes them from the list
					const std::vector<pending*> now = t_pending;
					for(pending* p : now)
						p->draw_pending();
				}

				bitmap_ptr make_bitmap(const std::shared_ptr<backend>& b, uint32_t width, uint32_t height, const bitmap_options& o,
				                       const void* pixels, uint32_t pitch)
				{
					if(!b || !width || !height) return nullptr;

					if(o.cpu_read)
					{
						draw::device_lock lock;
						std::unique_ptr<dg::readback> r = b->dev->create_readback(dg::format::bgra8_unorm, width, height);
						return r ? std::make_shared<gpu_bitmap>(b, std::move(r), o.mode) : nullptr;
					}

					// a new bitmap is transparent, as Direct2D's are
					texture_ptr t = b->create(width, height, o.target, pixels, pitch ? pitch : width * 4, true);
					return t ? std::make_shared<gpu_bitmap>(b, std::move(t), o.mode) : nullptr;
				}

				gpu_bitmap::gpu_bitmap(std::shared_ptr<backend> owner, texture_ptr texture, alpha mode)
					: m_owner(std::move(owner)),
					  m_texture(std::move(texture)),
					  m_mode(mode),
					  m_width(m_texture->width()),
					  m_height(m_texture->height())
				{
				}

				gpu_bitmap::gpu_bitmap(std::shared_ptr<backend> owner, std::unique_ptr<dg::readback> pixels, alpha mode)
					: m_owner(std::move(owner)),
					  m_pixels(std::move(pixels)),
					  m_mode(mode),
					  m_width(m_pixels->desc().width),
					  m_height(m_pixels->desc().height)
				{
				}

				gpu_bitmap::~gpu_bitmap()
				{
					if(!m_pixels) return;

					draw::device_lock lock;
					m_pixels.reset();
				}

				bool gpu_bitmap::copy_from(const point* at, bitmap& from, const rect* source)
				{
					auto* f = dynamic_cast<gpu_bitmap*>(&from);
					if(!f || !f->m_texture || f == this || f->m_owner != m_owner) return false;

					pending::draw_all();

					const uint32_t x = at ? static_cast<uint32_t>(at->x) : 0;
					const uint32_t y = at ? static_cast<uint32_t>(at->y) : 0;
					uint32_t left = 0;
					uint32_t top = 0;
					uint32_t right = f->width();
					uint32_t bottom = f->height();

					if(source)
					{
						left = static_cast<uint32_t>(source->left);
						top = static_cast<uint32_t>(source->top);
						right = static_cast<uint32_t>(source->right);
						bottom = static_cast<uint32_t>(source->bottom);
					}

					// the copy stays within both
					right = std::min({right, f->width(), left + (m_width > x ? m_width - x : 0)});
					bottom = std::min({bottom, f->height(), top + (m_height > y ? m_height - y : 0)});
					if(right <= left || bottom <= top) return true;

					draw::device_lock lock;
					backend& b = *m_owner;
					dg::texture* src = b.use(f->m_texture.get());
					const dg::box area = {left, top, 0, right - left, bottom - top, 1};

					if(m_pixels)
						b.dev->cmd().copy_texture(*m_pixels, x, y, *src, area);
					else
						b.dev->cmd().copy_texture(*b.use(m_texture.get(), true), x, y, *src, area);

					b.give_back();
					return true;
				}

				bool gpu_bitmap::write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch)
				{
					if(!m_texture || x + width > m_width || y + height > m_height) return false;

					pending::draw_all();

					draw::device_lock lock;
					backend& b = *m_owner;
					b.dev->cmd().write_texture(*b.use(m_texture.get(), true), 0, 0, {x, y, 0, width, height, 1}, pixels, pitch);
					b.give_back();
					b.worked(0, uint64_t(width) * height * 4);
					return true;
				}

				bool gpu_shared_picture::update(bitmap& from, const std::vector<rect>& parts)
				{
					auto* f = dynamic_cast<gpu_bitmap*>(&from);
					if(!f || !f->texture() || f->texture()->external() || f->width() != m_texture->width() ||
					   f->height() != m_texture->height())
						return false;

					pending::draw_all();

					// in one submission, so the program never samples a part of it
					draw::device_lock lock;
					backend& b = *m_owner;
					if(b.generation != shared::get().generation()) return false;

					for(const rect& r : parts)
					{
						const auto left = static_cast<uint32_t>(std::max(0.0f, r.left));
						const auto top = static_cast<uint32_t>(std::max(0.0f, r.top));
						const uint32_t right = std::min(f->width(), static_cast<uint32_t>(std::max(0.0f, r.right)));
						const uint32_t bottom = std::min(f->height(), static_cast<uint32_t>(std::max(0.0f, r.bottom)));
						if(right <= left || bottom <= top) continue;

						b.dev->cmd().copy_texture(m_texture->get(), left, top, f->texture()->get(),
						                          {left, top, 0, right - left, bottom - top, 1});
					}

					b.publish(m_texture->get());
					return b.generation == shared::get().generation();
				}

				const uint8_t* gpu_bitmap::map(uint32_t& pitch)
				{
					if(!m_pixels) return nullptr;

					pending::draw_all();

					draw::device_lock lock;
					return m_pixels->map(pitch);
				}

				void gpu_bitmap::unmap()
				{
					draw::device_lock lock;
					if(m_pixels) m_pixels->unmap();
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
