#include "cpu.h"

#include <windows.h>

#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace cpu
			{
				namespace
				{
					BITMAPINFO top_down(int width, int height)
					{
						BITMAPINFO bi{};
						bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
						bi.bmiHeader.biWidth = width;
						bi.bmiHeader.biHeight = -height;
						bi.bmiHeader.biPlanes = 1;
						bi.bmiHeader.biBitCount = 32;
						bi.bmiHeader.biCompression = BI_RGB;
						return bi;
					}

					// A window's frame in memory, put on the window with GDI.
					class cpu_window_surface : public window_surface
					{
						public:
							explicit cpu_window_surface(HWND hwnd) : m_hwnd(hwnd), m_context(new_context()) {}

							bool prepare(uint32_t width, uint32_t height) override
							{
								if(!width || !height) return false;

								if(!m_frame || m_frame->width() != width || m_frame->height() != height)
								{
									m_frame = std::make_shared<pixmap>(width, height, alpha::premultiplied);
									m_complete = false;
								}

								return true;
							}

							bool complete() const override { return m_complete; }

							void set_complete() override { m_complete = true; }

							bitmap_ptr frame() override { return m_frame; }

							uint32_t width() const override { return m_frame ? m_frame->width() : 0; }

							uint32_t height() const override { return m_frame ? m_frame->height() : 0; }

							context* begin_draw() override
							{
								if(!m_frame) return nullptr;

								m_context->set_target(m_frame.get());
								m_context->begin_draw();
								return m_context.get();
							}

							bool end_draw() override
							{
								m_context->end_draw();
								m_context->set_target(nullptr);
								return true;
							}

							bool scroll(int dx, int dy) override
							{
								if(!m_frame) return false;

								const int w = static_cast<int>(m_frame->width());
								const int h = static_cast<int>(m_frame->height());
								if(std::abs(dx) >= w || std::abs(dy) >= h) return false;

								// rows in the order that keeps each source row until it has moved
								const int first = dy > 0 ? h - 1 : 0;
								const int step = dy > 0 ? -1 : 1;
								for(int y = first; y >= 0 && y < h; y += step)
								{
									const int from = y - dy;
									if(from < 0 || from >= h) continue;

									const int x0 = std::max(0, dx);
									const int x1 = std::min(w, w + dx);
									std::memmove(m_frame->row(y) + x0, m_frame->row(from) + x0 - dx, size_t(x1 - x0) * 4);
								}

								return true;
							}

							bool present() override
							{
								if(!m_frame) return false;

								pixmap* shown = m_frame.get();
								if(m_overlay)
								{
									if(!m_shown || m_shown->width() != m_frame->width() || m_shown->height() != m_frame->height())
										m_shown = std::make_shared<pixmap>(m_frame->width(), m_frame->height(), alpha::premultiplied);

									*m_shown = *m_frame;
									m_context->set_target(m_shown.get());
									m_context->begin_draw();
									m_overlay(*m_context, m_frame);
									m_context->end_draw();
									m_context->set_target(nullptr);
									shown = m_shown.get();
								}

								const int w = static_cast<int>(shown->width());
								const int h = static_cast<int>(shown->height());
								const BITMAPINFO bi = top_down(w, h);

								HDC dc = GetDC(m_hwnd);
								if(!dc) return false;

								SetDIBitsToDevice(dc, 0, 0, w, h, 0, 0, 0, h, shown->row(0), &bi, DIB_RGB_COLORS);
								ReleaseDC(m_hwnd, dc);
								return true;
							}

							void set_margin_color(const color&) override {}

							void set_margin(uint32_t) override {}

							void release() override
							{
								m_frame.reset();
								m_shown.reset();
							}

							void set_overlay(std::function<void(context& c, const bitmap_ptr& frame)> fn) override
							{
								m_overlay = std::move(fn);
							}

						private:
							HWND m_hwnd;
							std::unique_ptr<context> m_context;
							pixmap_ptr m_frame;
							pixmap_ptr m_shown;
							bool m_complete = false;
							std::function<void(context& c, const bitmap_ptr& frame)> m_overlay;
					};

					// Reads the dc's pixels, draws over them and writes them back when the drawing ends.
					class cpu_dc_target : public dc_target
					{
						public:
							context* bind(HDC__* dc, int left, int top, int right, int bottom) override
							{
								const int w = right - left;
								const int h = bottom - top;
								if(!dc || w <= 0 || h <= 0) return nullptr;

								m_dc = dc;
								m_left = left;
								m_top = top;
								m_pixels = std::make_shared<pixmap>(w, h, alpha::premultiplied);

								// the dc's pixels, opaque
								BITMAPINFO bi = top_down(w, h);
								void* bits = nullptr;
								HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
								HDC mem = CreateCompatibleDC(dc);
								if(dib && mem)
								{
									HGDIOBJ old = SelectObject(mem, dib);
									BitBlt(mem, 0, 0, w, h, dc, left, top, SRCCOPY);
									GdiFlush();
									for(int y = 0; y < h; ++y)
									{
										const uint32_t* from = static_cast<const uint32_t*>(bits) + size_t(y) * w;
										for(int x = 0; x < w; ++x)
											m_pixels->row(y)[x] = from[x] | 0xff000000u;
									}

									SelectObject(mem, old);
								}

								if(mem) DeleteDC(mem);
								if(dib) DeleteObject(dib);

								m_context = new_context({}, [this] { write_back(); });
								m_context->set_target(m_pixels.get());
								return m_context.get();
							}

						private:
							void write_back()
							{
								if(!m_pixels || !m_dc) return;

								const int w = static_cast<int>(m_pixels->width());
								const int h = static_cast<int>(m_pixels->height());
								const BITMAPINFO bi = top_down(w, h);
								SetDIBitsToDevice(m_dc, m_left, m_top, w, h, 0, 0, 0, h, m_pixels->row(0), &bi, DIB_RGB_COLORS);
							}

							HDC m_dc = nullptr;
							int m_left = 0;
							int m_top = 0;
							pixmap_ptr m_pixels;
							std::unique_ptr<context> m_context;
					};

					class cpu_device : public device
					{
						public:
							uint64_t adapter_luid() override { return 0; }

							void gpu_memory(uint64_t& local, uint64_t& non_local) override
							{
								local = 0;
								non_local = 0;
							}

							uint64_t generation() const override { return 1; }

							void lost(uint64_t) override {}

							uint32_t max_bitmap_size() override { return 16384; }

							bool software() const override { return true; }

							void trim(uint32_t) override {}

							context& thread_context() override
							{
								thread_local std::unique_ptr<context> c = new_context();
								return *c;
							}

							std::unique_ptr<context> new_context() override { return cpu::new_context(); }

							bool paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(context&)>& draw) override
							{
								if(!pixels || width <= 0 || height <= 0) return false;

								pixmap px(width, height, alpha::premultiplied);
								px.write(0, 0, width, height, pixels, width * 4);

								std::unique_ptr<context> c = cpu::new_context();
								c->set_target(&px);
								c->begin_draw();
								draw(*c);
								c->end_draw();
								c->set_target(nullptr);

								std::memcpy(pixels, px.row(0), size_t(width) * height * 4);
								return true;
							}

							std::unique_ptr<window_surface> create_window_surface(HWND__* hwnd) override
							{
								return std::make_unique<cpu_window_surface>(hwnd);
							}

							std::unique_ptr<dc_target> create_dc_target() override { return std::make_unique<cpu_dc_target>(); }
					};
				} // namespace

				device& backend_device()
				{
					static cpu_device d;
					return d;
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
