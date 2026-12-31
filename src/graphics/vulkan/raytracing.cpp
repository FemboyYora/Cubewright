// src/graphics/vulkan/raytracing.cpp
// 硬件光线追踪加速结构（VK_KHR_acceleration_structure）：在GPU上同步构建场景两级BLAS/TLAS。
// 着色器侧通过VK_KHR_ray_query的RayQuery在内联光线追踪中使用RT Core完成三角形求交与alpha裁切候选遍历。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include <cstring>
#include <vector>

namespace Cubewright::VK {

namespace {

struct AccelObj {
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    // 持久refit临时缓冲（UPDATE模式复用；创建时按BUILD尺寸分配并保持设备地址不变）
    VkBuffer scratchBuf = VK_NULL_HANDLE;
    VkDeviceMemory scratchMem = VK_NULL_HANDLE;
    VkDeviceAddress scratchAddr = 0;
};

struct AccelGeometry {
    std::vector<AccelObj> blas;
    AccelObj tlas;
    // 持久顶点/实例缓冲：refit时在原设备地址覆写数据（UPDATE模式要求输入地址与拓扑不变）
    VkBuffer vertexBuf = VK_NULL_HANDLE;
    VkDeviceMemory vertexMem = VK_NULL_HANDLE;
    void* vertexMap = nullptr;
    VkDeviceAddress vertexAddr = 0;
    VkDeviceSize vertexBytes = 0;
    VkBuffer instBuf = VK_NULL_HANDLE;
    VkDeviceMemory instMem = VK_NULL_HANDLE;
    void* instMap = nullptr;
    VkDeviceAddress instAddr = 0;
    VkDeviceSize instBytes = 0;
    // 拓扑记录：UPDATE前校验（实例数/各实例三角形区间必须与创建时一致，否则回退完整重建）
    uint32_t triangleCount = 0;
    uint32_t instanceCount = 0;
    std::vector<uint32_t> triOffsets;
    std::vector<uint32_t> triCounts;
    // 普通内存中的顶点影子副本：用于逐实例差异检测（避免从映射的BAR内存读取导致数十毫秒级延迟）
    std::vector<float> cpuVertexShadow;
};

std::unordered_map<AccelHandle, std::unique_ptr<AccelGeometry>> s_accel;
AccelHandle s_nextAccel = 1;

struct RtProcs {
    bool loaded = false;
    bool ok = false;
    uint32_t scratchAlign = 1;
    PFN_vkGetBufferDeviceAddressKHR getBufferAddress = nullptr;
    PFN_vkCreateAccelerationStructureKHR createAS = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroyAS = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR getSizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR buildAS = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR getASAddress = nullptr;
};
RtProcs s_procs;

void* DevProc(const char* khrName, const char* coreName = nullptr) {
    if (!g || g->device == VK_NULL_HANDLE) return nullptr;
    void* p = reinterpret_cast<void*>(vkGetDeviceProcAddr(g->device, khrName));
    if (!p && coreName) p = reinterpret_cast<void*>(vkGetDeviceProcAddr(g->device, coreName));
    return p;
}

bool LoadProcs() {
    if (s_procs.loaded) return s_procs.ok;
    s_procs.loaded = true;
    if (!g || g->device == VK_NULL_HANDLE) return false;
    s_procs.getBufferAddress =
        reinterpret_cast<PFN_vkGetBufferDeviceAddressKHR>(DevProc("vkGetBufferDeviceAddressKHR", "vkGetBufferDeviceAddress"));
    s_procs.createAS = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(DevProc("vkCreateAccelerationStructureKHR"));
    s_procs.destroyAS = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(DevProc("vkDestroyAccelerationStructureKHR"));
    s_procs.getSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(DevProc("vkGetAccelerationStructureBuildSizesKHR"));
    s_procs.buildAS = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(DevProc("vkCmdBuildAccelerationStructuresKHR"));
    s_procs.getASAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        DevProc("vkGetAccelerationStructureDeviceAddressKHR"));

    VkPhysicalDeviceAccelerationStructurePropertiesKHR asp{};
    asp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &asp;
    vkGetPhysicalDeviceProperties2(g->phys, &p2);
    s_procs.scratchAlign = asp.minAccelerationStructureScratchOffsetAlignment > 0
                                ? asp.minAccelerationStructureScratchOffsetAlignment : 1u;

