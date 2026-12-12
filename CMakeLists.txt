cmake_minimum_required(VERSION 3.20)
project(InfiniteTexture LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(InfiniteTexture
    src/main.cpp
    src/TextureBake.cpp
    src/TextureBake.h
    shaders/Ground.hlsl
)

# The shader is compiled at runtime (so F5 can hot-reload it); keep Visual Studio from trying to build it.
set_source_files_properties(shaders/Ground.hlsl PROPERTIES VS_TOOL_OVERRIDE "None")

target_compile_definitions(InfiniteTexture PRIVATE
    UNICODE _UNICODE NOMINMAX
    SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders/"
)
target_link_libraries(InfiniteTexture PRIVATE d3d12 dxgi d3dcompiler windowscodecs ole32)

if(MSVC)
    target_compile_options(InfiniteTexture PRIVATE /W4 /permissive- /MP)
endif()

# Ship the shader next to the exe as a fallback when the source tree is not around.
add_custom_command(TARGET InfiniteTexture POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/shaders $<TARGET_FILE_DIR:InfiniteTexture>/shaders
)

set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT InfiniteTexture)
