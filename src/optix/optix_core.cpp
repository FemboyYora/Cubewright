// optix_core/src/optix_core.cpp
// ---------------------------------------------------------------------------
// Cubewright OptiX 内核 host 侧实现。
// OptiX context / pipeline / SBT / GAS、CUDA 资源、纹理对象、LaunchParams 更新，
// 以及 cubewright_optix.h 导出的全部 C ABI 函数。
// 只依赖 CUDA driver/runtime + OptiX host API（header-only 动态加载 nvoptix.dll）。
// ---------------------------------------------------------------------------
#define CWO_BUILD_DLL
#include "cubewright_optix.h"

#include <optix.h>
#include <optix_stubs.h>
#include <optix_function_table_definition.h>
#include <optix_stack_size.h>

#include <cuda.h>
#include <cuda_runtime.h>
#include <cuda_gl_interop.h>

#include "generated_ptx.h"

#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <chrono>

// 与设备侧 LaunchParams 逐字段镜像（按字节 cudaMemcpyToSymbol）。
struct HostLaunchParams {
    float3 camPos, camRight, camUp, camFront;
    float  tanHalfFovY, aspect, tMax;
    float4* accum;
    float4* guideNormalDepth;
    float4* guideAlbedo;
    float4* hdrOut;
    cudaTextureObject_t* textures;
    int    textureLayerCount;
    const float4* triangles;
    const float4* normals;
    const float2* uvs;
    const unsigned int* triMaterial;
    int    triCount;
    const void* materials;
    int    materialCount;
    const void* lights;
    int    lightCount;
    int    sampleIndex, samplesPerFrame, maxDepth;
    int    enableDirectLighting, enableRR, rrStartDepth;
    float  neeProbability;
    float3 envSky, envGround;
    int    width, height;
    OptixTraversableHandle rootHandle;
    int    writeGuide;
    float4* hybridOut;
    int    hybridAoSamples;
    float  hybridAoRadius;
};

// PTX 字符串（由 build 脚本生成到 generated_ptx.h）
extern const char* gPTX;

namespace {

struct CoreState {
    bool initialized = false;
    CUcontext cudaContext = nullptr;
    CUstream  stream = nullptr;
    OptixDeviceContext optixContext = nullptr;

    OptixModule module = nullptr;
    OptixProgramGroup raygenPG{}, missPG{}, hitPG{}, shadowMissPG{}, shadowHitPG{};
    OptixProgramGroup hybridRaygenPG{}; // 单次光线追踪（混合渲染）raygen
    OptixPipeline pipeline = nullptr;
    OptixPipelineCompileOptions pipelineCompileOptions{};
    OptixShaderBindingTable sbt{};

    // GAS
    OptixTraversableHandle gasHandle = 0;
    CUdeviceptr dGasBuffer = 0;

    // 几何缓冲（float4 tri / float2 uv / uint matIndex），外加 GAS 顶点缓冲
    CUdeviceptr dTriangles = 0;   // 供 closesthit 算法线（v0,e1,e2）
    CUdeviceptr dNormals = 0;     // 每角点平滑顶点法线（插值用，消除平面网格感）
    CUdeviceptr dUVs = 0;
    CUdeviceptr dTriMaterial = 0;
    CUdeviceptr dGasVertices = 0; // float3 顶点（供 GAS 构建）
    size_t triCount = 0;

    // 材质 / 灯光
    CUdeviceptr dMaterials = 0;
    CUdeviceptr dLights = 0;
    size_t materialCount = 0;
    size_t lightCount = 0;

    // 纹理：每层一个 2D array + texture object，object 句柄数组放设备内存
    std::vector<cudaArray_t> texArrays;
    std::vector<cudaTextureObject_t> texObjects;
    CUdeviceptr dTexObjects = 0;
    int texLayerSize = 0, texLayerCount = 0;

    // 输出
    CUdeviceptr dAccum = 0, dGuideND = 0, dGuideAlb = 0;
    std::vector<float> hAccum, hGuideND, hGuideAlb;
    int outWidth = 0, outHeight = 0;

    // OptiX AI Denoiser（GPU 侧，AOV 模型 + albedo/normal guide）
    OptixDenoiser denoiser = nullptr;
    CUdeviceptr dDenoiseState = 0;
    CUdeviceptr dDenoiseScratch = 0;
    CUdeviceptr dDenoiseIntensity = 0;
    CUdeviceptr dHDRInput = 0;       // accum 归一化后的 RGB float4
    CUdeviceptr dDenoisedOut = 0;    // 降噪输出 RGB float4
    size_t denoiseStateSize = 0, denoiseScratchSize = 0;
    CUfunction normalizeKernel = nullptr;  // 从 OptiX module 取出的 normalize kernel
    int denoiseW = 0, denoiseH = 0;

    // SBT host 记录与设备缓冲（record 必须 16 字节对齐，空 record 也要占满）
    struct alignas(16) RaygenSBT { OptixTraversableHandle handle; HostLaunchParams* params; } rgSBT{};
    struct alignas(16) EmptySBT { char pad[16]; } msSBT[2] = {};
    struct alignas(16) HitSBT { OptixTraversableHandle handle; unsigned int materialIndex; char pad[4]; } hitSBT[2] = {};
    CUdeviceptr dRgSBT = 0, dMsSBT = 0, dHitSBT = 0;
    RaygenSBT hybridRgSBT{};  // hybrid raygen 的 SBT 记录（同一 params 指针，独立 PG header）
    CUdeviceptr dHybridRgSBT = 0;
    CUdeviceptr dHybridOut = 0;  // 混合渲染输出缓冲（阴影/AO 因子）
    CUdeviceptr dHybridLights = 0; // 混合渲染独立灯光缓冲（不与 pathtrace 共用，避免切管线时互相释放）
    std::vector<float> hHybrid;  // host 回退缓冲
    int hybridW = 0, hybridH = 0; // hybrid 独立尺寸（绝不共用 outWidth/outHeight，否则切管线时 pathtrace 缓冲误判为已就绪而越界）

    // LaunchParams 设备缓冲（每帧 cudaMemcpy 更新）
    CUdeviceptr dParams = 0;

    // CUDA-GL interop（PBO）：注册后 OptiX 直接写 PBO 映射的 device 指针，免 D2H
    cudaGraphicsResource_t glBufferResource = nullptr;
    CUdeviceptr dMappedPBO = 0;
    size_t mappedPBOBytes = 0;
    bool pboMapped = false;
    bool lastFrameUsedPBO = false;  // 本帧结果是否真的落在 PBO 中（供 get_accum 决定取回路径）

