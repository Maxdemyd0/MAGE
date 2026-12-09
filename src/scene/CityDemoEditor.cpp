// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// In-engine City Editor window for CityDemo: road / node / destination / signal editing on top of the
// validated CityEditor model, a top-down editor camera, picking against the ground plane and a live
// overlay. "Apply" rebuilds the simulation, geometry and entities from the edited description.
#include "scene/CityDemo.h"

#include "core/Engine.h"
#include "core/Log.h"
#include "core/Window.h"
#include "scene/Testbed.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mage {
using namespace city;

bool CityDemo::WorldToScreen(Engine& engine, const glm::vec3& p, glm::vec2& out) const {
    int w = 0, h = 0;
    engine.GetWindow().GetFramebufferSize(w, h);
    if (w <= 0 || h <= 0) return false;
    const Camera& cam = engine.GetCamera();
    const glm::vec4 c = cam.Projection(static_cast<float>(w) / h) * cam.View() * glm::vec4(p, 1.0f);
    if (c.w <= 0.01f) return false;
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    out = {(c.x / c.w * 0.5f + 0.5f) * ds.x, (1.0f - (c.y / c.w * 0.5f + 0.5f)) * ds.y};
    return true;
}

bool CityDemo::GroundRay(Engine& engine, glm::vec2 mouse, glm::vec2& out) const {
    int w = 0, h = 0;
    engine.GetWindow().GetFramebufferSize(w, h);
    if (w <= 0 || h <= 0) return false;
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const glm::vec2 ndc(mouse.x / ds.x * 2.0f - 1.0f, 1.0f - mouse.y / ds.y * 2.0f);
    const Camera& cam = engine.GetCamera();
    const glm::mat4 inv = glm::inverse(cam.Projection(static_cast<float>(w) / h) * cam.View());
    glm::vec4 a = inv * glm::vec4(ndc, -1.0f, 1.0f), b = inv * glm::vec4(ndc, 1.0f, 1.0f);
    const glm::vec3 p0 = glm::vec3(a) / a.w, p1 = glm::vec3(b) / b.w;
    if (std::fabs(p1.y - p0.y) < 1e-6f) return false;
    const float t = (0.0f - p0.y) / (p1.y - p0.y);
    if (t < 0.0f) return false;
    const glm::vec3 g = p0 + (p1 - p0) * t;
    out = {g.x, g.z};
    return true;
}

void CityDemo::ApplyEditedCity(Engine& engine, Testbed&) {
    m_editorNeedsApply = false;
    const CityDesc desc = m_editor ? m_editor->Desc() : m_desc;
    std::string err;
    if (m_editor && !m_editor->Validate(&err)) {
        m_editorMessage = "Cannot apply: " + err;
        return;
    }
    if (BuildCity(engine, desc, m_district, true)) m_editorMessage = "Applied: the city was rebuilt from the edited description.";
    else m_editorMessage = "Applying failed (see log).";
}

