#include "renderer.hpp"

bool Renderer::isEntryInGroup(const IndexRange& entry, const int id){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    // this will have to be a linear search (list)
    for(const auto& p:m_groupIndices[id])
        if (p.first <= entry.first && p.second >= entry.second) return true;

    return false;
}

void Renderer::addEntryToGroup(const IndexRange& entry, const int id){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    auto& ranges = m_groupIndices[id];
    size_t mergedStart = entry.first;
    size_t mergedEnd = entry.second;

    // find and merge all overlapping/adjacent ranges
    for (auto it = ranges.begin(); it != ranges.end(); ) {
        auto& p = *it;

        if (entry.second < p.first) {
            ranges.insert(it, {mergedStart, mergedEnd});
            return;
        }
        if (entry.first > p.second) {
            it++;
            continue;
        }

        mergedStart = std::min(mergedStart, p.first);
        mergedEnd = std::max(mergedEnd, p.second);
        it = ranges.erase(it);
    }

    // insert merged range at the end if we reached this pt
    ranges.push_back({mergedStart, mergedEnd});
}

void Renderer::removeEntryFromGroup(const IndexRange& entry, const int id){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    auto& ranges = m_groupIndices[id];

    for(auto it = ranges.begin(); it != ranges.end(); ){
        auto& p = *it;

        if (entry.second < p.first) return;

        if (entry.first > p.second) it++;
        else{
            if (entry.first <= p.first){
                if (entry.second >= p.second) it = ranges.erase(it);
                else{
                    p.first = entry.second+1;
                    return;
                }
            }
            else{
                auto remember = p.second;
                p.second = entry.first-1;
                if (entry.second < remember){
                    ranges.insert(it, {entry.second+1, remember});
                    return;
                }
                it++;
            }
        }
    }
}

void Renderer::changeGroupColors(const glm::u8vec4 newColor){
    std::lock_guard lk(m_ownership);
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    for(const auto group:m_active_groups){
        for(const auto& p:m_groupIndices[group]){
            for(size_t i = p.first; i <= p.second; i++)
                m_appearances[i].color = newColor;
            m_needUpdating.push(p);
        }
    }
}

void Renderer::randomizeGroupColors(){
    std::lock_guard lk(m_ownership);
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    std::mt19937 rng(12345u);
    static std::uniform_int_distribution<int> dist(0, 255);
    for(const auto group:m_active_groups){
        for(const auto& p:m_groupIndices[group]){
            for(size_t i = p.first; i <= p.second; i++){
                int alpha = m_appearances[i].color.w; // preserve transparency value
                m_appearances[i].color = glm::u8vec4(dist(rng), dist(rng), dist(rng), alpha);
            }
            m_needUpdating.push(p);
        }
    }
}

void Renderer::changeGroupDims(const glm::vec2& dims){
    std::lock_guard lk(m_ownership);
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    for(const auto group:m_active_groups){
        for(const auto& p:m_groupIndices[group]){
            for(size_t i = p.first; i <= p.second; i++)
                m_appearances[i].halfExt = dims;
            m_needUpdating.push(p);
        }
    }
}

void Renderer::activateGroup(const int id) {
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    m_active_groups.insert(id);
}

void Renderer::deactivateGroup(const int id) {
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    m_active_groups.erase(id);
}

void Renderer::colorBulkByVector(const std::vector<size_t>& ids, const std::vector<glm::u8vec4>& cols){
    if (ids.size() != cols.size()){
        spdlog::warn("Renderer warning: Mismatch in bulk coloring array sizes; ids: {} | cols: {}", ids.size(), cols.size());
        return;
    }
    std::lock_guard lk(m_ownership);
    std::vector<size_t> updatedIds;

    // do bulk coloring
    for (size_t i = 0; i < ids.size(); i++){
        auto p = m_externalID2RendererID.find(ids.at(i));
        if (p == m_externalID2RendererID.end()){
            spdlog::warn("Renderer warning: non mapped external id: {}", ids.at(i));
            continue;
        }
        for (auto rid:p->second){
            m_appearances[rid].color = cols.at(i);
            updatedIds.emplace_back(rid);
        }
    }

    // condense updated ids and notify renderer updates on those ranges are required
    std::sort(updatedIds.begin(), updatedIds.end());
    for (auto it = updatedIds.begin(); it != updatedIds.end(); ) {
        auto jt = it;
        while (jt + 1 != updatedIds.end() && *(jt + 1) == *jt + 1) jt++;
        m_needUpdating.push({*it, *jt});
        it = jt + 1;
    }
}

