cmake_minimum_required(VERSION 3.20)
project(InfiniteTexture LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)

add_executable(InfiniteTexture
    src/main.cpp
    src/Demo.cpp
    src/Demo.h
    src/Gui.cpp
    src/Capture.cpp
    src/Settings.cpp
    src/Settings.h
    src/TextureLibrary.cpp
    src/TextureLibrary.h
    src/Math.h
    src/Helpers.h
    src/TextureBake.cpp
    src/TextureBake.h
    src/Repetition.cpp
    src/Repetition.h
    shaders/ShaderShared.h
    shaders/Ground.hlsl
    shaders/Resolve.hlsl
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(InfiniteTexture PRIVATE shaders ${IMGUI_DIR} ${IMGUI_DIR}/backends)

# Shaders are compiled at runtime (so F5 can hot-reload them); keep Visual Studio from trying to build them.
set_source_files_properties(shaders/Ground.hlsl shaders/Resolve.hlsl PROPERTIES VS_TOOL_OVERRIDE "None")
# Third-party code: build it without our warning level.
set_source_files_properties(
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    PROPERTIES COMPILE_OPTIONS "/W0")

target_compile_definitions(InfiniteTexture PRIVATE
    UNICODE _UNICODE NOMINMAX
    SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders/"
    TEXTURE_DIR="${CMAKE_SOURCE_DIR}/textures/"
)
target_link_libraries(InfiniteTexture PRIVATE d3d12 dxgi d3dcompiler windowscodecs ole32 dwmapi)

if(MSVC)
    target_compile_options(InfiniteTexture PRIVATE /W4 /permissive- /MP)
endif()

# Ship the shaders next to the exe as a fallback when the source tree is not around.
add_custom_command(TARGET InfiniteTexture POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/shaders $<TARGET_FILE_DIR:InfiniteTexture>/shaders
)

set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT InfiniteTexture)
