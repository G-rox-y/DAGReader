#include "window.hpp"

#include "frameLimiter.cpp"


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
        channel->addControllerTask(tasks::REFRESH_GRAPH);

        limiter.changeFPS(channel->max_fps.load());
        glfwPollEvents();

        // handle resize / MSAA change.
        // update_window_vars is also raised by the light/dark mode toggle; we clear
        // it unconditionally here and only rebuild the swapchain when MSAA actually
        // changed. (The clear color is read fresh every frame, so no rebuild needed
        // for a pure light/dark toggle.)
        bool needRecreate = (m_extent.width == 0);
        if (channel->update_window_vars.exchange(false)){
            if (channel->MSAA_enabled.load() != m_rendererCtx.MSAA_enabled
                || channel->OIT_enabled.load() != m_rendererCtx.OIT_enabled)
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
        this->manageGLFWInputs();

        // we should update the camera before drawing;
        channel->cam->update(m_fb_width, m_fb_height);

        // pass uniforms to the renderer (replaces GLProgram::setUniform*)
        channel->renderer->setMVP(channel->cam->getMat());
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

        VkClearValue clears[4] = {};
        // 0: color (background)
        if (channel->light_mode.load()){
            clears[0].color = {{1.f, 1.f, 1.f, 1.f}};
        } else {
            clears[0].color = {{0.1f, 0.1f, 0.1f, 1.f}};
        }
        // 1: depth
        clears[1].depthStencil.depth = 1.0f;
        clears[1].depthStencil.stencil = 0;
        rpbi.clearValueCount = 2;  // standard: only color + depth
        if (m_rendererCtx.OIT_enabled) {
            // 2: accum = black (zero)
            clears[2].color = {{0.f, 0.f, 0.f, 0.f}};
            // 3: reveal = white (fully revealed = nothing occluded yet)
            clears[3].color = {{1.f, 0.f, 0.f, 0.f}};
            rpbi.clearValueCount = 4;
        }
        rpbi.pClearValues = clears;

        vkCmdBeginRenderPass(m_cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{0, 0, (float)m_extent.width, (float)m_extent.height, 0, 1};
        VkRect2D scissor{{0,0}, m_extent};
        vkCmdSetViewport(m_cmd, 0, 1, &vp);
        vkCmdSetScissor(m_cmd, 0, 1, &scissor);

        // Subpass 0: graph rendering
        if (m_rendererCtx.OIT_enabled) {
            // OIT: draws bezier mesh into accum + reveal (subpass 0)
            channel->renderer->drawGraphics(m_cmd);

            // Transition to subpass 1: composite + ImGui
            vkCmdNextSubpass(m_cmd, VK_SUBPASS_CONTENTS_INLINE);

            // OIT composite: resolve accum/reveal into the color attachment
            channel->renderer->drawComposite(m_cmd);
        } else {
            // Standard: draws directly into the color attachment (subpass 0)
            channel->renderer->drawGraphics(m_cmd);
        }

        // ImGui (OIT: subpass 1; standard: subpass 0)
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
