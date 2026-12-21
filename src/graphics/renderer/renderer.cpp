#include "renderer.hpp"


void Renderer::boxInsert(const BezierBox& b){
    m_rendererID2ExternalID[m_controlPoints.size()] = b.originalID;
    m_externalID2RendererID[b.originalID].insert(m_controlPoints.size());
    m_controlPoints.emplace_back(std::array<glm::vec4, 4>{
        glm::vec4(b.start, 1.f), glm::vec4(b.CP1, 1.f), glm::vec4(b.CP2, 1.f), glm::vec4(b.end, 1.f)
    });
    m_appearances.emplace_back(appearance{b.color, static_cast<uint32_t>(b.wireframe), b.dims});
}

void Renderer::addBoxes(const std::vector<BezierBox>& boxes, const std::vector<bool>& selection){
    if (boxes.empty()) return;
    bool select = (selection.size() != boxes.size()) ? false : true;

    std::lock_guard lk(m_ownership);
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);

    size_t oldS = m_controlPoints.size();
    for(size_t i = 0; i < boxes.size(); i++){
        if (select && !selection[i]) continue;
        boxInsert(boxes[i]);
    }
    size_t newS = m_controlPoints.size() -1;

    for(const auto group:m_active_groups)
        m_groupIndices[group].emplace_back(std::make_pair(oldS, newS));

    m_resizeHappened = true;
}

void Renderer::clearAll()
{
    std::lock_guard lk(m_ownership);
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);

    m_controlPoints.clear();
    m_appearances.clear();
    m_indexSize = 0;
    m_rendererID2ExternalID.clear();
    m_externalID2RendererID.clear();

    m_selectionID = -1;

    m_active_groups.clear();
    m_groupIndices.clear();

    while(!m_needUpdating.empty()) m_needUpdating.pop();

    m_resizeHappened = true;
}


Renderer::~Renderer(){
    if (m_vk) destroyVulkanResources();
    m_vk = nullptr;
}
