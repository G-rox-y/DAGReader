#include "window.hpp"
#include "Roboto_Medium.hpp"

#include "frameLimiter.cpp"

// ---------------------------------------------------------------------------
// small RAII-ish helpers for vulkan objects the Window owns directly
// ---------------------------------------------------------------------------
namespace {
void checkVk(VkResult r, const char* what){
    if (r != VK_SUCCESS) spdlog::error("{} failed: {}", what, static_cast<int>(r));
}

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
} // namespace

void Window::manageInputs()
{
    if (ImGui::GetIO().WantCaptureKeyboard) return;

    auto keyDown = [this](int key) { return glfwGetKey(m_window, key) == GLFW_PRESS; };

    bool moveFast = keyDown(GLFW_KEY_LEFT_SHIFT);

    bool moveUp = keyDown(GLFW_KEY_SPACE), moveLeft = keyDown(GLFW_KEY_A), moveDown = keyDown(GLFW_KEY_C);
    bool moveRight = keyDown(GLFW_KEY_D), moveIn = keyDown(GLFW_KEY_W), moveOut = keyDown(GLFW_KEY_S);

    if (moveUp || moveLeft || moveDown || moveRight || moveIn || moveOut)
        channel->cam->move(moveUp, moveLeft, moveDown, moveRight, moveIn, moveOut, moveFast);

    bool rotUp = keyDown(GLFW_KEY_UP), rotLeft = keyDown(GLFW_KEY_LEFT), rotDown = keyDown(GLFW_KEY_DOWN);
    bool rotRight = keyDown(GLFW_KEY_RIGHT), yawCw = keyDown(GLFW_KEY_E), yawCcw = keyDown(GLFW_KEY_Q);

    if (rotUp || rotLeft || rotDown || rotRight || yawCw || yawCcw)
        channel->cam->rotate(rotUp, rotLeft, rotDown, rotRight, yawCw, yawCcw, moveFast);

    bool scaleIn = keyDown(GLFW_KEY_I), scaleOut = keyDown(GLFW_KEY_O);

    if (scaleIn || scaleOut)
        channel->cam->scale(scaleIn, scaleOut);

    // Other keys added as callbacks

    // mouse inverse projection stuff
    double mouse_xpos, mouse_ypos;
    glfwGetCursorPos(m_window, &mouse_xpos, &mouse_ypos);
    mouse_xpos = 2.0 * mouse_xpos / static_cast<double>(m_fb_width) - 1.0;
    mouse_ypos = -2.0 * mouse_ypos / static_cast<double>(m_fb_height) + 1.0;
    glm::mat4 invMVP = glm::inverse(channel->cam->getMat());
    glm::vec4 mouseNear = invMVP * glm::vec4(mouse_xpos, mouse_ypos, -1.0, 1.0);
    glm::vec4 mouseFar = invMVP * glm::vec4(mouse_xpos, mouse_ypos, 1.0, 1.0);
    mouseNear /= mouseNear.w; mouseFar /= mouseFar.w;
    channel->renderer->setMouseNear(glm::vec3(mouseNear));
    channel->renderer->setMouseFar(glm::vec3(mouseFar));
}

