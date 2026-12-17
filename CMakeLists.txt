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

# Direct2D, DirectWrite and WIC on one shared Direct3D 11 device, and window frames presented through it.
add_library(yurba-display-d2d STATIC src/d2d/shared.cpp src/d2d/video.cpp src/d2d/window_surface.cpp)
target_link_libraries(yurba-display-d2d PUBLIC yurba-display-d3d11 d2d1 dwrite windowscodecs dxguid ole32)

add_library(yurba-display-d3d12 STATIC src/d3d12/device.cpp src/d3d12/surface.cpp)
target_link_libraries(yurba-display-d3d12 PUBLIC yurba-display d3d12)

# The Vulkan headers come with the library; vulkan-1.dll is loaded at run time, so nothing is linked.
add_library(yurba-display-vulkan STATIC src/vulkan/loader.cpp src/vulkan/device.cpp src/vulkan/surface.cpp)
target_include_directories(yurba-display-vulkan PUBLIC third_party/vulkan/include)
target_link_libraries(yurba-display-vulkan PUBLIC yurba-display)

set(YD_TARGETS yurba-display yurba-display-d3d11 yurba-display-d2d yurba-display-d3d12 yurba-display-vulkan)
foreach(t ${YD_TARGETS})
    target_compile_definitions(${t} PRIVATE ${YD_DEFINES})
    target_compile_features(${t} PRIVATE cxx_std_20)
endforeach()

if(PROJECT_IS_TOP_LEVEL)
    get_filename_component(YD_PRESET ${CMAKE_BINARY_DIR} NAME)

    add_executable(display_test tests/display_test.cpp tests/display_test_gpu.cpp tests/display_test_d2d.cpp)
    target_compile_definitions(display_test PRIVATE ${YD_DEFINES})
    target_compile_features(display_test PRIVATE cxx_std_20)
    target_link_libraries(display_test PRIVATE yurba-display-d3d11 yurba-display-d2d yurba-display-d3d12 yurba-display-vulkan)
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
