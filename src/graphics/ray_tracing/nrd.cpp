// src/graphics/ray_tracing/nrd.cpp
// NVIDIA NRD（REBLUR_DIFFUSE_SPECULAR）Vulkan计算管线封装实现。
// 详见include/graphics/ray_tracing/nrd.h的设计说明。
#include "pch.h"
#include "graphics/ray_tracing/nrd.h"
#include "graphics/ray_tracing/gbuffer.h"

#include "NRD.h"

#include <cstring>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

constexpr nrd::Identifier kDenoiserId = 0; // 单实例单denoiser，路径追踪通道固定使用identifier0
constexpr uint32_t kMaxTexBindings = 32;  // 布局中采样图像绑定上限（NRD REBLUR默认18）
constexpr uint32_t kMaxStoBindings = 16;  // 布局中存储图像绑定上限（NRD REBLUR默认7）

struct NrdSlot {
    VkDescriptorSet resSet = VK_NULL_HANDLE;  // set0：采样/存储图像
    VkDescriptorSet sampSet = VK_NULL_HANDLE; // set1：不可变采样器+常量缓冲
    VK::BufHandle ubo = 0;                    // 每dispatch独立常量缓冲（约912字节）
};

struct NrdState {
    bool ready = false;
    bool failed = false;
    int width = 0, height = 0;

    nrd::Instance* instance = nullptr;
    const nrd::InstanceDesc* desc = nullptr;

    VkDescriptorSetLayout resLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout sampLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    std::vector<VkPipeline> pipelines;
    std::vector<VkSampler> samplers;

    std::vector<VK::ImgHandle> permanentPool;
    std::vector<VK::ImgHandle> transientPool;
    VK::ImgHandle dummyImg = 0;
    VkImageView dummyView = VK_NULL_HANDLE;

    std::vector<NrdSlot> slots;

    // 描述符绑定布局（来自NRD LibraryDesc/InstanceDesc）
    uint32_t uboBinding = 0;
    uint32_t samplerBase = 0;
    uint32_t texBase = 0;
    uint32_t stoBase = 0;
    uint32_t texCount = 0;
    uint32_t stoCount = 0;
    uint32_t maxUboSize = 0;

    uint32_t lastDispatchCount = 0;
    NrdReblurParams appliedReblur;   // 上次成功应用的REBLUR参数
    bool hasAppliedReblur = false;
    std::string status;
};

NrdState s;

// 将可调参数写入NRD REBLUR设置（初始化与参数变化时调用；不重建管线、不重置历史）
bool ApplyReblurSettings(const NrdReblurParams& p) {
    if (!s.instance) return false;
    const int maxAcc = std::clamp(p.maxAccumulatedFrameNum, 1,
                                  static_cast<int>(nrd::REBLUR_MAX_HISTORY_FRAME_NUM));
    const int maxFast = std::clamp(p.maxFastAccumulatedFrameNum, 0, maxAcc);
    nrd::ReblurSettings rs{};
    rs.hitDistanceParameters = {kReblurHitDistParamA, kReblurHitDistParamB, kReblurHitDistParamC};
    rs.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
    rs.enableAntiFirefly = p.antiFirefly;
    rs.maxAccumulatedFrameNum = static_cast<uint32_t>(maxAcc);
    rs.maxFastAccumulatedFrameNum = static_cast<uint32_t>(maxFast);
    rs.maxStabilizedFrameNum = nrd::REBLUR_MAX_HISTORY_FRAME_NUM;
    rs.diffusePrepassBlurRadius = std::clamp(p.diffusePrepassBlurRadius, 0.0f, 60.0f);
    rs.specularPrepassBlurRadius = std::clamp(p.specularPrepassBlurRadius, 0.0f, 60.0f);
    const nrd::Result r = nrd::SetDenoiserSettings(*s.instance, kDenoiserId, &rs);
    if (r != nrd::Result::SUCCESS) return false;
    s.appliedReblur = p;
    s.appliedReblur.maxAccumulatedFrameNum = maxAcc;
    s.appliedReblur.maxFastAccumulatedFrameNum = maxFast;
    s.appliedReblur.diffusePrepassBlurRadius = rs.diffusePrepassBlurRadius;
    s.appliedReblur.specularPrepassBlurRadius = rs.specularPrepassBlurRadius;
    s.hasAppliedReblur = true;
    return true;
}

