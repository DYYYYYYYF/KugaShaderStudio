cmake_minimum_required(VERSION 3.20)

project(KugaShaderStudio VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# ---------------------------------------------------------------------------
# Vulkan SDK（find_package 同时提供 vulkan.hpp / glm / vma 的头文件根目录）
# ---------------------------------------------------------------------------
find_package(Vulkan REQUIRED)
message(STATUS "Vulkan include dir : ${Vulkan_INCLUDE_DIR}")
message(STATUS "Vulkan library     : ${Vulkan_LIBRARY}")

# 运行时调用 glslc.exe 编译 GLSL、dxc.exe 编译 HLSL
find_program(KUGA_GLSLC_EXECUTABLE NAMES glslc HINTS ENV VULKAN_SDK PATH_SUFFIXES Bin Bin64)
find_program(KUGA_DXC_EXECUTABLE NAMES dxc HINTS ENV VULKAN_SDK PATH_SUFFIXES Bin Bin64)
message(STATUS "glslc              : ${KUGA_GLSLC_EXECUTABLE}")
message(STATUS "dxc                : ${KUGA_DXC_EXECUTABLE}")

if(NOT KUGA_GLSLC_EXECUTABLE)
    message(WARNING "未找到 glslc.exe，GLSL 热编译将在运行时失败")
endif()
if(NOT KUGA_DXC_EXECUTABLE)
    message(WARNING "未找到 dxc.exe，HLSL 热编译将在运行时失败")
endif()

# ---------------------------------------------------------------------------
# 源文件
# ---------------------------------------------------------------------------
set(KUGA_ENGINE_SOURCES
    src/Core/FileSystem.cpp
    src/Core/LogBridge.cpp
    src/Core/Process.cpp
    src/Gpu/GpuContext.cpp
    src/Gpu/RenderTarget.cpp
    src/Gpu/ShaderCompiler.cpp
    src/Gpu/ShaderWatcher.cpp
    src/Render/TextureImage.cpp
    src/Gpu/VmaImplementation.cpp
    src/Compute/ComputeImageFilter.cpp
    src/Compute/ComputeParticles.cpp
    src/Compute/ComputeFluid.cpp
    src/Shell/Win32Window.cpp
    src/Shell/PreviewPanel.cpp
    src/Shell/EditorView.cpp
    src/Shell/HighlightConfig.cpp
    src/Shell/InspectorPanel.cpp
    src/App.cpp
)

# ---------------------------------------------------------------------------
# UncleDon-Logger：日志出口（D:/C_Library/UncleDon-Logger）
# 该库自带 CMakeLists 声明了过低的 cmake_minimum_required，在 CMake 3.31 下无法
# add_subdirectory，因此直接把它的 src/Logger.cpp 编进本 target。
# ---------------------------------------------------------------------------
set(KUGA_LOGGER_DIR "D:/C_Library/UncleDon-Logger" CACHE PATH "UncleDon-Logger 根目录")
if(EXISTS "${KUGA_LOGGER_DIR}/src/Logger.cpp" AND EXISTS "${KUGA_LOGGER_DIR}/include/Logger.hpp")
    list(APPEND KUGA_ENGINE_SOURCES "${KUGA_LOGGER_DIR}/src/Logger.cpp")
    set(KUGA_HAS_UNCLE_LOGGER TRUE)
    message(STATUS "UncleDon-Logger    : ${KUGA_LOGGER_DIR}")
else()
    set(KUGA_HAS_UNCLE_LOGGER FALSE)
    message(WARNING "未找到 UncleDon-Logger（${KUGA_LOGGER_DIR}），日志只输出到控制台")
endif()

set(KUGA_ENGINE_HEADERS
    src/Core/Log.hpp
    src/Core/LogBridge.hpp
    src/Core/FileSystem.hpp
    src/Core/Process.hpp
    src/Gpu/GpuContext.hpp
    src/Gpu/RenderTarget.hpp
    src/Gpu/ShaderCompiler.hpp
    src/Gpu/ShaderWatcher.hpp
    src/Compute/ComputeImageFilter.hpp
    src/Compute/ComputeParticles.hpp
    src/Compute/ComputeFluid.hpp
    src/Shell/Win32Window.hpp
    src/Shell/PreviewPanel.hpp
    src/Shell/EditorView.hpp
    src/Shell/HighlightConfig.hpp
    src/Shell/ViewLayout.hpp
    src/Shell/InspectorPanel.hpp
    src/Render/MaterialSettings.hpp
    src/Render/TextureImage.hpp
    src/Render/ModelLoader.hpp
    src/App.hpp
)

add_executable(kuga_shader_studio
    src/main.cpp
    ${KUGA_ENGINE_SOURCES}
    ${KUGA_ENGINE_HEADERS}
)

# windowscodecs = Windows 自带的 WIC（PNG/JPG/BMP 解码），不引第三方库
target_link_libraries(kuga_shader_studio PRIVATE Vulkan::Vulkan comdlg32 windowscodecs ole32)

target_include_directories(kuga_shader_studio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    ${Vulkan_INCLUDE_DIR}
)

if(KUGA_HAS_UNCLE_LOGGER)
    target_include_directories(kuga_shader_studio PRIVATE "${KUGA_LOGGER_DIR}/include")
    target_compile_definitions(kuga_shader_studio PRIVATE KUGA_HAS_UNCLE_LOGGER=1)
endif()

target_compile_definitions(kuga_shader_studio PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    VK_USE_PLATFORM_WIN32_KHR=1
    VMA_VULKAN_VERSION=1002000
    KUGA_GLSLC_PATH="${KUGA_GLSLC_EXECUTABLE}"
    KUGA_DXC_PATH="${KUGA_DXC_EXECUTABLE}"
)

if(MSVC)
    target_compile_options(kuga_shader_studio PRIVATE /utf-8 /W3 /EHsc)
    # 去掉运行时弹出的 CMD 控制台窗口：走 Windows 子系统，入口仍是 main
    target_link_options(kuga_shader_studio PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    # 让 VS 的调试器以可执行文件目录作为工作目录
    set_target_properties(kuga_shader_studio PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:kuga_shader_studio>")
endif()

set_target_properties(kuga_shader_studio PROPERTIES
    OUTPUT_NAME "kuga_shader_studio"
)

# ---------------------------------------------------------------------------
# 把 shaders 目录复制到可执行文件旁边，保证 cwd 查找可用
# ---------------------------------------------------------------------------
add_custom_command(TARGET kuga_shader_studio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "$<TARGET_FILE_DIR:kuga_shader_studio>/shaders"
    COMMENT "复制 shaders 到输出目录"
)
