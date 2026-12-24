#pragma once

#include "imgui_windows/imguiIncludes.hpp"
#include <GLFW/glfw3.h>

#include "pch.hpp"

#include "vulkan_includes.hpp"

#include "imgui_windows/all_windows.hpp"

#include "camera.hpp"
#include "renderer/renderer.hpp"
#include "infoExchange.hpp"

// the class that controls the graphical window of the program
class Window{
private:
    infoExchange* channel; // shared variables between threads

    GLFWwindow* m_window; // window pointer

    std::vector<std::unique_ptr<imguiWindow>> m_imguis; // list of imgui windows

    int m_w_width, m_w_height; // window width and height
    int m_fb_width, m_fb_height; // framebuffer width and height

    // --- vulkan core handles (owned by the Window) ---
    // vk-bootstrap wrapper objects; their dtors do NOT destroy the underlying
    // Vulkan handles, so explicit vkb::destroy_* calls are used in teardown.
    vkb::Instance  m_vkbInst;
    vkb::Device    m_vkbDev;
    vkb::Swapchain m_vkbSwap;

    VkInstance      m_instance = VK_NULL_HANDLE;
    VkSurfaceKHR    m_surface  = VK_NULL_HANDLE;
    VkPhysicalDevice m_physDevice = VK_NULL_HANDLE;
    VkDevice        m_device   = VK_NULL_HANDLE;
    VkQueue         m_queue    = VK_NULL_HANDLE;
    uint32_t        m_queueFamily = 0;

    VmaAllocator    m_allocator = VK_NULL_HANDLE;

    VkSwapchainKHR  m_swapchain = VK_NULL_HANDLE;
    VkExtent2D      m_extent{};
    VkFormat        m_colorFormat = VK_FORMAT_UNDEFINED;
    VkFormat        m_depthFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits m_sampleCount = VK_SAMPLE_COUNT_1_BIT;

    VkRenderPass    m_renderPass = VK_NULL_HANDLE;
    std::vector<VkImageView> m_swapImageViews; // owned by vkb swapchain
    std::vector<VkFramebuffer> m_framebuffers;
    VkImage         m_depthImage = VK_NULL_HANDLE;
    VkDeviceMemory  m_depthMem = VK_NULL_HANDLE;
    VkImageView     m_depthView = VK_NULL_HANDLE;

    // around m_depthMem
    VkImage        m_msaaColorImage = VK_NULL_HANDLE;
    VkDeviceMemory m_msaaColorMem = VK_NULL_HANDLE;
    VkImageView    m_msaaColorView = VK_NULL_HANDLE;

    // OIT accumulation and revealage attachments
    VkImage        m_accumImage = VK_NULL_HANDLE;
    VkDeviceMemory m_accumMem = VK_NULL_HANDLE;
    VkImageView    m_accumView = VK_NULL_HANDLE;
    VkImage        m_revealImage = VK_NULL_HANDLE;
    VkDeviceMemory m_revealMem = VK_NULL_HANDLE;
    VkImageView    m_revealView = VK_NULL_HANDLE;

    VkCommandPool   m_cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer m_cmd = VK_NULL_HANDLE;

    VkSemaphore     m_imgAvail = VK_NULL_HANDLE;
    std::vector<VkSemaphore> m_renderDones;
    VkFence         m_inFlight = VK_NULL_HANDLE;

    // the renderer's view of the Vulkan state (borrowed, not owned)
    VulkanContext m_rendererCtx{};

    // GLFW functions
    void initGLFW();
    void setGLFWCallbacks();
    void manageGLFWInputs();

    // ImGui functions
    void initImgui();
    void drawImguiStuff(); // build ImGui draw data (CPU side)
    void recordImgui(VkCommandBuffer cmd); // record ImGui into the render pass

    // Vulkan functions
    void initVulkan();
    void createSwapchainAndFramebuffer(); // (re)create the swapchain + renderpass + framebuffers + depth + sync
    void destroySwapchainAndFramebuffer();
    void recreateSwapchain();
    VkSampleCountFlagBits pickSampleCount() const; // pick the max supported sample count up to 4x

    // the descriptor pool used by the ImGui Vulkan backend
    VkDescriptorPool m_imguiDescPool = VK_NULL_HANDLE;

public:
    Window(infoExchange* c, int W, int H);
    ~Window();

    void run();
};