    s_procs.ok = s_procs.getBufferAddress && s_procs.createAS && s_procs.destroyAS &&
                 s_procs.getSizes && s_procs.buildAS && s_procs.getASAddress;
    if (!s_procs.ok) {
        std::cerr << "[VK] 硬件光追函数指针加载失败（驱动不支持 VK_KHR_acceleration_structure）" << std::endl;
    }
    return s_procs.ok;
}

void FreeRawBuffer(VkBuffer& buf, VkDeviceMemory& mem) {
    if (g && g->device != VK_NULL_HANDLE) {
        if (buf) vkDestroyBuffer(g->device, buf, nullptr);
        if (mem) vkFreeMemory(g->device, mem, nullptr);
    }
    buf = VK_NULL_HANDLE;
    mem = VK_NULL_HANDLE;
}

bool MakeRawBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props,
                   VkBuffer& buf, VkDeviceMemory& mem) {
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size < 16 ? 16 : size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g->device, &bci, nullptr, &buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g->device, buf, &req);
    if (!AllocMem(req, props, &mem)) {
        FreeRawBuffer(buf, mem);
        return false;
    }
    if (vkBindBufferMemory(g->device, buf, mem, 0) != VK_SUCCESS) {
        FreeRawBuffer(buf, mem);
        return false;
    }
    return true;
}

void DestroyAccelObj(AccelObj& o) {
    if (o.as && s_procs.destroyAS && g && g->device != VK_NULL_HANDLE) {
        s_procs.destroyAS(g->device, o.as, nullptr);
    }
    o.as = VK_NULL_HANDLE;
    o.address = 0;
    FreeRawBuffer(o.buf, o.mem);
    FreeRawBuffer(o.scratchBuf, o.scratchMem);
    o.scratchAddr = 0;
}

void DestroyAccelGeometry(AccelGeometry& s) {
    for (AccelObj& b : s.blas) DestroyAccelObj(b);
    s.blas.clear();
    DestroyAccelObj(s.tlas);
    if (g && g->device != VK_NULL_HANDLE) {
        if (s.vertexMap && s.vertexMem) vkUnmapMemory(g->device, s.vertexMem);
        if (s.instMap && s.instMem) vkUnmapMemory(g->device, s.instMem);
    }
    s.vertexMap = nullptr;
    s.instMap = nullptr;
    FreeRawBuffer(s.vertexBuf, s.vertexMem);
    FreeRawBuffer(s.instBuf, s.instMem);
    s.vertexAddr = 0;
    s.instAddr = 0;
    s.vertexBytes = 0;
    s.instBytes = 0;
    s.triangleCount = 0;
    s.instanceCount = 0;
    s.triOffsets.clear();
    s.triCounts.clear();
    s.cpuVertexShadow.clear();
}

bool AllocAccelStructure(VkAccelerationStructureTypeKHR type, VkDeviceSize size, AccelObj& out) {
    if (!MakeRawBuffer(size,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out.buf, out.mem)) {
        return false;
    }
    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer = out.buf;
    ci.offset = 0;
    ci.size = size;
    ci.type = type;
    if (s_procs.createAS(g->device, &ci, nullptr, &out.as) != VK_SUCCESS) {
        FreeRawBuffer(out.buf, out.mem);
        return false;
    }
    VkAccelerationStructureDeviceAddressInfoKHR ai{};
    ai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    ai.accelerationStructure = out.as;
    out.address = s_procs.getASAddress(g->device, &ai);
    return out.address != 0;
}

VkDeviceAddress BufferAddress(VkBuffer buf) {
    VkBufferDeviceAddressInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    bi.buffer = buf;
    return s_procs.getBufferAddress(g->device, &bi);
}

struct BlasBuild {
    VkAccelerationStructureGeometryKHR geom{};
    VkAccelerationStructureBuildGeometryInfoKHR info{};
    VkAccelerationStructureBuildRangeInfoKHR range{};
    uint32_t primCount = 0;
};

} // namespace

bool SupportsRayTracing() {
    return g && g->ready && g->supportsRayTracing;
}

