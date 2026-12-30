// include/audio/audio_system.h
// 轻量音频系统（Windows waveOut软件混音；无外部依赖）：
//   - 加载WAV（PCM 8/16bit，单声道自动转立体声，非44.1kHz线性重采样）
//   - 多个音效可叠加播放，一首背景音乐循环播放，主音量/音乐音量独立控制
//   - 无可用音频设备时静默降级，所有接口变为空操作
#pragma once

namespace Cubewright::Audio {

// 首次播放时自动初始化音频设备；返回是否可用
bool Init();
// 关闭设备并清空所有声音与缓存（场景退出时调用）
void Shutdown();
// 加载WAV到缓存（同名覆盖）；返回是否成功
bool LoadSound(const string& name, const string& path);
// 播放一次性音效（loop=false）或循环音效（loop=true，重复调用会叠加）；volume为线性音量
void Play(const string& name, float volume, bool loop);
// 播放/切换背景音乐（单实例、循环）
void PlayMusic(const string& name, float volume);
void StopMusic();
void StopAll();
// 每帧调用：清理已播放完毕的音效声部
void Update();

} // namespace Cubewright::Audio
