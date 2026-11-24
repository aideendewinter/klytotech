// VulkanMemoryAllocator implementation. VMA's interface (vk_mem_alloc.h) is a
// plain C API; only its implementation needs C++, so it lives in this one
// translation unit. Vulkan entry points come from volk at runtime.
#include <volk.h>

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>