    uint32_t sampleCount = 0;
    double lastMs = 0.0;
    CWO_Stats stats{};
    std::string lastError;
};

CoreState g;

const char* cudaErrName(CUresult r) {
    const char* n = nullptr;
    cuGetErrorName(r, &n);
    return n ? n : "CUDA_ERROR";
}

bool SetCudaErr(CUresult r, const char* what) {
    if (r != CUDA_SUCCESS) {
        g.lastError = std::string(what) + ": " + cudaErrName(r);
        return false;
    }
    return true;
}

bool SetOptixErr(OptixResult r, const char* what) {
    if (r != OPTIX_SUCCESS) {
        g.lastError = std::string(what) + ": " + optixGetErrorString(r);
        return false;
    }
    return true;
}

// 只释放场景相关缓冲（几何/材质/GAS）。场景切换/几何重建时调用。
// 注意1：绝不能在这里释放输出缓冲 dAccum/dGuideND/dGuideAlb —— 那三块由尺寸变化
// 或 shutdown 单独管理。若在此释放但保留 outWidth/outHeight，下一帧 render 会
// 误判"尺寸未变"而跳过重建，用悬空指针导致 CUDA_ERROR_ILLEGAL_ADDRESS。
// 注意2：绝不能在这里释放 dLights / 清零 lightCount —— 灯光由 cwo_upload_lights
// 单独管理，且主工程用 hash 检测、仅在灯光数据变化时上传。异步场景快照重建会
// 调用本函数（上传新几何），若顺带清掉灯光，而后 hash 未变不再重传，lightCount
// 就永久停在 0 —— 表现为光源预制体"头 1 秒发光、之后全部熄灭"。
void FreeGeometryBuffers() {
    if (g.dTriangles)    cuMemFree(g.dTriangles),    g.dTriangles = 0;
    if (g.dNormals)      cuMemFree(g.dNormals),      g.dNormals = 0;
    if (g.dUVs)          cuMemFree(g.dUVs),          g.dUVs = 0;
    if (g.dTriMaterial)  cuMemFree(g.dTriMaterial),  g.dTriMaterial = 0;
    if (g.dGasVertices)  cuMemFree(g.dGasVertices),  g.dGasVertices = 0;
    if (g.dMaterials)    cuMemFree(g.dMaterials),    g.dMaterials = 0;
    if (g.dGasBuffer)    cuMemFree(g.dGasBuffer),    g.dGasBuffer = 0;
    g.triCount = g.materialCount = 0;
    g.gasHandle = 0;
    // dLights / lightCount 不在此释放，保持与几何生命周期解耦。
}

// 释放输出缓冲，并清零尺寸标记，保证下次 render 必然重建。
void FreeOutputBuffers() {
    if (g.dAccum)    cuMemFree(g.dAccum),    g.dAccum = 0;
    if (g.dGuideND)  cuMemFree(g.dGuideND),  g.dGuideND = 0;
    if (g.dGuideAlb) cuMemFree(g.dGuideAlb), g.dGuideAlb = 0;
    if (g.dHDRInput)   cuMemFree(g.dHDRInput),   g.dHDRInput = 0;
    if (g.dDenoisedOut) cuMemFree(g.dDenoisedOut), g.dDenoisedOut = 0;
    g.outWidth = 0;
    g.outHeight = 0;
    g.denoiseW = g.denoiseH = 0;
    g.hAccum.clear();
    g.hGuideND.clear();
    g.hGuideAlb.clear();
}

// 兼容旧调用点：完整释放（shutdown 用）。
void FreeGeometryAndOutputs() {
    FreeGeometryBuffers();
    FreeOutputBuffers();
}

// 确保 denoiser 在给定尺寸下已配置好（尺寸变化时重新 setup）。
bool EnsureDenoiseResources(int width, int height) {
    if (!g.denoiser) return false;
    if (g.denoiseW == width && g.denoiseH == height) return true;

    // 释放旧缓冲（dHDRInput 由 render 统一管理，这里不碰）
    if (g.dDenoisedOut) cuMemFree(g.dDenoisedOut), g.dDenoisedOut = 0;
    if (g.dDenoiseState) cuMemFree(g.dDenoiseState), g.dDenoiseState = 0;
    if (g.dDenoiseScratch) cuMemFree(g.dDenoiseScratch), g.dDenoiseScratch = 0;
    if (g.dDenoiseIntensity) cuMemFree(g.dDenoiseIntensity), g.dDenoiseIntensity = 0;

    OptixDenoiserSizes sizes{};
    if (!SetOptixErr(optixDenoiserComputeMemoryResources(g.denoiser, width, height, &sizes),
                     "denoiserComputeMemoryResources")) return false;

    g.denoiseStateSize = sizes.stateSizeInBytes;
    g.denoiseScratchSize = sizes.withoutOverlapScratchSizeInBytes;
    cuMemAlloc(&g.dDenoisedOut, sizeof(float4) * width * height);
    cuMemAlloc(&g.dDenoiseState, g.denoiseStateSize);
    cuMemAlloc(&g.dDenoiseScratch, g.denoiseScratchSize);
    cuMemAlloc(&g.dDenoiseIntensity, sizeof(float)); // intensity 标量

    if (!SetOptixErr(optixDenoiserSetup(g.denoiser, g.stream, width, height,
                                        g.dDenoiseState, g.denoiseStateSize,
                                        g.dDenoiseScratch, g.denoiseScratchSize),
                     "denoiserSetup")) return false;
    g.denoiseW = width;
    g.denoiseH = height;
    return true;
}

bool CreatePipeline() {
    OptixModuleCompileOptions mc{};
    mc.maxRegisterCount = OPTIX_COMPILE_DEFAULT_MAX_REGISTER_COUNT;
    mc.optLevel = OPTIX_COMPILE_OPTIMIZATION_DEFAULT;
    mc.debugLevel = OPTIX_COMPILE_DEBUG_LEVEL_NONE;

    g.pipelineCompileOptions = {};
    g.pipelineCompileOptions.traversableGraphFlags = OPTIX_TRAVERSABLE_GRAPH_FLAG_ALLOW_SINGLE_GAS;
    g.pipelineCompileOptions.numPayloadValues = 8;
    g.pipelineCompileOptions.numAttributeValues = 0;
    g.pipelineCompileOptions.exceptionFlags = OPTIX_EXCEPTION_FLAG_STACK_OVERFLOW |
                                              OPTIX_EXCEPTION_FLAG_TRACE_DEPTH |
                                              OPTIX_EXCEPTION_FLAG_USER;
    g.pipelineCompileOptions.pipelineLaunchParamsVariableName = "gParams";

    char log[8192]; size_t logSize = sizeof(log);
    if (!SetOptixErr(optixModuleCreate(g.optixContext, &mc, &g.pipelineCompileOptions,
                        gPTX, strlen(gPTX), log, &logSize, &g.module), "moduleCreate")) {
        g.lastError += std::string(" | ") + log;
        return false;
    }

    OptixProgramGroupOptions pgOptions{};
    OptixProgramGroupDesc desc[6] = {};
    desc[0].kind = OPTIX_PROGRAM_GROUP_KIND_RAYGEN;
    desc[0].raygen.module = g.module;
    desc[0].raygen.entryFunctionName = "__raygen__pathtrace";
    desc[5].kind = OPTIX_PROGRAM_GROUP_KIND_RAYGEN;
    desc[5].raygen.module = g.module;
    desc[5].raygen.entryFunctionName = "__raygen__hybrid";
    desc[1].kind = OPTIX_PROGRAM_GROUP_KIND_MISS;
    desc[1].miss.module = g.module;
    desc[1].miss.entryFunctionName = "__miss__pathtrace";
    desc[2].kind = OPTIX_PROGRAM_GROUP_KIND_HITGROUP;
    desc[2].hitgroup.moduleCH = g.module; desc[2].hitgroup.entryFunctionNameCH = "__closesthit__pathtrace";
    desc[2].hitgroup.moduleAH = g.module; desc[2].hitgroup.entryFunctionNameAH = "__anyhit__pathtrace";
    desc[3].kind = OPTIX_PROGRAM_GROUP_KIND_MISS;
    desc[3].miss.module = g.module;
    desc[3].miss.entryFunctionName = "__miss__shadow";
    desc[4].kind = OPTIX_PROGRAM_GROUP_KIND_HITGROUP;
    desc[4].hitgroup.moduleCH = g.module; desc[4].hitgroup.entryFunctionNameCH = "__closesthit__shadow";
    desc[4].hitgroup.moduleAH = g.module; desc[4].hitgroup.entryFunctionNameAH = "__anyhit__shadow";

    OptixProgramGroup groups[6] = {};
    logSize = sizeof(log);
    if (!SetOptixErr(optixProgramGroupCreate(g.optixContext, desc, 6, &pgOptions,
                        log, &logSize, groups), "programGroupCreate")) {
        g.lastError += std::string(" | ") + log;
        return false;
    }
    g.raygenPG = groups[0]; g.missPG = groups[1]; g.hitPG = groups[2];
    g.shadowMissPG = groups[3]; g.shadowHitPG = groups[4]; g.hybridRaygenPG = groups[5];

    OptixPipelineLinkOptions linkOptions{};
    linkOptions.maxTraceDepth = 1;

    OptixProgramGroup pgs[] = { g.raygenPG, g.missPG, g.hitPG, g.shadowMissPG, g.shadowHitPG, g.hybridRaygenPG };
    logSize = sizeof(log);
    if (!SetOptixErr(optixPipelineCreate(g.optixContext, &g.pipelineCompileOptions, &linkOptions,
                        pgs, 6, log, &logSize, &g.pipeline), "pipelineCreate")) {
        g.lastError += std::string(" | ") + log;
        return false;
    }

    // 栈大小（官方 optixUtil 工具）
    OptixStackSizes stackSizes{};
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.raygenPG, &stackSizes, g.pipeline), "accumStack-rg")) return false;
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.missPG, &stackSizes, g.pipeline), "accumStack-ms")) return false;
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.hitPG, &stackSizes, g.pipeline), "accumStack-hit")) return false;
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.shadowMissPG, &stackSizes, g.pipeline), "accumStack-sms")) return false;
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.shadowHitPG, &stackSizes, g.pipeline), "accumStack-sht")) return false;
    if (!SetOptixErr(optixUtilAccumulateStackSizes(g.hybridRaygenPG, &stackSizes, g.pipeline), "accumStack-hybrid")) return false;

    uint32_t directCallStackFromTraversal, directCallStackFromState, continuationStack;
    if (!SetOptixErr(optixUtilComputeStackSizes(&stackSizes, 1, 0, 0,
                        &directCallStackFromTraversal, &directCallStackFromState,
                        &continuationStack), "computeStack")) return false;
    if (!SetOptixErr(optixPipelineSetStackSize(g.pipeline, directCallStackFromTraversal,
                        directCallStackFromState, continuationStack, 1), "setStack")) return false;

    // SBT：raygen(1) / miss(2) / hitgroup(2)
    g.rgSBT.handle = 0;
    g.rgSBT.params = nullptr;
    cuMemAlloc(&g.dParams, sizeof(HostLaunchParams));
    cuMemAlloc(&g.dRgSBT, sizeof(g.rgSBT));
    cuMemcpyHtoD(g.dRgSBT, &g.rgSBT, sizeof(g.rgSBT));

    cuMemAlloc(&g.dMsSBT, sizeof(g.msSBT));
    cuMemcpyHtoD(g.dMsSBT, g.msSBT, sizeof(g.msSBT));

    g.hitSBT[0].handle = 0; g.hitSBT[0].materialIndex = 0;
    g.hitSBT[1].handle = 0; g.hitSBT[1].materialIndex = 0;
    cuMemAlloc(&g.dHitSBT, sizeof(g.hitSBT));
    cuMemcpyHtoD(g.dHitSBT, g.hitSBT, sizeof(g.hitSBT));

    // SBT record header 打包（optixSbtRecordPackHeader 覆盖前 8 字节）
    optixSbtRecordPackHeader(g.raygenPG, &g.rgSBT);
    cuMemcpyHtoD(g.dRgSBT, &g.rgSBT, sizeof(g.rgSBT));
    // hybrid raygen：独立 SBT 记录（同一 params 指针），miss/hit 复用上面的 dMsSBT/dHitSBT
    g.hybridRgSBT.handle = 0; g.hybridRgSBT.params = reinterpret_cast<HostLaunchParams*>(g.dParams);
    optixSbtRecordPackHeader(g.hybridRaygenPG, &g.hybridRgSBT);
    cuMemAlloc(&g.dHybridRgSBT, sizeof(g.hybridRgSBT));
    cuMemcpyHtoD(g.dHybridRgSBT, &g.hybridRgSBT, sizeof(g.hybridRgSBT));
    optixSbtRecordPackHeader(g.missPG, &g.msSBT[0]);
    optixSbtRecordPackHeader(g.shadowMissPG, &g.msSBT[1]);
    cuMemcpyHtoD(g.dMsSBT, g.msSBT, sizeof(g.msSBT));
    optixSbtRecordPackHeader(g.hitPG, &g.hitSBT[0]);
    optixSbtRecordPackHeader(g.shadowHitPG, &g.hitSBT[1]);
    cuMemcpyHtoD(g.dHitSBT, g.hitSBT, sizeof(g.hitSBT));

    g.sbt.raygenRecord = g.dRgSBT;
    g.sbt.missRecordBase = g.dMsSBT;
    g.sbt.missRecordStrideInBytes = sizeof(CoreState::EmptySBT);
    g.sbt.missRecordCount = 2;
    g.sbt.hitgroupRecordBase = g.dHitSBT;
    g.sbt.hitgroupRecordStrideInBytes = sizeof(CoreState::HitSBT);
    g.sbt.hitgroupRecordCount = 2;

    // 创建 OptiX AI Denoiser：AOV 模型，启用 albedo + normal guide（世界空间，匹配现有引导图）
    OptixDenoiserOptions dOpts{};
    dOpts.guideAlbedo = 1;
    dOpts.guideNormal = 1;
    if (!SetOptixErr(optixDenoiserCreate(g.optixContext, OPTIX_DENOISER_MODEL_KIND_AOV,
                                         &dOpts, &g.denoiser), "denoiserCreate")) return false;
    // 归一化在 raygen 内直接输出到 hdrOut，无需额外 kernel。

    return true;
}

} // namespace

