// include/graphics/ray_tracing/gbuffer.h
// 主射线G-buffer通道布局（每帧由路径追踪计算着色器写入，渲染分辨率）。
// 目标：为NRD（REBLUR/RELAX）提供标准输入，同时供现有À-Trous降噪读取。
//
// 图像布局（全部为存储/采样双用途，Vulkan图像布局GENERAL，逐帧覆写）：
//   G0NormalRoughness VK_FORMAT_A2B10G10R10_UNORM_PACK32（NRD名：R10G10B10A2_UNORM）
//       -RGB10:世界空间着色法线（朝相机一侧）的八面体编码+线性粗糙度幅度复用z通道、
//                n.z符号复用z通道符号位，与NRD`_NRD_EncodeNormalRoughness101010`完全一致：
//                  n /= |n.x| + |n.y| + |n.z|
//                  a = n.x * 0.5; b = n.y * 0.5 + 0.5;
//                  p.x = a + b; p.y = b - a;
//                  roughness = max(roughness, 1.5/512)
//                  p.z = (n.z < 0 ? -roughness : roughness) * 0.5 + 0.5
//       -A2:materialID/3（0..3四档材质ID，见GBufMaterialID）
//       对应NRD：IN_NORMAL_ROUGHNESS（NormalEncoding::R10_G10_B10_A2_UNORM，RoughnessEncoding::LINEAR）
//   G1 ViewZ            VK_FORMAT_R32_SFLOAT
//       -r:线性视图空间Z（右手系，相机前方为负）。天空/未命中写入-2*denoisingRange
//            （有限值，避免INF；按NRD约定abs(viewZ)>=denoisingRange视为跳过降噪）
//       对应NRD：IN_VIEWZ（viewZScale=1；denoisingRange=相机远平面）
//   G2 Motion           VK_FORMAT_R16G16B16A16_SFLOAT
//       -xy:屏幕空间运动向量（像素单位，prevUv-curUv，old=new+mv），供后处理运动模糊使用
//       -z:2.5D视图空间深度差viewZ_prev - viewZ
//       -w:保留（当前写0）
//   G4 NrdMotion        VK_FORMAT_R16G16B16A16_SFLOAT（独立存储图像，不占G-buffer编号）
//       -xyz:世界空间运动向量Xprev - X（物体/顶点真实位移；静态几何为0，相机运动由NRD用矩阵自行处理）
//       -w:保留
//       对应NRD：IN_MV（3D世界空间模式：isMotionVectorInWorldSpace=true，motionVectorScale={1,1,1}）。
//       相对屏幕空间2.5D模式的优点：相机运动不再参与逐像素投影，避免移动相机时因抖动/斜视角
//       深度梯度导致的运动向量误差与NRD历史大面积误拒（表现为移动视角时整屏噪点/黑点）。
//   G3 Albedo           VK_FORMAT_R16G16B16A16_SFLOAT
//       -rgb:主命中线性漫反射反照率（材质diffuse或已线性化纹理RGB），供材质解调与边缘停止
//       -a:主命中掩码（1=命中几何，0=天空/未命中）
// 材质解调/再调制无线程内耦合：NRD不直接消费albedo，解调在路径追踪写入diffuse通道时完成，
// 重调制在rt_nrd_composite.slang读取G3albedo后完成；materialID存于G0的A2位域。
//
// 相机抖动：主射线G-buffer取每帧首样本（Halton(2,3)帧级抖动）的命中；
//           NRD侧cameraJitter传像素抖动/分辨率（[-0.5,0.5]对应像素中心偏移）。
#pragma once
#include <cstdint>
#include <vulkan/vulkan.h>

namespace Cubewright::RT {

// 材质ID语义（NRD materialID2-bit四档）：
//   默认电介质/高光主导（金属近似）/镂空植被（alpha测试，可配NRD strandMaterialID）/自发光
enum GBufMaterialID : uint32_t {
    GBUF_MAT_DEFAULT = 0u,
    GBUF_MAT_METAL = 1u,
    GBUF_MAT_FOLIAGE = 2u,
    GBUF_MAT_EMISSIVE = 3u,
    GBUF_MAT_COUNT = 4u
};

// G-buffer图像格式常量（创建资源与后续NRD集成共用）
inline constexpr VkFormat kGBufNormalRoughnessFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
inline constexpr VkFormat kGBufViewZFormat = VK_FORMAT_R32_SFLOAT;
inline constexpr VkFormat kGBufMotionFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
inline constexpr VkFormat kGBufAlbedoFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

// 天空/未命中viewZ相对denoisingRange的倍数（着色器内一致）
inline constexpr float kGBufMissViewZScale = 2.0f;
// 线性粗糙度下限（与NRD10-bit通道编码一致，避免与n.z符号位冲突）
inline constexpr float kGBufMinLinearRoughness = 1.5f / 512.0f;

// ---------------------------------------------------------------------------
// NRD噪声输入（REBLUR_DIFFUSE_SPECULAR/RELAX_DIFFUSE_SPECULAR）
// ---------------------------------------------------------------------------
// 主射线主命中处按概率性lobe选择拆分（见rt_path_trace.slang）：
//   - IN_DIFF_RADIANCE_HITDIST / IN_SPEC_RADIANCE_HITDIST : RGBA16F
//       rgb=YCoCg(radiance)（对应NRD_NRD_LinearToYCoCg系数），
//       a=归一化hitT（REBLUR_FrontEnd_GetNormHitDist；0=未选中/无效，1=逃逸/无命中）。
//       每帧只写被选中的一瓣，另一瓣整通道写0（radiance=0,hitT=0）。
//       diffuse通道写入前按max(albedo,1/16)做albedo解调（详见rt_nrd_composite.slang：
//       合成阶段用G3albedo乘回同一分母重新调制，恢复纹理/材质边界细节）；
//       specular通道不解调。主命中后第一跳的命中距离作为hitT，
//       归一化粗糙度：漫反射取1.0，镜面取主命中线性粗糙度。
//   -主命中自发光（或主射线未命中时的天空环境辐射）与降噪输入解耦，单独输出为
//     gNrdEmission（RGBA16F：rgb线性辐射度，a=1命中表面/0天空），降噪后再叠加，
//     避免自发光/天空高频细节被降噪抹糊；自发光上限独立放宽到1024，保留光源HDR峰值。
//   -概率选择：首样本Bayer4x4空间抖动+逐帧Weyl1D平移（等价NRD sample的
//     Sequence::Bayer4x4+Weyl1D），两瓣均有能量时概率钳制在[1/4,3/4]（AREA_3X3要求），
//     单瓣为零时确定性0/1（例如纯漫反射/金属）。
//   -对应的REBLUR设置（后续接入NRD时使用）：
//       HitDistanceReconstructionMode::AREA_3X3，PrePass半径非0，
//       ReblurHitDistanceParameters={3.0,0.1,20.0}（默认值，与着色器常量同步）。
inline constexpr VkFormat kNrdRadianceHitDistFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
inline constexpr VkFormat kNrdEmissionFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
inline constexpr float kReblurHitDistParamA = 3.0f;
inline constexpr float kReblurHitDistParamB = 0.1f;
inline constexpr float kReblurHitDistParamC = 20.0f;
inline constexpr float kNrdLobeMinProbability = 0.25f;
inline constexpr float kNrdLobeMaxProbability = 0.75f;

} // namespace Cubewright::RT
