// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Uniform grid for 2D spatial partitioning (lane/road lookup, pedestrian neighbours). Items are
// inserted as points or boxes; queries return candidate ids (callers do exact tests).

#include "city/CityTypes.h"

#include <algorithm>

namespace mage::city {

class SpatialGrid {
public:
    void Init(Vec2 minB, Vec2 maxB, float cell) {
        m_cell = std::max(cell, 0.5f);
        m_min = minB - Vec2(m_cell);
        m_nx = std::max(1, static_cast<int>(std::ceil((maxB.x - m_min.x) / m_cell)) + 1);
        m_ny = std::max(1, static_cast<int>(std::ceil((maxB.y - m_min.y) / m_cell)) + 1);
        // Guard against absurd extents: coarsen the cell instead of allocating gigabytes.
        while (static_cast<int64_t>(m_nx) * m_ny > 4'000'000) {
            m_cell *= 2.0f;
            m_nx = std::max(1, static_cast<int>(std::ceil((maxB.x - m_min.x) / m_cell)) + 1);
            m_ny = std::max(1, static_cast<int>(std::ceil((maxB.y - m_min.y) / m_cell)) + 1);
        }
        m_cells.assign(static_cast<size_t>(m_nx) * m_ny, {});
    }
    void Clear() {
        for (auto& c : m_cells) c.clear();
    }
    void InsertPoint(uint32_t id, Vec2 p) { m_cells[CellIndex(Coord(p.x, m_min.x, m_nx), Coord(p.y, m_min.y, m_ny))].push_back(id); }
    void InsertBox(uint32_t id, Vec2 lo, Vec2 hi) {
        const int x0 = Coord(lo.x, m_min.x, m_nx), x1 = Coord(hi.x, m_min.x, m_nx);
        const int y0 = Coord(lo.y, m_min.y, m_ny), y1 = Coord(hi.y, m_min.y, m_ny);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) m_cells[CellIndex(x, y)].push_back(id);
    }
    // Appends candidate ids (possibly duplicated for boxes) overlapping the box.
    void QueryBox(Vec2 lo, Vec2 hi, std::vector<uint32_t>& out) const {
        const int x0 = Coord(lo.x, m_min.x, m_nx), x1 = Coord(hi.x, m_min.x, m_nx);
        const int y0 = Coord(lo.y, m_min.y, m_ny), y1 = Coord(hi.y, m_min.y, m_ny);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const auto& c = m_cells[CellIndex(x, y)];
                out.insert(out.end(), c.begin(), c.end());
            }
    }
    void QueryRadius(Vec2 p, float r, std::vector<uint32_t>& out) const { QueryBox(p - Vec2(r), p + Vec2(r), out); }
    static void Unique(std::vector<uint32_t>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    }
    float CellSize() const { return m_cell; }

private:
    int Coord(float v, float lo, int n) const { return std::clamp(static_cast<int>((v - lo) / m_cell), 0, n - 1); }
    size_t CellIndex(int x, int y) const { return static_cast<size_t>(y) * m_nx + x; }
    float m_cell = 8.0f;
    Vec2 m_min{0, 0};
    int m_nx = 1, m_ny = 1;
    std::vector<std::vector<uint32_t>> m_cells;
};

} // namespace mage::city