void Window::setGLFWCallbacks()
{
    // create a structure for data passthrough in callbacks
    static struct CallbackData {
        int* p_w_width;
        int* p_w_height;
        int* p_fb_width;
        int* p_fb_height;
        bool* cam_recalc;
        infoExchange* channel;
        Window* self;
    } callbackData;
    callbackData.p_w_width = &m_w_width;
    callbackData.p_w_height = &m_w_height;
    callbackData.p_fb_width = &m_fb_width;
    callbackData.p_fb_height = &m_fb_height;
    callbackData.channel = channel;
    callbackData.self = this;
    glfwSetWindowUserPointer(m_window, &callbackData);

    // set resize actions
    glfwSetWindowSizeCallback(m_window, [](GLFWwindow* window, int width, int height){
        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        *data->p_w_width = width;
        *data->p_w_height = height;
    });
    glfwSetFramebufferSizeCallback(m_window, [](GLFWwindow* window, int width, int height){
        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        *data->p_fb_width = width;
        *data->p_fb_height = height;
        data->channel->cam->shouldRecalc();
        // mark swapchain for recreation; handled at top of next loop iteration
        data->self->m_extent.width = 0;
    });

    // key callback
    glfwSetKeyCallback(m_window, [](GLFWwindow* window, int key, int scancode, int action, int mods){
        // check if ImGui wants keyboard input and if yes dont use it
        ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, mods);
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantCaptureKeyboard) return;

        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        if (key == GLFW_KEY_H && action == GLFW_RELEASE)
            data->channel->controls_window_toggled.store(!data->channel->controls_window_toggled.load());
        if (key == GLFW_KEY_X && action == GLFW_RELEASE)
            data->channel->selection_mode.store(!data->channel->selection_mode.load());
        if (key == GLFW_KEY_R && action == GLFW_RELEASE)
            data->channel->cam->resetView();
        if (key == GLFW_KEY_U && action == GLFW_RELEASE){
            data->channel->renderer->clearGroup(-3); // hardcoded this identity cuz lambda shit
            data->channel->addControllerTask(tasks::REFRESH_GRAPH);
        }
        if (key == GLFW_KEY_F && action == GLFW_RELEASE){
            if (auto res = data->channel->renderer->getGroupOrbitData(-3)){
                auto [pos, d] = res.value();
                data->channel->cam->engageOrbit(pos, d*2);
                data->channel->cam->disengageOrbit();
                data->channel->cam->shouldRecalc();
            }
            // ^ a hacky way to go about this, but i dont feel like implementing a function just for this
        }
    });

    // lmb callback
    glfwSetMouseButtonCallback(m_window, [](GLFWwindow* window, int button, int action, int mods){
        ImGui_ImplGlfw_MouseButtonCallback(window, button, action, mods);
        if (ImGui::GetIO().WantCaptureMouse) return;

        if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_RELEASE) {
            CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
            if (data->channel->selection_mode.load())
                if(data->channel->renderer->addMouseSelectionToGroup(groups::SELECTION))
                    data->channel->addControllerTask(tasks::REFRESH_GRAPH);
        }
    });

    // fetch framebuffer dimensions
    glfwGetFramebufferSize(m_window, &m_fb_width, &m_fb_height);

}

void Window::drawImguiStuff()
{
    // Start the ImGui frame
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGuiIO& io = ImGui::GetIO();

    // selection mode circle indicator
    if (channel->selection_mode.load() && !io.WantCaptureMouse)
        ImGui::GetForegroundDrawList()->AddCircleFilled(ImVec2(
                ImGui::GetMainViewport()->WorkPos.x + ImGui::GetMainViewport()->WorkSize.x * 0.5f,
                ImGui::GetMainViewport()->WorkPos.y + 20.0f), 10, IM_COL32(255, 100, 100, 200
        ));

    // Theme colors
    struct ThemeColor { ImGuiCol_ idx; ImVec4 dark; ImVec4 light; };
    static constexpr ThemeColor themeColors[] = {
        { ImGuiCol_WindowBg,      ImVec4(0.05f, 0.05f, 0.05f, 0.4f), ImVec4(0.8f, 0.8f, 0.8f, 0.4f) },
        { ImGuiCol_Header,        ImVec4(0.05f, 0.05f, 0.05f, 0.0f), ImVec4(0.8f, 0.8f, 0.8f, 0.0f) },
        { ImGuiCol_TableHeaderBg, ImVec4(0.05f, 0.05f, 0.05f, 0.4f), ImVec4(0.8f, 0.8f, 0.8f, 0.4f) },
    };

    const bool light = channel->light_mode.load();
    for (const auto& t : themeColors)
        ImGui::PushStyleColor(t.idx, light ? t.light : t.dark);

    // Common colors
    ImVec4 c0(1.f, 0.65f, 0.65f, 0.85f), c1(1.f, 0.65f, 0.65f, 0.7f);
    ImVec4 c2(1.f, 0.65f, 0.65f, 0.4f), c3(1.f, 0.65f, 0.65f, 0.2f);
    struct CommonColor { ImGuiCol_ idx; ImVec4 col; };
    static const CommonColor commonColors[] = { {ImGuiCol_HeaderHovered, c1},
        {ImGuiCol_HeaderActive, c2}, {ImGuiCol_Button, c1}, {ImGuiCol_ButtonHovered, c2},
        {ImGuiCol_ButtonActive, c3}, {ImGuiCol_CheckMark, c1}, {ImGuiCol_FrameBg, c3},
        {ImGuiCol_FrameBgActive, c1}, {ImGuiCol_FrameBgHovered, c2}, {ImGuiCol_SliderGrab, c1},
        {ImGuiCol_SliderGrabActive, c0}, {ImGuiCol_TitleBg, c1}, {ImGuiCol_TitleBgActive, c1},
    };
    for (const auto& c : commonColors)
        ImGui::PushStyleColor(c.idx, c.col);

    for(auto& win:m_imguis) win->draw(); // draw all imgui windows
    ImGui::PopStyleColor(16);

    // render imgui things (CPU side: build the draw data)
    ImGui::Render();
}