extern "C" {

int32_t cwo_get_api_version(void) { return CWO_API_VERSION; }
int32_t cwo_is_ready(void) { return g.initialized ? 1 : 0; }
const char* cwo_last_error(void) { return g.lastError.c_str(); }

int32_t cwo_init(void) {
    if (g.initialized) return 1;

    OptixResult orv = optixInit();
    if (orv != OPTIX_SUCCESS) { g.lastError = optixGetErrorString(orv); return 0; }

    if (!SetCudaErr(cuInit(0), "cuInit")) return 0;
    CUdevice device = 0;
    if (!SetCudaErr(cuDeviceGet(&device, 0), "cuDeviceGet")) return 0;
    if (!SetCudaErr(cuCtxCreate(&g.cudaContext, 0, device), "cuCtxCreate")) return 0;
    if (!SetCudaErr(cuStreamCreate(&g.stream, CU_STREAM_DEFAULT), "cuStreamCreate")) return 0;
    if (!SetOptixErr(optixDeviceContextCreate(g.cudaContext, nullptr, &g.optixContext),
                     "deviceContextCreate")) return 0;

    if (!CreatePipeline()) return 0;

    g.initialized = true;
    g.lastError.clear();
    std::strncpy(g.stats.backend, "OptiX RT Core", sizeof(g.stats.backend) - 1);
    return 1;
}

void cwo_shutdown(void) {
    if (!g.initialized) return;
    FreeGeometryAndOutputs();
    if (g.glBufferResource) {
        cudaGraphicsUnregisterResource(g.glBufferResource);
        g.glBufferResource = nullptr;
        g.pboMapped = false;
    }
    if (g.dDenoiseState) { cuMemFree(g.dDenoiseState); g.dDenoiseState = 0; }
    if (g.dDenoiseScratch) { cuMemFree(g.dDenoiseScratch); g.dDenoiseScratch = 0; }
    if (g.dDenoiseIntensity) { cuMemFree(g.dDenoiseIntensity); g.dDenoiseIntensity = 0; }
    if (g.dDenoisedOut) { cuMemFree(g.dDenoisedOut); g.dDenoisedOut = 0; }
    if (g.denoiser) { optixDenoiserDestroy(g.denoiser); g.denoiser = nullptr; }
    for (auto* a : g.texArrays) if (a) cudaFreeArray(a);
    g.texArrays.clear();
    for (auto t : g.texObjects) if (t) cudaDestroyTextureObject(t);
    g.texObjects.clear();
    if (g.dTexObjects) { cuMemFree(g.dTexObjects); g.dTexObjects = 0; }
    if (g.dRgSBT) { cuMemFree(g.dRgSBT); g.dRgSBT = 0; }
    if (g.dHybridRgSBT) { cuMemFree(g.dHybridRgSBT); g.dHybridRgSBT = 0; }
    if (g.dHybridOut) { cuMemFree(g.dHybridOut); g.dHybridOut = 0; }
    if (g.dHybridLights) { cuMemFree(g.dHybridLights); g.dHybridLights = 0; }
    if (g.dMsSBT) { cuMemFree(g.dMsSBT); g.dMsSBT = 0; }
    if (g.dHitSBT) { cuMemFree(g.dHitSBT); g.dHitSBT = 0; }
    if (g.dParams) { cuMemFree(g.dParams); g.dParams = 0; }
    if (g.pipeline) { optixPipelineDestroy(g.pipeline); g.pipeline = nullptr; }
    if (g.raygenPG) { optixProgramGroupDestroy(g.raygenPG); g.raygenPG = nullptr; }
    if (g.hybridRaygenPG) { optixProgramGroupDestroy(g.hybridRaygenPG); g.hybridRaygenPG = nullptr; }
    if (g.missPG) { optixProgramGroupDestroy(g.missPG); g.missPG = nullptr; }
    if (g.hitPG) { optixProgramGroupDestroy(g.hitPG); g.hitPG = nullptr; }
    if (g.shadowMissPG) { optixProgramGroupDestroy(g.shadowMissPG); g.shadowMissPG = nullptr; }
    if (g.shadowHitPG) { optixProgramGroupDestroy(g.shadowHitPG); g.shadowHitPG = nullptr; }
    if (g.module) { optixModuleDestroy(g.module); g.module = nullptr; }
    if (g.optixContext) { optixDeviceContextDestroy(g.optixContext); g.optixContext = nullptr; }
    if (g.stream) { cuStreamDestroy(g.stream); g.stream = nullptr; }
    if (g.cudaContext) { cuCtxDestroy(g.cudaContext); g.cudaContext = nullptr; }
    g.initialized = false;
    g.sampleCount = 0;
}

// ---- 场景上传 ----
int32_t cwo_upload_geometry(const float* tris, uint32_t triVec4Count,
                            const float* uvs, uint32_t uvVec2Count) {
    if (!g.initialized) return 0;
    if (!tris || triVec4Count == 0) { g.lastError = "empty geometry"; return 0; }
    if (triVec4Count % 3 != 0) { g.lastError = "triVec4Count not divisible by 3"; return 0; }

    const size_t triCount = triVec4Count / 3;
    FreeGeometryBuffers();   // 场景切换：只释放几何，输出缓冲保持不变

    // 1. 拷贝 (v0,e1,e2) 供设备侧算法线
    const size_t triBytes = sizeof(float) * 4 * triVec4Count;
    if (!SetCudaErr(cuMemAlloc(&g.dTriangles, triBytes), "alloc triangles")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dTriangles, tris, triBytes), "copy triangles")) return 0;

    // 2. UV
    if (uvs && uvVec2Count >= triCount * 3) {
        const size_t uvBytes = sizeof(float) * 2 * (triCount * 3);
        if (!SetCudaErr(cuMemAlloc(&g.dUVs, uvBytes), "alloc uvs")) return 0;
        if (!SetCudaErr(cuMemcpyHtoD(g.dUVs, uvs, uvBytes), "copy uvs")) return 0;
    } else {
        // 无 UV 时提供全 0
        std::vector<float2> zeros(triCount * 3);
        const size_t uvBytes = sizeof(float2) * zeros.size();
        cuMemAlloc(&g.dUVs, uvBytes);
        cuMemcpyHtoD(g.dUVs, zeros.data(), uvBytes);
    }

    // 3. 每三角形材质索引：从 e1.w 的位模式还原（与 GLSL floatBitsToUint 一致）
    std::vector<unsigned int> matIdx(triCount);
    unsigned int maxMat = 0;
    for (size_t i = 0; i < triCount; ++i) {
        float e1w = tris[(i * 3 + 1) * 4 + 3];
        unsigned int bits;
        std::memcpy(&bits, &e1w, sizeof(bits));
        matIdx[i] = bits;
        if (bits > maxMat) maxMat = bits;
    }
    const size_t matBytes = sizeof(unsigned int) * triCount;
    if (!SetCudaErr(cuMemAlloc(&g.dTriMaterial, matBytes), "alloc triMaterial")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dTriMaterial, matIdx.data(), matBytes), "copy triMaterial")) return 0;

    // 4. 还原 float3 顶点 (v0, v0+e1, v0+e2) 供 GAS 构建
    //    扫描 NaN/Inf 并夹到有限范围，防止无效 AABB 导致硬件遍历非法访问。
    std::vector<float3> verts(triCount * 3);
    size_t badVerts = 0;
    auto sanitize = [&badVerts](float v) -> float {
        if (!std::isfinite(v)) { ++badVerts; return 0.0f; }
        if (v > 1e6f) { ++badVerts; return 1e6f; }
        if (v < -1e6f) { ++badVerts; return -1e6f; }
        return v;
    };
    for (size_t i = 0; i < triCount; ++i) {
        const float* t0 = tris + (i * 3 + 0) * 4;
        const float* t1 = tris + (i * 3 + 1) * 4;
        const float* t2 = tris + (i * 3 + 2) * 4;
        verts[i * 3 + 0] = make_float3(sanitize(t0[0]), sanitize(t0[1]), sanitize(t0[2]));
        verts[i * 3 + 1] = make_float3(sanitize(t0[0]+t1[0]), sanitize(t0[1]+t1[1]), sanitize(t0[2]+t1[2]));
        verts[i * 3 + 2] = make_float3(sanitize(t0[0]+t2[0]), sanitize(t0[1]+t2[1]), sanitize(t0[2]+t2[2]));
    }
    if (badVerts) std::fprintf(stderr, "[OptiX] sanitized %zu bad vertices\n", badVerts);
    const size_t vertBytes = sizeof(float3) * verts.size();
    if (!SetCudaErr(cuMemAlloc(&g.dGasVertices, vertBytes), "alloc gas verts")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dGasVertices, verts.data(), vertBytes), "copy gas verts")) return 0;

    // 5. 构建 GAS
    OptixBuildInput bi{};
    bi.type = OPTIX_BUILD_INPUT_TYPE_TRIANGLES;
    bi.triangleArray.vertexFormat = OPTIX_VERTEX_FORMAT_FLOAT3;
    bi.triangleArray.vertexStrideInBytes = sizeof(float3);
    bi.triangleArray.numVertices = static_cast<unsigned>(verts.size());
    bi.triangleArray.vertexBuffers = &g.dGasVertices;

    unsigned int flags = OPTIX_GEOMETRY_FLAG_NONE; // 需要 anyhit 做 alpha 裁剪
    bi.triangleArray.flags = &flags;
    bi.triangleArray.numSbtRecords = 1;

    OptixAccelBuildOptions accelOptions{};
    accelOptions.buildFlags = OPTIX_BUILD_FLAG_NONE;
    accelOptions.operation = OPTIX_BUILD_OPERATION_BUILD;

    OptixAccelBufferSizes sizes{};
    if (!SetOptixErr(optixAccelComputeMemoryUsage(g.optixContext, &accelOptions, &bi, 1, &sizes),
                     "accelComputeMemoryUsage")) return 0;

    CUdeviceptr dTemp = 0;
    cuMemAlloc(&dTemp, sizes.tempSizeInBytes);
    cuMemAlloc(&g.dGasBuffer, sizes.outputSizeInBytes);
    if (!SetOptixErr(optixAccelBuild(g.optixContext, g.stream, &accelOptions, &bi, 1,
                    dTemp, sizes.tempSizeInBytes, g.dGasBuffer, sizes.outputSizeInBytes,
                    &g.gasHandle, nullptr, 0), "accelBuild")) {
        cuStreamSynchronize(g.stream);
        cuMemFree(dTemp);
        return 0;
    }
    // 必须等 GAS 构建完成再释放临时缓冲；否则异步 build 访问已释放内存导致非法地址。
    if (!SetCudaErr(cuStreamSynchronize(g.stream), "sync after accelBuild")) {
        cuMemFree(dTemp);
        return 0;
    }
    cuMemFree(dTemp);

    g.triCount = triCount;
    g.sampleCount = 0;
    return 1;
}

