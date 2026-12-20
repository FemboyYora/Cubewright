// optix_core/include/cubewright_optix.h
// ---------------------------------------------------------------------------
// Cubewright OptiX 内核 DLL 的纯 C ABI 接口。
//
// 这是 MinGW 主工程与 MSVC+nvcc 内核之间唯一的二进制契约。为了让两套工具链
// 生成的机器码能互相调用，本头文件遵守以下约束：
//   * 只使用 extern "C" 函数与 POD 结构体，不跨边界传递 C++ 对象 / STL / 异常。
//   * 所有结构体用定长整型与定长浮点数组，字段顺序与大小显式固定（见 static_assert）。
//   * 布局与现有 rt_scene.h 中的 RTMaterial / RTLight 严格一致，主工程可零拷贝转发。
//   * 导出宏在编译 DLL 时定义 CWO_BUILD_DLL，主工程侧不定义（走 dllimport）。
//
// 数据流向：
//   主工程 --upload_*--> DLL --render--> DLL 内部累积缓冲 --get_*--> 主工程上传 GL 纹理
// ---------------------------------------------------------------------------
#ifndef CUBEWRIGHT_OPTIX_H
#define CUBEWRIGHT_OPTIX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 接口版本：主工程应校验 cwo_get_api_version() == CWO_API_VERSION */
#define CWO_API_VERSION 1

#ifdef _WIN32
#  ifdef CWO_BUILD_DLL
#    define CWO_API __declspec(dllexport)
#  else
#    define CWO_API __declspec(dllimport)
#  endif
#else
#  define CWO_API
#endif

/* ------------------------------------------------------------------------ */
/* 固定布局的 POD 数据结构                                                    */
/* ------------------------------------------------------------------------ */

/* 材质：48 字节，与 RTMaterial 完全一致（三个 16 字节槽位）。 */
typedef struct CWO_Material {
    float     diffuse[3];        /* 线性漫反射色                              */
    float     opacity;           /* 不透明度                                  */
    float     specular[3];       /* 镜面反射色                                */
    float     shininess;         /* Phong 指数                                */
    float     emission[3];       /* 自发光（线性 HDR）                         */
    uint32_t  diffuseTexture;    /* 纹理数组层索引，1 基；0 = 无贴图           */
} CWO_Material;

/* 灯光：112 字节 = 7 个 vec4，与 RTLight 完全一致。 */
typedef struct CWO_Light {
    float positionType[4];   /* xyz 世界位置；w 类型 0方向/1点/2聚光/3面光      */
    float direction[4];      /* xyz 照射行进方向；w 未用                       */
    float colorIntensity[4]; /* rgb = color * intensity；w 未用               */
    float attenuation[4];    /* (constant, linear, quadratic, unused)          */
    float spot[4];           /* (cosInner, cosOuter, unused, unused)           */
    float areaRight[4];      /* xyz 右切向；w 半宽                             */
    float areaUp[4];         /* xyz 上切向；w 半高                             */
} CWO_Light;

/* 相机：与 rt_path_trace.glsl 的 uniform 集合对应。 */
typedef struct CWO_Camera {
    float pos[3];
    float right[3];
    float up[3];
    float front[3];
    float tanHalfFovY;
    float aspect;
    float tMax;              /* 远平面距离                                    */
} CWO_Camera;

/* 环境辐射：逃逸射线的天空/地面颜色。 */
typedef struct CWO_Env {
    float sky[3];
    float ground[3];
} CWO_Env;

/* 路径追踪参数：与 PathTracerSettings 对应（denoise 由 DLL 侧执行）。 */
typedef struct CWO_Settings {
    int32_t maxDepth;
    int32_t samplesPerFrame;
    float   exposure;        /* 仅记录，色调映射在主工程 display 阶段完成      */
    int32_t directLighting;  /* NEE 开关                                      */
    int32_t russianRoulette;
    int32_t rrStartDepth;
    int32_t denoise;
    int32_t denoisePasses;
    float   denoiseStrength;
    float   neeProbability;  /* NEE 采样概率 0..1，贡献按 1/p 补偿（无偏）      */
    float   denoiseBlend;    /* AI 降噪混合：0=100%降噪 1=100%原始；减轻 artifact */
} CWO_Settings;