VkSampler MakeNrdSampler(bool nearest) {
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.minFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.anisotropyEnable = VK_FALSE;
    ci.maxAnisotropy = 1.0f;
    ci.compareEnable = VK_FALSE;
    ci.minLod = 0.0f;
    ci.maxLod = VK_LOD_CLAMP_NONE;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    ci.unnormalizedCoordinates = VK_FALSE;
    VkSampler out = VK_NULL_HANDLE;
    if (vkCreateSampler(VK::Device(), &ci, nullptr, &out) != VK_SUCCESS) return VK_NULL_HANDLE;
    return out;
}

VkFormat ToVkFormat(nrd::Format f) {
    switch (f) {
        case nrd::Format::R8_UNORM: return VK_FORMAT_R8_UNORM;
        case nrd::Format::R8_SNORM: return VK_FORMAT_R8_SNORM;
        case nrd::Format::R8_UINT: return VK_FORMAT_R8_UINT;
        case nrd::Format::R8_SINT: return VK_FORMAT_R8_SINT;
        case nrd::Format::RG8_UNORM: return VK_FORMAT_R8G8_UNORM;
        case nrd::Format::RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
        case nrd::Format::RG8_UINT: return VK_FORMAT_R8G8_UINT;
        case nrd::Format::RG8_SINT: return VK_FORMAT_R8G8_SINT;
        case nrd::Format::RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case nrd::Format::RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
        case nrd::Format::RGBA8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
        case nrd::Format::RGBA8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
        case nrd::Format::RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
        case nrd::Format::R16_UNORM: return VK_FORMAT_R16_UNORM;
        case nrd::Format::R16_SNORM: return VK_FORMAT_R16_SNORM;
        case nrd::Format::R16_UINT: return VK_FORMAT_R16_UINT;
        case nrd::Format::R16_SINT: return VK_FORMAT_R16_SINT;
        case nrd::Format::R16_SFLOAT: return VK_FORMAT_R16_SFLOAT;
        case nrd::Format::RG16_UNORM: return VK_FORMAT_R16G16_UNORM;
        case nrd::Format::RG16_SNORM: return VK_FORMAT_R16G16_SNORM;
        case nrd::Format::RG16_UINT: return VK_FORMAT_R16G16_UINT;
        case nrd::Format::RG16_SINT: return VK_FORMAT_R16G16_SINT;
        case nrd::Format::RG16_SFLOAT: return VK_FORMAT_R16G16_SFLOAT;
        case nrd::Format::RGBA16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
        case nrd::Format::RGBA16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
        case nrd::Format::RGBA16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
        case nrd::Format::RGBA16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
        case nrd::Format::RGBA16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case nrd::Format::R32_UINT: return VK_FORMAT_R32_UINT;
        case nrd::Format::R32_SINT: return VK_FORMAT_R32_SINT;
        case nrd::Format::R32_SFLOAT: return VK_FORMAT_R32_SFLOAT;
        case nrd::Format::RG32_UINT: return VK_FORMAT_R32G32_UINT;
        case nrd::Format::RG32_SINT: return VK_FORMAT_R32G32_SINT;
        case nrd::Format::RG32_SFLOAT: return VK_FORMAT_R32G32_SFLOAT;
        case nrd::Format::RGB32_UINT: return VK_FORMAT_R32G32B32_UINT;
        case nrd::Format::RGB32_SINT: return VK_FORMAT_R32G32B32_SINT;
        case nrd::Format::RGB32_SFLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
        case nrd::Format::RGBA32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
        case nrd::Format::RGBA32_SINT: return VK_FORMAT_R32G32B32A32_SINT;
        case nrd::Format::RGBA32_SFLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case nrd::Format::R10_G10_B10_A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case nrd::Format::R10_G10_B10_A2_UINT: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        default: return VK_FORMAT_UNDEFINED;
    }
}

