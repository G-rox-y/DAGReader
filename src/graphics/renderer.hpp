#pragma once

#include "pch.hpp"
#include <glm/gtx/rotate_vector.hpp>

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include "bezier_comp.hpp"
#include "vertex_vert.hpp"
#include "fragment_frag.hpp"

struct BezierBox{
    glm::dvec3 start, end;
    glm::dvec3 CP1, CP2;
    glm::dvec2 dims;
    glm::u8vec4 color;
    size_t originalID;
};

// Vulkan handles that the Window owns and shares with the Renderer.
// The Window is responsible for the lifecycle of every member here.
// The Renderer uses these (read-only except for the command buffer it
// records into) to build its own pipelines and record draw commands.
struct VulkanContext {
    VkDevice          device = VK_NULL_HANDLE;
    VkPhysicalDevice  physicalDevice = VK_NULL_HANDLE;
    VkQueue           graphicsQueue = VK_NULL_HANDLE;
    uint32_t          queueFamilyIndex = 0;
    VmaAllocator      allocator = VK_NULL_HANDLE;
    VkRenderPass      renderPass = VK_NULL_HANDLE;   // color + depth, the renderer's graphics pass
    VkFormat          colorFormat = VK_FORMAT_UNDEFINED;
    VkFormat          depthFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;
    bool              MSAA_enabled = true;
};

// try to keep this a thread safe class
class Renderer {
public:
    // adding this just for better readability
    using IndexRange = std::pair<size_t, size_t>;
private:
    struct appearance {
        glm::u8vec4 color;
        uint32_t : 32; // padding so that we can pass the data directly and have it comply with glsl std430
        glm::vec2 halfExt; // dimensions of the box cross-section
    };

    // std140 layout of the per-frame UBO (see bezier.glsl FrameUBO)
    struct FrameUBO {
        glm::mat4 MVP;          // 0   (64 bytes)
        glm::vec4 CamPos;        // 64  (only .xyz used)
        glm::vec4 MouseNear;     // 80
        glm::vec4 MouseFar;      // 96
        float    PxPerRad;       // 112
        float    Selection;      // 116 (0.0 or 1.0)
    };

    // --- data

    std::vector<std::array<glm::vec4, 4>> m_controlPoints;
    std::vector<appearance> m_appearances;
    size_t m_indexSize = 0; // last saved vector size
    std::queue<IndexRange> m_needUpdating;
    bool m_resizeHappened = false;

    // groupIndices[x] contains all indices that are a part of group x
    // groupIndices[1] = list[<1, 3>, <7,8>, <10, 10>] means 1,2,3,7,8,10 are elements of group 1
    // special care should be taken to keep this list sorted!
    std::unordered_map<int, std::list<IndexRange>> m_groupIndices;
    std::unordered_set<int> m_active_groups;

    // indices within the structures like m_controlPoints are called "Renderer ID"
    // since the renderer creates this indexing from the data that already had its own external indexing,
    // we need to make a mapping between the "Renderer ID" and the "External ID"
    // due to curve segmentatoins, a single External ID can map to multiple renderer IDs
    std::unordered_map<size_t, size_t> m_rendererID2ExternalID;
    std::unordered_map<size_t, std::set<size_t>> m_externalID2RendererID;

    // --- vulkan data (owned by renderer)

    const VulkanContext* m_vk = nullptr; // borrowed from the Window, not owned

    // input buffers: VB0 control points, VB1 appearances, VB2 selection retrieval
    VkBuffer       m_VB0 = VK_NULL_HANDLE, m_VB1 = VK_NULL_HANDLE, m_VB2 = VK_NULL_HANDLE;
    VmaAllocation  m_VB0alloc{},            m_VB1alloc{},            m_VB2alloc{};

    // output buffers for bezier shader
    struct VertexOut { glm::vec4 pos; glm::vec4 color; };
    VkBuffer       m_meshBuffer = VK_NULL_HANDLE, m_meshIndexBuffer = VK_NULL_HANDLE, m_drawCountsBuffer = VK_NULL_HANDLE;
    VmaAllocation  m_meshAlloc{},                m_meshIndexAlloc{},                m_drawCountsAlloc{};
    size_t m_vertCapacity = 0, m_indCapacity = 0;
    size_t m_lastIndNum = 0, m_lastVertNum = 0;

    // per-frame UBO (host-visible, persistently mapped)
    VkBuffer      m_uboBuffer = VK_NULL_HANDLE;
    VmaAllocation m_uboAlloc{};
    void*         m_uboMapped = nullptr;
    FrameUBO      m_pendingUBO{};

