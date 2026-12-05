#include "window.hpp"

#include "Roboto_Medium.hpp"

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
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8 },
        { VK_DESCRIPTOR_TYPE_SAMPLER, 2 },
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

void Window::recordImgui(VkCommandBuffer cmd){
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}