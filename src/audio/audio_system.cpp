// src/audio/audio_system.cpp
// 基于Windows waveOut的轻量软件混音实现：44.1kHz立体声S16输出，4个循环缓冲。
#include "pch.h"
#include "audio/audio_system.h"

#ifndef _WIN32
namespace Cubewright::Audio {
bool Init() { return false; }
void Shutdown() {}
bool LoadSound(const string&, const string&) { return false; }
void Play(const string&, float, bool) {}
void PlayMusic(const string&, float) {}
void StopMusic() {}
void StopAll() {}
void Update() {}
}
#else

#include <mmsystem.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Cubewright::Audio {

namespace {

constexpr int kSampleRate = 44100;
constexpr int kChannels = 2;
constexpr int kFramesPerBuffer = 1024;
constexpr int kBufferCount = 4;

struct Clip {
    std::vector<float> samples; // 立体声交织，[-1,1]
    size_t frameCount() const { return samples.size() / kChannels; }
};

struct Voice {
    std::shared_ptr<Clip> clip;
    double framePos = 0.0;
    float volume = 1.0f;
    bool loop = false;
    bool music = false;
    bool alive = true;
};

HWAVEOUT s_WaveOut = nullptr;
WAVEHDR s_Headers[kBufferCount]{};
std::vector<int16_t> s_Buffers[kBufferCount];
std::atomic<bool> s_Running{false};
std::atomic<bool> s_Closing{false};
bool s_TriedInit = false;
bool s_Available = false;

std::mutex s_Mutex;
std::vector<Voice> s_Voices;
std::unordered_map<std::string, std::shared_ptr<Clip>> s_Clips;
float s_MasterVolume = 0.85f;
float s_MusicVolume = 1.0f;

uint16_t ReadU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// 解析WAV（仅PCM 8/16bit），统一转成44.1kHz立体声float
std::shared_ptr<Clip> LoadWavFile(const std::string& path) {
    const std::filesystem::path fspath(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()));
    std::ifstream f(fspath, std::ios::binary);
    if (!f) return nullptr;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 44) return nullptr;
    if (std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) return nullptr;

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t* pcm = nullptr;
    uint32_t pcmBytes = 0;
    size_t pos = 12;
    while (pos + 8 <= data.size()) {
        const uint8_t* chunk = data.data() + pos;
        const uint32_t size = ReadU32(chunk + 4);
        const size_t body = pos + 8;
        if (body + size > data.size()) break;
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            format = ReadU16(data.data() + body + 0);
            channels = ReadU16(data.data() + body + 2);
            rate = ReadU32(data.data() + body + 4);
            bits = ReadU16(data.data() + body + 14);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            pcm = data.data() + body;
            pcmBytes = size;
        }
        pos = body + size + (size & 1u);
    }
    if (!pcm || format != 1 || channels < 1 || channels > 2 || rate == 0 || (bits != 8 && bits != 16)) {
        std::cerr << "[Audio] 不支持的WAV格式: " << path << std::endl;
        return nullptr;
    }

    const uint32_t bytesPerSample = bits / 8;
    const uint32_t frameBytes = bytesPerSample * channels;
    const size_t srcFrames = pcmBytes / frameBytes;
    auto clip = std::make_shared<Clip>();
    clip->samples.reserve(srcFrames * 2);

    auto srcSample = [&](size_t frame, int ch) -> float {
        const uint8_t* s = pcm + frame * frameBytes + ch * bytesPerSample;
        if (bits == 16) return static_cast<float>(static_cast<int16_t>(ReadU16(s))) / 32768.0f;
        return (static_cast<float>(s[0]) - 128.0f) / 128.0f;
    };

    if (rate == kSampleRate) {
        for (size_t i = 0; i < srcFrames; ++i) {
            const float l = srcSample(i, 0);
            const float r = channels > 1 ? srcSample(i, 1) : l;
            clip->samples.push_back(l);
            clip->samples.push_back(r);
        }
    } else {
        // 线性重采样到44.1kHz
        const double ratio = static_cast<double>(rate) / static_cast<double>(kSampleRate);
        const size_t dstFrames = static_cast<size_t>(srcFrames / ratio);
        for (size_t i = 0; i < dstFrames; ++i) {
            const double srcPos = i * ratio;
            const size_t i0 = std::min(static_cast<size_t>(srcPos), srcFrames - 1);
            const size_t i1 = std::min(i0 + 1, srcFrames - 1);
            const float t = static_cast<float>(srcPos - static_cast<double>(i0));
            for (int ch = 0; ch < 2; ++ch) {
                const float a = srcSample(i0, std::min(ch, static_cast<int>(channels) - 1));
                const float b = srcSample(i1, std::min(ch, static_cast<int>(channels) - 1));
                clip->samples.push_back(a + (b - a) * t);
            }
        }
    }
    return clip;
}