int32_t cwo_upload_normals(const float* normals, uint32_t normalVec4Count) {
    if (!g.initialized) return 0;
    // 与几何分离上传：先释放旧的，再分配新的。数量应与 triVec4Count 一致
    // （每三角形 3 个 vec4），不一致时本函数失败，shader 会退化为几何面法线。
    if (g.dNormals) { cuMemFree(g.dNormals); g.dNormals = 0; }
    if (!normals || normalVec4Count == 0) {
        g.sampleCount = 0;
        return 1;  // 允许清空法线（退回几何法线）
    }
    const size_t bytes = sizeof(float4) * size_t(normalVec4Count);
    if (!SetCudaErr(cuMemAlloc(&g.dNormals, bytes), "alloc normals")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dNormals, normals, bytes), "copy normals")) return 0;
    g.sampleCount = 0;
    return 1;
}

int32_t cwo_upload_materials(const CWO_Material* mats, uint32_t count) {
    if (!g.initialized || !mats || count == 0) return 0;
    if (g.dMaterials) cuMemFree(g.dMaterials);
    const size_t bytes = sizeof(CWO_Material) * count;
    if (!SetCudaErr(cuMemAlloc(&g.dMaterials, bytes), "alloc materials")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dMaterials, mats, bytes), "copy materials")) return 0;
    g.materialCount = count;
    g.sampleCount = 0;
    return 1;
}

