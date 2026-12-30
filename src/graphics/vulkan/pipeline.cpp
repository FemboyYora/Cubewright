// src/graphics/vulkan/pipeline.cpp
// 管线与着色器模块：SPIR-V读取与VkShaderModule创建、内部全屏呈现管线、计算管线与模型图形管线的创建/销毁及管线布局查询。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include "utils/paths.h"

namespace Cubewright::VK {

// SPIR-V与全屏管线
namespace {
bool ReadFileWords(const std::string& path, std::vector<uint32_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0 || (sz % 4) != 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz) / 4);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

VkShaderModule MakeShaderModule(const std::string& path) {
    std::vector<uint32_t> code;
    if (!ReadFileWords(path, code)) {
        std::cerr << "[VK] 无法读取 SPIR-V: " << path << std::endl;
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = code.size() * 4;
    ci.pCode = code.data();
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g->device, &ci, nullptr, &m) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateShaderModule 失败: " << path << std::endl;
        return VK_NULL_HANDLE;
    }
    return m;
}

// 全屏呈现管线（顶点：2D位置+UV；片元：采样+push constant）
bool CreateFullscreenPipeline(const std::string& vertPath, const std::string& fragPath,
                              VkDescriptorSetLayout setLayout, VkFormat colorFormat, uint32_t pushSize,
                              VkPipeline* outPipe, VkPipelineLayout* outLayout) {
    VkPipelineLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.setLayoutCount = 1;
    lci.pSetLayouts = &setLayout;
    VkPushConstantRange pcr{};
    if (pushSize > 0) {
        pcr.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset = 0;
        pcr.size = pushSize;
        lci.pushConstantRangeCount = 1;
        lci.pPushConstantRanges = &pcr;
    }
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(g->device, &lci, nullptr, &layout) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreatePipelineLayout 失败" << std::endl;
        return false;
    }
    VkShaderModule vm = MakeShaderModule(vertPath);
    VkShaderModule fm = MakeShaderModule(fragPath);
    if (vm == VK_NULL_HANDLE || fm == VK_NULL_HANDLE) {
        if (vm) vkDestroyShaderModule(g->device, vm, nullptr);
        if (fm) vkDestroyShaderModule(g->device, fm, nullptr);
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return false;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vm;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fm;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = 4 * sizeof(float);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[2]{};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[0].offset = 0;
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[1].offset = 8;
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 2;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.depthClampEnable = VK_FALSE;
    rs.rasterizerDiscardEnable = VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = VK_FALSE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_FALSE;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.logicOpEnable = VK_FALSE;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkPipelineRenderingCreateInfo rend{};
    rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend.colorAttachmentCount = 1;
    rend.pColorAttachmentFormats = &colorFormat;

    VkGraphicsPipelineCreateInfo gci{};
    gci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gci.pNext = &rend;
    gci.stageCount = 2;
    gci.pStages = stages;
    gci.pVertexInputState = &vi;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vp;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pDepthStencilState = nullptr;
    gci.pColorBlendState = &cb;
    gci.pDynamicState = &ds;
    gci.layout = layout;
    gci.renderPass = VK_NULL_HANDLE;
    gci.subpass = 0;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &gci, nullptr, &pipe);
    vkDestroyShaderModule(g->device, vm, nullptr);
    vkDestroyShaderModule(g->device, fm, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] 创建全屏管线失败: " << vertPath << " + " << fragPath << " (" << r << ")" << std::endl;
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return false;
    }
    *outPipe = pipe;
    *outLayout = layout;
    return true;
}
} // namespace

// 内部呈现管线
bool CreateInternalPipelines() {
    const std::string base = Paths::ResourcePath("shaders/");
    const std::string vs = base + "vertex/screen_quad.vert.spv";
    bool ok = true;
    ok &= CreateFullscreenPipeline(vs, base + "fragment/screen_quad.frag.spv", g->copyLayout, g->swapFormat, 0, &g->pipeCopy, &g->layoutCopy);
    ok &= CreateFullscreenPipeline(vs, base + "fragment/rt_display.frag.spv", g->displayLayout, g->swapFormat, 88, &g->pipeDisplay, &g->layoutDisplay);
    ok &= CreateFullscreenPipeline(vs, base + "fragment/rt_debug.frag.spv", g->debugLayout, g->swapFormat, 12, &g->pipeDebug, &g->layoutDebug);
    // 混合渲染先合成到RGBA16F线性HDR目标，再与路径追踪/光栅共用统一后处理呈现
    ok &= CreateFullscreenPipeline(vs, base + "fragment/hybrid_composite.frag.spv", g->hybridLayout, kHdrColorFormat, 8, &g->pipeHybrid, &g->layoutHybrid);
    return ok;
}