// 混合一帧缓冲（调用方持有s_Mutex）
void MixBuffer(int16_t* out, int frames) {
    std::vector<float> acc(static_cast<size_t>(frames) * 2, 0.0f);
    for (Voice& v : s_Voices) {
        if (!v.alive || !v.clip) continue;
        const size_t len = v.clip->frameCount();
        if (len == 0) { v.alive = false; continue; }
        const float vol = v.volume * s_MasterVolume * (v.music ? s_MusicVolume : 1.0f);
        const float* src = v.clip->samples.data();
        size_t p = static_cast<size_t>(v.framePos);
        for (int i = 0; i < frames; ++i) {
            if (p >= len) {
                if (v.loop) p = 0;
                else { v.alive = false; break; }
            }
            acc[static_cast<size_t>(i) * 2 + 0] += src[p * 2 + 0] * vol;
            acc[static_cast<size_t>(i) * 2 + 1] += src[p * 2 + 1] * vol;
            ++p;
        }
        v.framePos = static_cast<double>(p);
    }
    for (size_t i = 0; i < acc.size(); ++i) {
        float s = acc[i];
        // 轻微软限幅，避免叠加削波产生爆音
        if (s > 0.95f) s = 0.95f + (s - 0.95f) / (1.0f + (s - 0.95f) * 4.0f);
        else if (s < -0.95f) s = -0.95f + (s + 0.95f) / (1.0f - (s + 0.95f) * 4.0f);
        s = std::clamp(s, -1.0f, 1.0f);
        out[i] = static_cast<int16_t>(s * 32767.0f);
    }
    s_Voices.erase(std::remove_if(s_Voices.begin(), s_Voices.end(),
                                  [](const Voice& v) { return !v.alive; }),
                   s_Voices.end());
}

void FillAndQueue(int index) {
    {
        std::lock_guard<std::mutex> lock(s_Mutex);
        MixBuffer(s_Buffers[index].data(), kFramesPerBuffer);
    }
    s_Headers[index].dwBufferLength = static_cast<DWORD>(s_Buffers[index].size() * sizeof(int16_t));
    s_Headers[index].dwFlags &= ~WHDR_DONE;
    waveOutWrite(s_WaveOut, &s_Headers[index], sizeof(WAVEHDR));
}

void CALLBACK WaveOutProc(HWAVEOUT, UINT msg, DWORD_PTR, DWORD_PTR dwParam1, DWORD_PTR) {
    if (msg != WOM_DONE || s_Closing.load() || !s_Running.load()) return;
    auto* hdr = reinterpret_cast<WAVEHDR*>(dwParam1);
    const int index = static_cast<int>(hdr->dwUser);
    if (index < 0 || index >= kBufferCount) return;
    FillAndQueue(index);
}

} // namespace

