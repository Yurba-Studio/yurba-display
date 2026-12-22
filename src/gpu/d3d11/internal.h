#pragma once

#include "../common.h"

#include <yurba/display/d3d11.h>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <map>
#include <unordered_map>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace d11
			{
				using Microsoft::WRL::ComPtr;

				class device_impl;

				class buffer_impl : public buffer
				{
					public:
						buffer_impl(device_impl& owner, const buffer_desc& d, ComPtr<ID3D11Buffer> b)
							: m_owner(owner), m_buffer(std::move(b))
						{
							m_desc = d;
						}

						~buffer_impl() override;

						ID3D11Buffer* get() const { return m_buffer.Get(); }

					private:
						device_impl& m_owner;
						ComPtr<ID3D11Buffer> m_buffer;
				};

				class texture_impl : public texture
				{
					public:
						texture_impl(device_impl& owner, const texture_desc& d, ComPtr<ID3D11Resource> r);
						~texture_impl() override;

						void* native() const override { return m_resource.Get(); }

						ID3D11Resource* resource() const { return m_resource.Get(); }

						ID3D11ShaderResourceView* srv();
						ID3D11RenderTargetView* rtv(uint32_t layer, uint32_t level);
						ID3D11DepthStencilView* dsv(bool read_only);

					private:
						device_impl& m_owner;
						ComPtr<ID3D11Resource> m_resource;
						ComPtr<ID3D11ShaderResourceView> m_srv;
						std::map<uint32_t, ComPtr<ID3D11RenderTargetView>> m_rtv;
						ComPtr<ID3D11DepthStencilView> m_dsv[2];
				};

				class readback_impl : public readback
				{
					public:
						readback_impl(device_impl& owner, const texture_desc& d, ComPtr<ID3D11Texture2D> t)
							: m_owner(owner), m_texture(std::move(t))
						{
							m_desc = d;
						}

						const uint8_t* map(uint32_t& pitch) override;
						void unmap() override;

						ID3D11Texture2D* get() const { return m_texture.Get(); }

					private:
						device_impl& m_owner;
						ComPtr<ID3D11Texture2D> m_texture;
				};

				class sampler_impl : public sampler
				{
					public:
						sampler_impl(const sampler_desc& d, ComPtr<ID3D11SamplerState> s)
						{
							m_desc = d;
							m_state = std::move(s);
						}

						ID3D11SamplerState* get() const { return m_state.Get(); }

					private:
						ComPtr<ID3D11SamplerState> m_state;
				};

				class shader_impl : public shader
				{
					public:
						shader_impl(const shader_desc& d, ComPtr<ID3D11VertexShader> vs, ComPtr<ID3D11PixelShader> ps)
						{
							m_desc = d;
							m_vs = std::move(vs);
							m_ps = std::move(ps);
						}

						ID3D11VertexShader* vs() const { return m_vs.Get(); }

						ID3D11PixelShader* ps() const { return m_ps.Get(); }

					private:
						ComPtr<ID3D11VertexShader> m_vs;
						ComPtr<ID3D11PixelShader> m_ps;
				};

				class pipeline_impl : public pipeline
				{
					public:
						explicit pipeline_impl(const pipeline_desc& d) { m_desc = d; }

						ComPtr<ID3D11InputLayout> layout;
						ComPtr<ID3D11RasterizerState> rasterizer;
						ComPtr<ID3D11DepthStencilState> depth;
						ComPtr<ID3D11BlendState> blend;
						D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
						bool needs_zero = false; // an input no stream has: the (0, 0, 0, 1) buffer after the streams
						bool depth_writes = false;
				};

				class commands_impl : public commands
				{
					public:
						explicit commands_impl(device_impl& owner);

						void set_targets(const targets& t) override;
						void set_viewport(const viewport& v) override;
						void set_scissor(const RECT& r) override;
						void set_pipeline(const pipeline* p) override;
						void set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset) override;
						void set_index_buffer(const buffer* b) override;
						void set_constants(uint32_t slot, const void* data, size_t size) override;
						void set_texture(uint32_t unit, const texture* t, const sampler* s) override;
						void draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) override;
						void draw_indexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
						                  uint32_t first_instance) override;
						void clear(const float color[4], float depth, const RECT* rect) override;
						void write_buffer(buffer& b, uint64_t offset, const void* data, size_t size) override;
						void write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
						                   uint32_t row_bytes) override;
						void copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region) override;
						void copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region) override;
						void generate_mips(texture& t) override;
						void resolve(texture& dst, texture& src) override;
						bool read_texture(texture& t, uint32_t layer, const box& region, void* out) override;
						void timer_begin(int id) override;
						void timer_end(int id) override;

						void state_changed() override { invalidate(); }

						// after a pass of the backend's own, or something else used the context: everything is set again
						void invalidate();
						// a texture going away: off the units and targets
						void forget(const texture_impl* t);
						void forget(const buffer_impl* b);
						// a shader going away: its pipelines go too
						void forget(const shader* s);

					private:
						device_impl& m_owner;
						ID3D11DeviceContext* m_ctx;

						targets m_targets;
						bool m_targets_dirty = true;
						viewport m_viewport;
						bool m_viewport_dirty = true;
						RECT m_scissor{};
						bool m_scissor_dirty = true;
						const pipeline_impl* m_pipeline = nullptr;

						struct stream
						{
								ID3D11Buffer* buffer = nullptr;
								UINT offset = 0;
						};

						stream m_streams[k_vertex_streams];
						ID3D11Buffer* m_index = nullptr;
						// what each slot reads, and the slot's buffers by size (a buffer of another size would read other bytes past
						// the data, or none)
						ID3D11Buffer* m_constants[k_constant_slots] = {};
						std::unordered_map<uint32_t, ComPtr<ID3D11Buffer>> m_constant_buffers[k_constant_slots];

						struct unit
						{
								texture_impl* tex = nullptr;
								const sampler_impl* smp = nullptr;
						};

						unit m_units[k_texture_units];

						// what the context has
						const pipeline_impl* m_last_pipeline = nullptr;
						ID3D11RasterizerState* m_last_rs = nullptr;
						ID3D11DepthStencilState* m_last_ds = nullptr;
						ID3D11BlendState* m_last_bs = nullptr;
						ID3D11VertexShader* m_last_vs = nullptr;
						ID3D11PixelShader* m_last_ps = nullptr;
						ID3D11InputLayout* m_last_layout = nullptr;
						D3D11_PRIMITIVE_TOPOLOGY m_last_topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
						std::array<ID3D11RenderTargetView*, k_max_targets> m_last_rtv{};
						int m_last_rtv_count = -1;
						ID3D11DepthStencilView* m_last_dsv = nullptr;

						void apply_targets(bool read_only_depth);
						bool prepare();
						void clear_scissored(const float color[4], float depth, const RECT& rect);
				};

				class swap_chain_impl : public swap_chain
				{
					public:
						swap_chain_impl(device_impl& owner, std::unique_ptr<d3d11::surface> s) : m_owner(owner), m_surface(std::move(s)) {}

						bool resize(uint32_t width, uint32_t height) override;
						void copy_from(texture& frame, bool flip_rows) override;
						present_result present(bool vsync) override;

						uint32_t width() const override { return static_cast<uint32_t>(m_surface->width()); }

						uint32_t height() const override { return static_cast<uint32_t>(m_surface->height()); }

					private:
						device_impl& m_owner;
						std::unique_ptr<d3d11::surface> m_surface;
						ComPtr<ID3D11RenderTargetView> m_rtv;
						ID3D11Texture2D* m_back = nullptr;
				};

				class device_impl : public device
				{
					public:
						explicit device_impl(std::shared_ptr<d3d11::device> d);
						~device_impl() override;

						api kind() const override { return api::d3d11; }

						const device_caps& caps() const override { return m_caps; }

						uint64_t adapter_luid() const override { return m_device->adapter_luid(); }

						std::string adapter_name() const override;

						bool warp() const override { return m_device->warp(); }

						void* native() const override { return m_dev; }

						uint32_t max_samples(format f, uint32_t wanted) const override;

						std::unique_ptr<buffer> create_buffer(const buffer_desc& desc, const void* data) override;
						std::unique_ptr<texture> create_texture(const texture_desc& desc, const void* pixels, uint32_t row_bytes) override;
						std::unique_ptr<texture> wrap_texture(void* native, const texture_desc& desc) override;
						std::unique_ptr<readback> create_readback(format fmt, uint32_t width, uint32_t height) override;
						const sampler* get_sampler(const sampler_desc& desc) override;
						std::unique_ptr<shader> create_shader(const shader_desc& desc, std::string& error) override;
						const pipeline* get_pipeline(const pipeline_desc& desc) override;
						void forget_shader(const shader* s) override;
						std::unique_ptr<swap_chain> create_swap_chain(HWND window, uint32_t width, uint32_t height,
						                                              const swap_chain_options& options) override;

						commands& cmd() override { return *m_cmd; }

						void submit() override {}

						void next_frame() override {}

						void wait_idle() override;

						bool lost() const override { return m_lost; }

						void timers_new_frame(bool enabled) override;

						float timer_ms(int id) const override { return id >= 0 && id < k_timers ? m_timer_ms[id] : 0.0f; }

						std::vector<std::string> debug_messages() override;

						ID3D11Device* dev() const { return m_dev; }

						ID3D11DeviceContext* ctx() const { return m_ctx; }

						const std::shared_ptr<d3d11::device>& display_device() const { return m_device; }

						commands_impl& commands_of() { return *m_cmd; }

						void set_lost() { m_lost = true; }

						// the backend's own passes: a triangle over the viewport, uv (0, 0) at its top-left
						ComPtr<ID3D11VertexShader> fullscreen_vs;
						ComPtr<ID3D11PixelShader> clear_ps;
						ComPtr<ID3D11PixelShader> depth_resolve_ps;
						ComPtr<ID3D11PixelShader> copy_ps;
						ComPtr<ID3D11PixelShader> copy_flip_ps;
						ComPtr<ID3D11Buffer> clear_cb;
						ComPtr<ID3D11RasterizerState> plain_rs;
						ComPtr<ID3D11RasterizerState> scissor_rs;
						ComPtr<ID3D11DepthStencilState> always_ds;
						ComPtr<ID3D11DepthStencilState> off_ds;
						ComPtr<ID3D11BlendState> opaque_bs;
						ComPtr<ID3D11Buffer> zero_vb;

						static constexpr int k_timers = 32;
						bool timers_on = false;
						int timer_ring = 0;
						ComPtr<ID3D11Query> timer_queries[k_timers][3][2];
						bool timer_used[k_timers][3] = {};

					private:
						std::shared_ptr<d3d11::device> m_device;
						ID3D11Device* m_dev = nullptr;
						ID3D11DeviceContext* m_ctx = nullptr;
						device_caps m_caps;
						std::unique_ptr<commands_impl> m_cmd;
						std::unordered_map<uint32_t, std::unique_ptr<sampler_impl>> m_samplers;
						std::unordered_map<std::string, std::unique_ptr<pipeline_impl>> m_pipelines;
						bool m_lost = false;

						ComPtr<ID3D11Query> m_disjoint[3];
						bool m_disjoint_open[3] = {};
						float m_timer_ms[k_timers] = {};

						ComPtr<ID3D11InfoQueue> m_info;
						std::vector<std::string> m_seen;
				};

				ComPtr<ID3D11VertexShader> compile_vs(ID3D11Device* dev, const char* source);
				ComPtr<ID3D11PixelShader> compile_ps(ID3D11Device* dev, const char* source);
			} // namespace d11
		} // namespace gpu
	} // namespace display
} // namespace yurba