uint32_t FormatBytes(nrd::Format f) {
    switch (f) {
        case nrd::Format::R8_UNORM: case nrd::Format::R8_SNORM: case nrd::Format::R8_UINT: case nrd::Format::R8_SINT: return 1;
        case nrd::Format::RG8_UNORM: case nrd::Format::RG8_SNORM: case nrd::Format::RG8_UINT: case nrd::Format::RG8_SINT:
        case nrd::Format::R16_UNORM: case nrd::Format::R16_SNORM: case nrd::Format::R16_UINT: case nrd::Format::R16_SINT:
        case nrd::Format::R16_SFLOAT: case nrd::Format::R10_G10_B10_A2_UNORM: case nrd::Format::R10_G10_B10_A2_UINT: return 2;
        case nrd::Format::R32_UINT: case nrd::Format::R32_SINT: case nrd::Format::R32_SFLOAT:
        case nrd::Format::RGBA8_UNORM: case nrd::Format::RGBA8_SNORM: case nrd::Format::RGBA8_UINT: case nrd::Format::RGBA8_SINT:
        case nrd::Format::RGBA8_SRGB: case nrd::Format::RG16_UNORM: case nrd::Format::RG16_SNORM: case nrd::Format::RG16_UINT:
        case nrd::Format::RG16_SINT: case nrd::Format::RG16_SFLOAT: case nrd::Format::R11_G11_B10_UFLOAT: return 4;
        case nrd::Format::RGBA16_UNORM: case nrd::Format::RGBA16_SNORM: case nrd::Format::RGBA16_UINT: case nrd::Format::RGBA16_SINT:
        case nrd::Format::RGBA16_SFLOAT: case nrd::Format::RG32_UINT: case nrd::Format::RG32_SINT: case nrd::Format::RG32_SFLOAT: return 8;
        case nrd::Format::RGB32_UINT: case nrd::Format::RGB32_SINT: case nrd::Format::RGB32_SFLOAT: return 12;
        case nrd::Format::RGBA32_UINT: case nrd::Format::RGBA32_SINT: case nrd::Format::RGBA32_SFLOAT: return 16;
        default: return 0;
    }
}