/* 单次光线追踪（混合渲染）参数 */
typedef struct CWO_HybridSettings {
    int32_t aoSamples;       /* 每像素 AO 射线数 1..16 */
    float   aoRadius;        /* AO 射线最大长度（世界单位） */
    float   aoStrength;      /* AO 强度 0..1 */
    float   shadowStrength;  /* 阴影强度 0..1 */
} CWO_HybridSettings;

/* 统计信息：与 PathTracerStats 对应，额外携带后端名。 */
typedef struct CWO_Stats {
    int32_t  valid;
    int32_t  width;
    int32_t  height;
    uint32_t sampleCount;
    double   lastMs;
    uint32_t lightCount;
    uint32_t textureLayers;
    int32_t  denoiseEnabled;
    int32_t  denoisePasses;
    char     backend[64];
} CWO_Stats;

/* ------------------------------------------------------------------------ */
/* 生命周期                                                                  */
/* ------------------------------------------------------------------------ */

/* 返回 1 成功，0 失败；失败原因见 cwo_last_error()。可重复调用（幂等）。 */
CWO_API int32_t cwo_init(void);

/* 释放全部 CUDA/OptiX 资源。进程退出前调用一次。 */
CWO_API void cwo_shutdown(void);

/* 接口版本校验。 */
CWO_API int32_t cwo_get_api_version(void);

/* 后端是否就绪（init 成功且设备可用）。 */
CWO_API int32_t cwo_is_ready(void);

/* 最近一次错误的静态字符串（线程内有效，勿释放）。 */
CWO_API const char* cwo_last_error(void);

/* ------------------------------------------------------------------------ */
/* 场景数据上传（几何变化或首次加载时调用）                                   */
/* ------------------------------------------------------------------------ */

/* 上传三角形几何。
 *   tris    : float[triVec4Count * 4]，每三角形连续 3 个 vec4 = (v0, e1, e2)，
 *             其中 e1 = v1 - v0，e2 = v2 - v0，e1.w 按位存储全局材质索引。
 *             与 StaticScene::GetTriangleVertices() 的布局完全一致，可零拷贝转发。
 *   uvs     : float[uvVec2Count * 2]，每三角形连续 3 个 vec2 = (uv0, uv1, uv2)。
 *   DLL 侧会从 (v0,e1,e2) 还原出 (v0,v1,v2) 供 OptiX 构建 GAS。
 */
CWO_API int32_t cwo_upload_geometry(const float* tris, uint32_t triVec4Count,
                                    const float* uvs,  uint32_t uvVec2Count);

/* 上传每角点的世界空间平滑法线，用于命中点插值消除平面着色的多边形网格感。
 *   normals : float[normalVec4Count * 4]，每三角形连续 3 个 vec4 = (n0, n1, n2)，
 *             xyz 为单位法线，w 未用。顺序须与 cwo_upload_geometry 的三角形一致。
 *   可与几何分开调用；未上传时后端退化为几何面法线（旧行为）。
 */
CWO_API int32_t cwo_upload_normals(const float* normals, uint32_t normalVec4Count);

/* 上传材质表（可零拷贝转发 GetMaterials().data()）。 */
CWO_API int32_t cwo_upload_materials(const CWO_Material* mats, uint32_t count);

/* 上传灯光表（逐帧可由场景重建后再次上传；布局与 RTLight 一致）。 */
CWO_API int32_t cwo_upload_lights(const CWO_Light* lights, uint32_t count);

/* 上传漫反射纹理数组。
 *   rgba      : uint8[layerSize*layerSize*4*layerCount]，RGB 已线性化，A 保留。
 *   layerSize : 每层边长（正方形）。
 *   layerCount: 层数，层 0 为白色兜底。
 */
CWO_API int32_t cwo_upload_textures(const uint8_t* rgba, uint32_t layerSize,
                                    uint32_t layerCount);

