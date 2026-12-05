#pragma once

#include <vulkan/vulkan.h>
#include <VkBootstrap.h>
#include <vk_mem_alloc.h>

// error checking
inline void checkVk(VkResult r, const char* what){
    if (r != VK_SUCCESS) spdlog::error("{} failed: {}", what, static_cast<int>(r));
}