void CityDemo::DrawEditor(Engine& engine, Testbed&) {
    if (!m_editor) return;
    CityEditor& ed = *m_editor;
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 360.0f, 70.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(340, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("City Editor (F6)", &m_showEditor)) { ImGui::End(); return; }
    ImGui::Checkbox("Top-down editor camera (WASD pan, Q/E or wheel zoom)", &m_editorCamera);
    const char* tools[] = {"Select / move", "Place road", "Delete", "Add destination", "Toggle signal", "Split road"};
    ImGui::Combo("Tool", &m_tool, tools, IM_ARRAYSIZE(tools));
    ImGui::SliderInt("New road lanes / dir", &m_editorLanes, 1, 4);
    if (m_tool == 1 && m_haveRoadStart) ImGui::TextDisabled("Click the end point of the road (right click cancels)");
    ImGui::Separator();
    if (ImGui::Button("Undo") && ed.CanUndo()) ed.Undo();
    ImGui::SameLine();
    if (ImGui::Button("Redo") && ed.CanRedo()) ed.Redo();
    ImGui::SameLine();
    if (ImGui::Button("Validate")) { std::string e; m_editorMessage = ed.Validate(&e) ? "City is valid." : "Invalid: " + e; }
    ImGui::SameLine();
    if (ImGui::Button("Apply to city")) m_editorNeedsApply = true;
    ImGui::InputText("File", m_filePath, sizeof(m_filePath));
    if (ImGui::Button("Save")) { std::string e; m_editorMessage = ed.Save(m_filePath, &e) ? std::string("Saved ") + m_filePath : "Save failed: " + e; }
    ImGui::SameLine();
    if (ImGui::Button("Load")) {
        std::string e;
        if (ed.Load(m_filePath, &e)) { m_editorMessage = std::string("Loaded ") + m_filePath + " (press Apply)"; m_selected = {}; }
        else m_editorMessage = "Load failed: " + e;
    }
    ImGui::Text("%zu nodes, %zu roads, %zu destinations%s", ed.Desc().nodes.size(), ed.Desc().roads.size(), ed.Desc().pois.size(), ed.Dirty() ? "  (unsaved)" : "");
    if (!ed.LastError().empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", ed.LastError().c_str());
    if (!m_editorMessage.empty()) ImGui::TextWrapped("%s", m_editorMessage.c_str());

    // selected object properties
    if (m_selected.kind == EditorHit::Kind::Road && m_selected.index < ed.Desc().roads.size()) {
        const RoadDesc r = ed.Desc().roads[m_selected.index];
        ImGui::Separator();
        ImGui::Text("Road %u  (%u - %u)", m_selected.index, r.a, r.b);
        int lanes = r.lanesPerDir;
        if (ImGui::SliderInt("Lanes / dir", &lanes, 1, 4)) ed.SetRoadLanes(m_selected.index, lanes);
        float speed = r.speedLimit * 3.6f;
        if (ImGui::SliderFloat("Speed limit km/h", &speed, 10.0f, 90.0f)) ed.SetRoadSpeed(m_selected.index, speed / 3.6f);
        bool ow = r.oneWay;
        if (ImGui::Checkbox("One way", &ow)) ed.SetRoadOneWay(m_selected.index, ow);
        if (ImGui::Button("Add crossing here")) ed.AddCrossing(m_selected.index, std::clamp(m_selected.t, 0.1f, 0.9f));
        ImGui::SameLine();
        if (ImGui::Button("Add parking")) ed.AddParking(m_selected.index, 1, std::clamp(m_selected.t, 0.1f, 0.9f));
    } else if (m_selected.kind == EditorHit::Kind::Node && m_selected.index < ed.Desc().nodes.size()) {
        const NodeDesc n = ed.Desc().nodes[m_selected.index];
        ImGui::Separator();
        ImGui::Text("Node %u at (%.1f, %.1f)", m_selected.index, n.pos.x, n.pos.y);
        int mode = static_cast<int>(n.signal);
        if (ImGui::Combo("Signal", &mode, "Auto\0Always\0Never\0")) ed.SetSignal(m_selected.index, static_cast<SignalMode>(mode));
        float off = n.signalOffset;
        if (ImGui::SliderFloat("Signal offset s", &off, 0.0f, 60.0f)) ed.SetSignalOffset(m_selected.index, off);
    } else if (m_selected.kind == EditorHit::Kind::Poi && m_selected.index < ed.Desc().pois.size()) {
        const PoiDesc p = ed.Desc().pois[m_selected.index];
        ImGui::Separator();
        int kind = static_cast<int>(p.kind);
        bool shelter = p.shelter;
        const bool c1 = ImGui::Combo("Destination", &kind, "Home\0Work\0Shop\0Park\0Transit\0");
        const bool c2 = ImGui::Checkbox("Shelter (rain)", &shelter);
        if (c1 || c2) ed.SetPoiKind(m_selected.index, static_cast<PoiKind>(kind), shelter);
    }
    ImGui::End();

    // ---- overlay: roads / nodes / destinations of the edited description, selection highlight -----------------
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const CityDesc& d = ed.Desc();
    auto proj = [&](Vec2 p, glm::vec2& s) { return WorldToScreen(engine, glm::vec3(p.x, 0.4f, p.y), s); };
    for (size_t i = 0; i < d.roads.size(); ++i) {
        const RoadDesc& r = d.roads[i];
        std::vector<Vec2> pts{d.nodes[r.a].pos};
        for (const Vec2& v : r.via) pts.push_back(v);
        pts.push_back(d.nodes[r.b].pos);
        const bool sel = m_selected.kind == EditorHit::Kind::Road && m_selected.index == i;
        for (size_t k = 0; k + 1 < pts.size(); ++k) {
            glm::vec2 a, b;
            if (proj(pts[k], a) && proj(pts[k + 1], b)) dl->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), sel ? IM_COL32(255, 220, 60, 255) : IM_COL32(80, 200, 255, 170), sel ? 3.0f : 1.5f);
        }
    }
    for (size_t i = 0; i < d.nodes.size(); ++i) {
        if (d.nodes[i].bend) continue;
        glm::vec2 s;
        if (!proj(d.nodes[i].pos, s)) continue;
        const bool sel = m_selected.kind == EditorHit::Kind::Node && m_selected.index == i;
        dl->AddCircleFilled(ImVec2(s.x, s.y), sel ? 7.0f : 4.5f, sel ? IM_COL32(255, 220, 60, 255) : IM_COL32(255, 255, 255, 230));
    }
    for (size_t i = 0; i < d.pois.size(); ++i) {
        glm::vec2 s;
        if (!proj(d.pois[i].pos, s)) continue;
        const bool sel = m_selected.kind == EditorHit::Kind::Poi && m_selected.index == i;
        dl->AddRectFilled(ImVec2(s.x - 4, s.y - 4), ImVec2(s.x + 4, s.y + 4), sel ? IM_COL32(255, 220, 60, 255) : IM_COL32(120, 255, 140, 230));
    }

    // ---- interaction ---------------------------------------------------------------------------------------------------
    if (!m_editorCamera || ImGui::GetIO().WantCaptureMouse) return;
    const Input& in = engine.GetInput();
    EditorPointer pointer;
    pointer.position = in.MousePosition();
    pointer.leftDown = in.IsMouseDown(GLFW_MOUSE_BUTTON_LEFT);
    pointer.leftPressed = in.IsMousePressed(GLFW_MOUSE_BUTTON_LEFT);
    pointer.rightPressed = in.IsMousePressed(GLFW_MOUSE_BUTTON_RIGHT);
    glm::vec2 ground;
    if (m_tool == 1 && m_haveRoadStart && GroundRay(engine, pointer.position, ground)) {
        glm::vec2 a, b;
        if (proj(m_roadStart, a) && proj(Vec2{ground.x, ground.y}, b)) dl->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), IM_COL32(120, 255, 120, 255), 2.0f);
    }
    HandleEditorPointer(engine, pointer);
}