// 计算管线
ComputePipeline CreateComputePipeline(const char* layoutName, const char* spvPath) {
    ComputePipeline out{};
    if (!g || g->device == VK_NULL_HANDLE) return out;
    VkDescriptorSetLayout setLayout = LayoutByName(layoutName);
    if (setLayout == VK_NULL_HANDLE) {
        std::cerr << "[VK] 未知计算描述符布局: " << (layoutName ? layoutName : "null") << std::endl;
        return out;
    }
    VkShaderModule mod = MakeShaderModule(spvPath ? spvPath : "");
    if (mod == VK_NULL_HANDLE) return out;

    VkPipelineLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.setLayoutCount = 1;
    lci.pSetLayouts = &setLayout;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(g->device, &lci, nullptr, &layout) != VK_SUCCESS) {
        vkDestroyShaderModule(g->device, mod, nullptr);
        return out;
    }

    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = mod;
    ci.stage.pName = "main";
    ci.layout = layout;

    VkResult r = vkCreateComputePipelines(g->device, VK_NULL_HANDLE, 1, &ci, nullptr, &out.pipeline);
    vkDestroyShaderModule(g->device, mod, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateComputePipelines 失败: " << (spvPath ? spvPath : "null")
                  << " (" << r << ")" << std::endl;
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return ComputePipeline{};
    }
    out.layout = layout;
    out.setLayout = setLayout;
    return out;
}

void DestroyComputePipeline(ComputePipeline& pipe) {
    if (g && g->device != VK_NULL_HANDLE) {
        if (pipe.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(g->device, pipe.pipeline, nullptr);
        if (pipe.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(g->device, pipe.layout, nullptr);
    }
    pipe = ComputePipeline{};
}

// 模型管线
bool CreateModelPipeline(const std::string& vertSpv, const std::string& fragSpv, VkPipeline* outPipeline) {
    if (!g || g->device == VK_NULL_HANDLE || !outPipeline) return false;
    *outPipeline = VK_NULL_HANDLE;
    VkShaderModule vm = MakeShaderModule(vertSpv);
    VkShaderModule fm = MakeShaderModule(fragSpv);
    if (vm == VK_NULL_HANDLE || fm == VK_NULL_HANDLE) {
        if (vm) vkDestroyShaderModule(g->device, vm, nullptr);
        if (fm) vkDestroyShaderModule(g->device, fm, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vm;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fm;
    stages[1].pName = "main";

    // Vertex: Position(0), Normal(1), Tangent(3), emitColor(4), TexCoords(2), Joints(5), Weights(6)
    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(float) * 22;   // 88字节（含4骨骼索引+4权重）
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[7]{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};    // Position
    attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};   // Normal
    attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 48};      // TexCoords
    attrs[3] = {3, 0, VK_FORMAT_R32G32B32_SFLOAT, 24};   // Tangent
    attrs[4] = {4, 0, VK_FORMAT_R32G32B32_SFLOAT, 36};   // emitColor
    attrs[5] = {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 56}; // 骨骼索引（float存整数）
    attrs[6] = {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 72}; // 骨骼权重

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 7;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.depthClampEnable = VK_FALSE;
    rs.rasterizerDiscardEnable = VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = VK_FALSE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo dss{};
    dss.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS;
    dss.depthBoundsTestEnable = VK_FALSE;
    dss.stencilTestEnable = VK_FALSE;
    dss.minDepthBounds = 0.0f;
    dss.maxDepthBounds = 1.0f;

    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.logicOpEnable = VK_FALSE;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkFormat colorFmt = kHdrColorFormat;
    VkFormat depthFmt = VK_FORMAT_D32_SFLOAT;
    VkPipelineRenderingCreateInfo rend{};
    rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend.colorAttachmentCount = 1;
    rend.pColorAttachmentFormats = &colorFmt;
    rend.depthAttachmentFormat = depthFmt;

    VkGraphicsPipelineCreateInfo gci{};
    gci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gci.pNext = &rend;
    gci.stageCount = 2;
    gci.pStages = stages;
    gci.pVertexInputState = &vi;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vp;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pDepthStencilState = &dss;
    gci.pColorBlendState = &cb;
    gci.pDynamicState = &ds;
    gci.layout = g->modelPipeLayout;
    gci.renderPass = VK_NULL_HANDLE;
    gci.subpass = 0;

    VkResult r = vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &gci, nullptr, outPipeline);
    vkDestroyShaderModule(g->device, vm, nullptr);
    vkDestroyShaderModule(g->device, fm, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] 创建模型管线失败: " << vertSpv << " + " << fragSpv << " (" << r << ")" << std::endl;
        *outPipeline = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

VkDescriptorSetLayout ModelUniformSetLayout() { return g ? g->modelUboLayout : VK_NULL_HANDLE; }
VkDescriptorSetLayout ModelTextureSetLayout() { return g ? g->modelTexLayout : VK_NULL_HANDLE; }
VkSampler LinearRepeatSampler() { return g ? g->samplerLinearRepeat : VK_NULL_HANDLE; }
VkSampler LinearClampSampler() { return g ? g->samplerLinearClamp : VK_NULL_HANDLE; }
VkSampler NearestClampSampler() { return g ? g->samplerNearestClamp : VK_NULL_HANDLE; }

} // namespace Cubewright::VK