void DestroyAllAccelerations() {
    if (!s_procs.destroyAS && g && g->device != VK_NULL_HANDLE) {
        s_procs.destroyAS = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
            DevProc("vkDestroyAccelerationStructureKHR"));
    }
    for (auto& kv : s_accel) {
        if (kv.second) DestroyAccelGeometry(*kv.second);
    }
    s_accel.clear();
}

AccelHandle CreateGeometryAcceleration(const float* trianglesWorld, uint32_t triangleCount,
                                    const uint32_t* instanceTriOffset, const uint32_t* instanceTriCountArr,
                                    uint32_t instanceCount) {
    if (!g || !g->supportsRayTracing || g->device == VK_NULL_HANDLE || g->uploadCmd == VK_NULL_HANDLE) return 0;
    if (!trianglesWorld || triangleCount == 0 || !instanceTriOffset || !instanceTriCountArr || instanceCount == 0) return 0;
    if (!LoadProcs()) return 0;

    auto project = std::make_unique<AccelGeometry>();
    project->blas.resize(instanceCount);
    project->triangleCount = triangleCount;
    project->instanceCount = instanceCount;
    project->triOffsets.assign(instanceTriOffset, instanceTriOffset + instanceCount);
    project->triCounts.assign(instanceTriCountArr, instanceTriCountArr + instanceCount);

    auto fail = [&]() -> AccelHandle {
        DestroyAccelGeometry(*project);
        return 0;
    };

    // ----------1.持久顶点缓冲（每三角形9个float：v0,v1,v2；UPDATE时在原地址覆写新数据）----------
    const VkDeviceSize vbBytes = static_cast<VkDeviceSize>(triangleCount) * 9ull * sizeof(float);
    if (!MakeRawBuffer(vbBytes,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       project->vertexBuf, project->vertexMem)) {
        std::cerr << "[VK] 硬件光追: 顶点缓冲创建失败" << std::endl;
        return fail();
    }
    if (vkMapMemory(g->device, project->vertexMem, 0, VK_WHOLE_SIZE, 0, &project->vertexMap) != VK_SUCCESS || !project->vertexMap) {
        project->vertexMap = nullptr;
        std::cerr << "[VK] 硬件光追: 顶点缓冲映射失败" << std::endl;
        return fail();
    }
    std::memcpy(project->vertexMap, trianglesWorld, static_cast<size_t>(vbBytes));
    project->cpuVertexShadow.assign(trianglesWorld, trianglesWorld + static_cast<size_t>(triangleCount) * 9ull);
    project->vertexAddr = BufferAddress(project->vertexBuf);
    project->vertexBytes = vbBytes;
    if (!project->vertexAddr) return fail();

    // ----------2.每个实例一个持久BLAS（ALLOW_UPDATE，支持后续refit）----------
    std::vector<BlasBuild> blasBuilds(instanceCount);
    for (uint32_t i = 0; i < instanceCount; ++i) {
        const uint32_t firstTri = instanceTriOffset[i];
        const uint32_t count = instanceTriCountArr[i];
        if (count == 0 || static_cast<uint64_t>(firstTri) + count > triangleCount) {
            std::cerr << "[VK] 硬件光追: 实例 " << i << " 三角形区间越界" << std::endl;
            return fail();
        }
        BlasBuild& bb = blasBuilds[i];
        bb.primCount = count;
        bb.geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        bb.geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        // 标记为不透明几何：硬件直接返回最近命中；着色器再按材质alpha裁切并从t+eps续射。
        bb.geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        bb.geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        bb.geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        bb.geom.geometry.triangles.vertexData.deviceAddress =
            project->vertexAddr + static_cast<VkDeviceAddress>(firstTri) * 3ull * 12ull;
        bb.geom.geometry.triangles.vertexStride = 12;
        bb.geom.geometry.triangles.maxVertex = count * 3u;
        bb.geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        bb.geom.geometry.triangles.indexData.deviceAddress = 0;

        bb.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        bb.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        bb.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                        VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
        bb.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        bb.info.geometryCount = 1;
        bb.info.pGeometries = &bb.geom;

        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        s_procs.getSizes(g->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bb.info, &bb.primCount, &sizes);
        if (sizes.accelerationStructureSize == 0) return fail();
        if (!AllocAccelStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                 sizes.accelerationStructureSize, project->blas[i])) {
            std::cerr << "[VK] 硬件光追: BLAS 存储分配失败" << std::endl;
            return fail();
        }
        // 持久scratch缓冲（对齐设备地址；BUILD/UPDATE复用）
        const VkDeviceSize align = s_procs.scratchAlign;
        if (!MakeRawBuffer(sizes.buildScratchSize + align,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                           project->blas[i].scratchBuf, project->blas[i].scratchMem)) {
            return fail();
        }
        const VkDeviceAddress sa = BufferAddress(project->blas[i].scratchBuf);
        project->blas[i].scratchAddr = (sa + align - 1ull) & ~(align - 1ull);
    }

    // ----------3.持久实例缓冲+ TLAS（实例变换单位阵，顶点已是世界空间）----------
    const VkDeviceSize instBytes = static_cast<VkDeviceSize>(instanceCount) * sizeof(VkAccelerationStructureInstanceKHR);
    if (!MakeRawBuffer(instBytes,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       project->instBuf, project->instMem)) {
        return fail();
    }
    if (vkMapMemory(g->device, project->instMem, 0, VK_WHOLE_SIZE, 0, &project->instMap) != VK_SUCCESS || !project->instMap) {
        project->instMap = nullptr;
        return fail();
    }
    auto* insts = static_cast<VkAccelerationStructureInstanceKHR*>(project->instMap);
    for (uint32_t i = 0; i < instanceCount; ++i) {
        VkAccelerationStructureInstanceKHR& inst = insts[i];
        std::memset(&inst, 0, sizeof(inst));
        inst.transform.matrix[0][0] = 1.0f;
        inst.transform.matrix[1][1] = 1.0f;
        inst.transform.matrix[2][2] = 1.0f;
        inst.instanceCustomIndex = i & 0xFFFFFFu;
        inst.mask = 0xFFu;
        inst.instanceShaderBindingTableRecordOffset = 0;
        inst.flags = 0;
        inst.accelerationStructureReference = project->blas[i].address;
    }
    project->instAddr = BufferAddress(project->instBuf);
    project->instBytes = instBytes;
    if (!project->instAddr) return fail();

    VkAccelerationStructureGeometryKHR tlasGeom{};
    tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeom.flags = 0;
    tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
    tlasGeom.geometry.instances.data.deviceAddress = project->instAddr;

    VkAccelerationStructureBuildGeometryInfoKHR tlasInfo{};
    tlasInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tlasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tlasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                     VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    tlasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tlasInfo.geometryCount = 1;
    tlasInfo.pGeometries = &tlasGeom;
    uint32_t tlasPrimCount = instanceCount;
    VkAccelerationStructureBuildSizesInfoKHR tlasSizes{};
    tlasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    s_procs.getSizes(g->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlasInfo, &tlasPrimCount, &tlasSizes);
    if (tlasSizes.accelerationStructureSize == 0 ||
        !AllocAccelStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                             tlasSizes.accelerationStructureSize, project->tlas)) {
        std::cerr << "[VK] 硬件光追: TLAS 存储分配失败" << std::endl;
        return fail();
    }
    {
        const VkDeviceSize align = s_procs.scratchAlign;
        if (!MakeRawBuffer(tlasSizes.buildScratchSize + align,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                           project->tlas.scratchBuf, project->tlas.scratchMem)) {
            return fail();
        }
        const VkDeviceAddress sa = BufferAddress(project->tlas.scratchBuf);
        project->tlas.scratchAddr = (sa + align - 1ull) & ~(align - 1ull);
    }

    // ----------4.提交GPU构建（BLAS → 屏障 → TLAS → 屏障）----------
    const bool submitted = SubmitImmediate([&](VkCommandBuffer cmd) {
        for (uint32_t i = 0; i < instanceCount; ++i) {
            BlasBuild& bb = blasBuilds[i];
            bb.info.dstAccelerationStructure = project->blas[i].as;
            bb.info.scratchData.deviceAddress = project->blas[i].scratchAddr;
            bb.range.primitiveOffset = 0;
            bb.range.primitiveCount = bb.primCount;
            bb.range.firstVertex = 0;
            bb.range.transformOffset = 0;
            const VkAccelerationStructureBuildRangeInfoKHR* ranges = &bb.range;
            s_procs.buildAS(cmd, 1, &bb.info, &ranges);
        }
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             0, 1, &mb, 0, nullptr, 0, nullptr);

        VkAccelerationStructureBuildRangeInfoKHR tlasRange{};
        tlasRange.primitiveOffset = 0;
        tlasRange.primitiveCount = instanceCount;
        tlasRange.firstVertex = 0;
        tlasRange.transformOffset = 0;
        tlasInfo.dstAccelerationStructure = project->tlas.as;
        tlasInfo.scratchData.deviceAddress = project->tlas.scratchAddr;
        const VkAccelerationStructureBuildRangeInfoKHR* tlasRanges = &tlasRange;
        s_procs.buildAS(cmd, 1, &tlasInfo, &tlasRanges);

        VkMemoryBarrier mb2{};
        mb2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb2.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 1, &mb2, 0, nullptr, 0, nullptr);
    });
    if (!submitted) {
        std::cerr << "[VK] 硬件光追: 加速结构构建提交失败" << std::endl;
        return fail();
    }

    const AccelHandle h = s_nextAccel++;
    s_accel[h] = std::move(project);
    return h;
}

