#include "renderer.hpp"

#include "bezier_comp.hpp"
#include "vertex_vert.hpp"
#include "fragment_frag.hpp"

namespace {
    // Create a VMA-backed buffer. usage = VkBufferUsageFlags. allocUsage controls
    // host visibility. Returns the raw handles; out_allocation may be left null.
    void createVmaBuffer(VmaAllocator alloc, VkDeviceSize size, VkBufferUsageFlags usage,
                        VmaMemoryUsage memUsage, VmaAllocationCreateFlags allocFlags,
                        VkBuffer& outBuf, VmaAllocation& outAlloc, void** outMapped = nullptr)
    {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size  = size;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo aci{};
        aci.usage = memUsage;
        aci.flags = allocFlags;

        VkResult r = vmaCreateBuffer(alloc, &bci, &aci, &outBuf, &outAlloc, nullptr);
        if (r != VK_SUCCESS)
            spdlog::error("vmaCreateBuffer failed: {}", static_cast<int>(r));

        if (outMapped) {
            r = vmaMapMemory(alloc, outAlloc, outMapped);
            if (r != VK_SUCCESS)
                spdlog::error("vmaMapMemory failed: {}", static_cast<int>(r));
        }
    }

    void destroyVmaBuffer(VkDevice device, VmaAllocator alloc, VkBuffer buf, VmaAllocation allocInfo)
    {
        if (buf != VK_NULL_HANDLE) {
            if (allocInfo) vmaDestroyBuffer(alloc, buf, allocInfo);
            else if (device) vkDestroyBuffer(device, buf, nullptr);
        }
    }
}

void Renderer::initVulkan(const VulkanContext& ctx)
{
    std::lock_guard lk(m_ownership);
    if (m_vk) destroyVulkanResources();
    m_vk = &ctx;
    createVulkanResources();
}