int32_t cwo_upload_lights(const CWO_Light* lights, uint32_t count) {
    if (!g.initialized) return 0;
    if (g.dLights) { cuMemFree(g.dLights); g.dLights = 0; }
    g.lightCount = count;
    if (lights && count > 0) {
        const size_t bytes = sizeof(CWO_Light) * count;
        if (!SetCudaErr(cuMemAlloc(&g.dLights, bytes), "alloc lights")) return 0;
        if (!SetCudaErr(cuMemcpyHtoD(g.dLights, lights, bytes), "copy lights")) return 0;
    }
    g.sampleCount = 0;
    return 1;
}

int32_t cwo_upload_textures(const uint8_t* rgba, uint32_t layerSize, uint32_t layerCount) {
    if (!g.initialized || !rgba || layerSize == 0 || layerCount == 0) return 0;

    // 清理旧的
    for (auto* a : g.texArrays) if (a) cudaFreeArray(a);
    g.texArrays.clear();
    for (auto t : g.texObjects) if (t) cudaDestroyTextureObject(t);
    g.texObjects.clear();
    if (g.dTexObjects) { cuMemFree(g.dTexObjects); g.dTexObjects = 0; }

    cudaChannelFormatDesc channelDesc = cudaCreateChannelDesc(8, 8, 8, 8, cudaChannelFormatKindUnsigned);
    cudaTextureDesc texDesc = {};
    texDesc.addressMode[0] = cudaAddressModeWrap;
    texDesc.addressMode[1] = cudaAddressModeWrap;
    texDesc.filterMode = cudaFilterModeLinear;
    texDesc.readMode = cudaReadModeNormalizedFloat;
    texDesc.normalizedCoords = 1;

    const size_t layerBytes = size_t(layerSize) * layerSize * 4;
    g.texArrays.resize(layerCount);
    g.texObjects.resize(layerCount);
    for (uint32_t i = 0; i < layerCount; ++i) {
        cudaArray_t arr = nullptr;
        cudaError_t ce = cudaMallocArray(&arr, &channelDesc, layerSize, layerSize, 0);
        if (ce != cudaSuccess) { g.lastError = std::string("cudaMallocArray: ") + cudaGetErrorString(ce); return 0; }
        g.texArrays[i] = arr;
        ce = cudaMemcpy2DToArray(arr, 0, 0, rgba + size_t(i) * layerBytes,
                                 layerSize * 4, layerSize * 4, layerSize, cudaMemcpyHostToDevice);
        if (ce != cudaSuccess) { g.lastError = std::string("cudaMemcpy2DToArray: ") + cudaGetErrorString(ce); return 0; }

        cudaResourceDesc resDesc = {};
        resDesc.resType = cudaResourceTypeArray;
        resDesc.res.array.array = arr;
        ce = cudaCreateTextureObject(&g.texObjects[i], &resDesc, &texDesc, nullptr);
        if (ce != cudaSuccess) { g.lastError = std::string("cudaCreateTextureObject: ") + cudaGetErrorString(ce); return 0; }
    }

    // 把 texture object 句柄数组拷到设备内存，供设备代码按层索引取用
    if (!SetCudaErr(cuMemAlloc(&g.dTexObjects, sizeof(cudaTextureObject_t) * layerCount),
                    "alloc tex objects")) return 0;
    if (!SetCudaErr(cuMemcpyHtoD(g.dTexObjects, g.texObjects.data(),
                                 sizeof(cudaTextureObject_t) * layerCount),
                    "copy tex objects")) return 0;

    g.texLayerSize = static_cast<int>(layerSize);
    g.texLayerCount = static_cast<int>(layerCount);
    g.sampleCount = 0;
    return 1;
}

