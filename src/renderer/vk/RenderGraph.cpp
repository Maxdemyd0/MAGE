// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "renderer/vk/RenderGraph.h"

#include <algorithm>

namespace mage::rg {

ResourceId RenderGraph::AddResource(const std::string& name, Kind kind, bool imported, State initial, State final) {
    Resource r;
    r.name = name;
    r.kind = kind;
    r.imported = imported;
    r.initial = initial;
    r.final = final;
    r.current = initial;
    m_resources.push_back(std::move(r));
    return static_cast<ResourceId>(m_resources.size() - 1);
}

uint32_t RenderGraph::AddPass(const std::string& name, std::vector<Access> reads, std::vector<Access> writes,
                              std::function<void(void*)> execute) {
    Pass p;
    p.name = name;
    p.reads = std::move(reads);
    p.writes = std::move(writes);
    p.execute = std::move(execute);
    m_passes.push_back(std::move(p));
    m_compiled = false;
    return static_cast<uint32_t>(m_passes.size() - 1);
}

void RenderGraph::MarkOutput(ResourceId r) { m_outputs.push_back(r); }

uint32_t RenderGraph::Compile() {
    // Backwards liveness: a pass is live if it writes a needed resource; its reads then become needed.
    // Imported resources with a final state (swapchain image) and marked outputs are needed from the start.
    std::vector<bool> needed(m_resources.size(), false);
    for (ResourceId r : m_outputs) if (r < needed.size()) needed[r] = true;
    for (size_t i = 0; i < m_resources.size(); ++i)
        if (m_resources[i].imported && m_resources[i].final != State::Undefined) needed[i] = true;

    for (Pass& p : m_passes) p.culled = true;
    for (size_t i = m_passes.size(); i-- > 0;) {
        Pass& p = m_passes[i];
        bool live = false;
        for (const Access& w : p.writes) if (needed[w.resource]) live = true;
        if (!live) continue;
        p.culled = false;
        for (const Access& r : p.reads) needed[r.resource] = true;
        // A read-modify-write keeps earlier writers alive too.
        for (const Access& w : p.writes) needed[w.resource] = true;
    }

    // Barriers, in execution order.
    for (Resource& r : m_resources) r.current = r.initial;
    std::vector<bool> lastWasWrite(m_resources.size(), false);
    uint32_t live = 0;
    for (Pass& p : m_passes) {
        p.before.clear();
        if (p.culled) continue;
        ++live;
        auto touch = [&](const Access& a) {
            Resource& res = m_resources[a.resource];
            const bool stateChange = res.current != a.state;
            const bool hazard = lastWasWrite[a.resource] || IsWrite(a.state);
            if (stateChange || hazard) {
                // Merge duplicate requests for the same resource within this pass (read + write of one image).
                auto it = std::find_if(p.before.begin(), p.before.end(), [&](const Transition& t) { return t.resource == a.resource; });
                if (it == p.before.end()) p.before.push_back({a.resource, res.current, a.state});
                else it->to = a.state;
            }
            res.current = a.state;
            lastWasWrite[a.resource] = IsWrite(a.state);
        };
        for (const Access& a : p.reads) touch(a);
        for (const Access& a : p.writes) touch(a);
    }
    m_final.clear();
    for (size_t i = 0; i < m_resources.size(); ++i) {
        const Resource& r = m_resources[i];
        if (r.imported && r.final != State::Undefined && r.current != r.final)
            m_final.push_back({static_cast<ResourceId>(i), r.current, r.final});
    }
    m_compiled = true;
    return live;
}

void RenderGraph::Execute(void* userContext, const std::function<void(const std::vector<Transition>&, void*)>& emitTransitions) {
    if (!m_compiled) Compile();
    for (const Pass& p : m_passes) {
        if (p.culled) continue;
        if (!p.before.empty() && emitTransitions) emitTransitions(p.before, userContext);
        if (p.execute) p.execute(userContext);
    }
    if (!m_final.empty() && emitTransitions) emitTransitions(m_final, userContext);
}

void RenderGraph::Reset() {
    m_resources.clear();
    m_passes.clear();
    m_outputs.clear();
    m_final.clear();
    m_compiled = false;
}

uint32_t RenderGraph::BarrierCount() const {
    uint32_t n = 0;
    for (const Pass& p : m_passes) if (!p.culled) n += static_cast<uint32_t>(p.before.size());
    return n + static_cast<uint32_t>(m_final.size());
}

} // namespace mage::rg
