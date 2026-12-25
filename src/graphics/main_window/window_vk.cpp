#include "window.hpp"

#include "cmakevars.hpp"

namespace {
    VkFormat findDepthFormat(VkPhysicalDevice pd){
        const VkFormat candidates[] = {
            VK_FORMAT_D32_SFLOAT_S8_UINT,
            VK_FORMAT_D32_SFLOAT,
            VK_FORMAT_D24_UNORM_S8_UINT
        };
        for (auto f : candidates){
            VkFormatProperties props;
            vkGetPhysicalDeviceFormatProperties(pd, f, &props);
            if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
                return f;
        }
        return VK_FORMAT_D32_SFLOAT;
    }

    uint32_t findMemoryType(VkPhysicalDevice pd, uint32_t typeBits, VkMemoryPropertyFlags props){
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(pd, &memProps);
        for (uint32_t i = 0; i < memProps.memoryTypeCount; i++)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }
}


void Window::createSwapchainAndFramebuffer()
{
    // destroy any previous swapchain resources
    destroySwapchainAndFramebuffer();

    // --- swapchain creation ---
    int w = m_fb_width, h = m_fb_height;
    if (w <= 0 || h <= 0){ w = 1; h = 1; }

    m_sampleCount = pickSampleCount();
    bool oitEnabled = channel->OIT_enabled.load();

    vkb::SwapchainBuilder sb(m_vkbDev);
    auto sr = sb
        .set_desired_extent(w, h)
        .set_desired_format(VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
        .add_fallback_format(VkSurfaceFormatKHR{VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
        .set_desired_present_mode(VK_PRESENT_MODE_FIFO_KHR)
        .add_image_usage_flags(VK_IMAGE_USAGE_TRANSFER_DST_BIT) // allow clears/transfers
        .build();
    if (!sr){
        spdlog::error("vk-bootstrap swapchain build failed: {}", sr.error().message());
        throw std::runtime_error("swapchain build failed");
    }
    m_vkbSwap = sr.value();
    m_swapchain = m_vkbSwap.swapchain;
    m_extent = VkExtent2D{m_vkbSwap.extent};
    m_colorFormat = static_cast<VkFormat>(m_vkbSwap.image_format);

    auto viewsRet = m_vkbSwap.get_image_views();
    if (!viewsRet){
        spdlog::error("swapchain get_image_views failed");
        throw std::runtime_error("swapchain views");
    }
    m_swapImageViews = viewsRet.value();

    // --- depth image + view ---
    m_depthFormat = findDepthFormat(m_physDevice);
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = m_depthFormat;
    ici.extent = {m_extent.width, m_extent.height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = m_sampleCount;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    checkVk(vkCreateImage(m_device, &ici, nullptr, &m_depthImage), "vkCreateImage(depth)");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(m_device, m_depthImage, &req);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = findMemoryType(m_physDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    checkVk(vkAllocateMemory(m_device, &mai, nullptr, &m_depthMem), "vkAllocateMemory(depth)");
    checkVk(vkBindImageMemory(m_device, m_depthImage, m_depthMem, 0), "vkBindImageMemory(depth)");

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = m_depthImage;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = m_depthFormat;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (m_depthFormat == VK_FORMAT_D32_SFLOAT_S8_UINT || m_depthFormat == VK_FORMAT_D24_UNORM_S8_UINT)
        ivci.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    ivci.subresourceRange.baseMipLevel = 0;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.baseArrayLayer = 0;
    ivci.subresourceRange.layerCount = 1;
    checkVk(vkCreateImageView(m_device, &ivci, nullptr, &m_depthView), "vkCreateImageView(depth)");

    // --- MSAA color target (only when MSAA is enabled) ---
    if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = m_colorFormat;
        ici.extent = {m_extent.width, m_extent.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = m_sampleCount;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        checkVk(vkCreateImage(m_device, &ici, nullptr, &m_msaaColorImage), "vkCreateImage(msaaColor)");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(m_device, m_msaaColorImage, &req);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = findMemoryType(m_physDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(vkAllocateMemory(m_device, &mai, nullptr, &m_msaaColorMem), "vkAllocateMemory(msaaColor)");
        checkVk(vkBindImageMemory(m_device, m_msaaColorImage, m_msaaColorMem, 0), "vkBindImageMemory(msaaColor)");

        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = m_msaaColorImage;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = m_colorFormat;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        checkVk(vkCreateImageView(m_device, &ivci, nullptr, &m_msaaColorView), "vkCreateImageView(msaaColor)");
    }

    if (oitEnabled) {
        // --- OIT accum image (R16G16B16A16_SFLOAT) ---
        {
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            ici.extent = {m_extent.width, m_extent.height, 1};
            ici.mipLevels = 1;
            ici.arrayLayers = 1;
            ici.samples = m_sampleCount;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            checkVk(vkCreateImage(m_device, &ici, nullptr, &m_accumImage), "vkCreateImage(accum)");
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(m_device, m_accumImage, &req);
            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = findMemoryType(m_physDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            checkVk(vkAllocateMemory(m_device, &mai, nullptr, &m_accumMem), "vkAllocateMemory(accum)");
            checkVk(vkBindImageMemory(m_device, m_accumImage, m_accumMem, 0), "vkBindImageMemory(accum)");

            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = m_accumImage;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            checkVk(vkCreateImageView(m_device, &ivci, nullptr, &m_accumView), "vkCreateImageView(accum)");
        }

        // --- OIT reveal image (R8_UNORM) ---
        {
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R8_UNORM;
            ici.extent = {m_extent.width, m_extent.height, 1};
            ici.mipLevels = 1;
            ici.arrayLayers = 1;
            ici.samples = m_sampleCount;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            checkVk(vkCreateImage(m_device, &ici, nullptr, &m_revealImage), "vkCreateImage(reveal)");
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(m_device, m_revealImage, &req);
            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = findMemoryType(m_physDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            checkVk(vkAllocateMemory(m_device, &mai, nullptr, &m_revealMem), "vkAllocateMemory(reveal)");
            checkVk(vkBindImageMemory(m_device, m_revealImage, m_revealMem, 0), "vkBindImageMemory(reveal)");

            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = m_revealImage;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_R8_UNORM;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            checkVk(vkCreateImageView(m_device, &ivci, nullptr, &m_revealView), "vkCreateImageView(reveal)");
        }
    }

    // --- Render pass ---
    if (oitEnabled) {
        // 2 subpasses: OIT accumulation → composite + ImGui
        // Attachments:
        //  0: color (MSAA or direct-to-swapchain) — composite output + ImGui
        //  1: depth (MSAA)
        //  2: accum  (MSAA) — OIT weighted color accumulation
        //  3: reveal (MSAA) — OIT revealage
        //  4: resolve (1x, swapchain) — only if MSAA

        VkAttachmentDescription attachments[6] = {};

        // 0: color
        attachments[0].format = m_colorFormat;
        attachments[0].samples = m_sampleCount;
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[0].finalLayout = (m_sampleCount == VK_SAMPLE_COUNT_1_BIT) ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        // 1: depth
        attachments[1].format = m_depthFormat;
        attachments[1].samples = m_sampleCount;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        // 2: accum
        attachments[2].format = VK_FORMAT_R16G16B16A16_SFLOAT;
        attachments[2].samples = m_sampleCount;
        attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[2].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        // 3: reveal
        attachments[3].format = VK_FORMAT_R8_UNORM;
        attachments[3].samples = m_sampleCount;
        attachments[3].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[3].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[3].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[3].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[3].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[3].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        uint32_t attachmentCount = 4;
        VkAttachmentReference resolveRef{};
        if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
            attachments[4].format = m_colorFormat;
            attachments[4].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[4].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[4].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[4].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[4].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[4].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[4].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            attachmentCount = 5;

            resolveRef.attachment = 4;
            resolveRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }

        // Subpass 0: OIT accumulation (draw bezier curves → accum + reveal)
        VkAttachmentReference sp0_colorRefs[2] = {
            {2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},  // accum
            {3, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},   // reveal
        };
        VkAttachmentReference sp0_depthRef = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

        VkSubpassDescription subpasses[2] = {};
        subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[0].colorAttachmentCount = 2;
        subpasses[0].pColorAttachments = sp0_colorRefs;
        subpasses[0].pDepthStencilAttachment = &sp0_depthRef;

        // Subpass 1: Composite + ImGui (reads accum/reveal as input attachments → color)
        VkAttachmentReference sp1_colorRef = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference sp1_depthRef = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkAttachmentReference sp1_inputRefs[2] = {
            {2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},  // accum
            {3, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},   // reveal
        };

        subpasses[1].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[1].colorAttachmentCount = 1;
        subpasses[1].pColorAttachments = &sp1_colorRef;
        subpasses[1].pDepthStencilAttachment = &sp1_depthRef;
        subpasses[1].inputAttachmentCount = 2;
        subpasses[1].pInputAttachments = sp1_inputRefs;
        if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
            subpasses[1].pResolveAttachments = &resolveRef;
        }

        // Subpass dependencies
        VkSubpassDependency deps[2] = {};

        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].srcAccessMask = 0;
        deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = 1;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        deps[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = attachmentCount;
        rpci.pAttachments = attachments;
        rpci.subpassCount = 2;
        rpci.pSubpasses = subpasses;
        rpci.dependencyCount = 2;
        rpci.pDependencies = deps;
        checkVk(vkCreateRenderPass(m_device, &rpci, nullptr, &m_renderPass), "vkCreateRenderPass");

        // Framebuffers
        m_framebuffers.resize(m_swapImageViews.size());
        for (size_t i = 0; i < m_swapImageViews.size(); i++){
            VkImageView att[5];
            att[0] = (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) ? m_msaaColorView : m_swapImageViews[i];
            att[1] = m_depthView;
            att[2] = m_accumView;
            att[3] = m_revealView;
            uint32_t attCount = 4;
            if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
                att[4] = m_swapImageViews[i];
                attCount = 5;
            }

            VkFramebufferCreateInfo fbci{};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = m_renderPass;
            fbci.attachmentCount = attCount;
            fbci.pAttachments = att;
            fbci.width = m_extent.width;
            fbci.height = m_extent.height;
            fbci.layers = 1;
            checkVk(vkCreateFramebuffer(m_device, &fbci, nullptr, &m_framebuffers[i]), "vkCreateFramebuffer");
        }
    } else {
        // Simple 1-subpass render pass: standard alpha blending
        // Attachments:
        //  0: color (MSAA or direct-to-swapchain)
        //  1: depth (MSAA)
        //  2: resolve (1x, swapchain) — only if MSAA

        VkAttachmentDescription attachments[3] = {};

        // 0: color
        attachments[0].format = m_colorFormat;
        attachments[0].samples = m_sampleCount;
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        // 1: depth
        attachments[1].format = m_depthFormat;
        attachments[1].samples = m_sampleCount;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        uint32_t attachmentCount = 2;
        VkAttachmentReference resolveRef{};
        if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
            attachments[2].format = m_colorFormat;
            attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[2].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            attachmentCount = 3;

            resolveRef.attachment = 2;
            resolveRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }

        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;
        subpass.pDepthStencilAttachment = &depthRef;
        subpass.pResolveAttachments = (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) ? &resolveRef : nullptr;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.srcAccessMask = 0;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = attachmentCount;
        rpci.pAttachments = attachments;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &subpass;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        checkVk(vkCreateRenderPass(m_device, &rpci, nullptr, &m_renderPass), "vkCreateRenderPass");

        // Framebuffers
        m_framebuffers.resize(m_swapImageViews.size());
        for (size_t i = 0; i < m_swapImageViews.size(); i++){
            VkImageView att[3];
            uint32_t attCount = 2;
            if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
                att[0] = m_msaaColorView;
                att[2] = m_swapImageViews[i];
                attCount = 3;
            } else {
                att[0] = m_swapImageViews[i];
            }
            att[1] = m_depthView;

            VkFramebufferCreateInfo fbci{};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = m_renderPass;
            fbci.attachmentCount = attCount;
            fbci.pAttachments = att;
            fbci.width = m_extent.width;
            fbci.height = m_extent.height;
            fbci.layers = 1;
            checkVk(vkCreateFramebuffer(m_device, &fbci, nullptr, &m_framebuffers[i]), "vkCreateFramebuffer");
        }
    }

    // --- sync objects (recreate to match image count) ---
    for (auto s : m_renderDones) vkDestroySemaphore(m_device, s, nullptr);
    m_renderDones.clear();
    if (m_imgAvail){ vkDestroySemaphore(m_device, m_imgAvail, nullptr); m_imgAvail = VK_NULL_HANDLE; }
    if (m_inFlight){ vkDestroyFence(m_device, m_inFlight, nullptr); m_inFlight = VK_NULL_HANDLE; }

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    checkVk(vkCreateSemaphore(m_device, &sci, nullptr, &m_imgAvail), "vkCreateSemaphore(imgAvail)");
    m_renderDones.resize(m_swapImageViews.size());
    for (auto& s : m_renderDones) checkVk(vkCreateSemaphore(m_device, &sci, nullptr, &s), "vkCreateSemaphore(renderDone)");
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    checkVk(vkCreateFence(m_device, &fci, nullptr, &m_inFlight), "vkCreateFence(inFlight)");

    // --- notify the renderer that the render pass / sample count may have changed ---
    m_rendererCtx.device = m_device;
    m_rendererCtx.physicalDevice = m_physDevice;
    m_rendererCtx.graphicsQueue = m_queue;
    m_rendererCtx.queueFamilyIndex = m_queueFamily;
    m_rendererCtx.allocator = m_allocator;
    m_rendererCtx.renderPass = m_renderPass;
    m_rendererCtx.colorFormat = m_colorFormat;
    m_rendererCtx.depthFormat = m_depthFormat;
    m_rendererCtx.sampleCount = m_sampleCount;
    m_rendererCtx.MSAA_enabled = channel->MSAA_enabled.load();
    m_rendererCtx.OIT_enabled = oitEnabled;
    m_rendererCtx.accumView = m_accumView;
    m_rendererCtx.revealView = m_revealView;
    if (channel->renderer) channel->renderer->onRenderPassChanged(m_rendererCtx);

    // ImGui's main pipeline must match the new render pass and sample count
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplVulkan_PipelineInfo pi{};
        pi.RenderPass = m_renderPass;
        pi.Subpass = oitEnabled ? 1 : 0;  // OIT: ImGui in subpass 1; standard: subpass 0
        pi.MSAASamples = m_sampleCount;
        ImGui_ImplVulkan_CreateMainPipeline(&pi);
    }
}

void Window::destroySwapchainAndFramebuffer()
{
    if (!m_device) return;
    vkDeviceWaitIdle(m_device);
    
    for (auto fb : m_framebuffers)
        if (fb) vkDestroyFramebuffer(m_device, fb, nullptr);
    m_framebuffers.clear();
    
    if (m_renderPass){
        vkDestroyRenderPass(m_device, m_renderPass, nullptr);
        m_renderPass = VK_NULL_HANDLE;
    }

    // OIT attachments
    if (m_revealView){
        vkDestroyImageView(m_device, m_revealView, nullptr);
        m_revealView = VK_NULL_HANDLE;
    }
    if (m_revealImage){
        vkDestroyImage(m_device, m_revealImage, nullptr);
        m_revealImage = VK_NULL_HANDLE;
    }
    if (m_revealMem){
        vkFreeMemory(m_device, m_revealMem, nullptr);
        m_revealMem = VK_NULL_HANDLE;
    }
    if (m_accumView){
        vkDestroyImageView(m_device, m_accumView, nullptr);
        m_accumView = VK_NULL_HANDLE;
    }
    if (m_accumImage){
        vkDestroyImage(m_device, m_accumImage, nullptr);
        m_accumImage = VK_NULL_HANDLE;
    }
    if (m_accumMem){
        vkFreeMemory(m_device, m_accumMem, nullptr);
        m_accumMem = VK_NULL_HANDLE;
    }

    if (m_depthView){
        vkDestroyImageView(m_device, m_depthView, nullptr);
        m_depthView = VK_NULL_HANDLE;
    }
    if (m_depthImage){
        vkDestroyImage(m_device, m_depthImage, nullptr);
        m_depthImage = VK_NULL_HANDLE;
    }
    if (m_depthMem){
        vkFreeMemory(m_device, m_depthMem, nullptr);
        m_depthMem = VK_NULL_HANDLE;
    }
    if (m_msaaColorView){
        vkDestroyImageView(m_device, m_msaaColorView, nullptr);
        m_msaaColorView = VK_NULL_HANDLE;
    }
    if (m_msaaColorImage){
        vkDestroyImage(m_device, m_msaaColorImage, nullptr);
        m_msaaColorImage = VK_NULL_HANDLE;
    }
    if (m_msaaColorMem){
        vkFreeMemory(m_device, m_msaaColorMem, nullptr);
        m_msaaColorMem = VK_NULL_HANDLE;
    }

    if (!m_swapImageViews.empty()) {
        m_vkbSwap.destroy_image_views(m_swapImageViews);
        m_swapImageViews.clear();
    }

    if (m_vkbSwap.swapchain) {
        vkb::destroy_swapchain(m_vkbSwap);
        m_vkbSwap = {};
        m_swapchain = VK_NULL_HANDLE;
    }
}

void Window::recreateSwapchain()
{
    spdlog::debug("Recreating swapchain");
    createSwapchainAndFramebuffer();
}

void Window::initVulkan()
{
    vkb::InstanceBuilder ib;
#ifdef DEBUG_LOGGING
    auto ir = ib
        .set_app_name("DAGReader")
        .require_api_version(1, 2, 0)
        .set_app_version(DAGR_VERSION_MAJOR, DAGR_VERSION_MINOR, DAGR_VERSION_MICRO)
        .request_validation_layers(true)
        .add_validation_feature_enable(VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT)
        .use_default_debug_messenger()
        .build();
#else
    auto ir = ib
        .set_app_name("DAGReader")
        .require_api_version(1, 2, 0)
        .set_app_version(DAGR_VERSION_MAJOR, DAGR_VERSION_MINOR, DAGR_VERSION_MICRO)
        .build();
#endif
    if (!ir){ spdlog::error("vkb instance build failed: {}", ir.error().message()); throw std::runtime_error("vkb instance"); }
    m_vkbInst = ir.value();
    m_instance = m_vkbInst.instance;
#ifdef DEBUG_LOGGING
    spdlog::info("Vulkan instance created (validation layers enabled)");
#else
    spdlog::info("Vulkan instance created");
#endif

    // --- surface ---
    if (glfwCreateWindowSurface(m_instance, m_window, nullptr, &m_surface) != VK_SUCCESS)
        throw std::runtime_error("Failed to create window surface");

    // --- physical device + logical device ---
    VkPhysicalDeviceFeatures feat{};
    feat.fillModeNonSolid = true;

    vkb::PhysicalDeviceSelector sel(m_vkbInst);
    auto pr = sel
        .set_surface(m_surface)
        .set_minimum_version(1, 4)
        .set_required_features(feat)
        .add_required_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)
        .select();
    if (!pr) {
        spdlog::error("vkb physical device select failed: {}", pr.error().message());
        throw std::runtime_error("vkb phys");
    }
    auto vkbPhys = pr.value();

    vkb::DeviceBuilder db(vkbPhys);
    auto dr = db.build();
    if (!dr) {
        spdlog::error("vkb device build failed: {}", dr.error().message());
        throw std::runtime_error("vkb dev");
    }
    m_vkbDev = dr.value();
    m_device = m_vkbDev.device;
    m_physDevice = m_vkbDev.physical_device.physical_device;

    auto qg = m_vkbDev.get_queue(vkb::QueueType::graphics);
    auto qp = m_vkbDev.get_queue(vkb::QueueType::present);
    auto qi = m_vkbDev.get_queue_index(vkb::QueueType::graphics);
    auto qpi = m_vkbDev.get_queue_index(vkb::QueueType::present);
    if (!qg || !qp || !qi || !qpi) throw std::runtime_error("failed to get graphics/present queue");
    if (qpi.value() != qi.value())
        throw std::runtime_error("Graphics and present queue families differ; not supported yet.");
    m_queue = qg.value();
    m_queueFamily = qi.value();

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(m_physDevice, &props);
    spdlog::info("Vulkan device: {}", props.deviceName);
    spdlog::info("Vulkan API version: {}.{}.{}", VK_API_VERSION_MAJOR(props.apiVersion),
        VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));

    // --- VMA allocator ---
    VmaAllocatorCreateInfo aci{};
    aci.physicalDevice = m_physDevice;
    aci.device = m_device;
    aci.instance = m_instance;
    aci.vulkanApiVersion = VK_API_VERSION_1_2;
    if (vmaCreateAllocator(&aci, &m_allocator) != VK_SUCCESS)
        throw std::runtime_error("vmaCreateAllocator failed");

    // --- command pool + main command buffer ---
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = m_queueFamily;
    checkVk(vkCreateCommandPool(m_device, &cpci, nullptr, &m_cmdPool), "vkCreateCommandPool");

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = m_cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    checkVk(vkAllocateCommandBuffers(m_device, &cbai, &m_cmd), "vkAllocateCommandBuffers");

    // --- swapchain + renderpass + framebuffers + sync ---
    createSwapchainAndFramebuffer();

    // --- connect the renderer to the vulkan context ---
    if (channel->renderer) channel->renderer->initVulkan(m_rendererCtx);
}

VkSampleCountFlagBits Window::pickSampleCount() const
{
    if (!channel->MSAA_enabled.load()) return VK_SAMPLE_COUNT_1_BIT;
    VkSampleCountFlags counts = 0;
    if (m_physDevice){
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(m_physDevice, &props);
        counts = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    }
    if (counts & VK_SAMPLE_COUNT_4_BIT) return VK_SAMPLE_COUNT_4_BIT;
    if (counts & VK_SAMPLE_COUNT_2_BIT) return VK_SAMPLE_COUNT_2_BIT;
    return VK_SAMPLE_COUNT_1_BIT;
}
