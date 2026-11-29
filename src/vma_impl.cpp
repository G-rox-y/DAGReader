// Translation unit that compiles the VulkanMemoryAllocator implementation.
// VMA is a header-only library fetched via FetchContent; exactly one TU in the
// executable must define VMA_IMPLEMENTATION before including vk_mem_alloc.h.
//
// Order matters: the Vulkan-Hpp default static dispatcher must be initialized
// (VULKAN_HPP_DISPATCH_LOADER_DYNAMIC=0 is set project-wide), and the Vulkan
// headers must be visible. We pull in vulkan.h via the Vulkan::Vulkan link.
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0

// Use the C interface of VMA. The renderer/window use the C API (vmaCreateBuffer,
// vmaMapMemory, ...) so we only need the C implementation here.
#define VMA_VULKAN_VERSION 1004000 // matches VK_API_VERSION_1_4 used at init time

#include <vk_mem_alloc.h>