int32_t cwo_render(const CWO_Camera* camera, const CWO_Env* env,
                   const CWO_Settings* settings,
                   uint32_t width, uint32_t height, int32_t resetAccum) {
    if (g.gasHandle == 0 || g.materialCount == 0) { g.lastError = "scene not uploaded"; return 0; }
    if (width == 0 || height == 0) return 0;

    // CUDA context 的错误状态是 sticky 的：一旦上一帧某个异步操作越界，之后每一次
    // CUDA API 都会返回同一个错误（典型表现就是每帧都报 copy launch params:
    // CUDA_ERROR_ILLEGAL_ADDRESS 并永久黑屏）。在帧首主动消费掉残留错误，让单帧
    // 异常可以自愈，而不是连锁刷屏。真正导致越界的根因在下面尺寸变化处一并修复。
    // cudaGetLastError 清除的是 context 级 sticky error（runtime 与 driver 共享同一
    // context 错误状态），正是让 cuMemcpyHtoD 不再连锁报错的关键。
    cudaGetLastError();

    // 输出缓冲（尺寸变化时重建）
    if (int(width) != g.outWidth || int(height) != g.outHeight) {
        // 释放旧缓冲前必须等 stream 空闲：上一帧的 optixLaunch/denoiser 可能仍在
        // 异步读这些 buffer，直接 cuMemFree 会造成 device 侧非法访问并把 context
        // 打成 sticky error。窗口最大化会瞬间跳变尺寸，最容易触发这条路径。
        cuStreamSynchronize(g.stream);
        if (g.dAccum) cuMemFree(g.dAccum), g.dAccum = 0;
        if (g.dGuideND) cuMemFree(g.dGuideND), g.dGuideND = 0;
        if (g.dGuideAlb) cuMemFree(g.dGuideAlb), g.dGuideAlb = 0;
        if (g.dHDRInput) cuMemFree(g.dHDRInput), g.dHDRInput = 0;
        const size_t pixels = size_t(width) * height;
        cuMemAlloc(&g.dAccum, sizeof(float4) * pixels);
        cuMemAlloc(&g.dGuideND, sizeof(float4) * pixels);
        cuMemAlloc(&g.dGuideAlb, sizeof(float4) * pixels);
        cuMemAlloc(&g.dHDRInput, sizeof(float4) * pixels);
        g.hAccum.assign(pixels * 4, 0.0f);
        g.outWidth = int(width);
        g.outHeight = int(height);
        resetAccum = 1;
    }
    if (resetAccum) g.sampleCount = 0;

    // 若启用 AI 降噪，确保 denoiser 资源按当前尺寸就绪
    const bool wantDenoise = settings->denoise != 0 && g.denoiser != nullptr;
    if (wantDenoise && !EnsureDenoiseResources(int(width), int(height))) {
        g.lastError = std::string("denoise setup: ") + g.lastError;
        return 0;
    }

    HostLaunchParams lp{};
    lp.camPos = make_float3(camera->pos[0], camera->pos[1], camera->pos[2]);
    lp.camRight = make_float3(camera->right[0], camera->right[1], camera->right[2]);
    lp.camUp = make_float3(camera->up[0], camera->up[1], camera->up[2]);
    lp.camFront = make_float3(camera->front[0], camera->front[1], camera->front[2]);
    lp.tanHalfFovY = std::isfinite(camera->tanHalfFovY) && camera->tanHalfFovY > 0.0f
                   ? camera->tanHalfFovY : 0.57735f;
    lp.aspect = std::isfinite(camera->aspect) && camera->aspect > 0.0f
              ? camera->aspect : float(width) / float(height);
    lp.tMax = std::isfinite(camera->tMax) && camera->tMax > 0.0f ? camera->tMax : 1000.0f;
    lp.accum = reinterpret_cast<float4*>(g.dAccum);
    lp.guideNormalDepth = reinterpret_cast<float4*>(g.dGuideND);
    lp.guideAlbedo = reinterpret_cast<float4*>(g.dGuideAlb);
    lp.hdrOut = reinterpret_cast<float4*>(g.dHDRInput);
    lp.textures = reinterpret_cast<cudaTextureObject_t*>(g.dTexObjects);
    lp.textureLayerCount = g.texLayerCount;
    lp.triangles = reinterpret_cast<const float4*>(g.dTriangles);
    lp.normals = reinterpret_cast<const float4*>(g.dNormals);
    lp.uvs = reinterpret_cast<const float2*>(g.dUVs);
    lp.triMaterial = reinterpret_cast<const unsigned int*>(g.dTriMaterial);
    lp.triCount = int(g.triCount);
    lp.materials = reinterpret_cast<const void*>(g.dMaterials);
    lp.materialCount = int(g.materialCount);
    lp.lights = reinterpret_cast<const void*>(g.dLights);
    lp.lightCount = int(g.lightCount);
    lp.sampleIndex = int(g.sampleCount);
    lp.samplesPerFrame = settings->samplesPerFrame;
    lp.maxDepth = settings->maxDepth;
    lp.enableDirectLighting = settings->directLighting;
    lp.neeProbability = settings->neeProbability;
    lp.enableRR = settings->russianRoulette;
    lp.rrStartDepth = settings->rrStartDepth;
    lp.envSky = make_float3(env->sky[0], env->sky[1], env->sky[2]);
    lp.envGround = make_float3(env->ground[0], env->ground[1], env->ground[2]);
    lp.width = int(width);
    lp.height = int(height);
    lp.rootHandle = g.gasHandle;
    lp.writeGuide = (g.sampleCount == 0) ? 1 : 0;

    // CUDA-GL 零拷贝：若注册了 PBO，映射到 device 指针作为最终输出目标。
    // 注意：窗口最大化时主工程会重建 PBO，尺寸跳变期间 PBO 容量可能仍停留在旧尺寸。
    // 必须在映射后校验实际字节数；容量不足就本帧退回 host 路径，绝不越界写 PBO
    // （越界会把 CUDA context 打成 sticky error，表现为后续每帧 copy launch params 失败）。
    bool usePBO = g.glBufferResource != nullptr;
    if (usePBO) {
        cudaError_t ce = cudaGraphicsMapResources(1, &g.glBufferResource, g.stream);
        if (ce != cudaSuccess) {
            g.lastError = std::string("cudaGraphicsMapResources: ") + cudaGetErrorString(ce);
            return 0;
        }
        size_t mappedBytes = 0;
        ce = cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void**>(&g.dMappedPBO),
                                                  &mappedBytes, g.glBufferResource);
        if (ce != cudaSuccess) {
            g.lastError = std::string("cudaGraphicsResourceGetMappedPointer: ") + cudaGetErrorString(ce);
            cudaGraphicsUnmapResources(1, &g.glBufferResource, g.stream);
            return 0;
        }
        const size_t needBytes = sizeof(float4) * size_t(width) * size_t(height);
        if (mappedBytes < needBytes || (g.mappedPBOBytes && g.mappedPBOBytes < needBytes)) {
            // PBO 容量落后于当前帧尺寸：安全回退到 host 回传，本帧不写 PBO。
            cudaGraphicsUnmapResources(1, &g.glBufferResource, g.stream);
            usePBO = false;
        } else {
            g.pboMapped = true;
            // 非降噪时 raygen 直接写 PBO；降噪时 raygen 写 dHDRInput，denoiser 输出到 PBO
            if (!wantDenoise) lp.hdrOut = reinterpret_cast<float4*>(g.dMappedPBO);
        }
    }

    // optixLaunch 的 pipelineParams 必须是设备内存指针：先把参数拷到设备缓冲。
    if (!SetCudaErr(cuMemcpyHtoD(g.dParams, &lp, sizeof(lp)), "copy launch params")) return 0;

    const unsigned int launchW = width, launchH = height;
    using Clock = std::chrono::steady_clock;
    const auto tLaunch = Clock::now();
    OptixResult orv = optixLaunch(g.pipeline, g.stream, g.dParams, sizeof(lp),
                                  &g.sbt, launchW, launchH, 1);
    if (orv != OPTIX_SUCCESS) {
        CUresult cru = cuCtxSynchronize();
        const char* cn = nullptr; cuGetErrorName(cru, &cn);
        g.lastError = std::string("optixLaunch: ") + optixGetErrorString(orv)
                    + " | cuda: " + (cn ? cn : "?");
        return 0;
    }

    // 若启用 AI 降噪：在 GPU 上计算 HDR intensity 并调用 OptiX Denoiser。
    if (wantDenoise) {
        OptixImage2D hdrInput{};
        hdrInput.data = g.dHDRInput;
        hdrInput.width = width;
        hdrInput.height = height;
        hdrInput.rowStrideInBytes = width * sizeof(float4);
        hdrInput.pixelStrideInBytes = sizeof(float4);
        hdrInput.format = OPTIX_PIXEL_FORMAT_FLOAT4;

        if (!SetOptixErr(optixDenoiserComputeIntensity(g.denoiser, g.stream, &hdrInput,
                            g.dDenoiseIntensity, g.dDenoiseScratch, g.denoiseScratchSize),
                         "denoiserComputeIntensity")) return 0;

        OptixImage2D albedo{};
        albedo.data = g.dGuideAlb;
        albedo.width = width; albedo.height = height;
        albedo.rowStrideInBytes = width * sizeof(float4);
        albedo.pixelStrideInBytes = sizeof(float4);
        albedo.format = OPTIX_PIXEL_FORMAT_FLOAT4;

        OptixImage2D normal{};
        normal.data = g.dGuideND;
        normal.width = width; normal.height = height;
        normal.rowStrideInBytes = width * sizeof(float4);
        normal.pixelStrideInBytes = sizeof(float4);
        normal.format = OPTIX_PIXEL_FORMAT_FLOAT4;

        OptixDenoiserGuideLayer guide{};
        guide.albedo = albedo;
        guide.normal = normal;

        OptixImage2D denoised{};
        denoised.data = usePBO ? g.dMappedPBO : g.dDenoisedOut;
        denoised.width = width; denoised.height = height;
        denoised.rowStrideInBytes = width * sizeof(float4);
        denoised.pixelStrideInBytes = sizeof(float4);
        denoised.format = OPTIX_PIXEL_FORMAT_FLOAT4;

        OptixDenoiserLayer layer{};
        layer.input = hdrInput;
        layer.output = denoised;

        OptixDenoiserParams params{};
        params.hdrIntensity = g.dDenoiseIntensity;
        // 降噪混合：0=全降噪（易出现 AI 涂抹/色块），1=全原始（保细节但噪点多）。
        // 默认 0.2，混入少量原始高频细节以减轻"包浆"质感；由 F3 面板实时调节。
        {
            float b = settings->denoiseBlend;
            if (!(b >= 0.0f)) b = 0.0f;      // 兼顾 NaN
            else if (b > 1.0f) b = 1.0f;
            params.blendFactor = b;
        }

        if (!SetOptixErr(optixDenoiserInvoke(g.denoiser, g.stream, &params,
                            g.dDenoiseState, g.denoiseStateSize, &guide,
                            &layer, 1, 0, 0, g.dDenoiseScratch, g.denoiseScratchSize),
                         "denoiserInvoke")) return 0;
    }

    // 同步
    if (!SetCudaErr(cuStreamSynchronize(g.stream), "stream sync")) return 0;
    const auto tGpuDone = Clock::now();
    if (usePBO) {
        // 零拷贝：结果已在 PBO 中，unmap 即可，主工程从 PBO 上传纹理（GPU→GPU）
        cudaGraphicsUnmapResources(1, &g.glBufferResource, g.stream);
        g.pboMapped = false;
    } else {
        // 兼容路径：回传 1 块到 host
        const size_t pixels = size_t(width) * height;
        const CUdeviceptr resultPtr = wantDenoise ? g.dDenoisedOut : g.dHDRInput;
        cuMemcpyDtoH(g.hAccum.data(), resultPtr, sizeof(float4) * pixels);
    }
    const auto tCopyDone = Clock::now();
    g.lastFrameUsedPBO = usePBO;

    g.lastMs = std::chrono::duration<double, std::milli>(tGpuDone - tLaunch).count();
    const double copyMs = std::chrono::duration<double, std::milli>(tCopyDone - tGpuDone).count();
    static int perfLog = 0;
    if (++perfLog <= 8 || perfLog % 60 == 0) {
        std::fprintf(stderr, "[OptiX perf] GPU(launch+denoise)=%.2f ms  out(%s)=%.2f ms  spp=%u\n",
                     g.lastMs, usePBO ? "PBO-unmap" : "D2H", copyMs, g.sampleCount);
    }

    g.sampleCount += static_cast<uint32_t>(settings->samplesPerFrame);
    return 1;
}

