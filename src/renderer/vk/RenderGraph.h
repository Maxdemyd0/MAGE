// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - a small render graph (Vulkan-agnostic bookkeeping; the Vulkan backend maps the states to
// layouts / stages / access masks).
//
// Passes are recorded in submission order and declare which resources they read and write and in which
// state. Compile() drops passes that no requested output depends on, and derives the transitions
// (barriers) that must be recorded in front of every remaining pass: a transition is needed when the
// state changes, or when the previous access wrote the resource (write -> read / write -> write).
// Read -> read in the same state needs none.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mage::rg {

using ResourceId = uint32_t;
inline constexpr ResourceId kInvalidResource = 0xFFFFFFFFu;

enum class State : uint8_t {
    Undefined,
    ColorAttachment,
    DepthAttachment,
    ShaderReadFragment,   // sampled image / uniform in fragment shaders
    ShaderReadCompute,
    ShaderReadVertex,     // storage buffer read in the vertex stage
    StorageWriteCompute,  // compute shader writes (image or buffer)
    StorageReadWriteCompute,
    TransferSrc,
    TransferDst,
    IndirectArgs,
    HostRead,
    Present,
};

enum class Kind : uint8_t { Image, Buffer };

constexpr bool IsWrite(State s) {
    return s == State::ColorAttachment || s == State::DepthAttachment || s == State::StorageWriteCompute ||
           s == State::StorageReadWriteCompute || s == State::TransferDst;
}

struct Access {
    ResourceId resource = kInvalidResource;
    State state = State::Undefined;
};

struct Transition {
    ResourceId resource = kInvalidResource;
    State from = State::Undefined;
    State to = State::Undefined;
};

struct Resource {
    std::string name;
    Kind kind = Kind::Image;
    bool imported = false;      // owned by the caller (swapchain image, persistent buffer): never culled, starts in 'initial'
    State initial = State::Undefined;
    State final = State::Undefined; // imported resources are transitioned here at the end (Undefined = leave)
    State current = State::Undefined;
};

struct Pass {
    std::string name;
    std::vector<Access> reads, writes;
    std::function<void(void* userContext)> execute;
    bool culled = false;
    std::vector<Transition> before; // barriers to emit before 'execute'
};

class MAGE_API RenderGraph {
public:
    ResourceId AddResource(const std::string& name, Kind kind, bool imported = false, State initial = State::Undefined,
                           State final = State::Undefined);
    // Returns the pass index. 'execute' receives the opaque user context given to Execute().
    uint32_t AddPass(const std::string& name, std::vector<Access> reads, std::vector<Access> writes,
                     std::function<void(void*)> execute);
    // Marks a resource whose final contents are wanted (passes that do not contribute are culled).
    void MarkOutput(ResourceId r);

    // Culls dead passes and computes the barriers. Returns the number of live passes.
    uint32_t Compile();
    // Executes live passes in order; 'emitTransitions' is called before each pass with its barriers (and once at
    // the end with the transitions that bring imported resources to their 'final' state).
    void Execute(void* userContext, const std::function<void(const std::vector<Transition>&, void*)>& emitTransitions);
    void Reset();

    const std::vector<Pass>& Passes() const { return m_passes; }
    const std::vector<Resource>& Resources() const { return m_resources; }
    const std::vector<Transition>& FinalTransitions() const { return m_final; }
    uint32_t BarrierCount() const;

private:
    std::vector<Resource> m_resources;
    std::vector<Pass> m_passes;
    std::vector<ResourceId> m_outputs;
    std::vector<Transition> m_final;
    bool m_compiled = false;
};

} // namespace mage::rg
