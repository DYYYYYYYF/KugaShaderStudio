#include "Gpu/GpuContext.hpp"

#include "Core/Log.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>

namespace vk::engine
{
    namespace
    {
        const std::vector<const char*>& requiredDeviceExtensions()
        {
            static const std::vector<const char*> extensions{ VK_KHR_SWAPCHAIN_EXTENSION_NAME };
            return extensions;
        }
    }

    GpuContext::~GpuContext()
    {
        destroy();
    }

    void GpuContext::createInstance(const std::vector<const char*>& requiredExtensions)
    {
        vk::ApplicationInfo applicationInfo;
        applicationInfo.setPApplicationName("Kuga Shader Studio")
            .setApplicationVersion(VK_MAKE_VERSION(0, 1, 0))
            .setPEngineName("Kuga Engine")
            .setEngineVersion(VK_MAKE_VERSION(0, 1, 0))
            .setApiVersion(VK_API_VERSION_1_2);

        std::vector<const char*> extensionNames(requiredExtensions.begin(), requiredExtensions.end());

        vk::InstanceCreateInfo createInfo;
        createInfo.setPApplicationInfo(&applicationInfo)
            .setPEnabledExtensionNames(extensionNames);

        try
        {
            m_instance = vk::createInstance(createInfo);
        }
        catch (const vk::SystemError& error)
        {
            logError("创建 vk::Instance 失败：%s", error.what());
            throw;
        }

        logInfo("vk::Instance 创建完成（Vulkan 实例 API 1.2）");
    }

    vk::SurfaceKHR GpuContext::createSurface(HWND nativeWindow) const
    {
        vk::Win32SurfaceCreateInfoKHR surfaceInfo;
        surfaceInfo.setHinstance(::GetModuleHandleW(nullptr))
            .setHwnd(nativeWindow);

        return m_instance.createWin32SurfaceKHR(surfaceInfo);
    }

    bool GpuContext::supportsRequiredExtensions(vk::PhysicalDevice physicalDevice) const
    {
        const std::vector<vk::ExtensionProperties> available = physicalDevice.enumerateDeviceExtensionProperties();
        const std::vector<const char*>& required = requiredDeviceExtensions();

        std::set<std::string> availableNames;
        for (const vk::ExtensionProperties& property : available)
        {
            availableNames.insert(property.extensionName);
        }

        for (const char* name : required)
        {
            if (availableNames.find(name) == availableNames.end())
            {
                return false;
            }
        }

        return true;
    }

    void GpuContext::pickPhysicalDevice(vk::SurfaceKHR probeSurface)
    {
        const std::vector<vk::PhysicalDevice> candidates = m_instance.enumeratePhysicalDevices();
        if (candidates.empty())
        {
            throw std::runtime_error("没有任何支持 Vulkan 的物理设备");
        }

        for (const vk::PhysicalDevice& candidate : candidates)
        {
            if (!supportsRequiredExtensions(candidate))
            {
                continue;
            }

            const std::vector<vk::QueueFamilyProperties> families = candidate.getQueueFamilyProperties();
            std::uint32_t graphicsFamily = ~0u;
            std::uint32_t presentFamily = ~0u;

            for (std::uint32_t familyIndex = 0; familyIndex < static_cast<std::uint32_t>(families.size()); ++familyIndex)
            {
                const bool hasGraphics = static_cast<bool>(families[familyIndex].queueFlags & vk::QueueFlagBits::eGraphics);

                if (hasGraphics && graphicsFamily == ~0u)
                {
                    graphicsFamily = familyIndex;
                }

                if (presentFamily == ~0u)
                {
                    const vk::Bool32 supported = candidate.getSurfaceSupportKHR(familyIndex, probeSurface);
                    if (supported == VK_TRUE && hasGraphics)
                    {
                        presentFamily = familyIndex;
                    }
                }
            }

            if (graphicsFamily == ~0u || presentFamily == ~0u)
            {
                continue;
            }

            m_physicalDevice = candidate;
            m_graphicsFamily = graphicsFamily;
            m_presentFamily = presentFamily;
            m_deviceProperties = candidate.getProperties();
            break;
        }

        if (!m_physicalDevice)
        {
            throw std::runtime_error("找不到同时支持 graphics 与 present 的物理设备");
        }

        logInfo("选择物理设备：%s", m_deviceProperties.deviceName.data());
    }

