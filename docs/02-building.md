# Building

YurbaDisplay is seven static libraries and a test (`display_test`), built with CMake and Ninja:

| Target | Header | What it has |
| --- | --- | --- |
| `yurba-display` | `yurba/display/window.h`, `yurba/display/gpu.h` | Windows, message windows, GPU choice |
| `yurba-display-d3d11` | `yurba/display/d3d11.h` | The Direct3D 11 device and surface |
| `yurba-display-image` | `yurba/display/image.h` | Pictures read and written through Windows Imaging Component |
| `yurba-display-d3d12` | `yurba/display/d3d12.h` | The Direct3D 12 device and surface |
| `yurba-display-vulkan` | `yurba/display/vulkan.h` | The Vulkan device and surface |
| `yurba-display-draw` | `yurba/display/draw.h`, `yurba/display/video.h` | 2D drawing, video frames and window frames on Direct2D, shaders on Direct3D 11, Direct3D 12 or Vulkan, or in software (brings `yurba-display-d3d11` and `yurba-display-gpu`) |
| `yurba-display-gpu` | `yurba/display/gpu/device.h` | Drawing on Direct3D 11, Direct3D 12 and Vulkan (brings the three device targets) |

Each API target brings `yurba-display` with it; `yurba-display-image` needs none of the others.

## Requirements

| Name | Version | Where |
| --- | --- | --- |
| Visual Studio | 2026 18.11 LTSC or 18.12+ with "Desktop development with C++" (MSVC v145; CMake and Ninja come with it) | https://visualstudio.microsoft.com/ |
| CMake | 3.28+ | with Visual Studio |

The library uses Direct3D 11, Direct3D 12, DXGI 1.2+, DirectComposition and DWM, all part of Windows 10 and 11. Vulkan
needs a GPU driver that has it; `vulkan-1.dll` is loaded at run time, so the library builds and runs without one, and
the Vulkan headers (Khronos, Apache-2.0 OR MIT) are in `third_party/vulkan/include`: no Vulkan SDK is needed. Mica and acrylic
need Windows 11; on Windows 10 those windows have no backdrop.

## Building from source

```
cmake --preset x64-release
cmake --build --preset x64-release
```

Run it from a Visual Studio developer prompt of the architecture you build (x64, or x86 for `x86-lite`). The output
is `build\<preset>\yurba-display*.lib`, `build\<preset>\YurbaDisplayConfig.cmake` and `dist\<preset>\display_test.exe`.

Every preset uses the DLL release CRT ([`/MD`](https://learn.microsoft.com/en-us/cpp/build/reference/md-mt-ld-use-run-time-library), in Debug too) and puts debug information into the objects ([`/Z7`](https://learn.microsoft.com/en-us/cpp/build/reference/z7-zi-zi-debug-information-format)). A
program that links the libraries must use the same CRT; build with other settings by passing
`-DCMAKE_MSVC_RUNTIME_LIBRARY=...` or by adding the folder to your own project (below).

| Preset | What it is |
| --- | --- |
| `x64-release`, `x64-lite`, `x86-lite` | Release (`x64-lite` is the same build as `x64-release`) |
| `x64-debug` | Debug code with the release CRT |
| `x64-memcheck` | [AddressSanitizer](https://learn.microsoft.com/en-us/cpp/sanitizers/asan) (`/fsanitize=address`, `_DISABLE_STL_ANNOTATION`) |
| `x64-fuzzer` | AddressSanitizer with libFuzzer coverage |
| `x64-ltcg` | Release with link-time code generation (`/GL`, `/LTCG`) |

The library is built as C++20; its headers need C++17 (designated initializers in your own code need C++20).

## Using it from another CMake project

Add the folder: the libraries are built with your project's compiler settings and CRT, and the test is not built.

```cmake
add_subdirectory(path/to/YurbaDisplay YurbaDisplay)
target_link_libraries(my_app PRIVATE yurba-display-d3d11)
```

Or link a build made with a preset:

```cmake
find_package(YurbaDisplay CONFIG REQUIRED PATHS path/to/YurbaDisplay/build/x64-release NO_DEFAULT_PATH)
target_link_libraries(my_app PRIVATE yurba-display-d3d11)
```

The targets bring their include folders and the Windows libraries they need: `yurba-display` has `dxgi`, `dcomp`, `dwmapi`, `shcore`, `user32`, `gdi32` and
`advapi32`; `-d3d11` adds `d3d11`, `-d3d12` adds `d3d12`, `-vulkan` adds the Vulkan headers and links nothing, and `-gpu` adds
`d3dcompiler`. The gpu drawing backend's shaders are built with `fxc` from the Windows SDK.

Their SPIR-V is in `src/draw/gpu/spirv`. After a change to `src/draw/gpu/*.hlsl` make it again with
[Slang](https://github.com/shader-slang/slang) in `YURBA_SLANG` (`../deps/slang` by default); `display_test` fails while it
is out of date:

```powershell
cmake --build --preset x64-release --target yurba-display-spirv
```

Next: [API](03-api.md).
