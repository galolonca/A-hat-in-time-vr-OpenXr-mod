cmake_minimum_required(VERSION 3.20)
project(HatInTimeVR LANGUAGES C CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)

# OpenXR SDK (static loader)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_LOADER ON CACHE BOOL "" FORCE)
set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_SYSTEM_JSONCPP OFF CACHE BOOL "" FORCE)
set(OPENXR_DEBUG_POSTFIX "" CACHE STRING "" FORCE)

FetchContent_Declare(
    openxr_sdk
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG release-1.1.65
    GIT_SHALLOW TRUE
)

# MinHook (static library)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(openxr_sdk minhook)

# Shared d3d9.dll proxy + VR mod
add_library(d3d9 SHARED
    src/d3d9_proxy.cpp
    src/d3d9_proxy.def
    src/d3d9_forwards.asm
    src/logger.cpp
    src/config.cpp
    src/vr_math.cpp
    src/vr_ik.cpp
    src/vr_net.cpp
    src/vr_camera.cpp
    src/vr_input.cpp
    src/d3d12_shaders.cpp
    src/openxr_manager.cpp
    src/vr_renderer.cpp
    src/ue3_hooks.cpp
)

set_target_properties(d3d9 PROPERTIES
    OUTPUT_NAME "d3d9"
    PREFIX ""
    SUFFIX ".dll"
)

target_include_directories(d3d9 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${minhook_SOURCE_DIR}/include
)

target_compile_definitions(d3d9 PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    XR_USE_PLATFORM_WIN32
    XR_USE_GRAPHICS_API_D3D12
)

target_compile_options(d3d9 PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/EHsc;/MP;/wd4100;/wd4201>
)

target_link_libraries(d3d9 PRIVATE
    openxr_loader
    minhook
    d3d12
    dxgi
    d3dcompiler
    dxguid
    xinput
)

# Ensure dependencies link cleanly with static CRT (matches d3d9.dll)
if(TARGET minhook)
    set_target_properties(minhook PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif()
if(TARGET openxr_loader)
    set_target_properties(openxr_loader PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif()

# Unit tests for VR math and HLSL shader compilation (no game/HMD needed)
add_executable(vr_math_test
    tests/vr_math_test.cpp
    src/vr_math.cpp
    src/vr_ik.cpp
    src/vr_net.cpp
    src/vr_camera.cpp
    src/config.cpp
    src/logger.cpp
    src/d3d12_shaders.cpp
)

target_include_directories(vr_math_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${openxr_sdk_SOURCE_DIR}/include
    ${openxr_sdk_BINARY_DIR}/include
)

target_compile_definitions(vr_math_test PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_compile_options(vr_math_test PRIVATE
    /W4
    /permissive-
    /EHsc
    /wd4100
    /wd4201
)

target_link_libraries(vr_math_test PRIVATE
    d3dcompiler
)
