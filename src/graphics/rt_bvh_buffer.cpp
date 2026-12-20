// src/graphics/rt_bvh_buffer.cpp
// 主线程 GL 侧：把 IO 线程构建好的 TLAS/BLAS 上传为 5 个 SSBO。
#include "pch.h"
#include "graphics/rt_bvh.h"

#include <chrono>
#include <iomanip>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {

TLASBuffer::~TLASBuffer() {
    Release();
}

void TLASBuffer::Release() {
    auto del = [](uint32_t& id) {
        if (id) {
            glDeleteBuffers(1, &id);
            id = 0;
        }
    };
    del(m_tlasNodeSSBO);
    del(m_instanceSSBO);
    del(m_blasNodeSSBO);
    del(m_triangleSSBO);
    del(m_uvSSBO);
    m_tlasNodeCount = 0;
    m_instanceCount = 0;
    m_blasNodeCount = 0;
    m_triangleCount = 0;
}

void TLASBuffer::Upload(const SceneTLAS& tlas) {
    Release();
    ++m_generation;
    if (tlas.IsEmpty()) return;

    const auto start = std::chrono::steady_clock::now();

    auto upload = [](uint32_t& id, const void* data, size_t bytes) {
        if (bytes == 0 || data == nullptr) return;
        glGenBuffers(1, &id);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes),
                     data, GL_STATIC_DRAW);
    };

    // binding 0: TLAS 节点（64 字节 Aila & Laine 节点）
    const std::vector<RTBVHNode>& tlasNodes = tlas.GetTLASNodes();
    upload(m_tlasNodeSSBO, tlasNodes.data(), tlasNodes.size() * sizeof(RTBVHNode));

    // binding 1: 实例表（uvec4：nodeOffset, triOffset, id, pad）
    const std::vector<RTInstance>& instances = tlas.GetInstances();
    upload(m_instanceSSBO, instances.data(), instances.size() * sizeof(RTInstance));

    // binding 2: BLAS 节点
    const std::vector<RTBVHNode>& blasNodes = tlas.GetBLASNodes();
    upload(m_blasNodeSSBO, blasNodes.data(), blasNodes.size() * sizeof(RTBVHNode));

    // binding 3: BLAS 三角形（每三角形 3 个 RTVec4：v0 / e1 / e2）
    const std::vector<RTVec4>& triangles = tlas.GetTriangles();
    upload(m_triangleSSBO, triangles.data(), triangles.size() * sizeof(RTVec4));

    // binding 4: BLAS 角点 UV（每三角形 3 个 RTVec2）
    const std::vector<RTVec2>& uvs = tlas.GetTriangleUVs();
    upload(m_uvSSBO, uvs.data(), uvs.size() * sizeof(RTVec2));

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

    m_tlasNodeCount = tlasNodes.size();
    m_instanceCount = instances.size();
    m_blasNodeCount = blasNodes.size();
    m_triangleCount = triangles.size() / 3;

    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        std::cerr << "[RT] TLAS/BLAS SSBO 上传出现 GL 错误: 0x" << std::hex << err << std::dec << std::endl;
    }

    if (DEBUG_INFO_LV > 0) {
        const double uploadMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        const double tlasMB = static_cast<double>(TLASNodeBytes()) / (1024.0 * 1024.0);
        const double instKB = static_cast<double>(InstanceBytes()) / 1024.0;
        const double blasMB = static_cast<double>(BLASNodeBytes()) / (1024.0 * 1024.0);
        const double triMB = static_cast<double>(TriangleBytes()) / (1024.0 * 1024.0);
        const double uvMB = static_cast<double>(UVBytes()) / (1024.0 * 1024.0);
        std::cout << "[RT] 场景TLAS/BLAS(GPU上传): 实例 " << m_instanceCount
                  << " (" << std::fixed << std::setprecision(1) << instKB << " KB)"
                  << ", TLAS 节点 SSBO " << std::setprecision(2) << tlasMB << " MB (" << m_tlasNodeCount << " 节点)"
                  << ", BLAS 节点 SSBO " << blasMB << " MB (" << m_blasNodeCount << " 节点)"
                  << ", 三角形 SSBO " << triMB << " MB (" << m_triangleCount << " 三角形)"
                  << ", UV SSBO " << uvMB << " MB"
                  << ", 上传耗时 " << uploadMs << " ms"
                  << std::endl;
    }
}

void TLASBuffer::Bind(uint32_t tlasNodeBinding, uint32_t instanceBinding,
                      uint32_t blasNodeBinding, uint32_t triangleBinding,
                      uint32_t uvBinding) const {
    if (!IsValid()) return;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, tlasNodeBinding, m_tlasNodeSSBO);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, instanceBinding, m_instanceSSBO);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, blasNodeBinding, m_blasNodeSSBO);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, triangleBinding, m_triangleSSBO);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, uvBinding, m_uvSSBO);
}

} // namespace Cubewright::RT
