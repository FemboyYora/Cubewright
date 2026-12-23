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
};

struct AccelScene {
    std::vector<AccelObj> blas;
    AccelObj tlas;
};

std::unordered_map<AccelHandle, std::unique_ptr<AccelScene>> s_accel;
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
}

void DestroyAccelScene(AccelScene& s) {
    for (AccelObj& b : s.blas) DestroyAccelObj(b);
    s.blas.clear();
    DestroyAccelObj(s.tlas);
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
        if (kv.second) DestroyAccelScene(*kv.second);
    }
    s_accel.clear();
}

AccelHandle CreateSceneAcceleration(const float* trianglesWorld, uint32_t triangleCount,
                                    const uint32_t* instanceTriOffset, const uint32_t* instanceTriCountArr,
                                    uint32_t instanceCount) {
    if (!g || !g->supportsRayTracing || g->device == VK_NULL_HANDLE || g->uploadCmd == VK_NULL_HANDLE) return 0;
    if (!trianglesWorld || triangleCount == 0 || !instanceTriOffset || !instanceTriCountArr || instanceCount == 0) return 0;
    if (!LoadProcs()) return 0;

    auto scene = std::make_unique<AccelScene>();
    scene->blas.resize(instanceCount);

    // 瞬时资源（构建结束即释放）
    VkBuffer vb = VK_NULL_HANDLE, instBuf = VK_NULL_HANDLE;
    VkDeviceMemory vbMem = VK_NULL_HANDLE, instMem = VK_NULL_HANDLE;
    std::vector<VkBuffer> scratchBufs;
    std::vector<VkDeviceMemory> scratchMems;
    auto cleanupTransient = [&]() {
        FreeRawBuffer(vb, vbMem);
        FreeRawBuffer(instBuf, instMem);
        for (size_t i = 0; i < scratchBufs.size(); ++i) FreeRawBuffer(scratchBufs[i], scratchMems[i]);
        scratchBufs.clear();
        scratchMems.clear();
    };
    auto fail = [&]() -> AccelHandle {
        cleanupTransient();
        DestroyAccelScene(*scene);
        return 0;
    };

    // ---------- 1.顶点缓冲（每三角形3个float3，共triangleCount*9个float）----------
    const VkDeviceSize vbBytes = static_cast<VkDeviceSize>(triangleCount) * 9ull * sizeof(float);
    if (!MakeRawBuffer(vbBytes,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, vb, vbMem)) {
        std::cerr << "[VK] 硬件光追: 顶点缓冲创建失败" << std::endl;
        return fail();
    }
    void* vbMap = nullptr;
    if (vkMapMemory(g->device, vbMem, 0, VK_WHOLE_SIZE, 0, &vbMap) != VK_SUCCESS || !vbMap) {
        std::cerr << "[VK] 硬件光追: 顶点缓冲映射失败" << std::endl;
        return fail();
    }
    std::memcpy(vbMap, trianglesWorld, static_cast<size_t>(vbBytes));
    vkUnmapMemory(g->device, vbMem);
    const VkDeviceAddress vbAddr = BufferAddress(vb);
    if (!vbAddr) return fail();

    // ---------- 2.每个实例一个BLAS（非不透明几何：着色器/RayQuery逐候选做alpha裁切）----------
    std::vector<BlasBuild> blasBuilds(instanceCount);
    std::vector<VkDeviceAddress> scratchAddrs(instanceCount, 0);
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
        // 标记为不透明几何：硬件直接返回最近命中（候选顺序未定义，不能边遍历边提交首个候选）；
        // 着色器再按贴图alpha做alpha裁切，透明命中时从t+eps继续发射同一射线直到找到不透明表面。
        bb.geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        bb.geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        bb.geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        bb.geom.geometry.triangles.vertexData.deviceAddress =
            vbAddr + static_cast<VkDeviceAddress>(firstTri) * 3ull * 12ull;
        bb.geom.geometry.triangles.vertexStride = 12;
        bb.geom.geometry.triangles.maxVertex = count * 3u;
        bb.geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        bb.geom.geometry.triangles.indexData.deviceAddress = 0;

        bb.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        bb.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        bb.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        bb.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        bb.info.geometryCount = 1;
        bb.info.pGeometries = &bb.geom;

        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        s_procs.getSizes(g->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bb.info, &bb.primCount, &sizes);
        if (sizes.accelerationStructureSize == 0) return fail();
        if (!AllocAccelStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                 sizes.accelerationStructureSize, scene->blas[i])) {
            std::cerr << "[VK] 硬件光追: BLAS 存储分配失败" << std::endl;
            return fail();
        }
        // scratch缓冲（按minAccelerationStructureScratchOffsetAlignment对齐设备地址）
        const VkDeviceSize align = s_procs.scratchAlign;
        const VkDeviceSize scratchBytes = sizes.buildScratchSize + align;
        VkBuffer sb = VK_NULL_HANDLE;
        VkDeviceMemory sm = VK_NULL_HANDLE;
        if (!MakeRawBuffer(scratchBytes,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, sb, sm)) {
            return fail();
        }
        scratchBufs.push_back(sb);
        scratchMems.push_back(sm);
        const VkDeviceAddress sa = BufferAddress(sb);
        scratchAddrs[i] = (sa + align - 1ull) & ~(align - 1ull);
    }

    // ---------- 3. TLAS：实例变换为单位阵（顶点已是世界空间），CustomIndex =实例号----------
    const VkDeviceSize instBytes = static_cast<VkDeviceSize>(instanceCount) * sizeof(VkAccelerationStructureInstanceKHR);
    if (!MakeRawBuffer(instBytes,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       instBuf, instMem)) {
        return fail();
    }
    void* instMap = nullptr;
    if (vkMapMemory(g->device, instMem, 0, VK_WHOLE_SIZE, 0, &instMap) != VK_SUCCESS || !instMap) return fail();
    auto* insts = static_cast<VkAccelerationStructureInstanceKHR*>(instMap);
    for (uint32_t i = 0; i < instanceCount; ++i) {
        VkAccelerationStructureInstanceKHR& inst = insts[i];
        std::memset(&inst, 0, sizeof(inst));
        inst.transform.matrix[0][0] = 1.0f;
        inst.transform.matrix[1][1] = 1.0f;
        inst.transform.matrix[2][2] = 1.0f;
        inst.instanceCustomIndex = i & 0xFFFFFFu;
        inst.mask = 0xFFu;
        inst.instanceShaderBindingTableRecordOffset = 0;
        inst.flags = 0; // 非不透明、不剔除
        inst.accelerationStructureReference = scene->blas[i].address;
    }
    vkUnmapMemory(g->device, instMem);
    const VkDeviceAddress instAddr = BufferAddress(instBuf);

    VkAccelerationStructureGeometryKHR tlasGeom{};
    tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeom.flags = 0;
    tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
    tlasGeom.geometry.instances.data.deviceAddress = instAddr;

    VkAccelerationStructureBuildGeometryInfoKHR tlasInfo{};
    tlasInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tlasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tlasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tlasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tlasInfo.geometryCount = 1;
    tlasInfo.pGeometries = &tlasGeom;
    uint32_t tlasPrimCount = instanceCount;
    VkAccelerationStructureBuildSizesInfoKHR tlasSizes{};
    tlasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    s_procs.getSizes(g->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlasInfo, &tlasPrimCount, &tlasSizes);
    if (tlasSizes.accelerationStructureSize == 0 ||
        !AllocAccelStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                             tlasSizes.accelerationStructureSize, scene->tlas)) {
        std::cerr << "[VK] 硬件光追: TLAS 存储分配失败" << std::endl;
        return fail();
    }
    {
        const VkDeviceSize align = s_procs.scratchAlign;
        VkBuffer sb = VK_NULL_HANDLE;
        VkDeviceMemory sm = VK_NULL_HANDLE;
        if (!MakeRawBuffer(tlasSizes.buildScratchSize + align,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, sb, sm)) {
            return fail();
        }
        scratchBufs.push_back(sb);
        scratchMems.push_back(sm);
        const VkDeviceAddress sa = BufferAddress(sb);
        tlasInfo.scratchData.deviceAddress = (sa + align - 1ull) & ~(align - 1ull);
    }

    // ---------- 4.提交GPU构建（同一即时命令缓冲内顺序执行：BLAS → 屏障 → TLAS → 屏障）----------
    const bool submitted = SubmitImmediate([&](VkCommandBuffer cmd) {
        for (uint32_t i = 0; i < instanceCount; ++i) {
            BlasBuild& bb = blasBuilds[i];
            bb.info.dstAccelerationStructure = scene->blas[i].as;
            bb.info.scratchData.deviceAddress = scratchAddrs[i];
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
        tlasInfo.dstAccelerationStructure = scene->tlas.as;
        const VkAccelerationStructureBuildRangeInfoKHR* tlasRanges = &tlasRange;
        s_procs.buildAS(cmd, 1, &tlasInfo, &tlasRanges);

        // AS构建结果对后续计算着色器可见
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
    cleanupTransient();

    const AccelHandle h = s_nextAccel++;
    s_accel[h] = std::move(scene);
    return h;
}

void DestroyAcceleration(AccelHandle h) {
    auto it = s_accel.find(h);
    if (it == s_accel.end()) return;
    if (it->second) DestroyAccelScene(*it->second);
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