bool UpdateGeometryAcceleration(AccelHandle h, const float* trianglesWorld, uint32_t triangleCount,
                             const uint32_t* instanceTriOffset, const uint32_t* instanceTriCountArr,
                             uint32_t instanceCount) {
    auto it = s_accel.find(h);
    if (it == s_accel.end() || !it->second) return false;
    AccelGeometry& sc = *it->second;
    if (!g || !g->supportsRayTracing || g->device == VK_NULL_HANDLE || g->uploadCmd == VK_NULL_HANDLE) return false;
    if (!LoadProcs()) return false;
    if (!trianglesWorld || triangleCount == 0 || !instanceTriOffset || !instanceTriCountArr || instanceCount == 0) return false;
    if (sc.triangleCount != triangleCount || sc.instanceCount != instanceCount) return false;
    if (sc.blas.size() != instanceCount || sc.triOffsets.size() != instanceCount ||
        sc.triCounts.size() != instanceCount || sc.tlas.as == VK_NULL_HANDLE) return false;
    if (!sc.vertexMap || !sc.instMap) return false;
    for (uint32_t i = 0; i < instanceCount; ++i) {
        if (sc.triOffsets[i] != instanceTriOffset[i] || sc.triCounts[i] != instanceTriCountArr[i]) return false;
        const uint32_t count = instanceTriCountArr[i];
        if (count == 0 || instanceTriOffset[i] >= triangleCount ||
            static_cast<uint64_t>(instanceTriOffset[i]) + count > triangleCount) return false;
    }

    // 逐实例比较顶点数据：只对发生变化的实例做refit；静态实例的BLAS完全不动。
    std::vector<uint8_t> dirty(instanceCount, 0);
    uint32_t dirtyCount = 0;
    float* baseVerts = static_cast<float*>(sc.vertexMap);
    float* shadowVerts = sc.cpuVertexShadow.data();
    if (sc.cpuVertexShadow.size() < static_cast<size_t>(triangleCount) * 9ull) return false;
    for (uint32_t i = 0; i < instanceCount; ++i) {
        const uint32_t count = instanceTriCountArr[i];
        const VkDeviceSize offFloats = static_cast<VkDeviceSize>(instanceTriOffset[i]) * 9ull;
        const float* src = trianglesWorld + offFloats;
        float* shadow = shadowVerts + offFloats;
        const size_t bytes = static_cast<size_t>(count) * 9ull * sizeof(float);
        // 在普通内存影子副本上比较（不要读取映射的BAR内存：未缓存读取会带来数十毫秒开销）
        if (std::memcmp(shadow, src, bytes) != 0) {
            std::memcpy(shadow, src, bytes);
            std::memcpy(baseVerts + offFloats, src, bytes);
            dirty[i] = 1;
            ++dirtyCount;
        }
    }
    if (dirtyCount == 0) return true;

    const bool submitted = SubmitImmediate([&](VkCommandBuffer cmd) {
        for (uint32_t i = 0; i < instanceCount; ++i) {
            if (!dirty[i]) continue;
            const uint32_t firstTri = instanceTriOffset[i];
            const uint32_t count = instanceTriCountArr[i];
            BlasBuild bb;
            bb.primCount = count;
            bb.geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            bb.geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            bb.geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
            bb.geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            bb.geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            bb.geom.geometry.triangles.vertexData.deviceAddress =
                sc.vertexAddr + static_cast<VkDeviceAddress>(firstTri) * 3ull * 12ull;
            bb.geom.geometry.triangles.vertexStride = 12;
            bb.geom.geometry.triangles.maxVertex = count * 3u;
            bb.geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
            bb.geom.geometry.triangles.indexData.deviceAddress = 0;

            bb.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            bb.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            bb.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                            VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
            bb.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
            bb.info.srcAccelerationStructure = sc.blas[i].as;
            bb.info.dstAccelerationStructure = sc.blas[i].as;
            bb.info.geometryCount = 1;
            bb.info.pGeometries = &bb.geom;
            bb.info.scratchData.deviceAddress = sc.blas[i].scratchAddr;
            bb.range.primitiveOffset = 0;
            bb.range.primitiveCount = count;
            bb.range.firstVertex = 0;
            bb.range.transformOffset = 0;
            const VkAccelerationStructureBuildRangeInfoKHR* ranges = &bb.range;
            s_procs.buildAS(cmd, 1, &bb.info, &ranges);
        }
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             0, 1, &mb, 0, nullptr, 0, nullptr);

        // TLAS同步refit：BLAS地址不变，仅重算实例包围盒/层次
        VkAccelerationStructureGeometryKHR tlasGeom{};
        tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        tlasGeom.flags = 0;
        tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
        tlasGeom.geometry.instances.data.deviceAddress = sc.instAddr;

        VkAccelerationStructureBuildGeometryInfoKHR tlasInfo{};
        tlasInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        tlasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        tlasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                         VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
        tlasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
        tlasInfo.srcAccelerationStructure = sc.tlas.as;
        tlasInfo.dstAccelerationStructure = sc.tlas.as;
        tlasInfo.geometryCount = 1;
        tlasInfo.pGeometries = &tlasGeom;
        tlasInfo.scratchData.deviceAddress = sc.tlas.scratchAddr;

        VkAccelerationStructureBuildRangeInfoKHR tlasRange{};
        tlasRange.primitiveOffset = 0;
        tlasRange.primitiveCount = instanceCount;
        tlasRange.firstVertex = 0;
        tlasRange.transformOffset = 0;
        const VkAccelerationStructureBuildRangeInfoKHR* tlasRanges = &tlasRange;
        s_procs.buildAS(cmd, 1, &tlasInfo, &tlasRanges);

        VkMemoryBarrier mb2{};
        mb2.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb2.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 1, &mb2, 0, nullptr, 0, nullptr);
    });
    if (!submitted) {
        std::cerr << "[VK] 硬件光追: 加速结构 refit 提交失败" << std::endl;
        return false;
    }
    return true;
}

void DestroyAcceleration(AccelHandle h) {
    auto it = s_accel.find(h);
    if (it == s_accel.end()) return;
    if (it->second) DestroyAccelGeometry(*it->second);
    s_accel.erase(it);
}

bool IsAccelerationValid(AccelHandle h) {
    auto it = s_accel.find(h);
    return it != s_accel.end() && it->second && it->second->tlas.as != VK_NULL_HANDLE;
}

void UpdateAccelerationStructure(VkDescriptorSet set, uint32_t binding, AccelHandle h) {
    if (!g || !g->supportsRayTracing || set == VK_NULL_HANDLE) return;
    auto it = s_accel.find(h);
    if (it == s_accel.end() || !it->second || it->second->tlas.as == VK_NULL_HANDLE) return;
    VkWriteDescriptorSetAccelerationStructureKHR was{};
    was.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    was.accelerationStructureCount = 1;
    was.pAccelerationStructures = &it->second->tlas.as;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.pNext = &was;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

} // namespace Cubewright::VK