// 释放全部资源（保留failed/status由调用方管理）
void DestroyResources() {
    const VkDevice dev = VK::Device();
    if (dev != VK_NULL_HANDLE) {
        for (NrdSlot& slot : s.slots) {
            if (slot.resSet != VK_NULL_HANDLE) VK::FreePersistentSet(slot.resSet);
            if (slot.sampSet != VK_NULL_HANDLE) VK::FreePersistentSet(slot.sampSet);
            if (slot.ubo) VK::DestroyBuffer(slot.ubo);
        }
        for (VkPipeline& p : s.pipelines) {
            if (p != VK_NULL_HANDLE) vkDestroyPipeline(dev, p, nullptr);
        }
        if (s.pipeLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(dev, s.pipeLayout, nullptr);
        if (s.resLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(dev, s.resLayout, nullptr);
        if (s.sampLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(dev, s.sampLayout, nullptr);
        for (VkSampler& smp : s.samplers) {
            if (smp != VK_NULL_HANDLE) vkDestroySampler(dev, smp, nullptr);
        }
        for (VK::ImgHandle& img : s.permanentPool) {
            if (img) VK::DestroyFloatImage(img);
        }
        for (VK::ImgHandle& img : s.transientPool) {
            if (img) VK::DestroyFloatImage(img);
        }
        if (s.dummyImg) VK::DestroyFloatImage(s.dummyImg);
    }
    if (s.instance) {
        nrd::DestroyInstance(*s.instance);
    }
    s.ready = false;
    s.width = 0;
    s.height = 0;
    s.instance = nullptr;
    s.desc = nullptr;
    s.resLayout = VK_NULL_HANDLE;
    s.sampLayout = VK_NULL_HANDLE;
    s.pipeLayout = VK_NULL_HANDLE;
    s.pipelines.clear();
    s.samplers.clear();
    s.permanentPool.clear();
    s.transientPool.clear();
    s.dummyImg = 0;
    s.dummyView = VK_NULL_HANDLE;
    s.slots.clear();
    s.uboBinding = s.samplerBase = s.texBase = s.stoBase = 0;
    s.texCount = s.stoCount = s.maxUboSize = 0;
    s.lastDispatchCount = 0;
    s.hasAppliedReblur = false;
    s.appliedReblur = NrdReblurParams{};
}

bool Fail(const std::string& msg) {
    std::cerr << "[NRD] " << msg << std::endl;
    DestroyResources();
    s.failed = true;
    s.status = msg;
    return false;
}

bool CreateSetLayout(const std::vector<VkDescriptorSetLayoutBinding>& bindings, VkDescriptorSetLayout& out) {
    VkDescriptorSetLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = static_cast<uint32_t>(bindings.size());
    ci.pBindings = bindings.data();
    out = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(VK::Device(), &ci, nullptr, &out) != VK_SUCCESS) {
        out = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

} // namespace

bool NrdDenoiser::Init(int width, int height) {
    if (s.ready && s.width == width && s.height == height) return true;
    if (s.failed) return false;
    if (!VK::IsReady() || VK::Device() == VK_NULL_HANDLE) return false;
    if (width <= 0 || height <= 0 || width > 65535 || height > 65535) return false;

    if (s.instance || s.ready) DestroyResources(); // 分辨率变化：重建全部资源
    s.failed = false;
    s.status.clear();

    const VkDevice dev = VK::Device();

    // ----------1.创建NRD实例（REBLUR_DIFFUSE_SPECULAR）----------
    nrd::DenoiserDesc denoiserDesc{};
    denoiserDesc.identifier = kDenoiserId;
    denoiserDesc.denoiser = nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR;
    nrd::InstanceCreationDesc icd{};
    icd.denoisers = &denoiserDesc;
    icd.denoisersNum = 1;
    nrd::Instance* inst = nullptr;
    nrd::Result nr = nrd::CreateInstance(icd, inst);
    if (nr != nrd::Result::SUCCESS || !inst) {
        return Fail("CreateInstance(REBLUR_DIFFUSE_SPECULAR) 失败: " + std::to_string((uint32_t)nr));
    }
    s.instance = inst;
    s.width = width;
    s.height = height;

    const nrd::InstanceDesc* desc = nrd::GetInstanceDesc(*s.instance);
    const nrd::LibraryDesc* lib = nrd::GetLibraryDesc();
    if (!desc || !lib) return Fail("GetInstanceDesc/GetLibraryDesc 返回空");
    s.desc = desc;

    // 当前SPIR-V固定：资源space0（set0），常量/采样器space1（set1）
    if (desc->resourcesSpaceIndex != 0 || desc->constantBufferAndSamplersSpaceIndex != 1) {
        return Fail("NRD SPIR-V 绑定空间与预期不符 (resources=" +
                    std::to_string(desc->resourcesSpaceIndex) + ", cb/samplers=" +
                    std::to_string(desc->constantBufferAndSamplersSpaceIndex) + ")");
    }
    if (desc->constantBufferMaxDataSize == 0 || desc->pipelinesNum == 0) {
        return Fail("NRD 实例描述无效（常量缓冲大小或管线数为 0）");
    }

    s.texBase = lib->spirvBindingOffsets.textureOffset + desc->resourcesBaseRegisterIndex;
    s.stoBase = lib->spirvBindingOffsets.storageTextureAndBufferOffset + desc->resourcesBaseRegisterIndex;
    s.uboBinding = lib->spirvBindingOffsets.constantBufferOffset + desc->constantBufferRegisterIndex;
    s.samplerBase = lib->spirvBindingOffsets.samplerOffset + desc->samplersBaseRegisterIndex;
    s.texCount = desc->descriptorPoolDesc.perSetTexturesMaxNum;
    s.stoCount = desc->descriptorPoolDesc.perSetStorageTexturesMaxNum;
    s.maxUboSize = desc->constantBufferMaxDataSize;
    if (s.texCount == 0 || s.texCount > kMaxTexBindings || s.stoCount == 0 || s.stoCount > kMaxStoBindings) {
        return Fail("NRD 单集资源数量超出预期 (tex=" + std::to_string(s.texCount) +
                    ", sto=" + std::to_string(s.stoCount) + ")");
    }

    // ----------2.采样器（NRD要求NEAREST/LINEAR CLAMP作为不可变采样器）----------
    const uint32_t samplersNum = desc->samplersNum;
    if (samplersNum == 0 || samplersNum > 8) return Fail("NRD 采样器数量无效: " + std::to_string(samplersNum));
    s.samplers.reserve(samplersNum);
    for (uint32_t i = 0; i < samplersNum; ++i) {
        const bool nearest = desc->samplers ? (desc->samplers[i] == nrd::Sampler::NEAREST_CLAMP)
                                            : (i == 0);
        VkSampler smp = MakeNrdSampler(nearest);
        if (smp == VK_NULL_HANDLE) return Fail("vkCreateSampler 失败");
        s.samplers.push_back(smp);
    }

    // ----------3.描述符集布局----------
    // set0：存储图像（stoBase..stoBase+stoCount-1）与采样图像（texBase..texBase+texCount-1）
    std::vector<VkDescriptorSetLayoutBinding> resBindings;
    resBindings.reserve(s.stoCount + s.texCount);
    for (uint32_t i = 0; i < s.stoCount; ++i) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = s.stoBase + i;
        b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        resBindings.push_back(b);
    }
    for (uint32_t i = 0; i < s.texCount; ++i) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = s.texBase + i;
        b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        resBindings.push_back(b);
    }
    if (!CreateSetLayout(resBindings, s.resLayout)) return Fail("NRD 资源描述符集布局创建失败");

    // set1：不可变采样器绑定+常量缓冲（UBO）
    std::vector<VkDescriptorSetLayoutBinding> sampBindings;
    sampBindings.reserve(samplersNum + 1);
    for (uint32_t i = 0; i < samplersNum; ++i) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = s.samplerBase + i;
        b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        b.pImmutableSamplers = &s.samplers[i];
        sampBindings.push_back(b);
    }
    {
        VkDescriptorSetLayoutBinding b{};
        b.binding = s.uboBinding;
        b.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        sampBindings.push_back(b);
    }
    if (!CreateSetLayout(sampBindings, s.sampLayout)) return Fail("NRD 采样器/常量描述符集布局创建失败");

    // ----------4.管线布局----------
    VkDescriptorSetLayout setLayouts[2] = {s.resLayout, s.sampLayout};
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 2;
    plci.pSetLayouts = setLayouts;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &s.pipeLayout) != VK_SUCCESS) {
        return Fail("vkCreatePipelineLayout 失败");
    }

    // ----------5.计算管线（内嵌SPIR-V）----------
    const char* entry = (desc->shaderEntryPoint && desc->shaderEntryPoint[0]) ? desc->shaderEntryPoint : "main";
    s.pipelines.reserve(desc->pipelinesNum);
    for (uint32_t i = 0; i < desc->pipelinesNum; ++i) {
        const nrd::PipelineDesc& pd = desc->pipelines[i];
        const uint32_t* code = static_cast<const uint32_t*>(pd.computeShaderSPIRV.bytecode);
        const uint64_t size = pd.computeShaderSPIRV.size;
        if (!code || size < 20 || (size % 4) != 0 || code[0] != 0x07230203u) {
            return Fail("NRD 管线 " + std::to_string(i) + " 内嵌 SPIR-V 无效");
        }
        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = static_cast<size_t>(size);
        smci.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(dev, &smci, nullptr, &mod) != VK_SUCCESS) {
            return Fail("NRD 管线 " + std::to_string(i) + " vkCreateShaderModule 失败");
        }
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = mod;
        ci.stage.pName = entry;
        ci.layout = s.pipeLayout;
        VkPipeline pipe = VK_NULL_HANDLE;
        const VkResult r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
        vkDestroyShaderModule(dev, mod, nullptr);
        if (r != VK_SUCCESS || pipe == VK_NULL_HANDLE) {
            return Fail("NRD 管线 " + std::to_string(i) + " vkCreateComputePipelines 失败: " + std::to_string(r));
        }
        s.pipelines.push_back(pipe);
    }

    // ----------6.NRD纹理池（存储/采样双用途，GENERAL布局）----------
    size_t poolBytes = 0;
    auto createPool = [&](const nrd::TextureDesc* pool, uint32_t count, std::vector<VK::ImgHandle>& out,
                          const char* tag) -> bool {
        out.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            const nrd::Format nf = pool[i].format;
            const VkFormat vf = ToVkFormat(nf);
            if (vf == VK_FORMAT_UNDEFINED) {
                Fail(std::string("NRD ") + tag + " 池格式不支持: " + std::to_string((uint32_t)nf));
                return false;
            }
            const int ds = pool[i].downsampleFactor > 0 ? static_cast<int>(pool[i].downsampleFactor) : 1;
            const int pw = (width + ds - 1) / ds;
            const int ph = (height + ds - 1) / ds;
            const VK::ImgHandle img = VK::CreateStorageImage(pw, ph, vf);
            if (!img) {
                Fail(std::string("NRD ") + tag + " 池纹理 " + std::to_string(i) + " 创建失败 (format=" +
                     std::to_string((uint32_t)(int)vf) + ", " + std::to_string(pw) + "x" + std::to_string(ph) + ")");
                return false;
            }
            out.push_back(img);
            poolBytes += static_cast<size_t>(pw) * static_cast<size_t>(ph) * FormatBytes(nf);
        }
        return true;
    };
    if (!createPool(desc->permanentPool, desc->permanentPoolSize, s.permanentPool, "permanent")) return false;
    if (!createPool(desc->transientPool, desc->transientPoolSize, s.transientPool, "transient")) return false;

    // 未使用绑定的占位视图（所有采样/存储绑定都写入有效描述符，不依赖PARTIALLY_BOUND）
    s.dummyImg = VK::CreateStorageImage(1, 1, VK_FORMAT_R32G32B32A32_SFLOAT);
    if (!s.dummyImg) return Fail("NRD 占位图像创建失败");
    s.dummyView = VK::GetFloatView(s.dummyImg);

    // ----------7.REBLUR参数（默认值；运行时由Denoise按需更新）----------
    if (!ApplyReblurSettings(NrdReblurParams{})) {
        return Fail("SetDenoiserSettings(REBLUR) 失败");
    }

    s.ready = true;
    s.failed = false;
    s.status = "REBLUR_DIFFUSE_SPECULAR 就绪";
    if (Cubewright::DEBUG_INFO_LV > 0) {
        std::cout << "[NRD] " << width << "x" << height
                  << ", NRD " << (int)lib->versionMajor << "." << (int)lib->versionMinor << "."
                  << (int)lib->versionBuild
                  << ", 管线 " << desc->pipelinesNum
                  << ", 纹理池 永久 " << desc->permanentPoolSize << " + 瞬时 " << desc->transientPoolSize
                  << " (约 " << (poolBytes / (1024 * 1024)) << " MB)"
                  << ", 绑定: 存储 " << s.stoBase << ".." << (s.stoBase + s.stoCount - 1)
                  << ", 采样 " << s.texBase << ".." << (s.texBase + s.texCount - 1)
                  << ", 采样器 " << s.samplerBase << ".." << (s.samplerBase + samplersNum - 1)
                  << ", UBO " << s.uboBinding << " (" << s.maxUboSize << " B)"
                  << ", 命中距离重建 AREA_3X3, antiFirefly 开" << std::endl;
    }
    return true;
}

