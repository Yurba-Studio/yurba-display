#include "context.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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
					constexpr uint32_t k_copy = 0;
					constexpr uint32_t k_color_matrix = 1;
					constexpr uint32_t k_blur = 2;
					constexpr uint32_t k_affine = 3;
					constexpr uint32_t k_composite = 4;
					constexpr uint32_t k_blend = 5;
					constexpr uint32_t k_alpha_mask = 6;
					constexpr uint32_t k_resample = 7;
					constexpr uint32_t k_tables = 8;
					constexpr uint32_t k_morphology = 9;
					constexpr uint32_t k_arithmetic = 10;

					constexpr uint32_t k_clamp = 1;
					constexpr uint32_t k_nearest = 2;
					constexpr uint32_t k_alpha_only = 4;
					constexpr uint32_t k_tinted = 8;
					constexpr uint32_t k_edge = 16;
					constexpr uint32_t k_dilate = 32;

					// scratch textures grow in steps, so that more of them fit the next run
					constexpr int k_scratch_step = 64;
					constexpr int k_max_size = 16384;
					constexpr int64_t k_max_pixels = int64_t{8192} * 8192;
					// gaussian samples each side of a pixel
					constexpr int k_max_taps = 256;

					raster::area grown(const raster::area& a, int x, int y)
					{
						if(is_empty(a)) return a;

						return {a.left - x, a.top - y, a.right + x, a.bottom + y};
					}

					void put(float out[4], const raster::area& a)
					{
						out[0] = static_cast<float>(a.left);
						out[1] = static_cast<float>(a.top);
						out[2] = static_cast<float>(a.right);
						out[3] = static_cast<float>(a.bottom);
					}

					// a's texels as the shader maps them
					void put_map(float out[4], const filtered& a)
					{
						if(!a.texture)
						{
							out[0] = 0;
							out[1] = 0;
							out[2] = 1;
							out[3] = 1;
							return;
						}

						out[0] = static_cast<float>(a.x);
						out[1] = static_cast<float>(a.y);
						out[2] = 1.0f / a.texture->width();
						out[3] = 1.0f / a.texture->height();
					}

					bool integer_translation(const matrix& m)
					{
						return m.m11 == 1 && m.m22 == 1 && m.m12 == 0 && m.m21 == 0 && m.dx == std::round(m.dx) && m.dy == std::round(m.dy);
					}
				} // namespace

				gpu_effect::gpu_effect(kind k)
				{
					m_settings.k = k;
					for(auto& table : m_settings.tables)
						for(int i = 0; i < 256; ++i)
							table[i] = static_cast<uint8_t>(i);
				}

				void gpu_effect::set_input(uint32_t index, image* in)
				{
					if(m_inputs.size() <= index) m_inputs.resize(index + 1);

					input& to = m_inputs[index];
					to = {};
					to.set = in != nullptr;
					if(!in) return;

					if(auto* e = dynamic_cast<gpu_effect*>(in))
					{
						to.effect = e->weak_from_this().lock();
						return;
					}

					if(auto* r = dynamic_cast<gpu_recording*>(in))
					{
						// an empty recording is a transparent input
						if(!r->pixels)
						{
							to.set = false;
							return;
						}

						to.texture = texture_of(*r->pixels);
						to.x = r->x;
						to.y = r->y;
						to.width = static_cast<int>(r->pixels->width());
						to.height = static_cast<int>(r->pixels->height());
						return;
					}

					auto* b = dynamic_cast<bitmap*>(in);
					if(!b) return;

					to.texture = texture_of(*b);
					to.mode = b->alpha_mode();
					to.width = static_cast<int>(b->width());
					to.height = static_cast<int>(b->height());
				}

				void gpu_effect::set_blur(float standard_deviation)
				{
					m_settings.sigma = standard_deviation;
				}

				void gpu_effect::set_hard_border(bool hard)
				{
					m_settings.hard = hard;
				}

				void gpu_effect::set_shadow_color(const color& c)
				{
					m_settings.shadow = c;
				}

				void gpu_effect::set_shadow_quality(bool)
				{
				}

				void gpu_effect::set_color_matrix(const float (&m)[20], bool clamp_output)
				{
					std::copy(m, m + 20, m_settings.matrix);
					m_settings.clamp = clamp_output;
				}

				void gpu_effect::set_opacity(float opacity)
				{
					m_settings.opacity = opacity;
				}

				void gpu_effect::set_crop(const rect& r)
				{
					m_settings.crop = r;
				}

				void gpu_effect::set_affine(const draw::matrix& m, interpolation filter)
				{
					m_settings.affine = m;
					m_settings.filter = filter;
				}

				void gpu_effect::set_blend(blend_mode mode)
				{
					m_settings.blend = mode;
				}

				void gpu_effect::set_composite(composite mode)
				{
					m_settings.mode = mode;
				}

				void gpu_effect::set_vertical(bool vertical)
				{
					m_settings.vertical = vertical;
				}

				void gpu_effect::set_tables(const float (&tables)[4][256])
				{
					for(int channel = 0; channel < 4; ++channel)
						for(int i = 0; i < 256; ++i)
							m_settings.tables[channel][i] =
								static_cast<uint8_t>(std::lround(std::clamp(tables[channel][i], 0.0f, 1.0f) * 255));
				}

				void gpu_effect::set_morphology(int rx, int ry, bool dilate)
				{
					m_settings.rx = rx;
					m_settings.ry = ry;
					m_settings.dilate = dilate;
				}

				void gpu_effect::set_arithmetic(const float (&k)[4])
				{
					std::copy(k, k + 4, m_settings.arithmetic);
				}

				const char* filter_runner::refusal(const gpu_effect& e, gpu_texture* target)
				{
					m_checked.clear();
					return refused_input(e, target);
				}

				const char* filter_runner::refused_input(const gpu_effect& e, gpu_texture* target)
				{
					for(const gpu_effect::input& in : e.inputs())
					{
						if(!in.set) continue;

						if(in.effect)
						{
							if(!m_checked.insert(in.effect.get()).second) continue;
							if(const char* why = refused_input(*in.effect, target)) return why;

							continue;
						}

						if(!in.texture) return "an effect input without a texture";
						if(in.texture.get() == target) return "the target as an effect input";
					}

					return nullptr;
				}

				bool filter_runner::run(backend& b, const gpu_effect& e, filtered& out)
				{
					if(m_generation != b.generation)
					{
						clear();
						m_generation = b.generation;
					}

					m_done.clear();
					const bool ok = on_device(b, [&] { return evaluate(e, out); });
					m_done.clear();
					return ok;
				}

				bool filter_runner::resample(backend& b, const filtered& in, const axis_map& x, const axis_map& y, const raster::area& area,
				                             filtered& out)
				{
					if(m_generation != b.generation)
					{
						clear();
						m_generation = b.generation;
					}

					const auto passes = [&]
					{
						// the rows the second pass reads, made by the first
						const float reach = 2 * y.stretch + 1;
						const float top = (area.top + 0.5f) * y.scale + y.offset - reach;
						const float bottom = (area.bottom - 0.5f) * y.scale + y.offset + reach;
						const raster::area rows = {area.left, std::max(in.area.top, static_cast<int>(std::floor(top))), area.right,
						                           std::min(in.area.bottom, static_cast<int>(std::ceil(bottom)))};

						filter_pass p{};
						p.mode[0] = k_resample;
						p.params[0] = x.scale;
						p.params[1] = x.offset;
						p.params[2] = x.stretch;

						filtered across;
						if(!pass(p, in, nullptr, rows, across)) return false;

						p.mode[1] = 1;
						p.params[0] = y.scale;
						p.params[1] = y.offset;
						p.params[2] = y.stretch;
						return pass(p, across, nullptr, area, out);
					};
					return on_device(b, passes);
				}

				bool filter_runner::composite(backend& b, const filtered& under, const filtered& image, draw::composite mode,
				                              const raster::area& area, filtered& out)
				{
					if(m_generation != b.generation)
					{
						clear();
						m_generation = b.generation;
					}

					const auto one = [&]
					{
						filter_pass p{};
						p.mode[0] = k_composite;
						p.mode[1] = static_cast<uint32_t>(mode);
						return pass(p, under, &image, area, out);
					};
					return on_device(b, one);
				}

				bool filter_runner::on_device(backend& b, const std::function<bool()>& work)
				{
					m_backend = &b;
					bool ok = false;
					{
						backend::scope scope(b);
						m_draws = 0;
						ok = work();

						b.dev->cmd().set_texture(0, nullptr, nullptr);
						b.dev->cmd().set_texture(1, nullptr, nullptr);
					}

					b.worked(m_draws, 0);
					m_backend = nullptr;
					return ok;
				}

				void filter_runner::drawn(backend& b)
				{
					for(texture_ptr& t : m_busy)
						b.keep(std::move(t));

					m_busy.clear();
				}

				void filter_runner::clear()
				{
					m_busy.clear();
				}

				bool filter_runner::input(const gpu_effect& e, size_t index, filtered& out)
				{
					out = {};
					if(index >= e.inputs().size()) return true;

					const gpu_effect::input& in = e.inputs()[index];
					if(in.effect) return evaluate(*in.effect, out);
					if(!in.texture) return !in.set;

					out.texture = in.texture;
					out.x = in.x;
					out.y = in.y;
					out.area = {in.x, in.y, in.x + in.width, in.y + in.height};
					out.mode = in.mode;
					return true;
				}

				bool filter_runner::evaluate(const gpu_effect& e, filtered& out)
				{
					auto done = m_done.find(&e);
					if(done != m_done.end())
					{
						out = done->second;
						return true;
					}

					filtered a;
					if(!input(e, 0, a) || !step(e, a, out)) return false;

					m_done.emplace(&e, out);
					return true;
				}

				bool filter_runner::step(const gpu_effect& e, const filtered& a, filtered& out)
				{
					const gpu_effect::settings& s = e.get();
					filter_pass p{};

					switch(s.k)
					{
					case effect::kind::gaussian_blur:
					case effect::kind::directional_blur:
						return blurred(a, s, false, out);
					case effect::kind::shadow:
						return blurred(a, s, true, out);
					case effect::kind::opacity:
						if(s.opacity == 1)
						{
							out = a;
							return true;
						}

						p.mode[0] = k_copy;
						p.params[0] = s.opacity;
						return pass(p, a, nullptr, a.area, out);
					case effect::kind::color_matrix:
						p.mode[0] = k_color_matrix;
						p.mode[2] = s.clamp ? k_clamp : 0;
						std::copy(s.matrix, s.matrix + 20, &p.rows[0][0]);
						return pass(p, a, nullptr, a.area, out);
					case effect::kind::crop:
						out = a;
						out.area = intersect(a.area, raster::outward(s.crop));
						return true;
					case effect::kind::affine:
						return moved(a, s, out);
					case effect::kind::blend:
						// input 0 the destination, input 1 the source
						return with_second(e, a, k_blend, static_cast<uint32_t>(s.blend), true, out);
					case effect::kind::composite:
						return composited(e, a, out);
					case effect::kind::alpha_mask:
						return with_second(e, a, k_alpha_mask, 0, false, out);
					case effect::kind::table_transfer:
						p.mode[0] = k_tables;
						std::memcpy(p.tables, s.tables, sizeof(p.tables));
						return pass(p, a, nullptr, a.area, out);
					case effect::kind::morphology:
						return morphed(a, s, out);
					case effect::kind::arithmetic:
						return with_second(e, a, k_arithmetic, 0, true, out);
					}

					return false;
				}

				bool filter_runner::moved(const filtered& a, const gpu_effect::settings& s, filtered& out)
				{
					// a move by whole pixels only changes where the pixels are read from
					if(integer_translation(s.affine))
					{
						const int dx = static_cast<int>(s.affine.dx);
						const int dy = static_cast<int>(s.affine.dy);

						out = a;
						out.x += dx;
						out.y += dy;
						out.area = {a.area.left + dx, a.area.top + dy, a.area.right + dx, a.area.bottom + dy};
						return true;
					}

					out = {};
					draw::matrix back = s.affine;
					if(!back.invert() || is_empty(a.area)) return true;

					filter_pass p{};
					p.mode[0] = k_affine;
					p.mode[2] = s.filter == interpolation::nearest ? k_nearest : 0;
					p.rows[0][0] = back.m11;
					p.rows[0][1] = back.m12;
					p.rows[0][2] = back.m21;
					p.rows[0][3] = back.m22;
					p.rows[1][0] = back.dx;
					p.rows[1][1] = back.dy;

					const rect from = {static_cast<float>(a.area.left), static_cast<float>(a.area.top), static_cast<float>(a.area.right),
					                   static_cast<float>(a.area.bottom)};
					return pass(p, a, nullptr, raster::outward(s.affine.bounds(from)), out);
				}

				// a pass over a and input 1: over both, or over a alone
				bool filter_runner::with_second(const gpu_effect& e, const filtered& a, uint32_t kind, uint32_t mode, bool both,
				                                filtered& out)
				{
					filtered b;
					if(!input(e, 1, b)) return false;

					filter_pass p{};
					p.mode[0] = kind;
					p.mode[1] = mode;
					std::copy(e.get().arithmetic, e.get().arithmetic + 4, p.params);
					return pass(p, a, &b, both ? united(a.area, b.area) : a.area, out);
				}

				// each input from the second on composited onto what the ones before it made, over all of them
				bool filter_runner::composited(const gpu_effect& e, const filtered& a, filtered& out)
				{
					const size_t count = e.inputs().size();
					std::vector<filtered> rest(count > 1 ? count - 1 : 0);
					raster::area all = a.area;
					for(size_t i = 0; i < rest.size(); ++i)
					{
						if(!input(e, i + 1, rest[i])) return false;

						all = united(all, rest[i].area);
					}

					filter_pass p{};
					p.mode[0] = k_composite;
					p.mode[1] = static_cast<uint32_t>(e.get().mode);

					out = a;
					for(const filtered& next : rest)
					{
						filtered made;
						if(!pass(p, out, &next, all, made)) return false;

						out = made;
					}

					return true;
				}

				// a gaussian blur, one axis after the other; past k_max_taps a side, a box of width n first and then the gaussian
				// sampled every n pixels, which follows the curve to about 1%
				bool filter_runner::blurred(const filtered& in, const gpu_effect::settings& s, bool shadow, filtered& out)
				{
					const bool unblurred = !shadow && s.sigma <= 0;
					if(unblurred || is_empty(in.area))
					{
						out = in;
						return true;
					}

					// a shadow with no blur still takes its colour
					const float sigma = std::max(s.sigma, 1e-3f);
					const int radius = static_cast<int>(std::ceil(3 * sigma));
					const int box = radius > k_max_taps ? (radius + k_max_taps - 1) / k_max_taps | 1 : 1;
					const int taps = (radius + box - 1) / box;

					// a hard border keeps the bounds and goes on with the edge pixels past them
					const bool soft = shadow || !s.hard;
					const uint32_t edge = soft ? 0 : k_edge;
					const uint32_t first = (shadow ? k_alpha_only : 0) | edge;

					filtered from = in;
					const bool one_axis = s.k == effect::kind::directional_blur;
					for(int axis = one_axis && s.vertical ? 1 : 0; axis < 2; ++axis)
					{
						const bool last_axis = axis == 1 || one_axis;

						filter_pass p{};
						p.mode[0] = k_blur;
						p.params[2 + axis] = 1;

						if(box > 1)
						{
							p.mode[2] = first;
							p.params[0] = 1e6f;
							p.params[1] = static_cast<float>(box / 2);

							filtered boxed;
							if(!pass(p, from, nullptr, soft ? grown(from.area, axis ? 0 : box / 2, axis ? box / 2 : 0) : from.area, boxed))
								return false;

							from = boxed;
						}

						p.mode[2] = last_axis ? (shadow ? k_tinted : 0) | edge : first;
						p.params[0] = sigma / box;
						p.params[1] = static_cast<float>(taps);
						p.params[2 + axis] = static_cast<float>(box);
						if(last_axis) premultiplied(s.shadow, 1, p.tint);

						const int reach = taps * box;
						const raster::area area = soft ? grown(from.area, axis ? 0 : reach, axis ? reach : 0) : from.area;

						filtered blurred_axis;
						if(!pass(p, from, nullptr, area, blurred_axis)) return false;

						from = blurred_axis;

						if(last_axis) break;
					}

					out = from;
					return true;
				}

				bool filter_runner::morphed(const filtered& in, const gpu_effect::settings& s, filtered& out)
				{
					out = in;
					const int reach[2] = {s.rx, s.ry};
					for(int axis = 0; axis < 2; ++axis)
					{
						const int r = reach[axis];
						if(r <= 0 || is_empty(out.area)) continue;

						filter_pass p{};
						p.mode[0] = k_morphology;
						p.mode[2] = s.dilate ? k_dilate : 0;
						p.params[1] = static_cast<float>(r);
						p.params[2 + axis] = 1;

						const filtered from = out;
						const raster::area area = s.dilate ? grown(from.area, axis ? 0 : r, axis ? r : 0) : from.area;
						if(!pass(p, from, nullptr, area, out)) return false;
					}

					return true;
				}

				bool filter_runner::pass(filter_pass& p, const filtered& a, const filtered* b, const raster::area& area, filtered& out)
				{
					out = {};
					out.area = area;
					if(is_empty(area)) return true;

					const int width = area.right - area.left;
					const int height = area.bottom - area.top;
					if(width > k_max_size || height > k_max_size || int64_t{width} * height > k_max_pixels) return false;

					out.texture = scratch(width, height);
					if(!out.texture) return false;

					out.x = area.left;
					out.y = area.top;

					p.out_rect[0] = 0;
					p.out_rect[1] = 0;
					p.out_rect[2] = static_cast<float>(width);
					p.out_rect[3] = static_cast<float>(height);
					p.out_size[0] = static_cast<float>(out.texture->width());
					p.out_size[1] = static_cast<float>(out.texture->height());
					p.out_origin[0] = static_cast<float>(area.left);
					p.out_origin[1] = static_cast<float>(area.top);
					put(p.a_area, a.area);
					put_map(p.a_map, a);

					const filtered none;
					const filtered& second = b ? *b : none;
					put(p.b_area, second.area);
					put_map(p.b_map, second);
					p.mode[3] = static_cast<uint32_t>(a.mode) | static_cast<uint32_t>(second.mode) << 2;

					backend& be = *m_backend;
					dg::texture* target = be.use(out.texture.get(), true);
					dg::texture* first_in = be.use(a.texture.get());
					dg::texture* second_in = be.use(second.texture.get());
					if(!target) return false;

					dg::commands& cmd = be.dev->cmd();
					dg::targets t;
					t.color[0].tex = target;
					t.count = 1;
					cmd.set_targets(t);
					cmd.set_viewport({0, 0, p.out_size[0], p.out_size[1], 0, 1});
					cmd.set_pipeline(be.filter);
					cmd.set_constants(0, &p, sizeof(p));
					cmd.set_texture(0, first_in, be.nearest);
					cmd.set_texture(1, second_in, be.nearest);
					cmd.draw(4);
					++m_draws;

					// a pass reads what earlier passes wrote: none of them is bound as a target and an input at once
					cmd.set_texture(0, nullptr, nullptr);
					cmd.set_texture(1, nullptr, nullptr);
					cmd.set_targets({});
					return true;
				}

				texture_ptr filter_runner::scratch(int width, int height)
				{
					const UINT w = static_cast<UINT>((width + k_scratch_step - 1) / k_scratch_step * k_scratch_step);
					const UINT h = static_cast<UINT>((height + k_scratch_step - 1) / k_scratch_step * k_scratch_step);
					// each pass fills the part it uses
					texture_ptr t = m_backend->take(w, h);
					if(!t) return nullptr;

					m_busy.push_back(t);
					return t;
				}

				// a Porter-Duff mode the blend state can't do: the target and the image composited into a texture, which replaces
				// the target there; the unbounded modes go over the whole clip, clearing where the image isn't
				bool gpu_context::composited_image(filtered f, const raster::area& shown, int ox, int oy, composite mode)
				{
					if(!m_target->readable())
					{
						m_why = "a target that can't be read";
						return false;
					}

					const bool unbounded = mode == composite::source_in || mode == composite::destination_in ||
					                       mode == composite::source_out || mode == composite::destination_atop ||
					                       mode == composite::source_copy;
					const raster::area placed = {shown.left + ox, shown.top + oy, shown.right + ox, shown.bottom + oy};
					const raster::area area = intersect(unbounded ? clip_area() : placed, clip_area());
					if(is_empty(area)) return true;

					f.x += ox;
					f.y += oy;
					f.area = placed;

					filtered under;
					under.texture = m_target;
					under.area = {0, 0, static_cast<int>(m_target->width()), static_cast<int>(m_target->height())};

					// the target and the image as drawn so far
					flush_gpu();

					filtered out;
					{
						draw::device_lock lock;
						std::shared_ptr<backend> be = current(m_api, m_generation);
						if(!be || !m_filters.composite(*be, under, f, mode, area, out)) return false;
					}

					const float w = static_cast<float>(out.texture->width());
					const float h = static_cast<float>(out.texture->height());
					const rect r = {static_cast<float>(area.left), static_cast<float>(area.top), static_cast<float>(area.right),
					                static_cast<float>(area.bottom)};

					instance& i = texture_quad(out.texture.get(), r, true);
					i.p0[0] = (r.left - out.x) / w;
					i.p0[1] = (r.top - out.y) / h;
					i.p0[2] = (r.right - out.x) / w;
					i.p0[3] = (r.bottom - out.y) / h;
					return true;
				}

				bool gpu_context::image_pixels(image& img, filtered& out)
				{
					out = {};
					if(auto* e = dynamic_cast<gpu_effect*>(&img))
					{
						m_why = m_filters.refusal(*e, m_target.get());
						if(m_why) return false;

						// the inputs as drawn so far
						flush_gpu();

						draw::device_lock lock;
						std::shared_ptr<backend> be = current(m_api, m_generation);
						return be && m_filters.run(*be, *e, out);
					}

					if(auto* r = dynamic_cast<gpu_recording*>(&img))
					{
						// nothing was drawn
						if(!r->pixels) return true;

						out.texture = texture_of(*r->pixels);
						out.x = r->x;
						out.y = r->y;
						out.area = {r->x, r->y, r->x + static_cast<int>(r->pixels->width()), r->y + static_cast<int>(r->pixels->height())};
						if(out.texture == m_target) m_why = "the target itself";
						return m_why == nullptr;
					}

					if(auto* b = dynamic_cast<bitmap*>(&img))
					{
						out.texture = texture_of(*b);
						out.area = {0, 0, static_cast<int>(b->width()), static_cast<int>(b->height())};
						out.mode = b->alpha_mode();
						if(!out.texture) m_why = "a bitmap of another backend";
						if(out.texture && out.texture == m_target) m_why = "the target itself";
						return m_why == nullptr;
					}

					m_why = "an image of another kind";
					return false;
				}

				void gpu_context::transformed_image(const filtered& f, const raster::area& shown, point moved, bool nearest)
				{
					const float w = static_cast<float>(f.texture->width());
					const float h = static_cast<float>(f.texture->height());

					const rect r = {moved.x + shown.left, moved.y + shown.top, moved.x + shown.right, moved.y + shown.bottom};
					instance& i = add(f.texture.get(), nearest, false);
					set_rect(i, r);
					set_transform(i);
					i.p0[0] = (shown.left - f.x) / w;
					i.p0[1] = (shown.top - f.y) / h;
					i.p0[2] = (shown.right - f.x) / w;
					i.p0[3] = (shown.bottom - f.y) / h;
					i.color[3] = 1;

					uint32_t flags = k_paint_bitmap;
					if(f.mode == alpha::ignore) flags |= k_alpha_ignore;
					if(f.mode == alpha::straight) flags |= k_alpha_straight;
					i.s[1] = static_cast<float>(flags);
				}

				bool gpu_context::image_quad(image& img, const point* offset, const rect* source, interpolation filter, composite mode)
				{
					const bool bounded_copy = mode == composite::bounded_source_copy;
					const bool quad = mode == composite::source_over || bounded_copy;

					filtered f;
					if(!image_pixels(img, f)) return false;
					if(!f.texture || is_empty(f.area)) return true;

					raster::area shown = f.area;
					if(source) shown = intersect(shown, raster::outward(*source));
					if(is_empty(shown)) return true;

					// image pixel p lands on user point at + p - from
					const point at = offset ? *offset : point{};
					const point from = source ? point{source->left, source->top} : point{};
					const float dx = at.x - from.x + m_transform.dx;
					const float dy = at.y - from.y + m_transform.dy;
					const bool moved_only = m_transform.m11 == 1 && m_transform.m22 == 1 && m_transform.m12 == 0 && m_transform.m21 == 0;
					const bool whole_pixels =
						dx == std::round(dx) && dy == std::round(dy) && from.x == std::round(from.x) && from.y == std::round(from.y);

					if(!moved_only || !whole_pixels)
					{
						if(mode != composite::source_over)
						{
							m_why = "a composite mode off whole pixels";
							return false;
						}

						const point moved = {at.x - from.x, at.y - from.y};
						transformed_image(f, shown, moved, filter == interpolation::nearest);
						return true;
					}

					const float w = static_cast<float>(f.texture->width());
					const float h = static_cast<float>(f.texture->height());

					const int ox = static_cast<int>(dx);
					const int oy = static_cast<int>(dy);
					if(!quad) return composited_image(f, shown, ox, oy, mode);

					const raster::area placed = {shown.left + ox, shown.top + oy, shown.right + ox, shown.bottom + oy};
					const raster::area area = intersect(placed, clip_area());
					if(is_empty(area)) return true;

					// texel = image pixel - (f.x, f.y) = device pixel - (ox + f.x, oy + f.y)
					const float tx = static_cast<float>(ox + f.x);
					const float ty = static_cast<float>(oy + f.y);
					const rect r = {static_cast<float>(area.left), static_cast<float>(area.top), static_cast<float>(area.right),
					                static_cast<float>(area.bottom)};

					instance& i = texture_quad(f.texture.get(), r, bounded_copy);
					if(f.mode == alpha::ignore) i.s[1] = static_cast<float>(static_cast<uint32_t>(i.s[1]) | k_alpha_ignore);
					if(f.mode == alpha::straight) i.s[1] = static_cast<float>(static_cast<uint32_t>(i.s[1]) | k_alpha_straight);
					i.p0[0] = (r.left - tx) / w;
					i.p0[1] = (r.top - ty) / h;
					i.p0[2] = (r.right - tx) / w;
					i.p0[3] = (r.bottom - ty) / h;
					return true;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