void CityDemo::HandleEditorPointer(Engine& engine, const EditorPointer& pointer) {
    CityEditor& ed = *m_editor;
    glm::vec2 g;
    if (!GroundRay(engine, pointer.position, g)) return;
    const float radius = std::max(2.0f, m_editorCamHeight * 0.025f);
    const Vec2 gp{g.x, g.y};
    if (pointer.rightPressed) m_haveRoadStart = false;
    if (m_tool == 0 && m_dragging && pointer.leftDown && m_selected.kind == EditorHit::Kind::Node) {
        ed.MoveNode(m_selected.index, gp);
    }
    if (!pointer.leftDown) m_dragging = false;
    if (!pointer.leftPressed) return;
    const EditorHit hit = ed.Pick(gp, radius);
    switch (m_tool) {
        case 0: m_selected = hit; m_dragging = hit.kind == EditorHit::Kind::Node; break;
        case 1:
            if (!m_haveRoadStart) { m_roadStart = gp; m_haveRoadStart = true; }
            else {
                const RoadId r = ed.PlaceRoad(m_roadStart, gp, m_editorLanes, radius);
                m_editorMessage = r == kNone ? "Road rejected: " + ed.LastError() : "Road placed (press Apply to see it in the city).";
                m_haveRoadStart = false;
            }
            break;
        case 2:
            if (hit.kind == EditorHit::Kind::Road) ed.DeleteRoad(hit.index);
            else if (hit.kind == EditorHit::Kind::Node) ed.DeleteNode(hit.index);
            else if (hit.kind == EditorHit::Kind::Poi) ed.DeletePoi(hit.index);
            if (!ed.LastError().empty()) m_editorMessage = "Delete rejected: " + ed.LastError();
            m_selected = {};
            break;
        case 3: {
            const PoiId p = ed.AddPoi(gp, PoiKind::Shop, false);
            if (p != kNone) m_selected = {EditorHit::Kind::Poi, p, 0.0f, gp, 0.0f};
            break;
        }
        case 4:
            if (hit.kind == EditorHit::Kind::Node) {
                const SignalMode cur = ed.Desc().nodes[hit.index].signal;
                ed.SetSignal(hit.index, cur == SignalMode::Off ? SignalMode::On : SignalMode::Off);
            }
            break;
        case 5:
            if (hit.kind == EditorHit::Kind::Road) {
                const NodeId n = ed.SplitRoad(hit.index, std::clamp(hit.t, 0.15f, 0.85f));
                m_editorMessage = n == kNone ? "Split rejected: " + ed.LastError() : "Road split.";
            }
            break;
    }
}