void NrdDenoiser::Release() {
    DestroyResources();
    s.failed = false;
    s.status.clear();
}

bool NrdDenoiser::IsReady() {
    return s.ready && s.instance;
}

bool NrdDenoiser::HasFailed() {
    return s.failed;
}

int NrdDenoiser::Width() { return s.width; }
int NrdDenoiser::Height() { return s.height; }
uint32_t NrdDenoiser::LastDispatchCount() { return s.lastDispatchCount; }
const char* NrdDenoiser::StatusString() { return s.status.c_str(); }

bool NrdDenoiser::Denoise(const NrdFrameParams& params,
                          VK::ImgHandle gbufNormalRoughness,
                          VK::ImgHandle gbufViewZ,
                          VK::ImgHandle gbufMotion,
                          VK::ImgHandle inDiffuse,
                          VK::ImgHandle inSpecular,
                          VK::ImgHandle outDiffuse,
                          VK::ImgHandle outSpecular) {
    static bool loggedFailure = false;
    auto failOnce = [&](const char* what) -> bool {
        if (!loggedFailure) {
            loggedFailure = true;
            std::cerr << "[NRD] " << what << "，本帧回退 À-Trous" << std::endl;
        }
        return false;
    };

    if (!s.ready || !s.instance) return false;
    if (params.width != s.width || params.height != s.height) return false;

    const VkImageView vMV = VK::GetFloatView(gbufMotion);
    const VkImageView vNR = VK::GetFloatView(gbufNormalRoughness);
    const VkImageView vVZ = VK::GetFloatView(gbufViewZ);
    const VkImageView vDiffIn = VK::GetFloatView(inDiffuse);
    const VkImageView vSpecIn = VK::GetFloatView(inSpecular);
    const VkImageView vDiffOut = VK::GetFloatView(outDiffuse);
    const VkImageView vSpecOut = VK::GetFloatView(outSpecular);
    if (!vMV || !vNR || !vVZ || !vDiffIn || !vSpecIn || !vDiffOut || !vSpecOut) {
        return failOnce("NRD 输入/输出图像视图无效");
    }

    // ----------1.公共设置（相机矩阵/抖动/运动向量缩放/累积模式）----------
    const RTFrameCamera& cur = params.camera;
    const RTFrameCamera& prev = params.hasPrev ? params.cameraPrev : params.camera;
    const float w = static_cast<float>(params.width);
    const float h = static_cast<float>(params.height);
    const float invW = 1.0f / w;
    const float invH = 1.0f / h;

    nrd::CommonSettings cs{};
    std::memcpy(cs.viewToClipMatrix, glm::value_ptr(cur.viewToClip), 16 * sizeof(float));
    std::memcpy(cs.viewToClipMatrixPrev, glm::value_ptr(prev.viewToClip), 16 * sizeof(float));
    std::memcpy(cs.worldToViewMatrix, glm::value_ptr(cur.worldToView), 16 * sizeof(float));
    std::memcpy(cs.worldToViewMatrixPrev, glm::value_ptr(prev.worldToView), 16 * sizeof(float));
    // 运动向量：3D世界空间模式，IN_MV.xyz = Xprev - X（仅物体/顶点自身位移，静态几何为0）：
    // 相机运动由NRD用前后帧世界/视图矩阵自行重投影，避免屏幕空间MV在相机移动时因抖动/斜视角深度梯度
    // 导致历史被大面积误拒（移动视角时整屏噪点）。动画/刚体实例的位移由该向量提供。
    cs.motionVectorScale[0] = 1.0f;
    cs.motionVectorScale[1] = 1.0f;
    cs.motionVectorScale[2] = 1.0f;
    cs.motionVectorBias[0] = cs.motionVectorBias[1] = cs.motionVectorBias[2] = 0.0f;
    const vec2 jit = params.jitter;
    const vec2 jitPrev = params.hasPrev ? params.jitterPrev : params.jitter;
    cs.cameraJitter[0] = std::clamp(jit.x * invW, -0.5f, 0.5f);
    cs.cameraJitter[1] = std::clamp(jit.y * invH, -0.5f, 0.5f);
    cs.cameraJitterPrev[0] = std::clamp(jitPrev.x * invW, -0.5f, 0.5f);
    cs.cameraJitterPrev[1] = std::clamp(jitPrev.y * invH, -0.5f, 0.5f);
    cs.resourceSize[0] = cs.resourceSizePrev[0] = static_cast<uint16_t>(params.width);
    cs.resourceSize[1] = cs.resourceSizePrev[1] = static_cast<uint16_t>(params.height);
    cs.rectSize[0] = cs.rectSizePrev[0] = static_cast<uint16_t>(params.width);
    cs.rectSize[1] = cs.rectSizePrev[1] = static_cast<uint16_t>(params.height);
    cs.viewZScale = 1.0f;
    cs.denoisingRange = params.denoisingRange > 0.0f ? params.denoisingRange : 1.0f;
    cs.frameIndex = params.frameIndex;
    cs.accumulationMode = params.resetHistory ? nrd::AccumulationMode::CLEAR_AND_RESTART
                                              : nrd::AccumulationMode::CONTINUE;
    cs.isMotionVectorInWorldSpace = true;
    cs.isHistoryConfidenceAvailable = false;
    cs.isDisocclusionThresholdMixAvailable = false;
    cs.enableValidation = false;

    nrd::Result nr = nrd::SetCommonSettings(*s.instance, cs);
    if (nr != nrd::Result::SUCCESS) {
        return failOnce("SetCommonSettings 失败");
    }

    // 可调REBLUR参数变化时重新应用（无需重建管线；不影响累积历史）
    if (!s.hasAppliedReblur || !params.reblur.SameAs(s.appliedReblur)) {
        if (!ApplyReblurSettings(params.reblur)) {
            return failOnce("SetDenoiserSettings(REBLUR) 失败");
        }
    }

    // ----------2.获取本帧dispatch列表（历史重启时含Clear pass）----------
    const nrd::Identifier ids[1] = {kDenoiserId};
    const nrd::DispatchDesc* dds = nullptr;
    uint32_t count = 0;
    nr = nrd::GetComputeDispatches(*s.instance, ids, 1, dds, count);
    if (nr != nrd::Result::SUCCESS || !dds || count == 0) {
        return failOnce("GetComputeDispatches 失败");
    }
    s.lastDispatchCount = count;

    // ----------3.为每个dispatch准备独立描述符集与常量缓冲----------
    const VkDevice dev = VK::Device();
    VkCommandBuffer cmd = VK::Cmd();
    if (cmd == VK_NULL_HANDLE) return failOnce("当前帧命令缓冲无效");

    while (s.slots.size() < count) {
        NrdSlot slot;
        slot.resSet = VK::AllocPersistentSetRaw(s.resLayout);
        slot.sampSet = VK::AllocPersistentSetRaw(s.sampLayout);
        slot.ubo = VK::CreateUniformBuffer(s.maxUboSize);
        if (slot.resSet == VK_NULL_HANDLE || slot.sampSet == VK_NULL_HANDLE || slot.ubo == 0) {
            if (slot.resSet != VK_NULL_HANDLE) VK::FreePersistentSet(slot.resSet);
            if (slot.sampSet != VK_NULL_HANDLE) VK::FreePersistentSet(slot.sampSet);
            if (slot.ubo != 0) VK::DestroyBuffer(slot.ubo);
            return failOnce("NRD 描述符集/常量缓冲分配失败");
        }
        s.slots.push_back(slot);
    }

    // 资源类型->图像视图
    auto resolveView = [&](const nrd::ResourceDesc& rd) -> VkImageView {
        switch (rd.type) {
            case nrd::ResourceType::IN_MV: return vMV;
            case nrd::ResourceType::IN_NORMAL_ROUGHNESS: return vNR;
            case nrd::ResourceType::IN_VIEWZ: return vVZ;
            case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST: return vDiffIn;
            case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: return vSpecIn;
            case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST: return vDiffOut;
            case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: return vSpecOut;
            case nrd::ResourceType::TRANSIENT_POOL:
                return rd.indexInPool < s.transientPool.size()
                           ? VK::GetFloatView(s.transientPool[rd.indexInPool]) : VK_NULL_HANDLE;
            case nrd::ResourceType::PERMANENT_POOL:
                return rd.indexInPool < s.permanentPool.size()
                           ? VK::GetFloatView(s.permanentPool[rd.indexInPool]) : VK_NULL_HANDLE;
            default: return VK_NULL_HANDLE;
        }
    };

    // ----------4.逐dispatch：更新常量缓冲/描述符并记录命令----------
    for (uint32_t i = 0; i < count; ++i) {
        const nrd::DispatchDesc& dd = dds[i];
        if (dd.pipelineIndex >= s.pipelines.size()) return failOnce("NRD dispatch 管线索引越界");
        if (dd.constantBufferDataSize > s.maxUboSize) return failOnce("NRD 常量缓冲数据超过上限");

        NrdSlot& slot = s.slots[i];
        if (dd.constantBufferDataSize > 0 && dd.constantBufferData) {
            VK::UpdateBuffer(slot.ubo, dd.constantBufferData, dd.constantBufferDataSize);
        }

        // 先全部填占位视图，再按dispatch资源表覆盖已用绑定
        VkDescriptorImageInfo sampled[kMaxTexBindings]{};
        VkDescriptorImageInfo storage[kMaxStoBindings]{};
        for (uint32_t k = 0; k < s.texCount; ++k) {
            sampled[k].sampler = VK_NULL_HANDLE;
            sampled[k].imageView = s.dummyView;
            sampled[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        for (uint32_t k = 0; k < s.stoCount; ++k) {
            storage[k].sampler = VK_NULL_HANDLE;
            storage[k].imageView = s.dummyView;
            storage[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        uint32_t ti = 0, si = 0;
        for (uint32_t k = 0; k < dd.resourcesNum; ++k) {
            const nrd::ResourceDesc& rd = dd.resources[k];
            const VkImageView view = resolveView(rd);
            if (view == VK_NULL_HANDLE) return failOnce("NRD dispatch 请求了未支持的资源类型/池索引");
            if (rd.descriptorType == nrd::DescriptorType::TEXTURE) {
                if (ti >= s.texCount) return failOnce("NRD 采样图像绑定数量超出布局上限");
                sampled[ti++].imageView = view;
            } else if (rd.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE) {
                if (si >= s.stoCount) return failOnce("NRD 存储图像绑定数量超出布局上限");
                storage[si++].imageView = view;
            } else {
                return failOnce("NRD 未知描述符类型");
            }
        }

        VkWriteDescriptorSet writes[2 * kMaxTexBindings + 1]{};
        uint32_t wc = 0;
        for (uint32_t k = 0; k < s.texCount; ++k) {
            VkWriteDescriptorSet& wr = writes[wc++];
            wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr.dstSet = slot.resSet;
            wr.dstBinding = s.texBase + k;
            wr.dstArrayElement = 0;
            wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            wr.pImageInfo = &sampled[k];
        }
        for (uint32_t k = 0; k < s.stoCount; ++k) {
            VkWriteDescriptorSet& wr = writes[wc++];
            wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr.dstSet = slot.resSet;
            wr.dstBinding = s.stoBase + k;
            wr.dstArrayElement = 0;
            wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            wr.pImageInfo = &storage[k];
        }
        VkDescriptorBufferInfo bi{};
        bi.buffer = VK::GetBuffer(slot.ubo);
        bi.offset = 0;
        bi.range = s.maxUboSize;
        {
            VkWriteDescriptorSet& wr = writes[wc++];
            wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr.dstSet = slot.sampSet;
            wr.dstBinding = s.uboBinding;
            wr.dstArrayElement = 0;
            wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            wr.pBufferInfo = &bi;
        }
        vkUpdateDescriptorSets(dev, wc, writes, 0, nullptr);

        VkDescriptorSet sets[2] = {slot.resSet, slot.sampSet};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipelines[dd.pipelineIndex]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipeLayout, 0, 2, sets, 0, nullptr);
        vkCmdDispatch(cmd, dd.gridWidth, dd.gridHeight, 1);
        VK::ComputeBarrier();
    }
    return true;
}

} // namespace Cubewright::RT
