# GPU

`yurba/display/gpu/device.h`, namespace `yurba::display::gpu`, target `yurba-display-gpu`. One interface for drawing on
Direct3D 11, Direct3D 12 and Vulkan: buffers, textures, samplers, shaders, pipelines with their state baked in, commands
recorded in order, and swap chains. The program brings shader code for each API (DXBC for Direct3D, SPIR-V for Vulkan)
and the bindings it reads.

```cpp
namespace gpu = yurba::display::gpu;

auto dev = gpu::device::create(gpu::api::vulkan);
auto chain = dev->create_swap_chain(hwnd, width, height);
auto frame = dev->create_texture({.width = width, .height = height, .usage = gpu::texture_sampled | gpu::texture_render_target});

gpu::targets t;
t.color[0].tex = frame.get();
t.count = 1;

gpu::commands& cmd = dev->cmd();
cmd.set_targets(t);
cmd.set_viewport({0, 0, float(width), float(height)});
const float blue[4] = {0, 0, 1, 1};
cmd.clear(blue, 1.0f);
// set_pipeline, set_vertex_buffer, set_constants, set_texture, draw...

chain->copy_from(*frame, false);
dev->submit();
chain->present(true);
dev->next_frame();
```

## `device`

| Member | What it does |
| --- | --- |
| `static create(api, const device_options&)` | `api::d3d11`, `d3d12` or `vulkan`; null if the API can't start on this computer. |
| `static adopt(d3d11::device)` | Direct3D 11 on a device made elsewhere; its owner's lock is held around every use of the commands. |
| `kind()`, `caps()`, `adapter_luid()`, `adapter_name()`, `warp()` | The API, what it can do, the GPU. |
| `native()` | `ID3D11Device*`, `ID3D12Device*` or `VkDevice`. |
| `max_samples(format, wanted)` | The most samples up to `wanted` a target of that format takes (1: none). |
| `create_buffer(desc, data)` | A vertex or index buffer, filled with `data` when given. |
| `create_texture(desc, pixels, row_bytes)` | A 2D texture, an array or a 3D texture; `levels = 0` asks for the full mip chain. `pixels` fill level 0. |
| `wrap_texture(native, desc)` | Direct3D 11: an `ID3D11Texture2D*` of the device made elsewhere, described by `desc`; null on the other APIs. |
| `create_readback(format, width, height)` | Pixels the CPU reads: `commands::copy_texture` writes them, `map(pitch)` waits for that and gives them, `unmap()`. |
| `open_texture(handle, desc)`, `open_fence(handle)` | Direct3D 12 and Vulkan: a texture and an [`ID3D11Fence`](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_3/nn-d3d11_3-id3d11fence) of a Direct3D 11 device on the same GPU, by NT handles, which stay the caller's. `fence::value()` is what the fence has reached. |
| `acquire(texture, fence, value)` | What is submitted from now on waits for `value` and may use the texture. |
| `release(texture, fence, value, now)` | The texture is Direct3D 11's again, and the fence gets `value` when the GPU is done. Submitted at once, or with the frame when `now` is false. |
| `share(options)` | Direct3D 12 and Vulkan: a second device on the same native device and queue, for another thread. Call it on this device's thread; either may go first. Resources belong to the device that made them. Null on Direct3D 11. |
| `publish(texture)` | Submits what was recorded and makes the texture ready for `view_of` on the sharing device. Call it after each change. |
| `view_of(std::shared_ptr<texture>)` | A published texture of the sharing device, for sampling. It keeps the texture alive until the GPU is done with it. |
| `get_sampler(desc)` | Made once per description and kept with the device. |
| `create_shader(desc, error)` | Null with `error` when the API refuses the code. |
| `get_pipeline(desc)` | Made on first use and kept; null when the API refuses it, which is reported once. |
| `forget_shader(shader*)` | Drops the pipelines of a shader that goes away. |
| `create_swap_chain(hwnd, width, height, options)` | A swap chain in a window. |
| `cmd()` | The command recorder. |
| `submit()` | Sends what was recorded to the GPU. |
| `next_frame()` | After the frame was presented: waits until the GPU is done with the frame before it. |
| `wait_idle()`, `lost()` | Waits for the GPU; the device was lost and must be made again. |
| `timers_new_frame(enabled)`, `timer_ms(id)` | GPU time of the sections `commands::timer_begin`/`timer_end` marked, a few frames late. |
| `debug_messages()` | The API's warnings and errors since the last call, each text once. |

`device_options`: `choice` and `adapter_luid` pick the GPU as for the other devices (see [API](03-api.md)),
`force_warp` asks for WARP (Vulkan: a CPU device if there is one), `frame_latency` is the frames the CPU may queue
ahead (2, up to 8), `frame_draws` the draws a Direct3D 12 frame has descriptors for (12500), `upload_block` the size of an upload ring's
chunk (16 MB) and `memory_block` the size of a Vulkan memory block (64 MB).

`device_caps`: `generate_mips` (`commands::generate_mips` works; otherwise the program writes the levels),
`shared_textures` (`texture_shared`, Direct3D 11 only) and `open_textures` (`open_texture` and `open_fence`).

`YURBA_D3D_DEBUG=1` turns on the Direct3D debug layer or Vulkan's validation layer where it is installed;
`debug_messages()` returns what they report.

