#include "renderer.hpp"

#include "bezier_RMF_comp.hpp"
#include "bezier_SF_comp.hpp"
#include "vertex_mesh_vert.hpp"
#include "vertex_line_vert.hpp"
#include "standard_mesh_vert.hpp"
#include "standard_line_vert.hpp"
#include "standard_frag.hpp"
#include "oit_frag.hpp"
#include "composite_vert.hpp"
#include "composite_frag.hpp"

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

    // --- descriptor set layout: bindings 0..7 SSBO, binding 8 UBO ---
    VkDescriptorSetLayoutBinding bindings[9] = {};
    for (int i = 0; i < 8; i++){
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        // compute writes 3,4,5,6,7; reads 0,1,2. vertex reads 3 and 5.
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | ((i == 3 || i == 5) ? VK_SHADER_STAGE_VERTEX_BIT : 0);
    }
    bindings[8].binding = 8;
    bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[8].descriptorCount = 1;
    bindings[8].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 9;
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
    m_meshVertCapacity = m_lineVertCapacity = 65536;
    m_meshIndCapacity = m_lineIndCapacity = 65536;
    
    createVmaBuffer(alloc, m_meshVertCapacity * sizeof(VertexOut),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_meshBuffer, m_meshAlloc);
    createVmaBuffer(alloc, m_meshIndCapacity * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_meshIndexBuffer, m_meshIndexAlloc);
    
    createVmaBuffer(alloc, m_lineVertCapacity * sizeof(VertexOut),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_lineBuffer, m_lineAlloc);
    createVmaBuffer(alloc, m_lineIndCapacity * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
        VMA_MEMORY_USAGE_AUTO, {}, m_lineIndexBuffer, m_lineIndexAlloc);
    
    // host-visible: we map/unmap it every frame to reset the counters to zero
    createVmaBuffer(alloc, 5 * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
        m_drawCountsBuffer, m_drawCountsAlloc);

    // --- readback buffer (host-visible, persistently mapped) ---
    // holds a copy of drawCounts (5 uint) + selection (selections struct)
    VkDeviceSize readbackSize = 5 * sizeof(uint32_t) + sizeof(selections);
    createVmaBuffer(alloc, readbackSize,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        m_readbackBuffer, m_readbackAlloc, &m_readbackMapped);

    // --- descriptor pool + set (main compute/OIT set) ---
    VkDescriptorPoolSize poolSizes[2] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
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
    VkDescriptorBufferInfo meshVertInfo{m_meshBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo meshIdxInfo{m_meshIndexBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo lineVertInfo{m_lineBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo lineIdxInfo{m_lineIndexBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo dcInfo{m_drawCountsBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo uboInfo{m_uboBuffer, 0, sizeof(FrameUBO)};
    VkWriteDescriptorSet writes[6] = {};
    for (int i = 0; i < 6; i++){
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = m_descriptorSet;
        writes[i].descriptorCount = 1;
    }
    writes[0].dstBinding = 3; writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[0].pBufferInfo = &meshVertInfo;
    writes[1].dstBinding = 4; writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[1].pBufferInfo = &meshIdxInfo;
    writes[2].dstBinding = 5; writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[2].pBufferInfo = &lineVertInfo;
    writes[3].dstBinding = 6; writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[3].pBufferInfo = &lineIdxInfo;
    writes[4].dstBinding = 7; writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[4].pBufferInfo = &dcInfo;
    writes[5].dstBinding = 8; writes[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; writes[5].pBufferInfo = &uboInfo;
    vkUpdateDescriptorSets(dev, 6, writes, 0, nullptr);

    // --- OIT composite descriptor set layout (2 input attachments) ---
    VkDescriptorSetLayoutBinding compositeBindings[2] = {};
    compositeBindings[0].binding = 0;
    compositeBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    compositeBindings[0].descriptorCount = 1;
    compositeBindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    compositeBindings[1].binding = 1;
    compositeBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    compositeBindings[1].descriptorCount = 1;
    compositeBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo cDslci{};
    cDslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    cDslci.bindingCount = 2;
    cDslci.pBindings = compositeBindings;
    if (vkCreateDescriptorSetLayout(dev, &cDslci, nullptr, &m_compositeDescSetLayout) != VK_SUCCESS)
        spdlog::error("vkCreateDescriptorSetLayout(composite) failed");

    // Composite pipeline layout
    VkPipelineLayoutCreateInfo cPlci{};
    cPlci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    cPlci.setLayoutCount = 1;
    cPlci.pSetLayouts = &m_compositeDescSetLayout;
    if (vkCreatePipelineLayout(dev, &cPlci, nullptr, &m_compositePipelineLayout) != VK_SUCCESS)
        spdlog::error("vkCreatePipelineLayout(composite) failed");

    // Composite descriptor pool + set
    VkDescriptorPoolSize cPoolSize = {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 2};
    VkDescriptorPoolCreateInfo cPoolci{};
    cPoolci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    cPoolci.maxSets = 1;
    cPoolci.poolSizeCount = 1;
    cPoolci.pPoolSizes = &cPoolSize;
    if (vkCreateDescriptorPool(dev, &cPoolci, nullptr, &m_compositeDescPool) != VK_SUCCESS)
        spdlog::error("vkCreateDescriptorPool(composite) failed");

    VkDescriptorSetAllocateInfo cDsai{};
    cDsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    cDsai.descriptorPool = m_compositeDescPool;
    cDsai.descriptorSetCount = 1;
    cDsai.pSetLayouts = &m_compositeDescSetLayout;
    if (vkAllocateDescriptorSets(dev, &cDsai, &m_compositeDescSet) != VK_SUCCESS)
        spdlog::error("vkAllocateDescriptorSets(composite) failed");

    // Write composite descriptor set (accum/reveal views will be updated in onRenderPassChanged)
    writeCompositeDescriptorSet();

    // pipelines
    rebuildPipelines();
}

void Renderer::writeCompositeDescriptorSet()
{
    if (!m_compositeDescSet || !m_vk || !m_vk->accumView || !m_vk->revealView) return;

    VkDescriptorImageInfo accumInfo{}, revealInfo{};
    accumInfo.sampler = VK_NULL_HANDLE;  // input attachments don't use samplers
    accumInfo.imageView = m_vk->accumView;
    accumInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    revealInfo.sampler = VK_NULL_HANDLE;
    revealInfo.imageView = m_vk->revealView;
    revealInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet writes[2] = {};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = m_compositeDescSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    writes[0].pImageInfo = &accumInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = m_compositeDescSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    writes[1].pImageInfo = &revealInfo;
    vkUpdateDescriptorSets(m_vk->device, 2, writes, 0, nullptr);
}

void Renderer::createGraphicsPipeline(int mode, VkShaderModule& vertMod, VkShaderModule& fragMod){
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
        if (mode == 0)
            inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        else if (mode == 1)
            inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;

        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterizer{};
        rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        if (mode == 0){
            rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
            rasterizer.cullMode = VK_CULL_MODE_NONE;
            rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        }
        else if (mode == 1){
            rasterizer.polygonMode = VK_POLYGON_MODE_LINE;
        }
        rasterizer.lineWidth = 1.f;
        
        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = m_vk->sampleCount;

        VkPipelineDepthStencilStateCreateInfo depthState{};
        depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthState.depthTestEnable = VK_TRUE;
        depthState.depthWriteEnable = m_vk->OIT_enabled ? VK_FALSE : VK_TRUE;  // OIT: no depth writes; standard: yes
        depthState.depthCompareOp = VK_COMPARE_OP_LESS;
        depthState.depthBoundsTestEnable = VK_FALSE;
        depthState.stencilTestEnable = VK_FALSE;

        // Blend state depends on OIT mode
        VkPipelineColorBlendAttachmentState oitBlendAtts[2] = {};
        VkPipelineColorBlendAttachmentState stdBlendAtt{};
        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.logicOpEnable = VK_FALSE;
        colorBlend.logicOp = VK_LOGIC_OP_COPY;

        if (m_vk->OIT_enabled) {
            // OIT: 2 color attachments with different blend modes
            // Accum: additive (ONE, ONE) — accumulate weighted premultiplied color
            oitBlendAtts[0].blendEnable = VK_TRUE;
            oitBlendAtts[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            oitBlendAtts[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            oitBlendAtts[0].colorBlendOp = VK_BLEND_OP_ADD;
            oitBlendAtts[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            oitBlendAtts[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            oitBlendAtts[0].alphaBlendOp = VK_BLEND_OP_ADD;
            oitBlendAtts[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                         | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            // Reveal: multiplicative (ZERO, ONE_MINUS_SRC_COLOR) — product of (1 - alpha)
            oitBlendAtts[1].blendEnable = VK_TRUE;
            oitBlendAtts[1].srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            oitBlendAtts[1].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            oitBlendAtts[1].colorBlendOp = VK_BLEND_OP_ADD;
            oitBlendAtts[1].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            oitBlendAtts[1].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            oitBlendAtts[1].alphaBlendOp = VK_BLEND_OP_ADD;
            oitBlendAtts[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT;

            colorBlend.attachmentCount = 2;
            colorBlend.pAttachments = oitBlendAtts;
        } else {
            // Standard alpha blending: 1 color attachment
            stdBlendAtt.blendEnable = VK_TRUE;
            stdBlendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            stdBlendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            stdBlendAtt.colorBlendOp = VK_BLEND_OP_ADD;
            stdBlendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            stdBlendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            stdBlendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
            stdBlendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                       | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            colorBlend.attachmentCount = 1;
            colorBlend.pAttachments = &stdBlendAtt;
        }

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
        ci.subpass = 0;  // always subpass 0 (OIT: accum, standard: color)

        if (mode == 0){
            if (vkCreateGraphicsPipelines(m_vk->device, VK_NULL_HANDLE, 1, &ci, nullptr, &m_graphicsPipeline_normal) != VK_SUCCESS)
                spdlog::error("vkCreateGraphicsPipelines failed");
        }
        else if (mode == 1){
            if (vkCreateGraphicsPipelines(m_vk->device, VK_NULL_HANDLE, 1, &ci, nullptr, &m_graphicsPipeline_lines) != VK_SUCCESS)
                spdlog::error("vkCreateGraphicsPipelines failed");
        }
        else{
            spdlog::error("Unsupported mode while creating graphics pipeline");
        }
}

void Renderer::rebuildPipelines()
{
    VkDevice dev = m_vk->device;
    if (!dev || !m_pipelineLayout) return;

    if (m_computePipeline){
        vkDestroyPipeline(dev, m_computePipeline, nullptr);
        m_computePipeline = VK_NULL_HANDLE;
    }
    if (m_graphicsPipeline_normal){
        vkDestroyPipeline(dev, m_graphicsPipeline_normal, nullptr);
        m_graphicsPipeline_normal = VK_NULL_HANDLE;
    }
    if (m_graphicsPipeline_lines){
        vkDestroyPipeline(dev, m_graphicsPipeline_lines, nullptr);
        m_graphicsPipeline_lines = VK_NULL_HANDLE;
    }
    if (m_compositePipeline){
        vkDestroyPipeline(dev, m_compositePipeline, nullptr);
        m_compositePipeline = VK_NULL_HANDLE;
    }

    VkShaderModule compMod{}, vertMeshMod{}, vertLineMod{}, oitFragMod{}, stdVertMeshMod{}, stdVertLineMod{}, stdFragMod{}, compVertMod{}, compFragMod{};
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
    if (m_useRMF) compMod = makeModule(embedded_shaders::bezier_RMF_comp, embedded_shaders::bezier_RMF_comp_size);
    else compMod = makeModule(embedded_shaders::bezier_SF_comp, embedded_shaders::bezier_SF_comp_size);
    vertMeshMod = makeModule(embedded_shaders::vertex_mesh_vert, embedded_shaders::vertex_mesh_vert_size);
    vertLineMod = makeModule(embedded_shaders::vertex_line_vert, embedded_shaders::vertex_line_vert_size);
    oitFragMod = makeModule(embedded_shaders::oit_frag, embedded_shaders::oit_frag_size);
    stdVertMeshMod = makeModule(embedded_shaders::standard_mesh_vert, embedded_shaders::standard_mesh_vert_size);
    stdVertLineMod = makeModule(embedded_shaders::standard_line_vert, embedded_shaders::standard_line_vert_size);
    stdFragMod = makeModule(embedded_shaders::standard_frag, embedded_shaders::standard_frag_size);
    compVertMod = makeModule(embedded_shaders::composite_vert, embedded_shaders::composite_vert_size);
    compFragMod = makeModule(embedded_shaders::composite_frag, embedded_shaders::composite_frag_size);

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

    // OIT graphics pipelines (subpass 0): no vertex attributes, shader reads from SSBO by gl_VertexIndex
    if (m_vk->OIT_enabled) {
        createGraphicsPipeline(0, vertMeshMod, oitFragMod);
        createGraphicsPipeline(1, vertLineMod, oitFragMod);
    } else {
        createGraphicsPipeline(0, stdVertMeshMod, stdFragMod);
        createGraphicsPipeline(1, stdVertLineMod, stdFragMod);
    }

    // Composite pipeline (subpass 1): only built when OIT is enabled
    if (m_vk->OIT_enabled) {
    {
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = compVertMod;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = compFragMod;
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
        rasterizer.lineWidth = 1.f;

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = m_vk->sampleCount;

        VkPipelineDepthStencilStateCreateInfo depthState{};
        depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthState.depthTestEnable = VK_FALSE;  // no depth needed for composite
        depthState.depthWriteEnable = VK_FALSE;

        // Blend: ONE / ONE_MINUS_SRC_ALPHA — composites OIT result over background
        VkPipelineColorBlendAttachmentState blendAtt{};
        blendAtt.blendEnable = VK_TRUE;
        blendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAtt.colorBlendOp = VK_BLEND_OP_ADD;
        blendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.logicOpEnable = VK_FALSE;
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
        ci.layout = m_compositePipelineLayout;
        ci.renderPass = m_vk->renderPass;
        ci.subpass = 1;  // composite subpass

        if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &m_compositePipeline) != VK_SUCCESS)
            spdlog::error("vkCreateGraphicsPipelines(composite) failed");
    }
    } // end OIT-enabled composite pipeline

    if (compMod) vkDestroyShaderModule(dev, compMod, nullptr);
    if (vertMeshMod) vkDestroyShaderModule(dev, vertMeshMod, nullptr);
    if (vertLineMod) vkDestroyShaderModule(dev, vertLineMod, nullptr);
    if (oitFragMod) vkDestroyShaderModule(dev, oitFragMod, nullptr);
    if (stdVertMeshMod) vkDestroyShaderModule(dev, stdVertMeshMod, nullptr);
    if (stdVertLineMod) vkDestroyShaderModule(dev, stdVertLineMod, nullptr);
    if (stdFragMod) vkDestroyShaderModule(dev, stdFragMod, nullptr);
    if (compVertMod) vkDestroyShaderModule(dev, compVertMod, nullptr);
    if (compFragMod) vkDestroyShaderModule(dev, compFragMod, nullptr);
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
    if (m_graphicsPipeline_normal) vkDestroyPipeline(dev, m_graphicsPipeline_normal, nullptr);
    if (m_graphicsPipeline_lines) vkDestroyPipeline(dev, m_graphicsPipeline_lines, nullptr);
    if (m_compositePipeline) vkDestroyPipeline(dev, m_compositePipeline, nullptr);
    if (m_pipelineLayout)    vkDestroyPipelineLayout(dev, m_pipelineLayout, nullptr);
    if (m_compositePipelineLayout) vkDestroyPipelineLayout(dev, m_compositePipelineLayout, nullptr);
    if (m_descSetLayout)     vkDestroyDescriptorSetLayout(dev, m_descSetLayout, nullptr);
    if (m_descriptorPool)    vkDestroyDescriptorPool(dev, m_descriptorPool, nullptr);
    if (m_compositeDescSetLayout) vkDestroyDescriptorSetLayout(dev, m_compositeDescSetLayout, nullptr);
    if (m_compositeDescPool) vkDestroyDescriptorPool(dev, m_compositeDescPool, nullptr);

    if (m_uboMapped){ vmaUnmapMemory(alloc, m_uboAlloc); m_uboMapped = nullptr; }
    if (m_readbackMapped){ vmaUnmapMemory(alloc, m_readbackAlloc); m_readbackMapped = nullptr; }
    destroyVmaBuffer(dev, alloc, m_uboBuffer, m_uboAlloc);
    destroyVmaBuffer(dev, alloc, m_VB0, m_VB0alloc);
    destroyVmaBuffer(dev, alloc, m_VB1, m_VB1alloc);
    destroyVmaBuffer(dev, alloc, m_VB2, m_VB2alloc);
    destroyVmaBuffer(dev, alloc, m_meshBuffer, m_meshAlloc);
    destroyVmaBuffer(dev, alloc, m_meshIndexBuffer, m_meshIndexAlloc);
    destroyVmaBuffer(dev, alloc, m_lineBuffer, m_lineAlloc);
    destroyVmaBuffer(dev, alloc, m_lineIndexBuffer, m_lineIndexAlloc);
    destroyVmaBuffer(dev, alloc, m_drawCountsBuffer, m_drawCountsAlloc);
    destroyVmaBuffer(dev, alloc, m_readbackBuffer, m_readbackAlloc);

    m_computePipeline = m_graphicsPipeline_normal = m_graphicsPipeline_lines = m_compositePipeline = VK_NULL_HANDLE;
    m_pipelineLayout  = VK_NULL_HANDLE;
    m_compositePipelineLayout = VK_NULL_HANDLE;
    m_descSetLayout   = VK_NULL_HANDLE;
    m_descriptorPool  = VK_NULL_HANDLE;
    m_descriptorSet = VK_NULL_HANDLE;
    m_compositeDescSetLayout = VK_NULL_HANDLE;
    m_compositeDescPool = VK_NULL_HANDLE;
    m_compositeDescSet = VK_NULL_HANDLE;
    m_uboBuffer = m_VB0 = m_VB1 = m_VB2 = m_meshBuffer = m_meshIndexBuffer = m_lineBuffer
        = m_lineIndexBuffer = m_drawCountsBuffer = m_readbackBuffer = VK_NULL_HANDLE;
}

void Renderer::onRenderPassChanged(const VulkanContext& ctx)
{
    std::lock_guard lk(m_ownership);
    m_vk = &ctx;
    // update the composite descriptor set with new input attachment views
    writeCompositeDescriptorSet();
    // graphics + composite pipelines depend on the render pass / sample count
    rebuildPipelines();
}

static bool compute_drawn = false;

void Renderer::drawCompute(VkCommandBuffer cmd) {
    compute_drawn = false;
    std::unique_lock lk(m_ownership, std::try_to_lock);
    if (!lk.owns_lock() || !m_vk) return;

    if (!m_needUpdating.empty() || m_resizeHappened)
        updateBuffers();

    if (m_indexSize == 0 || !m_computePipeline) return;

    compute_drawn = true;

    // reset counters
    uint32_t zeroes[5] = {0, 0, 0, 0, 0};
    vkCmdUpdateBuffer(cmd, m_drawCountsBuffer, 0, sizeof(zeroes), zeroes);

    // ensure the update is visible before compute reads/writes it
    VkMemoryBarrier initBarrier{};
    initBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    initBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    initBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &initBarrier, 0, nullptr, 0, nullptr);

    // grow output buffers if the last frame overflowed them
    // type 0 = vertex buffer, type 1 = index buffer
    auto resizeBuffer = [&](size_t binding, bool type, size_t& lastNum, size_t& capacity, VkBuffer& buffer, VmaAllocation& alloc){
        if (lastNum > capacity){
            destroyVmaBuffer(m_vk->device, m_vk->allocator, buffer, alloc);
            capacity = std::max(lastNum, capacity * 2);
            createVmaBuffer(m_vk->allocator, capacity * ((type) ? sizeof(VertexOut) : sizeof(uint32_t)),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | ((type) ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT : VK_BUFFER_USAGE_INDEX_BUFFER_BIT),
                VMA_MEMORY_USAGE_AUTO, {}, buffer, alloc);
            VkDescriptorBufferInfo info{buffer, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = m_descriptorSet;
            w.dstBinding = binding;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &info;
            vkUpdateDescriptorSets(m_vk->device, 1, &w, 0, nullptr);
        }    
    };

    resizeBuffer(3, true, m_lastMeshVertNum, m_meshVertCapacity, m_meshBuffer, m_meshAlloc);
    resizeBuffer(4, false, m_lastMeshIndNum, m_meshIndCapacity, m_meshIndexBuffer, m_meshIndexAlloc);
    resizeBuffer(5, true, m_lastLineVertNum, m_lineVertCapacity, m_lineBuffer, m_lineAlloc);
    resizeBuffer(6, false, m_lastLineIndNum, m_lineIndCapacity, m_lineIndexBuffer, m_lineIndexAlloc);
    
    // upload per-frame UBO (after resize so capacities are correct)
    m_pendingUBO.meshVertCapacity = static_cast<uint32_t>(m_meshVertCapacity);
    m_pendingUBO.meshIdxCapacity  = static_cast<uint32_t>(m_meshIndCapacity);
    m_pendingUBO.lineVertCapacity = static_cast<uint32_t>(m_lineVertCapacity);
    m_pendingUBO.lineIdxCapacity  = static_cast<uint32_t>(m_lineIndCapacity);
    uploadUBO();

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_computePipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    uint32_t groups = static_cast<uint32_t>((m_indexSize + 63) / 64);
    vkCmdDispatch(cmd, groups, 1, 1);

    // make compute writes visible to the copy below and to the graphics pass
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);

    // copy drawCounts + selection into the host-visible readback buffer
    VkBufferCopy regions[2] = {};
    regions[0].srcOffset = 0;
    regions[0].dstOffset = 0;
    regions[0].size = 5 * sizeof(uint32_t);
    regions[1].srcOffset = 0;
    regions[1].dstOffset = 5 * sizeof(uint32_t);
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
    if (!m_readbackMapped || !compute_drawn) return;
    vmaInvalidateAllocation(m_vk->allocator, m_readbackAlloc, 0, VK_WHOLE_SIZE);

    const auto* counts = reinterpret_cast<const uint32_t*>(m_readbackMapped);
    uint32_t rawMeshVertCount = counts[0];
    uint32_t rawMeshIndCount  = counts[1];
    uint32_t rawLineVertCount = counts[2];
    uint32_t rawLineIndCount  = counts[3];
    uint32_t selectionCount = counts[4];

    m_overflowSkipDraw = (rawMeshVertCount > m_meshVertCapacity) || (rawMeshIndCount > m_meshIndCapacity)
        || (rawLineVertCount > m_lineVertCapacity) || (rawLineIndCount > m_lineIndCapacity);
    m_lastMeshVertNum = rawMeshVertCount;
    m_lastMeshIndNum  = rawMeshIndCount;
    m_lastLineVertNum = rawLineVertCount;
    m_lastLineIndNum  = rawLineIndCount;

    const selections* results = reinterpret_cast<const selections*>(
        static_cast<char*>(m_readbackMapped) + 5 * sizeof(uint32_t));

    int bestID = -1; float bestDist = 1e10f;
    for (uint32_t i = 0; i < selectionCount && i < MAX_SELECTIONS; i++) {
        if (results->dists[i] < bestDist) {
            bestID = results->ids[i];
            bestDist = results->dists[i];
        }
    }
    m_selectionID = bestID;

    clearGroup(-4); // -4 is the hover group id
    addMouseSelectionToGroup(-4);
}

void Renderer::drawGraphics(VkCommandBuffer cmd) {
    std::unique_lock lk(m_ownership, std::try_to_lock);
    if (!lk.owns_lock() || !m_vk || m_indexSize == 0 || !m_graphicsPipeline_lines || !m_graphicsPipeline_normal) return;

    if (m_overflowSkipDraw) return;
    
    // draw things composed of triangles (normal ones) — into accum + reveal (subpass 0)
    uint32_t totalMeshIndices = static_cast<uint32_t>(m_lastMeshIndNum);
    if (totalMeshIndices != 0){
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_graphicsPipeline_normal);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
        vkCmdBindIndexBuffer(cmd, m_meshIndexBuffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, totalMeshIndices, 1, 0, 0, 0);
    }

    // draw things composed of lines — into accum + reveal (subpass 0)
    uint32_t totalLineIndices = static_cast<uint32_t>(m_lastLineIndNum);
    if (totalLineIndices != 0){
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_graphicsPipeline_lines);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
        vkCmdBindIndexBuffer(cmd, m_lineIndexBuffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, totalLineIndices, 1, 0, 0, 0);
    }
}

void Renderer::drawComposite(VkCommandBuffer cmd) {
    std::unique_lock lk(m_ownership, std::try_to_lock);
    if (!lk.owns_lock() || !m_vk || !m_compositePipeline) return;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_compositePipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_compositePipelineLayout, 0, 1,
                            &m_compositeDescSet, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);  // fullscreen triangle
}

void Renderer::uploadUBO()
{
    if (!m_uboMapped) return;
    std::memcpy(m_uboMapped, &m_pendingUBO, sizeof(FrameUBO));
    // host-visible, non-coherent in general; flush to be safe
    vmaFlushAllocation(m_vk->allocator, m_uboAlloc, 0, sizeof(FrameUBO));
}