bool CityDemo::CheckEditorMouse(Engine& engine) {
    CityEditor& ed = *m_editor;
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        Log::Info("City editor mouse check: {} {}", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };
    // screen position of a ground point, as the mouse would see it
    auto screen = [&](Vec2 p) { glm::vec2 s(-1.0f); WorldToScreen(engine, glm::vec3(p.x, 0.0f, p.y), s); return s; };
    auto click = [&](Vec2 p) {
        HandleEditorPointer(engine, {screen(p), true, true, false});
        HandleEditorPointer(engine, {screen(p), false, false, false});
    };
    // the node nearest to the view centre
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    glm::vec2 centre;
    if (!GroundRay(engine, {ds.x * 0.5f, ds.y * 0.5f}, centre)) { expect(false, "view centre hits the ground"); return false; }
    NodeId node = 0;
    float best = 1e30f;
    for (size_t i = 0; i < ed.Desc().nodes.size(); ++i) {
        const float dist = glm::distance(glm::vec2(ed.Desc().nodes[i].pos.x, ed.Desc().nodes[i].pos.y), centre);
        if (dist < best) { best = dist; node = static_cast<NodeId>(i); }
    }
    const Vec2 start = ed.Desc().nodes[node].pos;
    const bool camera = m_editorCamera;
    m_editorCamera = true;

    m_tool = 0;
    HandleEditorPointer(engine, {screen(start), true, true, false});
    expect(m_selected.kind == EditorHit::Kind::Node && m_selected.index == node, "click selects the node under the cursor");
    const Vec2 moved{start.x + 4.0f, start.y + 3.0f};
    HandleEditorPointer(engine, {screen(moved), true, false, false});
    HandleEditorPointer(engine, {screen(moved), false, false, false});
    expect(glm::distance(ed.Desc().nodes[node].pos, moved) < 1.0f, "drag moves the node to the cursor");
    while (ed.CanUndo() && glm::distance(ed.Desc().nodes[node].pos, start) > 0.01f) ed.Undo();
    expect(glm::distance(ed.Desc().nodes[node].pos, start) < 0.01f, "undo restores the node");

    m_tool = 4;
    const SignalMode before = ed.Desc().nodes[node].signal;
    click(start);
    expect(ed.Desc().nodes[node].signal != before, "signal tool toggles the junction");
    ed.Undo();

    m_tool = 3;
    const size_t pois = ed.Desc().pois.size();
    click({start.x + 12.0f, start.y + 12.0f});
    expect(ed.Desc().pois.size() == pois + 1, "destination tool adds a destination");
    ed.Undo();

    const size_t roads = ed.Desc().roads.size();
    m_tool = 1;
    click({start.x + 20.0f, start.y + 20.0f});
    HandleEditorPointer(engine, {screen(start), false, false, true});
    expect(!m_haveRoadStart && ed.Desc().roads.size() == roads, "right click cancels a started road");

    m_tool = 5;
    size_t road = 0;   // the straight road (curved ones cannot be split) whose middle is nearest the view centre
    best = 1e30f;
    for (size_t i = 0; i < ed.Desc().roads.size(); ++i) {
        const RoadDesc& r = ed.Desc().roads[i];
        if (!r.via.empty()) continue;
        const auto m = (ed.Desc().nodes[r.a].pos + ed.Desc().nodes[r.b].pos) * 0.5f;
        const float dist = glm::distance(glm::vec2(m.x, m.y), centre);
        if (dist < best) { best = dist; road = i; }
    }
    const Vec2 a = ed.Desc().nodes[ed.Desc().roads[road].a].pos, b = ed.Desc().nodes[ed.Desc().roads[road].b].pos;
    const Vec2 middle{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
    click(middle);
    expect(ed.Desc().roads.size() == roads + 1, "split tool splits the road under the cursor");
    if (ed.Desc().roads.size() != roads) ed.Undo();

    m_tool = 2;
    click(middle);
    expect(ed.Desc().roads.size() < roads, "delete tool removes the road under the cursor");
    if (ed.Desc().roads.size() != roads) ed.Undo();
    expect(ed.Desc().roads.size() == roads, "undo restores the road");

    m_tool = 0;
    m_selected = {};
    m_editorCamera = camera;
    Log::Info("City editor mouse check: {} failure(s)", failures);
    return failures == 0;
}

} // namespace mage
