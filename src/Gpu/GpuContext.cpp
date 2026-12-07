#include "Gpu/GpuContext.hpp"

#include "Core/Log.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace vk::engine
{
    namespace
    {
        constexpr const char* kValidationLayerName = "VK_LAYER_KHRONOS_validation";
        constexpr const char* kValidationEnvName = "KUGA_VALIDATION";

        const std::vector<const char*>& requiredDeviceExtensions()
        {
            static const std::vector<const char*> extensions{ VK_KHR_SWAPCHAIN_EXTENSION_NAME };
            return extensions;
        }

        // 校验层默认开启（验收要求「无 VUID 报错」）；把 KUGA_VALIDATION 设为 0 / off / false 可关闭。
        bool validationRequestedByEnv()
        {
            char buffer[16] = {};
            const DWORD length = ::GetEnvironmentVariableA(kValidationEnvName, buffer, sizeof(buffer));
            if (length == 0 || length >= sizeof(buffer))
            {
                return true;
            }

            const std::string value(buffer, buffer + length);
            return value != "0" && value != "off" && value != "OFF" && value != "false";
        }

        bool hasInstanceLayer(const char* layerName)
        {
            std::vector<vk::LayerProperties> layers;
            try
            {
                layers = vk::enumerateInstanceLayerProperties();
            }
            catch (const vk::SystemError&)
            {
                return false;
            }

            for (const vk::LayerProperties& layer : layers)
            {
                if (layer.layerName != nullptr && std::strcmp(layer.layerName, layerName) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        bool hasInstanceExtension(const char* extensionName)
        {
            std::vector<vk::ExtensionProperties> extensions;
            try
            {
                extensions = vk::enumerateInstanceExtensionProperties();
            }
            catch (const vk::SystemError&)
            {
                return false;
            }

            for (const vk::ExtensionProperties& extension : extensions)
            {
                if (extension.extensionName != nullptr && std::strcmp(extension.extensionName, extensionName) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        std::mutex g_validationMutex;
        std::set<std::uint32_t> g_seenValidationIds;

        const char* severityText(vk::DebugUtilsMessageSeverityFlagBitsEXT severity)
        {
            if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eError)
            {
                return "ERROR";
            }
            if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning)
            {
                return "WARN";
            }
            return "INFO";
        }

        // 同一 messageId 只打印一次：校验层在每帧 dispatch / barrier 出错时会产生同 ID 的洪水日志。
        VKAPI_ATTR vk::Bool32 VKAPI_CALL onDebugMessage(
            vk::DebugUtilsMessageSeverityFlagBitsEXT severity,
            vk::DebugUtilsMessageTypeFlagsEXT,
            const vk::DebugUtilsMessengerCallbackDataEXT* callbackData,
            void*)
        {
            if (callbackData == nullptr || callbackData->pMessage == nullptr)
            {
                return VK_FALSE;
            }

            if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose)
            {
                return VK_FALSE;
            }

            const std::uint32_t messageId = callbackData->messageIdNumber;
            {
                std::lock_guard<std::mutex> guard(g_validationMutex);
                if (!g_seenValidationIds.insert(messageId).second)
                {
                    return VK_FALSE;
                }
            }

            const char* name = callbackData->pMessageIdName != nullptr ? callbackData->pMessageIdName : "(unknown)";
            const std::uint32_t repeats = callbackData->messageIdNumber;

            if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eError)
            {
                logError("VUID %s（id=%u）%s", name, repeats, callbackData->pMessage);
            }
            else if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning)
            {
                logWarning("VUID %s（id=%u）%s", name, repeats, callbackData->pMessage);
            }
            else
            {
                logInfo("校验层 %s：%s（id=%u，同一 ID 后续重复不再打印）", severityText(severity), name, repeats);
            }

            return VK_FALSE;
        }

        vk::DebugUtilsMessengerCreateInfoEXT debugMessengerCreateInfo()
        {
            vk::DebugUtilsMessengerCreateInfoEXT info;
            info.setMessageSeverity(vk::DebugUtilsMessageSeverityFlagBitsEXT::eError
                                    | vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning)
                .setMessageType(vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral
                                | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation
                                | vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance);

            // 回调形参是 vk:: 枚举，而 PFN 用的是 C 枚举，签名等价但编译器不做隐式转换，这里显式转一次。
            info.setPfnUserCallback(reinterpret_cast<PFN_vkDebugUtilsMessengerCallbackEXT>(&onDebugMessage));
            return info;
        }
    }

    GpuContext::~GpuContext()
    {
        destroy();
    }

    void GpuContext::setupValidation(std::vector<const char*>& extensionNames,
                                     std::vector<const char*>& layerNames) const
    {
        m_validationEnabled = false;

        if (!validationRequestedByEnv())
        {
            logInfo("校验层已关闭：环境变量 %s=0（默认开启）", kValidationEnvName);
            return;
        }

        if (!hasInstanceLayer(kValidationLayerName))
        {
            logWarning("校验层不可用：未找到 %s（VulkanSDK 的 Bin 与 layers 需要能搜到），本次运行不做校验",
                       kValidationLayerName);
            return;
        }

        if (!hasInstanceExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
        {
            logWarning("校验层不可用：驱动未提供 %s", VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            return;
        }

        layerNames.push_back(kValidationLayerName);

        if (std::find(extensionNames.begin(), extensionNames.end(), VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == extensionNames.end())
        {
            extensionNames.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        m_validationEnabled = true;
    }

    void GpuContext::createDebugMessenger()
    {
        if (!m_validationEnabled || !m_instance)
        {
            return;
        }

        const vk::DebugUtilsMessengerCreateInfoEXT info = debugMessengerCreateInfo();

        // vkCreateDebugUtilsMessengerEXT 是本层扩展函数，loader 不导出，必须经 vkGetInstanceProcAddr 动态取。
        const vk::DispatchLoaderDynamic dynamicDispatcher(m_instance, ::vkGetInstanceProcAddr);
        m_debugMessenger = m_instance.createDebugUtilsMessengerEXT(info, nullptr, dynamicDispatcher);

        logInfo("校验层已启用：%s（%s=0 可关闭，同一 VUID 只打印一次）",
                kValidationLayerName, kValidationEnvName);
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
        std::vector<const char*> layerNames;
        setupValidation(extensionNames, layerNames);

        // 创建期就挂上 messenger：instance 创建/销毁这一段的校验消息也能收到。
        vk::DebugUtilsMessengerCreateInfoEXT messengerCreateInfo = debugMessengerCreateInfo();

        vk::InstanceCreateInfo createInfo;
        createInfo.setPApplicationInfo(&applicationInfo)
            .setPEnabledExtensionNames(extensionNames)
            .setPEnabledLayerNames(layerNames);

        if (m_validationEnabled)
        {
            createInfo.setPNext(&messengerCreateInfo);
        }

        try
        {
            m_instance = vk::createInstance(createInfo);
        }
        catch (const vk::SystemError& error)
        {
            logError("创建 vk::Instance 失败：%s", error.what());
            throw;
        }

        createDebugMessenger();

        logInfo("vk::Instance 创建完成（Vulkan 实例 API 1.2，校验层 %s）",
                m_validationEnabled ? "开启" : "关闭");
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

        // base.geom.glsl 走几何着色器：特性必须在创建设备时显式请求，
        // 否则校验层报 VUID-VkPipelineShaderStageCreateInfo-stage-00704 + pCode-08740。
        vk::PhysicalDeviceFeatures availableFeatures;
        if (m_physicalDevice)
        {
            availableFeatures = m_physicalDevice.getFeatures();
        }

        vk::PhysicalDeviceFeatures enabledFeatures{};
        m_geometryShaderSupported = availableFeatures.geometryShader == VK_TRUE;
        if (m_geometryShaderSupported)
        {
            enabledFeatures.geometryShader = VK_TRUE;
        }
        else
        {
            logWarning("物理设备不支持几何着色器，预览跳过 base.geom 阶段");
        }
        deviceCreateInfo.pEnabledFeatures = &enabledFeatures;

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
            // 附属资源必须在 instance 之前销毁，否则校验层会报 VUID-vkDestroyInstance-pNext
            if (m_debugMessenger)
            {
                const vk::DispatchLoaderDynamic dynamicDispatcher(m_instance, ::vkGetInstanceProcAddr);
                m_instance.destroyDebugUtilsMessengerEXT(m_debugMessenger, nullptr, dynamicDispatcher);
                m_debugMessenger = nullptr;
            }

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