void Renderer::createVulkanResources()
{
    m_overflowSkipDraw = false;
    VkDevice dev = m_vk->device;
    VmaAllocator alloc = m_vk->allocator;
    if (!dev || !alloc) return;

    // --- descriptor set layout: bindings 0..5 SSBO, binding 6 UBO ---
    VkDescriptorSetLayoutBinding bindings[7] = {};
    for (int i = 0; i < 6; i++){
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        // compute writes 3,4,5; reads 0,1,2. vertex reads 3.
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | (i == 3 ? VK_SHADER_STAGE_VERTEX_BIT : 0);
    }
    bindings[6].binding = 6;
    bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[6].descriptorCount = 1;
    bindings[6].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 7;
    dslci.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &m_descSetLayout) != VK_SUCCESS)
        spdlog::error("vkCreateDescriptorSetLayout failed");

    // --- pipeline layout (no push constants needed: counts live in buffers) ---
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &m_descSetLayout;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &m_pipelineLayout) != VK_SUCCESS)
        spdlog::error("vkCreatePipelineLayout failed");

    // --- UBO (host-visible, persistently mapped) ---
    createVmaBuffer(alloc, sizeof(FrameUBO),
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        m_uboBuffer, m_uboAlloc, &m_uboMapped);

    // --- mesh output + index + draw-counts buffers (device-local SSBOs) ---
    // initial small capacity, grown in drawCompute as needed
    m_vertCapacity = 4096;
    m_indCapacity = 4096;
    createVmaBuffer(alloc, m_vertCapacity * sizeof(VertexOut),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_meshBuffer, m_meshAlloc);
    createVmaBuffer(alloc, m_indCapacity * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_meshIndexBuffer, m_meshIndexAlloc);
    // host-visible: we map/unmap it every frame to reset the counters to zero
    createVmaBuffer(alloc, 3 * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
        m_drawCountsBuffer, m_drawCountsAlloc);

    // --- readback buffer (host-visible, persistently mapped) ---
    // holds a copy of drawCounts (3 uint) + selection (selections struct)
    VkDeviceSize readbackSize = 3 * sizeof(uint32_t) + sizeof(selections);
    createVmaBuffer(alloc, readbackSize,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        m_readbackBuffer, m_readbackAlloc, &m_readbackMapped);

    // --- descriptor pool + set ---
    VkDescriptorPoolSize poolSizes[2] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}
    };
    VkDescriptorPoolCreateInfo poolci{};
    poolci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolci.maxSets = 1;
    poolci.poolSizeCount = 2;
    poolci.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(dev, &poolci, nullptr, &m_descriptorPool) != VK_SUCCESS)
        spdlog::error("vkCreateDescriptorPool failed");

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = m_descriptorPool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &m_descSetLayout;
    if (vkAllocateDescriptorSets(dev, &dsai, &m_descriptorSet) != VK_SUCCESS)
        spdlog::error("vkAllocateDescriptorSets failed");

    // initial writes: mesh/index/drawcounts/ubo known; VB0/VB1/VB2 written in updateBuffers
    VkDescriptorBufferInfo meshInfo{m_meshBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo idxInfo{m_meshIndexBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo dcInfo{m_drawCountsBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo uboInfo{m_uboBuffer, 0, sizeof(FrameUBO)};
    VkWriteDescriptorSet writes[4] = {};
    for (int i = 0; i < 4; i++){
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = m_descriptorSet;
        writes[i].descriptorCount = 1;
    }
    writes[0].dstBinding = 3; writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[0].pBufferInfo = &meshInfo;
    writes[1].dstBinding = 4; writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[1].pBufferInfo = &idxInfo;
    writes[2].dstBinding = 5; writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[2].pBufferInfo = &dcInfo;
    writes[3].dstBinding = 6; writes[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; writes[3].pBufferInfo = &uboInfo;
    vkUpdateDescriptorSets(dev, 4, writes, 0, nullptr);

    // pipelines
    rebuildPipelines();
}

void Renderer::rebuildPipelines()
{
    VkDevice dev = m_vk->device;
    if (!dev || !m_pipelineLayout) return;

    if (m_computePipeline){ vkDestroyPipeline(dev, m_computePipeline, nullptr); m_computePipeline = VK_NULL_HANDLE; }
    if (m_graphicsPipeline){ vkDestroyPipeline(dev, m_graphicsPipeline, nullptr); m_graphicsPipeline = VK_NULL_HANDLE; }

    VkShaderModule compMod{}, vertMod{}, fragMod{};
    auto makeModule = [&](const uint32_t* code, size_t bytes) -> VkShaderModule {
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = bytes;
        ci.pCode = code;
        VkShaderModule m = VK_NULL_HANDLE;
        if (vkCreateShaderModule(dev, &ci, nullptr, &m) != VK_SUCCESS)
            spdlog::error("vkCreateShaderModule failed");
        return m;
    };
    compMod = makeModule(embedded_shaders::bezier_comp, embedded_shaders::bezier_comp_size);
    vertMod = makeModule(embedded_shaders::vertex_vert, embedded_shaders::vertex_vert_size);
    fragMod = makeModule(embedded_shaders::fragment_frag, embedded_shaders::fragment_frag_size);

    // compute pipeline
    {
        VkPipelineShaderStageCreateInfo stage{};
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = compMod;
        stage.pName = "main";

        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage = stage;
        ci.layout = m_pipelineLayout;
        if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &m_computePipeline) != VK_SUCCESS)
            spdlog::error("vkCreateComputePipelines failed");
    }

    // graphics pipeline: no vertex attributes (shader reads from SSBO by gl_VertexIndex)
    {
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertMod;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragMod;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterizer{};
        rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
        rasterizer.cullMode = VK_CULL_MODE_NONE;
        rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterizer.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = m_vk->sampleCount;

        VkPipelineDepthStencilStateCreateInfo depthState{};
        depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthState.depthTestEnable = VK_TRUE;
        depthState.depthWriteEnable = VK_TRUE;
        depthState.depthCompareOp = VK_COMPARE_OP_LESS;
        depthState.depthBoundsTestEnable = VK_FALSE;
        depthState.stencilTestEnable = VK_FALSE;

        VkPipelineColorBlendAttachmentState blendAtt{};
        blendAtt.blendEnable = VK_TRUE;
        blendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAtt.colorBlendOp = VK_BLEND_OP_ADD;
        blendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.logicOpEnable = VK_FALSE;
        colorBlend.logicOp = VK_LOGIC_OP_COPY;
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &blendAtt;

        VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynState{};
        dynState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynState.dynamicStateCount = 2;
        dynState.pDynamicStates = dynStates;

        VkGraphicsPipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vertexInput;
        ci.pInputAssemblyState = &inputAssembly;
        ci.pViewportState = &viewportState;
        ci.pRasterizationState = &rasterizer;
        ci.pMultisampleState = &multisample;
        ci.pDepthStencilState = &depthState;
        ci.pColorBlendState = &colorBlend;
        ci.pDynamicState = &dynState;
        ci.layout = m_pipelineLayout;
        ci.renderPass = m_vk->renderPass;
        ci.subpass = 0;
        if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &m_graphicsPipeline) != VK_SUCCESS)
            spdlog::error("vkCreateGraphicsPipelines failed");
    }

    if (compMod) vkDestroyShaderModule(dev, compMod, nullptr);
    if (vertMod) vkDestroyShaderModule(dev, vertMod, nullptr);
    if (fragMod) vkDestroyShaderModule(dev, fragMod, nullptr);
}

