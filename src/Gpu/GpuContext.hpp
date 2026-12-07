#pragma once

#define VK_USE_PLATFORM_WIN32_KHR 1

#include <vulkan/vulkan.hpp>
#include <vma/vk_mem_alloc.h>

#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

// 引擎层统一使用 Vulkan-Hpp 的 C++ 绑定：vk::Device / vk::Buffer / vk::CommandBuffer ...
// 不出现裸 VkXxx 句柄（VMA 的内部 C 结构除外，且仅在 GpuContext 与 VertexBuffer 的封装内转换）。
namespace vk::engine
{
    class GpuContext
    {
    public:
        GpuContext() = default;
        ~GpuContext();

        GpuContext(const GpuContext&) = delete;
        GpuContext& operator=(const GpuContext&) = delete;

        // 1) 创建 vk::Instance（启用 surface 相关扩展）
        void createInstance(const std::vector<const char*>& requiredExtensions);

        // 2) 为指定窗口创建独立的 vk::SurfaceKHR
        vk::SurfaceKHR createSurface(HWND nativeWindow) const;

        // 3) 选择物理设备并创建逻辑设备（需要至少一个可用 surface 判断 present 能力）
        void createDevice(vk::SurfaceKHR probeSurface);

        void destroy();

        // 校验层（VK_LAYER_KHRONOS_validation）是否真的启用：日志与验收文档以此为准。
        bool validationEnabled() const { return m_validationEnabled; }

        // base.geom.glsl 需要几何着色器特性：设备创建时请求成功才允许把 geom 阶段挂到预览管线上。
        bool geometryShaderSupported() const { return m_geometryShaderSupported; }

        vk::Instance instance() const { return m_instance; }
        vk::PhysicalDevice physicalDevice() const { return m_physicalDevice; }
        vk::Device device() const { return m_device; }
        vk::Queue graphicsQueue() const { return m_graphicsQueue; }
        vk::Queue presentQueue() const { return m_presentQueue; }
        vk::CommandPool commandPool() const { return m_commandPool; }

        std::uint32_t graphicsFamily() const { return m_graphicsFamily; }
        std::uint32_t presentFamily() const { return m_presentFamily; }

        VmaAllocator allocator() const { return m_allocator; }

        std::uint32_t findMemoryType(std::uint32_t typeBits, vk::MemoryPropertyFlags properties) const;

        // VMA 的封装：对外只暴露 vk:: 类型，VkBufferCreateInfo 等 C 结构仅在本文件内部使用。
        struct BufferAllocation
        {
            vk::Buffer     buffer;
            VmaAllocation  allocation = nullptr;
            void*          mapped = nullptr;
        };

        BufferAllocation createBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage, bool hostVisible) const;
        void destroyBuffer(BufferAllocation& resource) const;
        void* mapBuffer(BufferAllocation& resource) const;
        void unmapBuffer(BufferAllocation& resource) const;
        void flushBuffer(BufferAllocation& resource) const;

        const vk::PhysicalDeviceProperties& deviceProperties() const { return m_deviceProperties; }

        void waitIdle() const;

    private:
        void pickPhysicalDevice(vk::SurfaceKHR probeSurface);
        bool supportsRequiredExtensions(vk::PhysicalDevice physicalDevice) const;

        // 校验层附属资源：debug utils messenger 必须在 instance 销毁前显式销毁。
        void setupValidation(std::vector<const char*>& extensionNames,
                             std::vector<const char*>& layerNames) const;
        void createDebugMessenger();

        vk::Instance m_instance;
        vk::DebugUtilsMessengerEXT m_debugMessenger;
        mutable bool m_validationEnabled = false;
        bool m_geometryShaderSupported = false;
        vk::PhysicalDevice m_physicalDevice;
        vk::Device m_device;
        vk::Queue m_graphicsQueue;
        vk::Queue m_presentQueue;
        vk::CommandPool m_commandPool;

        std::uint32_t m_graphicsFamily = 0;
        std::uint32_t m_presentFamily = 0;

        vk::PhysicalDeviceProperties m_deviceProperties{};
        VmaAllocator m_allocator = nullptr;
    };
}