bool Init() {
    if (s_TriedInit) return s_Available;
    s_TriedInit = true;
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = kChannels;
    fmt.nSamplesPerSec = kSampleRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = static_cast<WORD>(fmt.nChannels * fmt.wBitsPerSample / 8);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    fmt.cbSize = 0;
    if (waveOutOpen(&s_WaveOut, WAVE_MAPPER, &fmt, reinterpret_cast<DWORD_PTR>(&WaveOutProc),
                    static_cast<DWORD_PTR>(0), CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
        s_WaveOut = nullptr;
        std::cerr << "[Audio] 未找到可用的音频输出设备，音频已禁用" << std::endl;
        s_Available = false;
        return false;
    }
    for (int i = 0; i < kBufferCount; ++i) {
        s_Buffers[i].assign(static_cast<size_t>(kFramesPerBuffer) * kChannels, 0);
        std::memset(&s_Headers[i], 0, sizeof(WAVEHDR));
        s_Headers[i].lpData = reinterpret_cast<LPSTR>(s_Buffers[i].data());
        s_Headers[i].dwBufferLength = static_cast<DWORD>(s_Buffers[i].size() * sizeof(int16_t));
        s_Headers[i].dwUser = static_cast<DWORD_PTR>(i);
        waveOutPrepareHeader(s_WaveOut, &s_Headers[i], sizeof(WAVEHDR));
    }
    s_Closing.store(false);
    s_Running.store(true);
    for (int i = 0; i < kBufferCount; ++i) FillAndQueue(i);
    s_Available = true;
    std::cout << "[Audio] waveOut 混音器已启动 (44100Hz 立体声)" << std::endl;
    return true;
}

void Shutdown() {
    if (s_WaveOut) {
        s_Closing.store(true);
        s_Running.store(false);
        waveOutReset(s_WaveOut);
        for (int i = 0; i < kBufferCount; ++i) {
            waveOutUnprepareHeader(s_WaveOut, &s_Headers[i], sizeof(WAVEHDR));
        }
        waveOutClose(s_WaveOut);
        s_WaveOut = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(s_Mutex);
        s_Voices.clear();
        s_Clips.clear();
    }
    s_Available = false;
    s_TriedInit = false;
}

bool LoadSound(const std::string& name, const std::string& path) {
    auto clip = LoadWavFile(path);
    if (!clip) {
        std::cerr << "[Audio] 加载失败: " << path << std::endl;
        return false;
    }
    std::lock_guard<std::mutex> lock(s_Mutex);
    s_Clips[name] = clip;
    return true;
}

void Play(const std::string& name, float volume, bool loop) {
    if (!Init()) return;
    std::lock_guard<std::mutex> lock(s_Mutex);
    auto it = s_Clips.find(name);
    if (it == s_Clips.end()) return;
    Voice v;
    v.clip = it->second;
    v.volume = std::clamp(volume, 0.0f, 2.0f);
    v.loop = loop;
    v.music = false;
    s_Voices.push_back(std::move(v));
}

void PlayMusic(const std::string& name, float volume) {
    if (!Init()) return;
    std::lock_guard<std::mutex> lock(s_Mutex);
    auto it = s_Clips.find(name);
    if (it == s_Clips.end()) return;
    for (Voice& v : s_Voices) {
        if (v.music) v.alive = false;
    }
    Voice v;
    v.clip = it->second;
    v.volume = std::clamp(volume, 0.0f, 2.0f);
    v.loop = true;
    v.music = true;
    s_Voices.push_back(std::move(v));
}

void StopMusic() {
    std::lock_guard<std::mutex> lock(s_Mutex);
    for (Voice& v : s_Voices) {
        if (v.music) v.alive = false;
    }
}

void StopAll() {
    std::lock_guard<std::mutex> lock(s_Mutex);
    s_Voices.clear();
}

void Update() {
    // 声部清理由混音线程/Play时惰性完成；此处仅做一次快速清扫
    if (!s_Available) return;
    std::lock_guard<std::mutex> lock(s_Mutex);
    s_Voices.erase(std::remove_if(s_Voices.begin(), s_Voices.end(),
                                  [](const Voice& v) { return !v.alive; }),
                   s_Voices.end());
}

} // namespace Cubewright::Audio
#endif
