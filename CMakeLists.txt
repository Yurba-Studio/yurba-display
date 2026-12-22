cmake_minimum_required(VERSION 3.28)
project(YurbaDisplay LANGUAGES CXX)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(YD_DEFINES _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# yurba-display: windows and GPU choice. Each graphics API is a target of its own on top of it.
add_library(yurba-display STATIC
    src/common/adapter.cpp
    src/common/swap_chain.cpp
    src/window/window.cpp
    src/window/message_window.cpp
    src/window/monitor.cpp
)
target_include_directories(yurba-display PUBLIC include)
target_link_libraries(yurba-display PUBLIC dxgi dcomp dwmapi shcore user32 gdi32 advapi32)

add_library(yurba-display-d3d11 STATIC src/d3d11/device.cpp src/d3d11/surface.cpp)
target_link_libraries(yurba-display-d3d11 PUBLIC yurba-display d3d11)

# Pictures read and written through Windows Imaging Component.
add_library(yurba-display-image STATIC src/image/image.cpp)
target_include_directories(yurba-display-image PUBLIC include)
target_link_libraries(yurba-display-image PUBLIC windowscodecs ole32 oleaut32)

add_library(yurba-display-d3d12 STATIC src/d3d12/device.cpp src/d3d12/surface.cpp)
target_link_libraries(yurba-display-d3d12 PUBLIC yurba-display d3d12)

# The Vulkan headers come with the library; vulkan-1.dll is loaded at run time, so nothing is linked.
add_library(yurba-display-vulkan STATIC src/vulkan/loader.cpp src/vulkan/device.cpp src/vulkan/surface.cpp)
target_include_directories(yurba-display-vulkan PUBLIC third_party/vulkan/include)
target_link_libraries(yurba-display-vulkan PUBLIC yurba-display)

add_library(yurba-display-gpu STATIC src/gpu/common.cpp src/gpu/d3d11/device.cpp src/gpu/d3d11/commands.cpp
    src/gpu/d3d12/device.cpp src/gpu/d3d12/commands.cpp src/gpu/vulkan/device.cpp src/gpu/vulkan/commands.cpp
    src/gpu/vulkan/reflect.cpp)
target_link_libraries(yurba-display-gpu PUBLIC yurba-display-d3d11 yurba-display-d3d12 yurba-display-vulkan d3dcompiler)

# 2D drawing: shapes, paints, bitmaps, effects and text; the d2d backend is Direct2D, DirectWrite and WIC on one shared
# Direct3D 11 device; the gpu backend draws through display::gpu on that device, the cpu backend in memory.
add_library(yurba-display-draw STATIC src/draw/types.cpp src/draw/path.cpp src/draw/box_shadow.cpp src/draw/coverage.cpp src/draw/raster.cpp src/draw/glyphs.cpp
    src/draw/cpu/blend.cpp src/draw/cpu/blur.cpp src/draw/cpu/context.cpp src/draw/cpu/device.cpp src/draw/cpu/effects.cpp
    src/draw/cpu/filters.cpp src/draw/cpu/pixmap.cpp src/draw/cpu/record.cpp
    src/draw/cpu/resample.cpp src/draw/cpu/shader.cpp src/draw/cpu/shadow.cpp src/draw/cpu/text.cpp src/draw/d2d/draw.cpp src/draw/d2d/geometry.cpp src/draw/d2d/shadow_cache.cpp src/draw/d2d/shared.cpp src/draw/d2d/video.cpp src/draw/d2d/window_surface.cpp
    src/draw/gpu/atlas.cpp src/draw/gpu/backend.cpp src/draw/gpu/bitmap.cpp src/draw/gpu/context.cpp src/draw/gpu/device.cpp src/draw/gpu/effects.cpp src/draw/gpu/layers.cpp src/draw/gpu/plan.cpp src/draw/gpu/texture.cpp src/draw/gpu/window_surface.cpp
    src/draw/gpu/shapes.cpp src/draw/gpu/text.cpp)
target_link_libraries(yurba-display-draw PUBLIC yurba-display-d3d11 yurba-display-gpu d2d1 dwrite windowscodecs dxguid ole32)

# The gpu backend's shaders, compiled by fxc from the Windows SDK into headers of bytecode.
file(GLOB YD_SDK_BINS "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/10.*")
list(SORT YD_SDK_BINS ORDER DESCENDING)
list(TRANSFORM YD_SDK_BINS APPEND /x64)
find_program(YD_FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64" ${YD_SDK_BINS} REQUIRED)
set(YD_SHADERS ${CMAKE_CURRENT_BINARY_DIR}/shaders)
foreach(shader quad plain filter)
    set(source ${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu/${shader}.hlsl)
    foreach(stage vs ps)
        add_custom_command(OUTPUT ${YD_SHADERS}/${shader}_${stage}.h
            COMMAND ${CMAKE_COMMAND} -E make_directory ${YD_SHADERS}
            COMMAND ${YD_FXC} /nologo /O3 /E ${stage}_main /T ${stage}_5_0 /Vn k_${shader}_${stage} /Fh ${YD_SHADERS}/${shader}_${stage}.h ${source}
            DEPENDS ${source} VERBATIM)
        target_sources(yurba-display-draw PRIVATE ${YD_SHADERS}/${shader}_${stage}.h)
    endforeach()
endforeach()
target_include_directories(yurba-display-draw PRIVATE ${YD_SHADERS})

# For Vulkan the same shaders are in src/draw/gpu/spirv. After a change to them build yurba-display-spirv, which needs
# the Slang compiler in YURBA_SLANG.
set(YURBA_SLANG "${CMAKE_CURRENT_SOURCE_DIR}/../deps/slang" CACHE PATH "Slang, for yurba-display-spirv")
if(PROJECT_IS_TOP_LEVEL AND EXISTS "${YURBA_SLANG}/include/slang.h")
    add_executable(yurba_spirv EXCLUDE_FROM_ALL tools/spirv/spirv.cpp)
    target_compile_features(yurba_spirv PRIVATE cxx_std_20)
    target_include_directories(yurba_spirv PRIVATE ${YURBA_SLANG}/include)
    target_link_libraries(yurba_spirv PRIVATE ${YURBA_SLANG}/lib/slang.lib)
    add_custom_target(yurba-display-spirv
        COMMAND ${CMAKE_COMMAND} -E env --modify PATH=path_list_prepend:${YURBA_SLANG}/bin $<TARGET_FILE:yurba_spirv>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu/spirv ${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu/quad.hlsl ${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu/plain.hlsl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu/filter.hlsl
        VERBATIM)
endif()

set(YD_TARGETS yurba-display yurba-display-d3d11 yurba-display-image yurba-display-draw yurba-display-d3d12 yurba-display-vulkan yurba-display-gpu)
foreach(t ${YD_TARGETS})
    target_compile_definitions(${t} PRIVATE ${YD_DEFINES})
    target_compile_features(${t} PRIVATE cxx_std_20)
endforeach()

if(PROJECT_IS_TOP_LEVEL)
    get_filename_component(YD_PRESET ${CMAKE_BINARY_DIR} NAME)

    add_executable(display_test tests/display_test.cpp tests/display_test_gpu.cpp tests/display_test_d2d.cpp tests/display_test_image.cpp tests/display_test_rhi.cpp tests/display_test_draw.cpp tests/display_test_host.cpp)
    target_compile_definitions(display_test PRIVATE ${YD_DEFINES} YD_SHADER_SOURCES="${CMAKE_CURRENT_SOURCE_DIR}/src/draw/gpu")
    target_compile_features(display_test PRIVATE cxx_std_20)
    target_link_libraries(display_test PRIVATE yurba-display-d3d11 yurba-display-draw yurba-display-image yurba-display-d3d12 yurba-display-vulkan yurba-display-gpu)
    set_target_properties(display_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/dist/${YD_PRESET})
    # the DLL CRT next to the test (Visual Studio's redist files)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP ON)
    include(InstallRequiredSystemLibraries)
    list(FILTER CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS INCLUDE REGEX "(vcruntime|msvcp)140[^/]*\\.dll$")
    add_custom_command(TARGET display_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} $<TARGET_FILE_DIR:display_test>
        VERBATIM)

    # find_package(YurbaDisplay CONFIG PATHS <this folder>/build/<preset>). yurba_libs and YURBA_IMPORTED_LIBS are what
    # yurba_require of the Yurba projects builds and relinks by.
    export(TARGETS ${YD_TARGETS} FILE ${CMAKE_BINARY_DIR}/YurbaDisplayTargets.cmake)
    add_custom_target(yurba_libs)
    add_dependencies(yurba_libs ${YD_TARGETS})
    set(_config "include_guard(GLOBAL)\ninclude(\"\${CMAKE_CURRENT_LIST_DIR}/YurbaDisplayTargets.cmake\")\n")
    string(APPEND _config "set_property(GLOBAL APPEND PROPERTY YURBA_IMPORTED_LIBS")
    foreach(t ${YD_TARGETS})
        string(APPEND _config " \"$<TARGET_LINKER_FILE:${t}>\"")
    endforeach()
    string(APPEND _config ")\n")
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/YurbaDisplayConfig.cmake CONTENT "${_config}")
endif()
