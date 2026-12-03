// VMA 的唯一编译单元：这里定义 VMA_IMPLEMENTATION。
// 其余源文件只需包含 <vma/vk_mem_alloc.h> 的声明即可。
#include <vulkan/vulkan.hpp>

#define VMA_IMPLEMENTATION
#include <vma/vk_mem_alloc.h>