// ---------------------------------------------------------------------------
// 单次光线追踪 + 混合渲染：每像素发 1 主射线 + 阴影 + AO，输出遮蔽因子。
// 结果写入已注册的 PBO（若注册）或 g.dHybridOut；主工程全屏采样并与光栅化画面相乘。
// ---------------------------------------------------------------------------
int32_t cwo_render_hybrid(const CWO_Camera* camera, const CWO_Env* env,
                          const CWO_Light* lights, uint32_t lightCount,
                          const CWO_HybridSettings* hybrid,
                          uint32_t width, uint32_t height) {
    if (!g.initialized || g.gasHandle == 0 || g.materialCount == 0) {
        g.lastError = "hybrid: scene not uploaded"; return 0;
    }
    if (width == 0 || height == 0) return 0;
    using Clock = std::chrono::steady_clock;
    cudaGetLastError(); // 清 sticky error

    const size_t pixels = size_t(width) * height;
    // 输出缓冲（尺寸变化时重建）——用 hybrid 独立尺寸，绝不写 g.outWidth/outHeight，
    // 否则切回路径追踪时 cwo_render 会误判 dAccum/dHDRInput 已按该尺寸就绪而跳过重建，
    // 导致写入越界 → cudaGraphicsMapResources illegal memory access。
    if (int(width) != g.hybridW || int(height) != g.hybridH) {
        cuStreamSynchronize(g.stream);
        if (g.dHybridOut) { cuMemFree(g.dHybridOut); g.dHybridOut = 0; }
        cuMemAlloc(&g.dHybridOut, sizeof(float4) * pixels);
        g.hybridW = int(width); g.hybridH = int(height);
    }

    // 灯光：混合渲染用独立缓冲，绝不动 g.dLights/g.lightCount（那是 pathtrace 的）。
    // 否则 hybrid 会释放 pathtrace 的灯光，切回路径追踪且 hash 未变时不再重传 → 全黑。
    if (g.dHybridLights) { cuMemFree(g.dHybridLights); g.dHybridLights = 0; }
    if (lights && lightCount > 0) {
        const size_t bytes = sizeof(CWO_Light) * lightCount;
        if (!SetCudaErr(cuMemAlloc(&g.dHybridLights, bytes), "hybrid alloc lights")) return 0;
        if (!SetCudaErr(cuMemcpyHtoD(g.dHybridLights, lights, bytes), "hybrid copy lights")) return 0;
    }

    // hybrid 固定走 host 回传：输出写到 dHybridOut，末尾 cuMemcpyDtoH 到 hHybrid。
    // 不与 pathtrace 共用的 PBO 纠缠，逻辑独立清晰。
    CUdeviceptr outPtr = g.dHybridOut;
    const bool usePBO = false;

    HostLaunchParams lp{};
    lp.camPos = make_float3(camera->pos[0], camera->pos[1], camera->pos[2]);
    lp.camRight = make_float3(camera->right[0], camera->right[1], camera->right[2]);
    lp.camUp = make_float3(camera->up[0], camera->up[1], camera->up[2]);
    lp.camFront = make_float3(camera->front[0], camera->front[1], camera->front[2]);
    lp.tanHalfFovY = (std::isfinite(camera->tanHalfFovY) && camera->tanHalfFovY > 0.0f) ? camera->tanHalfFovY : 0.57735f;
    lp.aspect = (std::isfinite(camera->aspect) && camera->aspect > 0.0f) ? camera->aspect : float(width) / float(height);
    lp.tMax = (std::isfinite(camera->tMax) && camera->tMax > 0.0f) ? camera->tMax : 1000.0f;
    lp.textures = reinterpret_cast<cudaTextureObject_t*>(g.dTexObjects);
    lp.textureLayerCount = g.texLayerCount;
    lp.triangles = reinterpret_cast<const float4*>(g.dTriangles);
    lp.normals = reinterpret_cast<const float4*>(g.dNormals);
    lp.uvs = reinterpret_cast<const float2*>(g.dUVs);
    lp.triMaterial = reinterpret_cast<const unsigned int*>(g.dTriMaterial);
    lp.triCount = int(g.triCount);
    lp.materials = reinterpret_cast<const void*>(g.dMaterials);
    lp.materialCount = int(g.materialCount);
    lp.lights = reinterpret_cast<const void*>(g.dHybridLights);
    lp.lightCount = int(lightCount);
    lp.envSky = make_float3(env->sky[0], env->sky[1], env->sky[2]);
    lp.envGround = make_float3(env->ground[0], env->ground[1], env->ground[2]);
    lp.width = int(width); lp.height = int(height);
    lp.rootHandle = g.gasHandle;
    lp.hybridOut = reinterpret_cast<float4*>(outPtr);
    lp.hybridAoSamples = hybrid ? hybrid->aoSamples : 8;
    lp.hybridAoRadius = hybrid ? hybrid->aoRadius : 2.0f;

    if (!SetCudaErr(cuMemcpyHtoD(g.dParams, &lp, sizeof(lp)), "hybrid copy params")) {
        return 0;
    }

    const auto t0 = Clock::now();
    // hybrid raygen 用独立 SBT（只替换 raygen record，miss/hit 复用）
    OptixShaderBindingTable hybridSBT = g.sbt;
    hybridSBT.raygenRecord = g.dHybridRgSBT;
    OptixResult orv = optixLaunch(g.pipeline, g.stream, g.dParams, sizeof(lp),
                                  &hybridSBT, width, height, 1);
    if (orv != OPTIX_SUCCESS) {
        g.lastError = std::string("hybrid optixLaunch: ") + optixGetErrorString(orv);
        return 0;
    }
    if (!SetCudaErr(cuStreamSynchronize(g.stream), "hybrid sync")) return 0;
    // device → host 回传（尺寸变化时重建 host 缓冲）
    if (g.hHybrid.size() != pixels * 4) g.hHybrid.assign(pixels * 4, 0.0f);
    cuMemcpyDtoH(g.hHybrid.data(), g.dHybridOut, sizeof(float4) * pixels);

    g.lastMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    // 不写 g.lastFrameUsedPBO：那是 pathtrace 的 get_accum 路由标志，hybrid 有自己的 get_hybrid
    static int hLog = 0;
    if (++hLog <= 3 || hLog % 60 == 0)
        std::fprintf(stderr, "[OptiX hybrid] %.2f ms  ao=%d r=%.2f  out=%s\n",
                     g.lastMs, lp.hybridAoSamples, lp.hybridAoRadius, usePBO ? "PBO" : "dev");
    return 1;
}