    void GpuContext::createDevice(vk::SurfaceKHR probeSurface)
    {
        pickPhysicalDevice(probeSurface);

        const float queuePriority = 1.0f;
        std::vector<std::uint32_t> uniqueFamilies{ m_graphicsFamily };
        if (m_presentFamily != m_graphicsFamily)
        {
            uniqueFamilies.push_back(m_presentFamily);
        }

        std::vector<vk::DeviceQueueCreateInfo> queueCreateInfos;
        queueCreateInfos.reserve(uniqueFamilies.size());
        for (const std::uint32_t familyIndex : uniqueFamilies)
        {
            vk::DeviceQueueCreateInfo queueInfo;
            queueInfo.setQueueFamilyIndex(familyIndex)
                .setQueuePriorities(queuePriority);
            queueCreateInfos.push_back(queueInfo);
        }

        const std::vector<const char*>& deviceExtensions = requiredDeviceExtensions();

        vk::DeviceCreateInfo deviceCreateInfo;
        deviceCreateInfo.setQueueCreateInfos(queueCreateInfos)
            .setPEnabledExtensionNames(deviceExtensions);

        try
        {
            m_device = m_physicalDevice.createDevice(deviceCreateInfo);
        }
        catch (const vk::SystemError& error)
        {
            logError("创建 vk::Device 失败：%s", error.what());
            throw;
        }

        m_graphicsQueue = m_device.getQueue(m_graphicsFamily, 0);
        m_presentQueue = m_device.getQueue(m_presentFamily, 0);

        vk::CommandPoolCreateInfo poolInfo;
        poolInfo.setQueueFamilyIndex(m_graphicsFamily)
            .setFlags(vk::CommandPoolCreateFlagBits::eResetCommandBuffer);
        m_commandPool = m_device.createCommandPool(poolInfo);

        // VMA 分配器：骨架里用于顶点缓冲，后续可直接扩展到纹理 / 动态几何。
        VmaAllocatorCreateInfo allocatorInfo{};
        allocatorInfo.physicalDevice = static_cast<VkPhysicalDevice>(m_physicalDevice);
        allocatorInfo.device = static_cast<VkDevice>(m_device);
        allocatorInfo.instance = static_cast<VkInstance>(m_instance);
        allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_2;

        const VkResult allocationResult = vmaCreateAllocator(&allocatorInfo, &m_allocator);
        if (allocationResult != VK_SUCCESS)
        {
            m_allocator = nullptr;
            logWarning("创建 VMA 分配器失败（VkResult = %d），顶点缓冲将不可用", static_cast<int>(allocationResult));
        }

        logInfo("vk::Device 创建完成：graphics 队列族 %u，present 队列族 %u", m_graphicsFamily, m_presentFamily);
    }

    void GpuContext::destroy()
    {
        if (m_device)
        {
            m_device.waitIdle();

            if (m_allocator != nullptr)
            {
                vmaDestroyAllocator(m_allocator);
                m_allocator = nullptr;
            }

            if (m_commandPool)
            {
                m_device.destroyCommandPool(m_commandPool);
                m_commandPool = nullptr;
            }

            m_device.destroy();
            m_device = nullptr;
        }

        if (m_physicalDevice)
        {
            m_physicalDevice = nullptr;
        }

        if (m_instance)
        {
            m_instance.destroy();
            m_instance = nullptr;
        }
    }

    std::uint32_t GpuContext::findMemoryType(std::uint32_t typeBits, vk::MemoryPropertyFlags properties) const
    {
        const vk::PhysicalDeviceMemoryProperties memoryProperties = m_physicalDevice.getMemoryProperties();

        for (std::uint32_t index = 0; index < memoryProperties.memoryTypeCount; ++index)
        {
            const bool supported = (typeBits & (1u << index)) != 0;
            const bool matched = (memoryProperties.memoryTypes[index].propertyFlags & properties) == properties;

            if (supported && matched)
            {
                return index;
            }
        }

        return 0;
    }

    void GpuContext::waitIdle() const
    {
        if (m_device)
        {
            m_device.waitIdle();
        }
    }

    GpuContext::BufferAllocation GpuContext::createBuffer(vk::DeviceSize size,
                                                          vk::BufferUsageFlags usage,
                                                          bool hostVisible) const
    {
        BufferAllocation resource;

        if (m_allocator == nullptr)
        {
            logError("VMA 分配器不可用，无法创建缓冲区");
            return resource;
        }

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = static_cast<VkDeviceSize>(size);
        bufferInfo.usage = static_cast<VkBufferUsageFlags>(usage);
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocationInfo{};
        allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocationInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        if (hostVisible)
        {
            allocationInfo.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
        }

        VkBuffer rawBuffer = VK_NULL_HANDLE;
        VmaAllocationInfo detail{};
        const VkResult created = vmaCreateBuffer(m_allocator, &bufferInfo, &allocationInfo,
                                                 &rawBuffer, &resource.allocation, &detail);
        if (created != VK_SUCCESS)
        {
            logError("vmaCreateBuffer 失败（VkResult %d）", static_cast<int>(created));
            resource.allocation = nullptr;
            return resource;
        }

        resource.buffer = vk::Buffer(rawBuffer);
        if (hostVisible && detail.pMappedData != nullptr)
        {
            resource.mapped = detail.pMappedData;
        }

        return resource;
    }

    void GpuContext::destroyBuffer(BufferAllocation& resource) const
    {
        if (m_allocator != nullptr && resource.allocation != nullptr)
        {
            vmaDestroyBuffer(m_allocator, static_cast<VkBuffer>(resource.buffer), resource.allocation);
        }

        resource.buffer = nullptr;
        resource.allocation = nullptr;
        resource.mapped = nullptr;
    }

    void* GpuContext::mapBuffer(BufferAllocation& resource) const
    {
        if (m_allocator == nullptr || resource.allocation == nullptr)
        {
            return nullptr;
        }

        void* data = nullptr;
        if (vmaMapMemory(m_allocator, resource.allocation, &data) != VK_SUCCESS)
        {
            return nullptr;
        }

        resource.mapped = data;
        return data;
    }

    void GpuContext::unmapBuffer(BufferAllocation& resource) const
    {
        if (m_allocator == nullptr || resource.allocation == nullptr)
        {
            return;
        }

        vmaUnmapMemory(m_allocator, resource.allocation);
        resource.mapped = nullptr;
    }

    void GpuContext::flushBuffer(BufferAllocation& resource) const
    {
        if (m_allocator == nullptr || resource.allocation == nullptr)
        {
            return;
        }

        vmaFlushAllocation(m_allocator, resource.allocation, 0, VK_WHOLE_SIZE);
    }
}