    // descriptor set layout / pool / set / pipeline layout / pipelines
    VkDescriptorSetLayout m_descSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool      m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet        m_descriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout       m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline             m_computePipeline = VK_NULL_HANDLE;
    VkPipeline             m_graphicsPipeline = VK_NULL_HANDLE;

    // staging buffer for readback of selection + draw counts
    VkBuffer      m_readbackBuffer = VK_NULL_HANDLE;
    VmaAllocation m_readbackAlloc{};
    void*         m_readbackMapped = nullptr;

    // --- shader info return
    static constexpr size_t MAX_SELECTIONS = 16;

    struct selections {
        int ids[MAX_SELECTIONS];
        float dists[MAX_SELECTIONS];
    };

    int m_selectionID = -1;

    // --- other
    void boxInsert(const BezierBox& b);

    // this function is going to fill the vertex buffer object with data
    void updateBuffers();

    mutable std::mutex m_ownership; // ownership mutex to keep the renderer thread safe
    mutable std::recursive_mutex m_group_lock; // group modification mutex

    bool isEntryInGroup(const IndexRange& entry, const int id);
    void addEntryToGroup(const IndexRange& entry, const int id);
    void removeEntryFromGroup(const IndexRange& entry, const int id);

    std::optional<std::tuple<glm::vec3, float>> getOrbitData(const std::vector<IndexRange>& ranges) const ;

    // vulkan helpers
    void createVulkanResources();
    void rebuildPipelines();
public:
    Renderer();
    ~Renderer();

    // but not meant to be copied!!
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;

    // connect to the Vulkan context owned by the Window (call once, before draw)
    void initVulkan(const VulkanContext& ctx);

    void destroyVulkanResources();

    // called by the window when the render pass / sample count changed
    void onRenderPassChanged(const VulkanContext& ctx);

    void changeGroupColors(const glm::u8vec4 newColor);
    void randomizeGroupColors();
    void changeGroupDims(const glm::vec2& dims);

    void activateGroup(const int id);
    void deactivateGroup(const int id);

    // take a list of external ids and color their vertices accordingly
    void colorBulkByVector(const std::vector<size_t>& ids, const std::vector<glm::u8vec4>& cols);

    // takes in an external ID and adds its local equivalent to the specified group
    void addID2Group(const size_t id, const int groupID);

    void clearGroup(const int groupID);
    void addGroupXToY(const int X, const int Y);
    void removeGroupXFromY(const int X, const int Y);

    void addBoxes(const std::vector<BezierBox>& boxes, const std::vector<bool>& selection = std::vector<bool>());

    void clearAll();

    // record the compute pass (mesh generation + selection) into cmd
    void drawCompute(VkCommandBuffer cmd);
    // read back draw counts + selection from mapped buffers (call after compute
    // submission completes) and update m_lastIndNum / m_selectionID
    void processComputeResults();
    // record the graphics pass (inside the color/depth render pass) into cmd
    void drawGraphics(VkCommandBuffer cmd);

    // returns false if no changes were made
    bool addMouseSelectionToGroup(const int id);

    // shader uniform setters (window updates these each frame before draw)
    void setMVP(const glm::mat4& m)        { m_pendingUBO.MVP = m; }
    void setCamPos(const glm::vec3& v)    { m_pendingUBO.CamPos = glm::vec4(v, 0.f); }
    void setMouseNear(const glm::vec3& v){ m_pendingUBO.MouseNear = glm::vec4(v, 0.f); }
    void setMouseFar(const glm::vec3& v) { m_pendingUBO.MouseFar = glm::vec4(v, 0.f); }
    void setPxPerRad(float v)             { m_pendingUBO.PxPerRad = v; }
    void setSelection(bool on)            { m_pendingUBO.Selection = on ? 1.0f : 0.0f; }
    // uploads the cached uniforms into the mapped UBO
    void uploadUBO();

    // this function returns the IDs of all elements of a group
    std::vector<size_t> getGroupIDs(int ID) const;

    // get a tuple containing the data needed for a camera to orbit around this group
    // first element is the point around which the camera will orbit, and second is the distance
    std::optional<std::tuple<glm::vec3, float>> getGroupOrbitData(int ID) const;
    std::optional<std::tuple<glm::vec3, float>> getIDOrbitData(int externalID) const;

    // get mesh element number (as debug info)
    size_t getMeshElNum() { return m_lastIndNum / 3; }
};