## Resources

| Type | Description |
| --- | --- |
| `buffer_desc` | `size`, `usage`: `buffer_vertex`, `buffer_index` (32-bit indices). |
| `texture_desc` | `kind` (`tex2d`, `tex2d_array`, `tex3d`), `fmt`, `width`, `height`, `depth` (layers or slices), `levels`, `samples`, `usage`: `texture_sampled`, `texture_render_target`, `texture_depth`, `texture_shared`. |
| `sampler_desc` | `min`, `mag`, `mip` filters, `mipmapped` (false: level 0 only), `u`, `v`, `w` (`clamp`, `wrap`), `anisotropy` (above 1, with all filters linear). |
| `target_view` | One level of one layer of a texture as a draw target. |

`texture::native()` is the `ID3D11Resource*`, `ID3D12Resource*` or `VkImage`. A depth texture is 32-bit float on every
API.

## Shaders and bindings

Every API gets the same binding model: constant buffers in slots `b0`..`b13`, textures on units `t0`..`t31` seen by
both stages, and per stage up to 16 samplers (`s0`..`s15`), each one taking the sampler of a texture unit.

| `shader_desc` | Description |
| --- | --- |
| `vs`, `ps` | DXBC for Direct3D, SPIR-V for Vulkan. |
| `inputs` | Each vertex input: the `location` vertex attributes name it by, its HLSL `semantic` and `semantic_index` (Direct3D), its `spirv_location` (Vulkan). |
| `vertex`, `fragment` | `stage_bindings`: the constant slots a stage reads and their sizes, the texture units and the shape each is read as (`tex2d`, `tex2d_array`, `tex3d`, `tex2d_ms`, `cube`), and `sampler_units`: the texture unit of each sampler slot. |
| `name` | Used in messages. |

SPIR-V uses descriptor set 0: constant slot N at binding N, texture unit N at `k_spirv_textures + N` (16) and the
sampler of unit N at `k_spirv_samplers + N` (48). `reflect_spirv(code, bindings, inputs, error)` reads the bindings and
the input locations from such code; on Vulkan `sampler_units` lists the units whose samplers the stage reads.

A unit the shader reads with nothing bound reads zeros. A sampler slot with no sampler bound samples with the default
`sampler_desc`.

## Pipelines

`pipeline_desc` holds everything a draw needs besides its bindings: the shader, the vertex `streams` (stride,
per-instance, attributes by location), `prim` (`triangle_list`, `triangle_strip`), `cull_back` (fronts are clockwise),
`wireframe`, `depth_clip`, `scissor`, the depth test (`depth_test`, `depth_write`, `depth_compare`), `blend` (factors
for colour and alpha, `inv_src1_color` and `inv_src1_alpha` for dual-source blending, `alpha_to_coverage`), and the target formats, depth format and sample count. Shader inputs that
no stream feeds read (0, 0, 0, 1).

## Commands

`commands` records in order and the GPU runs it in that order. Bindings stay until they are changed.

| Member | What it does |
| --- | --- |
| `set_targets`, `set_viewport`, `set_scissor` | The targets of the next draws; the scissor is used by pipelines with `scissor` on. |
| `set_pipeline`, `set_vertex_buffer`, `set_index_buffer` | |
| `set_constants(slot, data, size)` | Copied at once: a later change of `data` doesn't reach the draws recorded before. |
| `set_texture(unit, texture, sampler)` | |
| `draw`, `draw_indexed` | With instances and first vertex, index or instance. |
| `clear(color, depth, rect)` | The targets set, only inside `rect` when one is given. |
| `write_buffer`, `write_texture` | Ordered with the draws around them; texture rows are `row_bytes` apart. |
| `copy_texture(dst, x, y, src, box)` | A region of level 0 into a texture or a readback of the same format. |
| `generate_mips` | Levels from level 0 (`caps().generate_mips`). |
| `resolve(dst, src)` | Multisampled colour or depth into a single-sampled texture of the same size and format; depth takes sample 0. |
| `read_texture(texture, layer, box, out)` | Waits for the GPU and copies a region out, rows tightly packed. |
| `timer_begin(id)`, `timer_end(id)` | A timed section, ids 0..31; sections don't nest. |
| `state_changed()` | Direct3D 11: other code used the immediate context, so the next draw sets everything again. |

A texture that is also a target of the draw reads nothing, except a depth target the pipeline doesn't write, which is
read while it is tested.

## Swap chains

| Member | What it does |
| --- | --- |
| `copy_from(frame, flip_rows)` | Copies a texture of the swap chain's size into the next buffer, rows turned over with `flip_rows`. |
| `present(vsync)` | After `device::submit`; returns `present_result`. |
| `resize(width, height)`, `width()`, `height()` | |

`swap_chain_options`: `vsync_off_tears` (a present without vsync isn't held to the refresh rate) and `buffers`. A
Vulkan swap chain always has the window's client size.

## Row order

Rows go as each API has them. A program that keeps OpenGL's row order (row 0 at the bottom) flips clip y in its
Direct3D shaders, leaves its Vulkan shaders as they are, and presents with `copy_from(frame, true)`.

Next: [Architecture](04-architecture.md).