/* ------------------------------------------------------------------------ */
/* 渲染                                                                      */
/* ------------------------------------------------------------------------ */

/* 调度一帧渐进式路径追踪。
 *   resetAccum != 0 时清空累积从 0 样本开始；否则在既有累积上追加样本。
 *   函数内部完成 GPU 同步，返回后 get_* 指针即可安全读取。
 */
CWO_API int32_t cwo_render(const CWO_Camera* camera, const CWO_Env* env,
                           const CWO_Settings* settings,
                           uint32_t width, uint32_t height, int32_t resetAccum);

/* 累积 HDR 缓冲：float[w*h*4]，rgb = 辐射度总和（线性），a = 已累积样本数。
 * 布局与主工程 gAccumTex 完全一致，可直接 glTexSubImage2D 上传后复用 rt_display.glsl。
 */
CWO_API const float* cwo_get_accum(uint32_t* width, uint32_t* height);

/* 引导图：float[w*h*4]，rgb = 主命中世界法线，a = 主命中距离（未命中 -1）。
 * 与 gGuideNormalDepthTex 一致。 */
CWO_API const float* cwo_get_guide_normal_depth(uint32_t* width, uint32_t* height);

/* 引导图：float[w*h*4]，rgb = 主命中 albedo，a = 命中标记（1/0）。 */
CWO_API const float* cwo_get_guide_albedo(uint32_t* width, uint32_t* height);

/* 单次光线追踪 + 混合渲染：输出每像素的阴影/AO 遮蔽因子。
 *   camera/env/lights 与 cwo_render 相同；hybrid 为阴影/AO 参数。
 *   width/height 为屏幕尺寸。输出写到已注册的 PBO（通过 cwo_register_gl_buffer），
 *   或可由 cwo_get_accum 读取的临时缓冲；每像素 RGBA32F：
 *     r = 阴影可见度(1=全亮 0=全遮挡), g = AO(1=无遮蔽), b = 命中标记, a = 未用
 */
CWO_API int32_t cwo_render_hybrid(const CWO_Camera* camera, const CWO_Env* env,
                                  const CWO_Light* lights, uint32_t lightCount,
                                  const CWO_HybridSettings* hybrid,
                                  uint32_t width, uint32_t height);

/* 混合渲染输出：float[w*h*4]，r=阴影可见度 g=AO b=命中标记。
 * 若本帧写了 PBO 则返回 nullptr（主工程从 PBO 读取）。 */
CWO_API const float* cwo_get_hybrid(uint32_t* width, uint32_t* height);

/* 最近一帧统计。 */
CWO_API void cwo_get_stats(CWO_Stats* out);

/* ---- 可选：CUDA-GL 零拷贝 interop（PBO 方案）----
 * 注册主工程的 GL PBO（GL_PIXEL_UNPACK_BUFFER），OptiX 结果直接写入映射的 device 指针，
 * 消除 device→host→GL 的往返。必须在 GL context 当前的线程调用。返回 1 成功。
 * bufferId 为 0 时取消注册，退回 host 回传路径。
 */
CWO_API int32_t cwo_register_gl_buffer(unsigned int bufferId, uint32_t bytes);

#ifdef __cplusplus
} /* extern "C" */

/* 编译期布局断言：仅 MSVC 侧编译 DLL 时生效，防止改动结构体破坏 ABI。 */
#ifdef CWO_BUILD_DLL
#  include <type_traits>
static_assert(sizeof(CWO_Material) == 48,  "CWO_Material must be 48 bytes");
static_assert(sizeof(CWO_Light)    == 112, "CWO_Light must be 112 bytes");
static_assert(sizeof(CWO_Camera)   == 60,  "CWO_Camera must be 60 bytes");
static_assert(sizeof(CWO_Env)      == 24,  "CWO_Env must be 24 bytes");
static_assert(sizeof(CWO_Settings) == 44,  "CWO_Settings must be 44 bytes");
#endif
#endif /* __cplusplus */
#endif /* CUBEWRIGHT_OPTIX_H */