const float* cwo_get_hybrid(uint32_t* width, uint32_t* height) {
    if (width) *width = g.hybridW;
    if (height) *height = g.hybridH;
    return g.hHybrid.empty() ? nullptr : g.hHybrid.data();
}

const float* cwo_get_accum(uint32_t* width, uint32_t* height) {
    if (width) *width = g.outWidth;
    if (height) *height = g.outHeight;
    // 仅当本帧结果确实写进了 PBO 时才让主工程走 PBO 上传；若因尺寸跳变回退到
    // host 路径，这里必须返回 host 数据，否则主工程会从 PBO 读到未更新的旧画面。
    if (g.lastFrameUsedPBO) return nullptr;
    return g.hAccum.empty() ? nullptr : g.hAccum.data();
}

const float* cwo_get_guide_normal_depth(uint32_t* width, uint32_t* height) {
    if (width) *width = g.outWidth;
    if (height) *height = g.outHeight;
    return g.hGuideND.empty() ? nullptr : g.hGuideND.data();
}

const float* cwo_get_guide_albedo(uint32_t* width, uint32_t* height) {
    if (width) *width = g.outWidth;
    if (height) *height = g.outHeight;
    return g.hGuideAlb.empty() ? nullptr : g.hGuideAlb.data();
}

void cwo_get_stats(CWO_Stats* out) {
    if (!out) return;
    g.stats.valid = g.initialized ? 1 : 0;
    g.stats.width = g.outWidth;
    g.stats.height = g.outHeight;
    g.stats.sampleCount = g.sampleCount;
    g.stats.lastMs = g.lastMs;
    g.stats.lightCount = static_cast<uint32_t>(g.lightCount);
    g.stats.textureLayers = static_cast<uint32_t>(g.texLayerCount);
    g.stats.denoiseEnabled = 0; // 降噪由 DLL 侧执行（此处仅占位）
    g.stats.denoisePasses = 0;
    *out = g.stats;
}

int32_t cwo_register_gl_buffer(unsigned int bufferId, uint32_t bytes) {
    if (!g.initialized) return 0;
    // 先取消旧注册。窗口最大化时主工程会先注销旧 PBO 再删除 GL buffer，
    // 注销前必须等 stream 空闲并解开可能残留的 map，否则 unregister 一个仍被
    // GPU 使用/映射的资源会失败并污染 context（后续 copy launch params 报错）。
    if (g.glBufferResource) {
        cudaStreamSynchronize(g.stream);
        if (g.pboMapped) {
            cudaGraphicsUnmapResources(1, &g.glBufferResource, g.stream);
            cudaStreamSynchronize(g.stream);
        }
        cudaGraphicsUnregisterResource(g.glBufferResource);
        cudaGetLastError();  // 丢弃注销过程可能产生的非致命错误，避免 sticky 传播
        g.glBufferResource = nullptr;
        g.dMappedPBO = 0;
        g.pboMapped = false;
        g.mappedPBOBytes = 0;
        g.lastFrameUsedPBO = false;
    }
    if (bufferId == 0 || bytes == 0) return 1; // 取消注册，退回 host 路径
    cudaGetLastError();  // 注册前清干净错误状态
    cudaError_t ce = cudaGraphicsGLRegisterBuffer(&g.glBufferResource, bufferId,
                                                   cudaGraphicsRegisterFlagsNone);
    if (ce != cudaSuccess) {
        g.lastError = std::string("cudaGraphicsGLRegisterBuffer: ") + cudaGetErrorString(ce);
        g.glBufferResource = nullptr;
        return 0;
    }
    g.mappedPBOBytes = bytes;
    g.lastFrameUsedPBO = false;
    return 1;
}

} // extern "C"