void Renderer::updateBuffers()
{
    if (!m_vk) return;
    VkDevice dev = m_vk->device;
    VmaAllocator alloc = m_vk->allocator;
    if (!dev || !alloc) return;

    static const size_t arrsize = sizeof(std::array<glm::vec4, 4>);
    static const size_t appsize = sizeof(appearance);

    if (m_appearances.size() != m_controlPoints.size())
        spdlog::error("Renderer error: Mismatch in bezier box array sizes; Appearances: {} | ControlPoints: {}",
            m_appearances.size(), m_controlPoints.size());

    size_t old_indexSize = m_indexSize;
    m_indexSize = m_controlPoints.size();

    if (m_indexSize == 0){
        m_resizeHappened = false;
        return;
    }

    if (m_resizeHappened || m_indexSize != old_indexSize){
        // recreate VB0 and VB1 (device-local + host-visible, copied via mapping)
        destroyVmaBuffer(dev, alloc, m_VB0, m_VB0alloc); m_VB0 = VK_NULL_HANDLE;
        destroyVmaBuffer(dev, alloc, m_VB1, m_VB1alloc); m_VB1 = VK_NULL_HANDLE;
        createVmaBuffer(alloc, m_indexSize * arrsize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            m_VB0, m_VB0alloc);
        createVmaBuffer(alloc, m_indexSize * appsize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            m_VB1, m_VB1alloc);

        // VB2 selection output (device-local SSBO, copied out for readback)
        destroyVmaBuffer(dev, alloc, m_VB2, m_VB2alloc); m_VB2 = VK_NULL_HANDLE;
        createVmaBuffer(alloc, sizeof(selections),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_MEMORY_USAGE_AUTO, {}, m_VB2, m_VB2alloc);

        void* p = nullptr;
        vmaMapMemory(alloc, m_VB0alloc, &p);
        std::memcpy(p, m_controlPoints.data(), m_indexSize * arrsize);
        vmaUnmapMemory(alloc, m_VB0alloc);
        vmaMapMemory(alloc, m_VB1alloc, &p);
        std::memcpy(p, m_appearances.data(), m_indexSize * appsize);
        vmaUnmapMemory(alloc, m_VB1alloc);

        while(!m_needUpdating.empty()) m_needUpdating.pop();
        m_resizeHappened = false;

        // re-record descriptor set binding points that point at these recreated buffers
        if (m_descriptorSet){
            VkDescriptorBufferInfo b0{m_VB0, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo b1{m_VB1, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo b2{m_VB2, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet writes[3] = {};
            for (int i = 0; i < 3; i++){
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = m_descriptorSet;
                writes[i].dstBinding = i;
                writes[i].descriptorCount = 1;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            }
            writes[0].pBufferInfo = &b0;
            writes[1].pBufferInfo = &b1;
            writes[2].pBufferInfo = &b2;
            vkUpdateDescriptorSets(dev, 3, writes, 0, nullptr);
        }
    }
    else{
        while(!m_needUpdating.empty()){
            auto[start, end] = m_needUpdating.front(); m_needUpdating.pop();
            if (end >= m_indexSize) continue;
            void* p = nullptr;
            vmaMapMemory(alloc, m_VB0alloc, &p);
            std::memcpy(static_cast<char*>(p) + start * arrsize,
                        m_controlPoints.data() + start,
                        (end - start + 1) * arrsize);
            vmaUnmapMemory(alloc, m_VB0alloc);
            vmaMapMemory(alloc, m_VB1alloc, &p);
            std::memcpy(static_cast<char*>(p) + start * appsize,
                        m_appearances.data() + start,
                        (end - start + 1) * appsize);
            vmaUnmapMemory(alloc, m_VB1alloc);
        }
    }
}

void Renderer::destroyVulkanResources()
{
    VkDevice dev = m_vk ? m_vk->device : VK_NULL_HANDLE;
    VmaAllocator alloc = m_vk ? m_vk->allocator : VK_NULL_HANDLE;
    if (!dev) return;

    if (m_computePipeline)  vkDestroyPipeline(dev, m_computePipeline, nullptr);
    if (m_graphicsPipeline) vkDestroyPipeline(dev, m_graphicsPipeline, nullptr);
    if (m_pipelineLayout)    vkDestroyPipelineLayout(dev, m_pipelineLayout, nullptr);
    if (m_descSetLayout)     vkDestroyDescriptorSetLayout(dev, m_descSetLayout, nullptr);
    if (m_descriptorPool)    vkDestroyDescriptorPool(dev, m_descriptorPool, nullptr);

    if (m_uboMapped){ vmaUnmapMemory(alloc, m_uboAlloc); m_uboMapped = nullptr; }
    if (m_readbackMapped){ vmaUnmapMemory(alloc, m_readbackAlloc); m_readbackMapped = nullptr; }
    destroyVmaBuffer(dev, alloc, m_uboBuffer, m_uboAlloc);
    destroyVmaBuffer(dev, alloc, m_VB0, m_VB0alloc);
    destroyVmaBuffer(dev, alloc, m_VB1, m_VB1alloc);
    destroyVmaBuffer(dev, alloc, m_VB2, m_VB2alloc);
    destroyVmaBuffer(dev, alloc, m_meshBuffer, m_meshAlloc);
    destroyVmaBuffer(dev, alloc, m_meshIndexBuffer, m_meshIndexAlloc);
    destroyVmaBuffer(dev, alloc, m_drawCountsBuffer, m_drawCountsAlloc);
    destroyVmaBuffer(dev, alloc, m_readbackBuffer, m_readbackAlloc);

    m_computePipeline = m_graphicsPipeline = VK_NULL_HANDLE;
    m_pipelineLayout  = VK_NULL_HANDLE;
    m_descSetLayout   = VK_NULL_HANDLE;
    m_descriptorPool  = VK_NULL_HANDLE;
    m_descriptorSet = VK_NULL_HANDLE;
    m_uboBuffer = m_VB0 = m_VB1 = m_VB2 = m_meshBuffer = m_meshIndexBuffer = m_drawCountsBuffer = m_readbackBuffer = VK_NULL_HANDLE;
}

void Renderer::onRenderPassChanged(const VulkanContext& ctx)
{
    std::lock_guard lk(m_ownership);
    m_vk = &ctx;
    // only the graphics pipeline depends on the render pass / sample count
    rebuildPipelines();
}

void Renderer::drawCompute(VkCommandBuffer cmd) {
    std::unique_lock lk(m_ownership, std::try_to_lock);
    if (!lk.owns_lock() || !m_vk) return;

    if (!m_needUpdating.empty() || m_resizeHappened)
        updateBuffers();

    if (m_indexSize == 0 || !m_computePipeline) return;

    // upload per-frame UBO
    m_pendingUBO.vertCapacity = static_cast<uint32_t>(m_vertCapacity);
    m_pendingUBO.idxCapacity  = static_cast<uint32_t>(m_indCapacity);
    uploadUBO();

    // reset counters on the device (3 uints = 0)
    uint32_t zeroes[3] = {0, 0, 0};
    void* countsMapped = nullptr;
    if (vmaMapMemory(m_vk->allocator, m_drawCountsAlloc, &countsMapped) == VK_SUCCESS){
        std::memcpy(countsMapped, zeroes, sizeof(zeroes));
        vmaUnmapMemory(m_vk->allocator, m_drawCountsAlloc);
        vmaFlushAllocation(m_vk->allocator, m_drawCountsAlloc, 0, sizeof(zeroes));
    }

    // grow output buffers if the last frame overflowed them
    if (m_lastVertNum > m_vertCapacity){
        destroyVmaBuffer(m_vk->device, m_vk->allocator, m_meshBuffer, m_meshAlloc);
        m_vertCapacity = std::max(m_lastVertNum, m_vertCapacity * 2);
        createVmaBuffer(m_vk->allocator, m_vertCapacity * sizeof(VertexOut),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO, {}, m_meshBuffer, m_meshAlloc);
        VkDescriptorBufferInfo info{m_meshBuffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = m_descriptorSet;
        w.dstBinding = 3;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(m_vk->device, 1, &w, 0, nullptr);
    }
    if (m_lastIndNum > m_indCapacity){
        destroyVmaBuffer(m_vk->device, m_vk->allocator, m_meshIndexBuffer, m_meshIndexAlloc);
        m_indCapacity = std::max(m_lastIndNum, m_indCapacity * 2);
        createVmaBuffer(m_vk->allocator, m_indCapacity * sizeof(uint32_t),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO, {}, m_meshIndexBuffer, m_meshIndexAlloc);
        VkDescriptorBufferInfo info{m_meshIndexBuffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = m_descriptorSet;
        w.dstBinding = 4;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(m_vk->device, 1, &w, 0, nullptr);
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_computePipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    uint32_t groups = static_cast<uint32_t>((m_indexSize + 63) / 64);
    vkCmdDispatch(cmd, groups, 1, 1);

    // make compute writes visible to the copy below and to the graphics pass
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);

    // copy drawCounts + selection into the host-visible readback buffer
    VkBufferCopy regions[2] = {};
    regions[0].srcOffset = 0;
    regions[0].dstOffset = 0;
    regions[0].size = 3 * sizeof(uint32_t);
    regions[1].srcOffset = 0;
    regions[1].dstOffset = 3 * sizeof(uint32_t);
    regions[1].size = sizeof(selections);
    vkCmdCopyBuffer(cmd, m_drawCountsBuffer, m_readbackBuffer, 1, &regions[0]);
    vkCmdCopyBuffer(cmd, m_VB2, m_readbackBuffer, 1, &regions[1]);

    // make the copy result host-visible
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

void Renderer::processComputeResults()
{
    if (!m_readbackMapped) return;
    vmaInvalidateAllocation(m_vk->allocator, m_readbackAlloc, 0, VK_WHOLE_SIZE);

    const auto* counts = reinterpret_cast<const uint32_t*>(m_readbackMapped);
    uint32_t rawVertCount = counts[0];
    uint32_t rawIndCount  = counts[1];
    uint32_t selectionCount = counts[2];

    m_overflowSkipDraw = (rawVertCount > m_vertCapacity) || (rawIndCount > m_indCapacity);
    m_lastVertNum = rawVertCount;
    m_lastIndNum  = rawIndCount;

    const selections* results = reinterpret_cast<const selections*>(
        static_cast<char*>(m_readbackMapped) + 3 * sizeof(uint32_t));

    int bestID = -1; float bestDist = 1e10f;
    for (uint32_t i = 0; i < selectionCount && i < MAX_SELECTIONS; i++) {
        if (results->dists[i] < bestDist) {
            bestID = results->ids[i];
            bestDist = results->dists[i];
        }
    }
    m_selectionID = bestID;
}

void Renderer::drawGraphics(VkCommandBuffer cmd) {
    std::unique_lock lk(m_ownership, std::try_to_lock);
    if (!lk.owns_lock() || !m_vk || m_indexSize == 0 || !m_graphicsPipeline) return;

    uint32_t totalIndices = static_cast<uint32_t>(m_lastIndNum);
    if (totalIndices == 0 || m_overflowSkipDraw) return;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_graphicsPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    vkCmdBindIndexBuffer(cmd, m_meshIndexBuffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, totalIndices, 1, 0, 0, 0);
}

void Renderer::uploadUBO()
{
    if (!m_uboMapped) return;
    std::memcpy(m_uboMapped, &m_pendingUBO, sizeof(FrameUBO));
    // host-visible, non-coherent in general; flush to be safe
    vmaFlushAllocation(m_vk->allocator, m_uboAlloc, 0, sizeof(FrameUBO));
}