void Renderer::addID2Group(const size_t id, const int groupID){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    auto elit = m_externalID2RendererID.find(id);
    if (elit == m_externalID2RendererID.end()) return;
    for(auto rid:elit->second)
        addEntryToGroup({rid, rid}, groupID);
}

void Renderer::clearGroup(const int groupID){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    m_groupIndices[groupID].clear();
}

void Renderer::addGroupXToY(const int X, const int Y){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    for(const auto& entry:m_groupIndices[X])
        addEntryToGroup(entry, Y);
}

void Renderer::removeGroupXFromY(const int X, const int Y){
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    for(const auto& entry:m_groupIndices[X])
        removeEntryFromGroup(entry, Y);
}

bool Renderer::addMouseSelectionToGroup(const int id){
    std::lock_guard lk(m_ownership);
    if (m_selectionID < 0 || static_cast<size_t>(m_selectionID) > m_rendererID2ExternalID.size()) return false;
    auto ids = m_externalID2RendererID.at(m_rendererID2ExternalID.at(m_selectionID));
    for (auto el:ids){
        auto entry = std::make_pair(el, el);
        if (isEntryInGroup(entry, id))
            removeEntryFromGroup(entry, id);
        else addEntryToGroup(entry, id);
    }
    return true;
}

std::vector<size_t> Renderer::getGroupIDs(int ID) const {
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);

    std::vector<size_t> ret{};

    auto it = m_groupIndices.find(ID);
    if (it == m_groupIndices.end()) return ret;

    std::vector<Renderer::IndexRange> indicePairs(it->second.begin(), it->second.end());
    for (auto& el:indicePairs)
        for(size_t i = el.first; i <= el.second; i++)
            ret.emplace_back(m_rendererID2ExternalID.at(i));

    // sort and remove duplicates
    sort(ret.begin(), ret.end());
    auto dit = unique(ret.begin(), ret.end());
    ret.erase(dit, ret.end());

    return ret;
}

std::optional<std::tuple<glm::vec3, float>> Renderer::getOrbitData(const std::vector<IndexRange>& ranges) const {
    if (ranges.empty()) return std::nullopt;

    glm::vec3 pos(0.f);
    size_t ctr = 0;
    float dist = 0.0f;

    for (const auto& el : ranges) {
        if (el.second < el.first) continue;   // paranoia
        ctr += el.second - el.first + 1;
        for (size_t i = el.first; i <= el.second; i++) {
            pos += glm::vec3(m_controlPoints[i][0]);
            pos += glm::vec3(m_controlPoints[i][3]);
        }
    }

    if (ctr == 0) return std::nullopt;
    pos /= static_cast<float>(ctr * 2);

    for (const auto& el : ranges) {
        if (el.second < el.first) continue;
        for (size_t i = el.first; i <= el.second; i++) {
            dist = std::max(dist,
                std::max(glm::distance(glm::vec3(m_controlPoints[i][0]), pos),
                         glm::distance(glm::vec3(m_controlPoints[i][3]), pos)));
        }
    }

    if (dist <= 0.0f) dist = 0.001f;
    return std::make_tuple(pos, dist);
}

std::optional<std::tuple<glm::vec3, float>> Renderer::getGroupOrbitData(int ID) const {
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    auto it = m_groupIndices.find(ID);
    if (it == m_groupIndices.end()) return std::nullopt;
    std::vector<Renderer::IndexRange> indicePairs = {it->second.begin(), it->second.end()};
    return getOrbitData(indicePairs);
}

std::optional<std::tuple<glm::vec3, float>> Renderer::getIDOrbitData(int externalID) const {
    std::lock_guard<std::recursive_mutex> lk2(m_group_lock);
    auto it = m_externalID2RendererID.find(externalID);
    if (it == m_externalID2RendererID.end()) return std::nullopt;

    std::vector<Renderer::IndexRange> indicePairs;
    for (size_t rid : it->second) indicePairs.emplace_back(rid, rid);

    return getOrbitData(indicePairs);
}