void Window::recordImgui(VkCommandBuffer cmd)
{
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void Window::initGLFW()
{
    spdlog::info("GLFW version: {}.{}.{}", GLFW_VERSION_MAJOR, GLFW_VERSION_MINOR, GLFW_VERSION_REVISION);

    // init glfw library
    if (!glfwInit()){
        spdlog::error("GLFW init failed!");
        throw std::runtime_error("GLFW init failed!");
    }

    // add window hints (Vulkan, no GL context)
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "DAGReader");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "DAGReader");

    // create the window
    m_window = glfwCreateWindow(m_w_width, m_w_height, "DAGReader", NULL, NULL);
    if (!m_window) [[unlikely]] {
        spdlog::error("Window init failed!");
        glfwTerminate();
        throw std::runtime_error("Window init failed!");
    }

    // no GL context to make current for Vulkan
    glfwSetInputMode(m_window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);

    // set icon
    glfwSetWindowIcon(m_window, 0, NULL); // TODO: make an icon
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

void Window::createSwapchainAndFramebuffer()
{
    // destroy any previous swapchain resources
    destroySwapchainAndFramebuffer();

    // --- swapchain creation ---
    int w = m_fb_width, h = m_fb_height;
    if (w <= 0 || h <= 0){ w = 1; h = 1; }

    m_sampleCount = pickSampleCount();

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

    VkAttachmentDescription attachments[3] = {};

    // 0: color (MSAA if enabled, otherwise direct-to-swapchain)
    attachments[0].format = m_colorFormat;
    attachments[0].samples = m_sampleCount;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    // 1: depth (always same sample count as color)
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
        // 2: resolve target (the swapchain image, 1x, stored for presentation)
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

    m_framebuffers.resize(m_swapImageViews.size());
    for (size_t i = 0; i < m_swapImageViews.size(); i++){
        VkImageView att[3];
        uint32_t attCount = 2;
        if (m_sampleCount > VK_SAMPLE_COUNT_1_BIT) {
            att[0] = m_msaaColorView;       // MSAA render target
            att[2] = m_swapImageViews[i];   // resolve target
            attCount = 3;
        } else {
            att[0] = m_swapImageViews[i];   // direct-to-swapchain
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
    if (channel->renderer) channel->renderer->onRenderPassChanged(m_rendererCtx);

    // ImGui's main pipeline must match the new render pass and sample count
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplVulkan_PipelineInfo pi{};
        pi.RenderPass = m_renderPass;
        pi.Subpass = 0;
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
        .request_validation_layers(true)
        .use_default_debug_messenger()
        .build();
#else
    auto ir = ib
        .set_app_name("DAGReader")
        .require_api_version(1, 2, 0)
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
    vkb::PhysicalDeviceSelector sel(m_vkbInst);
    auto pr = sel
        .set_surface(m_surface)
        .set_minimum_version(1, 2)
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

namespace {
    template<typename... Ts>
    void addWindows(std::vector<std::unique_ptr<imguiWindow>>& vec, infoExchange* ch) {
        (vec.emplace_back(std::make_unique<Ts>(ch)), ...);
    }
}

void Window::initImgui()
{
    spdlog::info("IMGUI version: {}", IMGUI_VERSION);

    // initialize imgui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // let X handle cursor

    static const ImWchar CRO_RANGES[] = {
        0x0020, 0x00FF,   // Basic Latin + Latin-1
        0x0100, 0x017F,   // Latin Extended-A (č ć š đ ž …)
        0
    };
    [[maybe_unused]] ImFont* f = io.Fonts->AddFontFromMemoryCompressedTTF(
        Roboto_Medium_compressed_data, Roboto_Medium_compressed_size, 15.0f, nullptr, CRO_RANGES
    );
    IM_ASSERT(f && "Font failed to load");

    // descriptor pool for the imgui vulkan backend
    VkDescriptorPoolSize poolSizes[] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8 },   // IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE
        { VK_DESCRIPTOR_TYPE_SAMPLER, 2 },         // IMGUI_IMPL_VULKAN_MINIMUM_SAMPLER_POOL_SIZE
    };
    VkDescriptorPoolCreateInfo poolci{};
    poolci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolci.maxSets = 10;
    poolci.poolSizeCount = 2;
    poolci.pPoolSizes = poolSizes;
    checkVk(vkCreateDescriptorPool(m_device, &poolci, nullptr, &m_imguiDescPool), "vkCreateDescriptorPool(imgui)");

    // Setup Platform/Renderer backends for imgui
    ImGui_ImplGlfw_InitForVulkan(m_window, true);

    ImGui_ImplVulkan_InitInfo init_info = {};
    init_info.Instance = m_instance;
    init_info.PhysicalDevice = m_physDevice;
    init_info.Device = m_device;
    init_info.QueueFamily = m_queueFamily;
    init_info.Queue = m_queue;
    init_info.PipelineCache = VK_NULL_HANDLE;
    init_info.DescriptorPool = m_imguiDescPool;
    init_info.MinImageCount = 2;
    init_info.ImageCount = static_cast<uint32_t>(m_swapImageViews.size());
    init_info.Allocator = nullptr;
    init_info.PipelineInfoMain.RenderPass = m_renderPass;
    init_info.PipelineInfoMain.Subpass = 0;
    init_info.PipelineInfoMain.MSAASamples = m_sampleCount;
    init_info.CheckVkResultFn = [](VkResult err){ if (err != VK_SUCCESS) spdlog::error("[imgui-vulkan] {}", static_cast<int>(err)); };
    if (!ImGui_ImplVulkan_Init(&init_info))
        spdlog::error("ImGui_ImplVulkan_Init failed");

    // add custom imgui windows
    addWindows<menuBar, sidePanel, about, controls, info, selectionWindow, license>(m_imguis, channel);
}

Window::Window(infoExchange* c, int W, int H) : channel(c), m_w_width(W), m_w_height(H) {
    // create the camera and renderer first so that initVulkan() can hand the
    // Vulkan context to the renderer in one place (see initVulkan's last line).
    channel->cam = std::make_unique<Camera>();
    if (!channel->renderer) channel->renderer = std::make_unique<Renderer>();

    initGLFW(); initVulkan(); initImgui(); // order is important
    // initVulkan() already called renderer->initVulkan(m_rendererCtx)

    setGLFWCallbacks(); // set event callbacks
}

Window::~Window()
{
    if (!m_device) return;
    vkDeviceWaitIdle(m_device);

    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    if (m_imguiDescPool){ vkDestroyDescriptorPool(m_device, m_imguiDescPool, nullptr); m_imguiDescPool = VK_NULL_HANDLE; }
    ImGui::DestroyContext();

    destroySwapchainAndFramebuffer();

    if (channel && channel->renderer)
        channel->renderer->destroyVulkanResources();

    if (m_cmd) vkFreeCommandBuffers(m_device, m_cmdPool, 1, &m_cmd);
    if (m_cmdPool){ vkDestroyCommandPool(m_device, m_cmdPool, nullptr); m_cmdPool = VK_NULL_HANDLE; }
    for (auto s : m_renderDones) vkDestroySemaphore(m_device, s, nullptr);
    m_renderDones.clear();
    if (m_imgAvail){ vkDestroySemaphore(m_device, m_imgAvail, nullptr); m_imgAvail = VK_NULL_HANDLE; }
    if (m_inFlight){ vkDestroyFence(m_device, m_inFlight, nullptr); m_inFlight = VK_NULL_HANDLE; }

    if (m_allocator){ vmaDestroyAllocator(m_allocator); m_allocator = VK_NULL_HANDLE; }

    // vkb teardown (in dependency order)
    vkb::destroy_device(m_vkbDev); m_device = VK_NULL_HANDLE;
    if (m_surface){ vkDestroySurfaceKHR(m_instance, m_surface, nullptr); m_surface = VK_NULL_HANDLE; }
    vkb::destroy_instance(m_vkbInst); m_instance = VK_NULL_HANDLE;

    if (m_window) glfwDestroyWindow(m_window);
    glfwTerminate();
}

void Window::run()
{
    // reveal the window (the window is hidden in the beginning to avoid showing the window while its loading)
    glfwShowWindow(m_window);
    glfwFocusWindow(m_window);
    spdlog::debug("Starting the window loop");
    FrameLimiter limiter(channel->max_fps.load());
    while(!glfwWindowShouldClose(m_window))
    {
        limiter.changeFPS(channel->max_fps.load());
        glfwPollEvents();

        // handle resize / MSAA change.
        // update_window_vars is also raised by the light/dark mode toggle; we clear
        // it unconditionally here and only rebuild the swapchain when MSAA actually
        // changed. (The clear color is read fresh every frame, so no rebuild needed
        // for a pure light/dark toggle.)
        bool needRecreate = (m_extent.width == 0);
        if (channel->update_window_vars.exchange(false)){
            if (channel->MSAA_enabled.load() != m_rendererCtx.MSAA_enabled)
                needRecreate = true;
        }
        if (needRecreate){
            glfwGetFramebufferSize(m_window, &m_fb_width, &m_fb_height);
            recreateSwapchain();
            // tell imgui about the new image count
            ImGui_ImplVulkan_SetMinImageCount(2);
            // PipelineInfoMain.RenderPass unchanged (recreated renderpass is compatible);
        }

        // system events
        this->manageInputs();

        // we should update the camera before drawing;
        channel->cam->update(m_fb_width, m_fb_height);

        // pass uniforms to the renderer (replaces GLProgram::setUniform*)
        channel->renderer->setMVP(channel->cam->getMat());
        channel->renderer->setSelection(channel->selection_mode.load());
        channel->renderer->setCamPos(channel->cam->getPos());
        channel->renderer->setPxPerRad((float)m_fb_height / channel->cam->getFOV());

        // ----- wait for the previous frame and acquire the next image -----
        vkWaitForFences(m_device, 1, &m_inFlight, VK_TRUE, UINT64_MAX);
        vkResetFences(m_device, 1, &m_inFlight);

        uint32_t imageIndex = 0;
        VkResult acq = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, m_imgAvail, VK_NULL_HANDLE, &imageIndex);
        if (acq == VK_ERROR_OUT_OF_DATE_KHR){ recreateSwapchain(); continue; }
        if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR){
            spdlog::error("vkAcquireNextImageKHR failed: {}", static_cast<int>(acq));
            break;
        }

        // ----- record the frame -----
        vkResetCommandBuffer(m_cmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(m_cmd, &bi);

        // compute pass: generate the bezier mesh + selection
        channel->renderer->drawCompute(m_cmd);

        vkEndCommandBuffer(m_cmd);

        // submit the compute pass and wait for it so we can read back the counts
        {
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &m_cmd;
            // wait on the image-acquire semaphore so the compute pass doesn't
            // run before the swapchain image is available (not strictly required
            // for the compute, but keeps things ordered with the graphics submit).
            VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &m_imgAvail;
            si.pWaitDstStageMask = &waitStage;
            si.signalSemaphoreCount = 0;
            vkQueueSubmit(m_queue, 1, &si, VK_NULL_HANDLE);
        }
        vkQueueWaitIdle(m_queue);

        // read back draw counts + selection (CPU side)
        channel->renderer->processComputeResults();

        // ----- build ImGui draw data (CPU side) -----
        this->drawImguiStuff();

        // ----- record the graphics + imgui pass -----
        vkResetCommandBuffer(m_cmd, 0);
        vkBeginCommandBuffer(m_cmd, &bi);

        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = m_renderPass;
        rpbi.framebuffer = m_framebuffers[imageIndex];
        rpbi.renderArea.extent = m_extent;

        VkClearValue clears[2] = {};
        // Background color
        if (channel->light_mode.load()){
            clears[0].color = {{1.f, 1.f, 1.f, 1.f}};
        } else {
            clears[0].color = {{0.1f, 0.1f, 0.1f, 1.f}};
        }
        clears[1].depthStencil.depth = 1.0f;
        clears[1].depthStencil.stencil = 0;
        rpbi.clearValueCount = 2;
        rpbi.pClearValues = clears;

        vkCmdBeginRenderPass(m_cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{0, 0, (float)m_extent.width, (float)m_extent.height, 0, 1};
        VkRect2D scissor{{0,0}, m_extent};
        vkCmdSetViewport(m_cmd, 0, 1, &vp);
        vkCmdSetScissor(m_cmd, 0, 1, &scissor);

        // graph rendering (draws the bezier mesh)
        channel->renderer->drawGraphics(m_cmd);

        // ImGui
        this->recordImgui(m_cmd);

        vkCmdEndRenderPass(m_cmd);
        vkEndCommandBuffer(m_cmd);

        // ----- submit the graphics pass -----
        VkSemaphore renderDone = m_renderDones[imageIndex];
        {
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            // we already waited idle for compute, so no semaphore wait needed here
            si.commandBufferCount = 1;
            si.pCommandBuffers = &m_cmd;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &renderDone;
            vkQueueSubmit(m_queue, 1, &si, m_inFlight);
        }

        // ----- present -----
        {
            VkPresentInfoKHR pi{};
            pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &renderDone;
            pi.swapchainCount = 1;
            pi.pSwapchains = &m_swapchain;
            pi.pImageIndices = &imageIndex;
            VkResult pr = vkQueuePresentKHR(m_queue, &pi);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) recreateSwapchain();
        }

        // Frame limiter: sleep until the target frame time has elapsed
        limiter.wait();
    }
    spdlog::debug("Window Closed, notifiyng file controller to close...");
    channel->addControllerTask(tasks::EXIT);
}
