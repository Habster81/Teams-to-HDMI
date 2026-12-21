// Teams-to-HDMIOutput-Tool - plays the audio of one virtual device on an audio output (WASAPI)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "AudioOutput.h"

#include "../../common/SharedProtocol.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include <algorithm>
#include <vector>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

namespace thdmi {

namespace {
template <class T>
void safeRelease(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}
} // namespace

void AudioOutput::start(void* base, const std::wstring& endpointId, int delayMs)
{
    stop();
    m_base = base;
    m_target = base;
    m_endpoint = endpointId;
    m_delayMs = std::clamp(delayMs, 20, 500);
    m_stop = false;
    setError({});
    if (!base || endpointId.empty())
        return;
    m_running = true;
    m_thread = std::thread([this] { run(); });
}

void AudioOutput::setSource(void* base)
{
    m_target = base;
    if (!m_running)
        m_base = base;
}

void AudioOutput::stop()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
    m_running = false;
    m_channels = 0;
}

std::wstring AudioOutput::error() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_error;
}

void AudioOutput::setError(const std::wstring& e)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_error = e;
}

void AudioOutput::run()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // multimedia scheduling (MMCSS): steady audio without raising the whole process
    DWORD mmTask = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Audio", &mmTask);
    struct MmRevert {
        HANDLE h;
        ~MmRevert()
        {
            if (h)
                AvRevertMmThreadCharacteristics(h);
        }
    } mmRevert{mm};
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // one reader: the audio source of this output (other inputs are not read at all)
    struct Source {
        void* base = nullptr;
        long long readPos = -1;
        long long formatGen = -1;
        unsigned ch = 0;
        uint32_t committed = 0; // audio ring channels committed in this view (memory on demand)
        void* committedBase = nullptr;
        bool enabled = false;
        // positions the reader once per buffer; returns the frames available
        long long prepare(long long delayFrames)
        {
            if (!base)
                return 0;
            auto* block = static_cast<shm::DeviceBlock*>(base);
            enabled = block->audioEnabled != 0 && block->audioChannels > 0;
            const long long writePos = block->audioWritePos;
            ch = std::min<unsigned>(block->audioChannels, shm::kAudioMaxChannels);
            if (committedBase != base) {
                committedBase = base;
                committed = 0;
            }
            if (enabled && !shm::commitAudio(base, ch, committed))
                enabled = false;
            if (!enabled || formatGen != block->audioFormatGen) {
                formatGen = block->audioFormatGen;
                readPos = -1;
            }
            // keep the delay between Teams and the output constant (start, overrun, Teams restarted)
            if (enabled && (readPos < 0 || readPos > writePos || writePos - readPos > delayFrames + 48 * 150))
                readPos = std::max<long long>(0, writePos - delayFrames);
            return enabled ? writePos - readPos : 0;
        }
        void frame(long long i, float& l, float& r) const
        {
            const int32_t* s = shm::audioRing(base) + size_t((readPos + i) % shm::kAudioRingFrames) * ch;
            l = float(s[0]) / 2147483648.0f;
            r = ch > 1 ? float(s[1]) / 2147483648.0f : l;
        }
    };
    Source cur;
    cur.base = m_base;
    constexpr long long kRamp = 48 * 25; // 25 ms fade out, then 25 ms fade in on a source change
    bool switching = false;
    long long fadeOutPos = 0, fadeInPos = kRamp;

    while (!m_stop) {
        // ---- open the endpoint (retried every 2 s, e.g. after the monitor was switched on)
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&en));
        if (SUCCEEDED(hr))
            hr = en->GetDevice(m_endpoint.c_str(), &dev);
        if (SUCCEEDED(hr))
            hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        WAVEFORMATEXTENSIBLE fmt = {};
        if (SUCCEEDED(hr)) {
            fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
            fmt.Format.nChannels = 2;
            fmt.Format.nSamplesPerSec = 48000;
            fmt.Format.wBitsPerSample = 32;
            fmt.Format.nBlockAlign = 8;
            fmt.Format.nAvgBytesPerSec = 48000 * 8;
            fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
            fmt.Samples.wValidBitsPerSample = 32;
            fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
            fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
            const REFERENCE_TIME buffer = 100 * 10000; // 100 ms
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                                        | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                    buffer, 0, &fmt.Format, nullptr);
        }
        if (SUCCEEDED(hr))
            hr = client->SetEventHandle(event);
        if (SUCCEEDED(hr))
            hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
        UINT32 bufferFrames = 0;
        if (SUCCEEDED(hr))
            hr = client->GetBufferSize(&bufferFrames);
        if (SUCCEEDED(hr))
            hr = client->Start();
        if (FAILED(hr)) {
            wchar_t msg[96];
            swprintf(msg, 96, L"audio output unavailable (0x%08lx)", hr);
            setError(msg);
            safeRelease(render);
            safeRelease(client);
            safeRelease(dev);
            safeRelease(en);
            for (int i = 0; i < 20 && !m_stop; ++i)
                Sleep(100);
            continue;
        }
        setError({});

        // ---- play
        cur.readPos = -1;
        const long long delayFrames = 48LL * m_delayMs;
        bool deviceLost = false;
        while (!m_stop && !deviceLost) {
            WaitForSingleObject(event, 200);
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                deviceLost = true;
                break;
            }
            const UINT32 freeFrames = bufferFrames - padding;
            if (!freeFrames)
                continue;
            BYTE* data = nullptr;
            if (FAILED(render->GetBuffer(freeFrames, &data))) {
                deviceLost = true;
                break;
            }
            float* out = reinterpret_cast<float*>(data);
            // audio source changed (fallback or setting): fade the old one out, then the new one in
            void* target = m_target.load();
            if (target != cur.base && !switching) {
                switching = true;
                fadeOutPos = 0;
            }
            long long availCur = cur.prepare(delayFrames);
            if (switching && (fadeOutPos >= kRamp || availCur <= 0 || !cur.base)) {
                cur = Source{};
                cur.base = m_target.load();
                switching = false;
                fadeInPos = 0;
                availCur = cur.prepare(delayFrames);
            }
            m_channels = cur.enabled ? int(cur.ch) : 0;
            const UINT32 n = UINT32(std::min<long long>(std::max<long long>(availCur, 0), freeFrames));
            for (UINT32 i = 0; i < n; ++i) {
                float l = 0, r = 0;
                cur.frame(i, l, r);
                float g = 1.0f;
                if (switching)
                    g = std::max(0.0f, 1.0f - float(fadeOutPos + i) / float(kRamp));
                else if (fadeInPos < kRamp)
                    g = std::min(1.0f, float(fadeInPos + i) / float(kRamp));
                out[i * 2] = l * g;
                out[i * 2 + 1] = r * g;
            }
            cur.readPos += n;
            if (switching)
                fadeOutPos += n;
            else if (fadeInPos < kRamp)
                fadeInPos += n;
            for (UINT32 i = n; i < freeFrames; ++i) {
                out[i * 2] = 0.0f;
                out[i * 2 + 1] = 0.0f;
            }
            render->ReleaseBuffer(freeFrames, 0);
        }
        client->Stop();
        safeRelease(render);
        safeRelease(client);
        safeRelease(dev);
        safeRelease(en);
        if (deviceLost) {
            setError(L"audio output lost, retrying");
            for (int i = 0; i < 10 && !m_stop; ++i)
                Sleep(100);
        }
    }
    CloseHandle(event);
    CoUninitialize();
    m_channels = 0;
}

} // namespace thdmi
