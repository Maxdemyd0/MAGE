// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - GLSL program wrapper with a uniform-location cache.

#include <string>
#include <unordered_map>

#include <glm/glm.hpp>

namespace mage {

class MAGE_API Shader {
public:
    Shader() = default;
    ~Shader();
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    bool Create(const char* name, const char* vertexSource, const char* fragmentSource);
    bool CreateCompute(const char* name, const char* computeSource); // OpenGL 4.3+
    void Destroy();
    void Bind() const;
    bool Valid() const { return m_program != 0; }

    int Location(const char* uniform);
    void SetInt(const char* name, int v);
    void SetFloat(const char* name, float v);
    void SetVec2(const char* name, const glm::vec2& v);
    void SetVec3(const char* name, const glm::vec3& v);
    void SetVec4(const char* name, const glm::vec4& v);
    void SetMat3(const char* name, const glm::mat3& m);
    void SetMat4(const char* name, const glm::mat4& m);
    void SetFloatArray(const char* name, const float* v, int count);
    void SetVec4Array(const char* name, const glm::vec4* v, int count);

private:
    unsigned int m_program = 0;
    std::string m_name;
    std::unordered_map<std::string, int> m_locations;
};

} // namespace mage
