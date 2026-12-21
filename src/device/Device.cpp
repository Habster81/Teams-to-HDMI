// Teams-to-HDMIOutput-Tool - virtual DeckLink output device (loaded into the Teams process)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Implements the playback part of the DeckLink API (SDK 12.x interfaces) without hardware.
// Frames and audio that Teams sends to the "device" are handed to the output program through
// shared memory (see SharedProtocol.h); the program shows them full screen on an HDMI monitor.
// Every call and every unknown interface request is written to the diagnostic log.
#include "Device.h"

#include "Chain.h"
#include "Log.h"
#include "../common/SharedProtocol.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace thdmi {

std::atomic<long> g_objects{0};
std::atomic<long> g_locks{0};
HMODULE g_module = nullptr;

namespace {

// ------------------------------------------------------------------ helpers
constexpr long kMaxAudioChannels = 16;
constexpr unsigned kMaxQueuedFrames = 60;

BSTR bstr(const std::wstring& s) { return SysAllocStringLen(s.data(), UINT(s.size())); }

std::wstring regString(HKEY root, const wchar_t* key, const wchar_t* value, const std::wstring& def)
{
    wchar_t buf[256];
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
        return buf;
    return def;
}

long long regInt(HKEY root, const wchar_t* key, const wchar_t* value, long long def)
{
    DWORD dw = 0, size = sizeof(dw);
    if (RegGetValueW(root, key, value, RRF_RT_REG_DWORD, nullptr, &dw, &size) == ERROR_SUCCESS)
        return dw;
    ULONGLONG qw = 0;
    size = sizeof(qw);
    if (RegGetValueW(root, key, value, RRF_RT_REG_QWORD, nullptr, &qw, &size) == ERROR_SUCCESS)
        return (long long)qw;
    const std::wstring s = regString(root, key, value, L"");
    if (!s.empty())
        return _wtoi64(s.c_str());
    return def;
}

double qpcSeconds()
{
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / freq;
}

// ------------------------------------------------------------------ display modes
struct ModeInfo {
    BMDDisplayMode mode;
    const wchar_t* name;
    long width, height;
    BMDTimeValue duration;
    BMDTimeScale scale;
    bool interlaced;
    int family; // 50 = PAL family, 60 = NTSC/60 family, 24 = film
};

const ModeInfo kModes[] = {
    {bmdModeHD1080p50, L"1080p50", 1920, 1080, 1000, 50000, false, 50},
    {bmdModeHD1080p25, L"1080p25", 1920, 1080, 1000, 25000, false, 50},
    {bmdModeHD1080i50, L"1080i50", 1920, 1080, 1000, 25000, true, 50},
    {bmdModeHD720p50, L"720p50", 1280, 720, 1000, 50000, false, 50},
    {bmdModeHD1080p5994, L"1080p59.94", 1920, 1080, 1001, 60000, false, 60},
    {bmdModeHD1080p6000, L"1080p60", 1920, 1080, 1000, 60000, false, 60},
    {bmdModeHD1080p2997, L"1080p29.97", 1920, 1080, 1001, 30000, false, 60},
    {bmdModeHD1080p30, L"1080p30", 1920, 1080, 1000, 30000, false, 60},
    {bmdModeHD1080i5994, L"1080i59.94", 1920, 1080, 1001, 30000, true, 60},
    {bmdModeHD1080i6000, L"1080i60", 1920, 1080, 1000, 30000, true, 60},
    {bmdModeHD720p5994, L"720p59.94", 1280, 720, 1001, 60000, false, 60},
    {bmdModeHD720p60, L"720p60", 1280, 720, 1000, 60000, false, 60},
    {bmdModeHD1080p2398, L"1080p23.98", 1920, 1080, 1001, 24000, false, 24},
    {bmdModeHD1080p24, L"1080p24", 1920, 1080, 1000, 24000, false, 24},
};

// Formats offered to Teams: HKCU ...\Devices  Formats = "all" | "50" | "60"
bool modeAllowed(const ModeInfo& m)
{
    const std::wstring f = regString(HKEY_CURRENT_USER, shm::kRegKey, L"Formats", L"all");
    if (f == L"50")
        return m.family == 50;
    if (f == L"60")
        return m.family == 60;
    return true;
}

const ModeInfo* findMode(BMDDisplayMode mode)
{
    for (const auto& m : kModes)
        if (m.mode == mode)
            return &m;
    return nullptr;
}

bool pixelFormatSupported(BMDPixelFormat pf)
{
    return pf == bmdFormat8BitYUV || pf == bmdFormat10BitYUV || pf == bmdFormat8BitBGRA || pf == bmdFormat8BitARGB;
}

uint32_t toShmFormat(BMDPixelFormat pf)
{
    switch (pf) {
    case bmdFormat8BitYUV: return shm::PixUYVY8;
    case bmdFormat10BitYUV: return shm::PixV210;
    case bmdFormat8BitBGRA: return shm::PixBGRA8;
    case bmdFormat8BitARGB: return shm::PixARGB8;
    default: return shm::PixNone;
    }
}

long minRowBytes(BMDPixelFormat pf, long width)
{
    switch (pf) {
    case bmdFormat8BitYUV: return width * 2;
    case bmdFormat10BitYUV: return ((width + 47) / 48) * 128;
    default: return width * 4;
    }
}

// ------------------------------------------------------------------ base class
template <class Primary>
class ComObject : public Primary {
public:
    ComObject() { ++g_objects; }
    virtual ~ComObject() { --g_objects; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --m_ref;
        if (r == 0)
            delete this;
        return r;
    }

protected:
    std::atomic<ULONG> m_ref{1};
};

#define THDMI_QI_LOG(cls, riid) logf("%s::QueryInterface %s -> E_NOINTERFACE", cls, guidName(riid).c_str())

// ------------------------------------------------------------------ display mode objects
class DisplayModeImpl final : public ComObject<IDeckLinkDisplayMode> {
public:
    explicit DisplayModeImpl(const ModeInfo& m) : m_mode(m) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkDisplayMode)) {
            *ppv = static_cast<IDeckLinkDisplayMode*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        THDMI_QI_LOG("DisplayMode", riid);
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetName(BSTR* name) override
    {
        if (!name)
            return E_POINTER;
        *name = bstr(m_mode.name);
        return S_OK;
    }
    BMDDisplayMode STDMETHODCALLTYPE GetDisplayMode() override { return m_mode.mode; }
    long STDMETHODCALLTYPE GetWidth() override { return m_mode.width; }
    long STDMETHODCALLTYPE GetHeight() override { return m_mode.height; }
    HRESULT STDMETHODCALLTYPE GetFrameRate(BMDTimeValue* duration, BMDTimeScale* scale) override
    {
        if (duration)
            *duration = m_mode.duration;
        if (scale)
            *scale = m_mode.scale;
        return S_OK;
    }
    BMDFieldDominance STDMETHODCALLTYPE GetFieldDominance() override
    {
        return m_mode.interlaced ? bmdUpperFieldFirst : bmdProgressiveFrame;
    }
    BMDDisplayModeFlags STDMETHODCALLTYPE GetFlags() override { return bmdDisplayModeColorspaceRec709; }

private:
    ModeInfo m_mode;
};

class DisplayModeIteratorImpl final : public ComObject<IDeckLinkDisplayModeIterator> {
public:
    DisplayModeIteratorImpl()
    {
        for (const auto& m : kModes)
            if (modeAllowed(m))
                m_modes.push_back(&m);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkDisplayModeIterator)) {
            *ppv = static_cast<IDeckLinkDisplayModeIterator*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        THDMI_QI_LOG("DisplayModeIterator", riid);
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Next(IDeckLinkDisplayMode** mode) override
    {
        if (!mode)
            return E_POINTER;
        *mode = nullptr;
        if (m_pos >= m_modes.size())
            return S_FALSE;
        *mode = new DisplayModeImpl(*m_modes[m_pos++]);
        return S_OK;
    }

private:
    std::vector<const ModeInfo*> m_modes;
    size_t m_pos = 0;
};

// ------------------------------------------------------------------ video frame
class VideoFrameImpl final : public ComObject<IDeckLinkMutableVideoFrame> {
public:
    VideoFrameImpl(long w, long h, long rowBytes, BMDPixelFormat pf, BMDFrameFlags flags)
        : m_w(w), m_h(h), m_row(rowBytes), m_pf(pf), m_flags(flags)
    {
        m_bytes = static_cast<uint8_t*>(_aligned_malloc(size_t(rowBytes) * size_t(h), 64));
        if (m_bytes)
            memset(m_bytes, 0, size_t(rowBytes) * size_t(h));
    }
    ~VideoFrameImpl() override { _aligned_free(m_bytes); }
    bool valid() const { return m_bytes != nullptr; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkVideoFrame)
            || IsEqualIID(riid, IID_IDeckLinkMutableVideoFrame)) {
            *ppv = static_cast<IDeckLinkMutableVideoFrame*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        logRated("frameqi", "VideoFrame::QueryInterface %s -> E_NOINTERFACE", guidName(riid).c_str());
        return E_NOINTERFACE;
    }
    long STDMETHODCALLTYPE GetWidth() override { return m_w; }
    long STDMETHODCALLTYPE GetHeight() override { return m_h; }
    long STDMETHODCALLTYPE GetRowBytes() override { return m_row; }
    BMDPixelFormat STDMETHODCALLTYPE GetPixelFormat() override { return m_pf; }
    BMDFrameFlags STDMETHODCALLTYPE GetFlags() override { return m_flags; }
    HRESULT STDMETHODCALLTYPE GetBytes(void** buffer) override
    {
        if (!buffer)
            return E_POINTER;
        *buffer = m_bytes;
        return m_bytes ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetTimecode(BMDTimecodeFormat, IDeckLinkTimecode** tc) override
    {
        if (tc)
            *tc = nullptr;
        return S_FALSE; // no timecode
    }
    HRESULT STDMETHODCALLTYPE GetAncillaryData(IDeckLinkVideoFrameAncillary** anc) override
    {
        if (anc)
            *anc = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE SetFlags(BMDFrameFlags f) override
    {
        m_flags = f;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTimecode(BMDTimecodeFormat, IDeckLinkTimecode*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTimecodeFromComponents(BMDTimecodeFormat, unsigned char, unsigned char, unsigned char,
                                                        unsigned char, BMDTimecodeFlags) override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetAncillaryData(IDeckLinkVideoFrameAncillary*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTimecodeUserBits(BMDTimecodeFormat, BMDTimecodeUserBits) override { return S_OK; }

private:
    long m_w, m_h, m_row;
    BMDPixelFormat m_pf;
    BMDFrameFlags m_flags;
    uint8_t* m_bytes = nullptr;
};

// ------------------------------------------------------------------ output runtime (one per device per process)
class OutputRuntime {
public:
    explicit OutputRuntime(int index) : m_index(index) {}
    ~OutputRuntime() { shutdown(); }

    int index() const { return m_index; }

    bool busyByOtherProcess()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return otherWriterLocked();
    }
    BMDDisplayMode currentMode()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_videoEnabled && m_mode ? m_mode->mode : bmdModeUnknown;
    }
    BMDPixelFormat lastPixelFormat()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPixelFormat;
    }
    bool videoEnabled()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_videoEnabled;
    }

    HRESULT enableVideo(BMDDisplayMode mode, BMDVideoOutputFlags flags)
    {
        const ModeInfo* m = findMode(mode);
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m) {
            logf("Output%d EnableVideoOutput %s: unsupported mode", m_index, modeName(mode).c_str());
            return E_INVALIDARG;
        }
        if (!openMapping())
            return E_FAIL;
        if (otherWriterLocked()) {
            logf("Output%d EnableVideoOutput: device is used by another process (pid %ld)", m_index,
                 m_map.block()->writerPid);
            return E_ACCESSDENIED;
        }
        m_mode = m;
        m_videoEnabled = true;
        m_period = double(m->duration) / double(m->scale);
        shm::DeviceBlock* b = m_map.block();
        b->displayMode = uint32_t(m->mode);
        b->width = uint32_t(m->width);
        b->height = uint32_t(m->height);
        b->fpsNum = uint32_t(m->scale);
        b->fpsDen = uint32_t(m->duration);
        b->interlaced = m->interlaced ? 1 : 0;
        WideCharToMultiByte(CP_UTF8, 0, m->name, -1, b->modeName, sizeof(b->modeName), nullptr, nullptr);
        wchar_t exe[MAX_PATH] = L"";
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const wchar_t* base = wcsrchr(exe, L'\\');
        wcsncpy_s(b->writerExe, base ? base + 1 : exe, _TRUNCATE);
        InterlockedExchange(&b->writerPid, LONG(GetCurrentProcessId()));
        InterlockedExchange(&b->state, shm::StateEnabled);
        InterlockedExchange64(&b->writerHeartbeat, LONG64(GetTickCount64()));
        logf("Output%d EnableVideoOutput %s flags=0x%x", m_index, modeName(mode).c_str(), unsigned(flags));
        ensureWorkerLocked();
        return S_OK;
    }

    HRESULT disableVideo()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        logf("Output%d DisableVideoOutput", m_index);
        if (!m_videoEnabled)
            return S_OK;
        m_videoEnabled = false;
        m_playing = false;
        flushQueueLocked();
        releaseOwnershipLocked();
        m_cv.notify_all();
        return S_OK;
    }

    HRESULT displaySync(IDeckLinkVideoFrame* frame)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_videoEnabled)
            return E_ACCESSDENIED;
        logRated("displaysync", "Output%d DisplayVideoFrameSync", m_index);
        return publishLocked(frame) ? S_OK : E_FAIL;
    }

    HRESULT schedule(IDeckLinkVideoFrame* frame, BMDTimeValue time, BMDTimeValue duration, BMDTimeScale scale)
    {
        if (!frame || scale <= 0)
            return E_INVALIDARG;
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_videoEnabled)
            return E_ACCESSDENIED;
        if (m_queue.size() >= kMaxQueuedFrames) {
            logRated("queuefull", "Output%d ScheduleVideoFrame: queue full", m_index);
            return E_OUTOFMEMORY;
        }
        frame->AddRef();
        Scheduled s{frame, double(time) / double(scale), double(duration) / double(scale)};
        auto it = std::upper_bound(m_queue.begin(), m_queue.end(), s,
                                   [](const Scheduled& a, const Scheduled& b) { return a.start < b.start; });
        m_queue.insert(it, s);
        logRated("schedule", "Output%d ScheduleVideoFrame t=%lld d=%lld scale=%lld queued=%zu", m_index,
                 (long long)time, (long long)duration, (long long)scale, m_queue.size());
        return S_OK;
    }

    HRESULT setVideoCallback(IDeckLinkVideoOutputCallback* cb)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (cb)
            cb->AddRef();
        if (m_videoCb)
            m_releaseLater.push_back(m_videoCb);
        m_videoCb = cb;
        logf("Output%d SetScheduledFrameCompletionCallback %p", m_index, (void*)cb);
        return S_OK;
    }

    HRESULT bufferedFrames(unsigned* count)
    {
        if (!count)
            return E_POINTER;
        std::lock_guard<std::mutex> lock(m_mutex);
        *count = unsigned(m_queue.size());
        return S_OK;
    }

    HRESULT enableAudio(BMDAudioSampleRate rate, BMDAudioSampleType type, unsigned channels, BMDAudioOutputStreamType st)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        logf("Output%d EnableAudioOutput rate=%u type=%u channels=%u stream=%u", m_index, unsigned(rate),
             unsigned(type), channels, unsigned(st));
        if (rate != bmdAudioSampleRate48kHz || (type != bmdAudioSampleType16bitInteger && type != bmdAudioSampleType32bitInteger)
            || channels < 1 || channels > unsigned(kMaxAudioChannels))
            return E_INVALIDARG;
        if (!openMapping())
            return E_FAIL;
        if (!shm::commitAudio(m_map.base, channels, m_audioCommitted)) {
            logf("Output%d audio ring could not be committed (error %lu)", m_index, GetLastError());
            return E_OUTOFMEMORY;
        }
        updateCommittedLocked();
        m_audioEnabled = true;
        m_audioChannels = channels;
        m_audioType = type;
        m_fifo.assign(size_t(48000) * 2 * channels, 0);
        m_fifoRead = m_fifoWrite = 0;
        m_peak.fill(0);
        m_peakFrames = 0;
        m_audioSync = false;
        shm::DeviceBlock* b = m_map.block();
        b->audioChannels = channels;
        b->audioSampleType = unsigned(type);
        b->audioRate = 48000;
        InterlockedIncrement64(&b->audioFormatGen);
        InterlockedExchange(&b->audioEnabled, 1);
        ensureWorkerLocked();
        return S_OK;
    }

    HRESULT disableAudio()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        logf("Output%d DisableAudioOutput", m_index);
        m_audioEnabled = false;
        m_prerolling = false;
        m_fifoRead = m_fifoWrite = 0;
        if (m_map.base)
            InterlockedExchange(&m_map.block()->audioEnabled, 0);
        m_cv.notify_all();
        return S_OK;
    }

    HRESULT writeAudio(void* buffer, unsigned frames, unsigned* written, bool sync)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_audioEnabled)
            return E_ACCESSDENIED;
        if (!buffer && frames)
            return E_POINTER;
        if (sync)
            m_audioSync = true;
        const size_t capacityFrames = m_fifo.size() / m_audioChannels;
        const size_t freeFrames = capacityFrames - size_t(m_fifoWrite - m_fifoRead);
        const unsigned n = unsigned(std::min<size_t>(frames, freeFrames));
        const unsigned ch = m_audioChannels;
        for (unsigned i = 0; i < n; ++i) {
            const size_t dst = size_t((m_fifoWrite + i) % capacityFrames) * ch;
            if (m_audioType == bmdAudioSampleType16bitInteger) {
                const int16_t* src = static_cast<const int16_t*>(buffer) + size_t(i) * ch;
                for (unsigned c = 0; c < ch; ++c)
                    m_fifo[dst + c] = int32_t(src[c]) * 65536;
            } else {
                memcpy(&m_fifo[dst], static_cast<const int32_t*>(buffer) + size_t(i) * ch, ch * sizeof(int32_t));
            }
            for (unsigned c = 0; c < ch; ++c) {
                const long long a = std::llabs((long long)m_fifo[dst + c]);
                if (a > m_peak[c])
                    m_peak[c] = a;
            }
        }
        m_fifoWrite += n;
        // level per channel once per second: shows in the log whether this output gets its own participant's audio
        m_peakFrames += n;
        if (m_peakFrames >= 48000) {
            std::string levels;
            for (unsigned c = 0; c < ch; ++c) {
                char buf[24];
                if (m_peak[c] > 0)
                    snprintf(buf, sizeof buf, "%s%.1f", c ? " " : "", 20.0 * std::log10(double(m_peak[c]) / 2147483648.0));
                else
                    snprintf(buf, sizeof buf, "%s-inf", c ? " " : "");
                levels += buf;
                m_peak[c] = 0;
            }
            logf("Output%d audio peak dBFS last %.1f s, %u ch %s: %s", m_index, double(m_peakFrames) / 48000.0, ch,
                 m_audioType == bmdAudioSampleType16bitInteger ? "16 bit" : "32 bit", levels.c_str());
            m_peakFrames = 0;
        }
        if (written)
            *written = n;
        logRated(sync ? "audiosync" : "audiosched", "Output%d %s frames=%u accepted=%u buffered=%llu", m_index,
                 sync ? "WriteAudioSamplesSync" : "ScheduleAudioSamples", frames, n,
                 (unsigned long long)(m_fifoWrite - m_fifoRead));
        return S_OK;
    }

    HRESULT bufferedAudio(unsigned* count)
    {
        if (!count)
            return E_POINTER;
        std::lock_guard<std::mutex> lock(m_mutex);
        *count = unsigned(m_fifoWrite - m_fifoRead);
        return S_OK;
    }

    HRESULT flushAudio()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_fifoRead = m_fifoWrite;
        return S_OK;
    }

    HRESULT preroll(bool begin)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        logf("Output%d %s", m_index, begin ? "BeginAudioPreroll" : "EndAudioPreroll");
        m_prerolling = begin;
        m_cv.notify_all();
        return S_OK;
    }

    HRESULT setAudioCallback(IDeckLinkAudioOutputCallback* cb)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (cb)
            cb->AddRef();
        if (m_audioCb)
            m_releaseLater.push_back(m_audioCb);
        m_audioCb = cb;
        logf("Output%d SetAudioCallback %p", m_index, (void*)cb);
        return S_OK;
    }

    HRESULT start(BMDTimeValue startTime, BMDTimeScale scale, double speed)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        logf("Output%d StartScheduledPlayback start=%lld scale=%lld speed=%.3f queued=%zu", m_index,
             (long long)startTime, (long long)scale, speed, m_queue.size());
        if (!m_videoEnabled || scale <= 0)
            return E_ACCESSDENIED;
        m_playing = true;
        m_speed = speed > 0 ? speed : 1.0;
        m_streamStart = double(startTime) / double(scale);
        m_qpcStart = qpcSeconds();
        m_audioConsumed = 0;
        if (m_map.base)
            InterlockedExchange(&m_map.block()->state, shm::StatePlaying);
        m_cv.notify_all();
        return S_OK;
    }

    HRESULT stop(BMDTimeValue stopAt, BMDTimeValue* actual, BMDTimeScale scale)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        logf("Output%d StopScheduledPlayback at=%lld scale=%lld", m_index, (long long)stopAt, (long long)scale);
        const double now = streamTimeLocked();
        if (actual && scale > 0)
            *actual = BMDTimeValue(std::llround(now * double(scale)));
        if (!m_playing)
            return S_OK;
        m_playing = false;
        m_stoppedAt = now;
        flushQueueLocked();
        m_notifyStopped = true;
        if (m_map.base && m_videoEnabled)
            InterlockedExchange(&m_map.block()->state, shm::StateEnabled);
        m_cv.notify_all();
        return S_OK;
    }

    HRESULT isRunning(BOOL* active)
    {
        if (!active)
            return E_POINTER;
        std::lock_guard<std::mutex> lock(m_mutex);
        *active = m_playing ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT streamTime(BMDTimeScale scale, BMDTimeValue* time, double* speed)
    {
        if (scale <= 0)
            return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (time)
            *time = BMDTimeValue(std::llround(streamTimeLocked() * double(scale)));
        if (speed)
            *speed = m_playing ? m_speed : 0.0;
        return S_OK;
    }

    HRESULT hardwareClock(BMDTimeScale scale, BMDTimeValue* hw, BMDTimeValue* inFrame, BMDTimeValue* perFrame)
    {
        if (scale <= 0)
            return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(m_mutex);
        const double t = qpcSeconds();
        const BMDTimeValue now = BMDTimeValue(std::llround(t * double(scale)));
        const BMDTimeValue ticks = std::max<BMDTimeValue>(1, BMDTimeValue(std::llround(m_period * double(scale))));
        if (hw)
            *hw = now;
        if (perFrame)
            *perFrame = ticks;
        if (inFrame)
            *inFrame = now % ticks;
        return S_OK;
    }

    HRESULT completionTimestamp(IDeckLinkVideoFrame* frame, BMDTimeScale scale, BMDTimeValue* ts)
    {
        if (!ts || scale <= 0)
            return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(m_mutex);
        for (size_t i = 1; i <= m_completionTimes.size(); ++i) { // newest first
            const CompletionTime& c = m_completionTimes[(m_completionNext + m_completionTimes.size() - i) % m_completionTimes.size()];
            if (c.frame == frame) {
                *ts = BMDTimeValue(std::llround(c.time * double(scale)));
                return S_OK;
            }
        }
        return E_FAIL;
    }

    void shutdown()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_videoEnabled = false;
        m_audioEnabled = false;
        m_playing = false;
        m_stopWorker = true;
        flushQueueLocked();
        releaseOwnershipLocked();
        m_cv.notify_all();
        lock.unlock();
        if (m_worker.joinable() && m_worker.get_id() != std::this_thread::get_id())
            m_worker.join();
        else if (m_worker.joinable())
            m_worker.detach();
        lock.lock();
        // callbacks still held: release them now (frames were released by the worker or below)
        for (auto& c : m_pendingCompletions)
            c.frame->Release();
        m_pendingCompletions.clear();
        for (IUnknown* u : m_releaseLater)
            u->Release();
        m_releaseLater.clear();
        if (m_videoCb)
            m_videoCb->Release();
        if (m_audioCb)
            m_audioCb->Release();
        m_videoCb = nullptr;
        m_audioCb = nullptr;
    }

private:
    struct Scheduled {
        IDeckLinkVideoFrame* frame;
        double start;
        double duration;
    };
    struct Completion {
        IDeckLinkVideoFrame* frame;
        BMDOutputFrameCompletionResult result;
    };

    bool openMapping()
    {
        if (m_map.base)
            return true;
        if (!m_map.open(m_index)) {
            logf("Output%d: shared memory could not be opened (error %lu)", m_index, GetLastError());
            return false;
        }
        for (auto& c : m_slotCommitted)
            c = 0;
        m_audioCommitted = 0;
        return true;
    }

    // what this device has committed in the shared memory (for the resource display of the program)
    void updateCommittedLocked()
    {
        uint64_t bytes = shm::kHeaderBytes + uint64_t(m_audioCommitted) * shm::kAudioRingFrames * sizeof(int32_t);
        for (uint32_t c : m_slotCommitted)
            bytes += c;
        if (m_map.base && m_map.block()->committedBytes < LONG64(bytes))
            InterlockedExchange64(&m_map.block()->committedBytes, LONG64(bytes));
    }

    bool otherWriterLocked()
    {
        if (!m_map.base && !openMapping())
            return false;
        shm::DeviceBlock* b = m_map.block();
        const DWORD pid = DWORD(b->writerPid);
        if (!pid || pid == GetCurrentProcessId() || b->state == shm::StateIdle)
            return false;
        const ULONGLONG age = GetTickCount64() - ULONGLONG(b->writerHeartbeat);
        return age < shm::kHeartbeatTimeoutMs && shm::processAlive(pid);
    }

    void releaseOwnershipLocked()
    {
        if (!m_map.base)
            return;
        shm::DeviceBlock* b = m_map.block();
        if (DWORD(b->writerPid) == GetCurrentProcessId()) {
            InterlockedExchange(&b->state, shm::StateIdle);
            InterlockedExchange(&b->writerPid, 0);
        }
    }

    void flushQueueLocked()
    {
        for (const auto& s : m_queue)
            m_pendingCompletions.push_back({s.frame, bmdOutputFrameFlushed});
        m_queue.clear();
    }

    double streamTimeLocked() const
    {
        if (!m_playing)
            return m_stoppedAt;
        return m_streamStart + (qpcSeconds() - m_qpcStart) * m_speed;
    }

    void ensureWorkerLocked()
    {
        m_stopWorker = false;
        if (m_workerRunning)
            return;
        if (m_worker.joinable())
            m_worker.join(); // finished thread
        m_workerRunning = true;
        m_worker = std::thread([this] { workerLoop(); });
    }

    bool publishLocked(IDeckLinkVideoFrame* frame)
    {
        if (!frame || !m_map.base)
            return false;
        const long w = frame->GetWidth(), h = frame->GetHeight(), row = frame->GetRowBytes();
        const BMDPixelFormat pf = frame->GetPixelFormat();
        void* bytes = nullptr;
        if (FAILED(frame->GetBytes(&bytes)) || !bytes) {
            logRated("nobytes", "Output%d frame without bytes (GetBytes failed)", m_index);
            return false;
        }
        const uint32_t fmt = toShmFormat(pf);
        if (!fmt || w <= 0 || h <= 0 || row < minRowBytes(pf, w)
            || uint64_t(row) * uint64_t(h) > shm::kSlotBytes) {
            logRated("badframe", "Output%d unsupported frame %ldx%ld row=%ld %s", m_index, w, h, row,
                     pixelFormatName(pf).c_str());
            return false;
        }
        shm::DeviceBlock* b = m_map.block();
        const int slot = int((b->latestSlot + 1) % shm::kSlots);
        // memory for the slot only as large as this format needs (committed once per format change)
        if (!shm::commitSlot(m_map.base, slot, uint64_t(row) * uint64_t(h), m_slotCommitted[slot])) {
            logRated("commit", "Output%d video slot could not be committed (error %lu)", m_index, GetLastError());
            return false;
        }
        updateCommittedLocked();
        shm::VideoSlot& s = b->videoSlots[slot];
        const LONG64 seq = s.seq;
        InterlockedExchange64(&s.seq, seq + 1); // odd: writing
        memcpy(shm::videoSlotData(m_map.base, slot), bytes, size_t(row) * size_t(h));
        s.width = uint32_t(w);
        s.height = uint32_t(h);
        s.rowBytes = uint32_t(row);
        s.format = fmt;
        s.tick = int64_t(GetTickCount64());
        InterlockedExchange64(&s.seq, seq + 2); // even: complete
        InterlockedExchange64(&b->latestSlot, slot);
        InterlockedIncrement64(&b->latestSeq);
        InterlockedIncrement64(&b->framesReceived);
        b->pixelFormat = fmt;
        if (m_map.frameEvent)
            SetEvent(m_map.frameEvent);
        // hot path: no logging work per frame, only on format changes and for the first frames
        if (pf != m_lastPixelFormat || w != m_lastWidth || h != m_lastHeight) {
            logf("Output%d video %ldx%ld %s (mode %s), %lld KB shared memory", m_index, w, h,
                 pixelFormatName(pf).c_str(), m_mode ? modeName(m_mode->mode).c_str() : "?",
                 (long long)(b->committedBytes / 1024));
            m_framesLogged = 0;
        }
        m_lastPixelFormat = pf;
        m_lastWidth = w;
        m_lastHeight = h;
        if (m_framesLogged < 3 && logActive()) {
            ++m_framesLogged;
            logf("Output%d frame %ldx%ld row=%ld -> slot %d", m_index, w, h, row, slot);
        }
        return true;
    }

    void pushAudioLocked(double now)
    {
        if (!m_audioEnabled || !m_map.base)
            return;
        // audio leaves the device in real time, aligned to the video clock
        const bool running = m_audioSync || m_playing;
        if (!running)
            return;
        if (m_audioClockStart < 0) {
            m_audioClockStart = now;
            m_audioConsumed = 0;
        }
        const long long target = (long long)((now - m_audioClockStart) * 48000.0);
        long long want = target - m_audioConsumed;
        if (want <= 0)
            return;
        if (want > 48000) { // the clock jumped (debugger, suspend): resync
            m_audioClockStart = now;
            m_audioConsumed = 0;
            return;
        }
        m_audioConsumed += want;
        const unsigned ch = m_audioChannels;
        const size_t capacityFrames = m_fifo.size() / ch;
        const unsigned long long avail = m_fifoWrite - m_fifoRead;
        const unsigned long long n = std::min<unsigned long long>(avail, (unsigned long long)want);
        shm::DeviceBlock* b = m_map.block();
        int32_t* ring = shm::audioRing(m_map.base);
        long long pos = b->audioWritePos;
        for (unsigned long long i = 0; i < n; ++i) {
            const size_t src = size_t((m_fifoRead + i) % capacityFrames) * ch;
            const size_t dst = size_t((unsigned long long)(pos + (long long)i) % shm::kAudioRingFrames) * ch;
            memcpy(ring + dst, &m_fifo[src], ch * sizeof(int32_t));
        }
        m_fifoRead += n;
        InterlockedExchange64(&b->audioWritePos, pos + (long long)n);
        if (n < (unsigned long long)want)
            logRated("underrun", "Output%d audio underrun: needed %lld, had %llu", m_index, want,
                     (unsigned long long)n);
    }

    void workerLoop()
    {
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer)
            timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        double next = qpcSeconds();
        logf("Output%d worker started", m_index);
        // reused every period: no allocations in the frame loop
        std::vector<Completion> completions;
        std::vector<IUnknown*> releases;
        completions.reserve(16);
        releases.reserve(16);
        for (;;) {
            completions.clear();
            releases.clear();
            IDeckLinkVideoOutputCallback* vcb = nullptr;
            IDeckLinkAudioOutputCallback* acb = nullptr;
            bool callAudio = false, prerollCall = false, notifyStopped = false;
            double period = 0.02;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                const bool active = m_videoEnabled || m_audioEnabled;
                if (m_stopWorker || (!active && m_pendingCompletions.empty() && !m_notifyStopped)) {
                    m_workerRunning = false;
                    break;
                }
                period = m_videoEnabled ? m_period : 0.02;
                const double tnow = qpcSeconds();
                if (m_map.base) {
                    InterlockedExchange64(&m_map.block()->writerHeartbeat, LONG64(GetTickCount64()));
                    InterlockedExchange64(&m_map.block()->framesDropped, m_dropped);
                }
                if (m_playing && m_videoEnabled) {
                    const double now = streamTimeLocked();
                    // all frames whose start time has come; the newest is shown, older ones were too late
                    size_t due = 0;
                    while (due < m_queue.size() && m_queue[due].start <= now + period * 0.5)
                        ++due;
                    if (due > 0) {
                        for (size_t i = 0; i + 1 < due; ++i) {
                            completions.push_back({m_queue[i].frame, bmdOutputFrameDropped});
                            ++m_dropped;
                        }
                        const Scheduled& show = m_queue[due - 1];
                        publishLocked(show.frame);
                        const bool late = show.start + std::max(show.duration, period) < now - period * 0.5;
                        completions.push_back({show.frame, late ? bmdOutputFrameDisplayedLate : bmdOutputFrameCompleted});
                        m_completionTimes[m_completionNext] = {show.frame, tnow};
                        m_completionNext = (m_completionNext + 1) % m_completionTimes.size();
                        m_queue.erase(m_queue.begin(), m_queue.begin() + ptrdiff_t(due));
                    }
                }
                pushAudioLocked(tnow);
                if (!m_audioEnabled)
                    m_audioClockStart = -1;
                for (auto& c : m_pendingCompletions)
                    completions.push_back(c);
                m_pendingCompletions.clear();
                releases.swap(m_releaseLater);
                notifyStopped = m_notifyStopped;
                m_notifyStopped = false;
                vcb = m_videoCb;
                if (vcb)
                    vcb->AddRef();
                acb = m_audioCb;
                if (acb) {
                    acb->AddRef();
                    callAudio = m_audioEnabled && (m_playing || m_audioSync);
                    prerollCall = m_audioEnabled && m_prerolling && !m_playing;
                }
            }
            // ---- callbacks without holding the lock (the application may call back into the device)
            for (const auto& c : completions) {
                if (vcb)
                    vcb->ScheduledFrameCompleted(c.frame, c.result);
                c.frame->Release();
            }
            if (notifyStopped && vcb) {
                logf("Output%d ScheduledPlaybackHasStopped", m_index);
                vcb->ScheduledPlaybackHasStopped();
            }
            if (acb && (callAudio || prerollCall))
                acb->RenderAudioSamples(prerollCall ? TRUE : FALSE);
            if (vcb)
                vcb->Release();
            if (acb)
                acb->Release();
            for (IUnknown* u : releases)
                u->Release();

            // ---- wait for the next frame period (drift free)
            next += period;
            double now = qpcSeconds();
            if (next < now - period * 4)
                next = now; // fell behind (suspend): restart the cadence
            double wait = next - now;
            if (wait > 0) {
                if (timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -LONGLONG(wait * 1e7);
                    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(timer, DWORD(wait * 1000) + 50);
                } else {
                    Sleep(DWORD(wait * 1000));
                }
            }
        }
        if (timer)
            CloseHandle(timer);
        logf("Output%d worker stopped", m_index);
    }

    const int m_index;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    shm::Mapping m_map;
    const ModeInfo* m_mode = nullptr;
    double m_period = 0.02;
    bool m_videoEnabled = false;
    bool m_audioEnabled = false;
    bool m_playing = false;
    bool m_prerolling = false;
    bool m_audioSync = false;
    bool m_notifyStopped = false;
    double m_speed = 1.0;
    double m_streamStart = 0;
    double m_qpcStart = 0;
    double m_stoppedAt = 0;
    double m_audioClockStart = -1;
    long long m_audioConsumed = 0;
    std::deque<Scheduled> m_queue;
    std::vector<Completion> m_pendingCompletions;
    std::vector<IUnknown*> m_releaseLater;
    // completion times of the last frames (GetFrameCompletionReferenceTimestamp), a ring: no allocation per frame
    struct CompletionTime {
        IDeckLinkVideoFrame* frame = nullptr;
        double time = 0;
    };
    std::array<CompletionTime, 64> m_completionTimes{};
    size_t m_completionNext = 0;
    uint32_t m_slotCommitted[shm::kSlots] = {};
    uint32_t m_audioCommitted = 0;
    int m_framesLogged = 0;
    IDeckLinkVideoOutputCallback* m_videoCb = nullptr;
    IDeckLinkAudioOutputCallback* m_audioCb = nullptr;
    BMDPixelFormat m_lastPixelFormat = bmdFormatUnspecified;
    long m_lastWidth = 0, m_lastHeight = 0;
    unsigned m_audioChannels = 2;
    BMDAudioSampleType m_audioType = bmdAudioSampleType16bitInteger;
    std::vector<int32_t> m_fifo;
    unsigned long long m_fifoRead = 0, m_fifoWrite = 0;
    long long m_dropped = 0;
    std::array<long long, kMaxAudioChannels> m_peak{};
    unsigned long long m_peakFrames = 0;
    std::thread m_worker;
    bool m_workerRunning = false;
    bool m_stopWorker = false;
};

std::mutex g_runtimeMutex;
// Intentionally never destroyed: at process exit the host's callbacks and frames may already be gone and
// the worker threads are killed, so a static destructor would call into freed objects. The OS cleans up.
std::shared_ptr<OutputRuntime>* const g_runtimes = new std::shared_ptr<OutputRuntime>[shm::kMaxDevices];

std::shared_ptr<OutputRuntime> runtimeFor(int index)
{
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    auto& r = g_runtimes[std::clamp(index, 1, shm::kMaxDevices) - 1];
    if (!r) {
        // a runtime owns a worker thread running code of this DLL: never let COM unload it afterwards
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&runtimeFor), &self);
        r = std::make_shared<OutputRuntime>(index);
    }
    return r;
}

// ------------------------------------------------------------------ device
class DeviceImpl;

// Tear-off interfaces share the lifetime and QueryInterface of the device.
#define THDMI_TEAROFF_IUNKNOWN                                                                                   \
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;                                 \
    ULONG STDMETHODCALLTYPE AddRef() override;                                                                   \
    ULONG STDMETHODCALLTYPE Release() override;

class OutputPart final : public IDeckLinkOutput {
public:
    explicit OutputPart(DeviceImpl* d) : m_dev(d) {}
    THDMI_TEAROFF_IUNKNOWN
    HRESULT STDMETHODCALLTYPE DoesSupportVideoMode(BMDVideoConnection connection, BMDDisplayMode mode,
                                                   BMDPixelFormat pf, BMDVideoOutputConversionMode conv,
                                                   BMDSupportedVideoModeFlags flags, BMDDisplayMode* actual,
                                                   BOOL* supported) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(BMDDisplayMode mode, IDeckLinkDisplayMode** result) override;
    HRESULT STDMETHODCALLTYPE GetDisplayModeIterator(IDeckLinkDisplayModeIterator** it) override;
    HRESULT STDMETHODCALLTYPE SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback*) override;
    HRESULT STDMETHODCALLTYPE EnableVideoOutput(BMDDisplayMode mode, BMDVideoOutputFlags flags) override;
    HRESULT STDMETHODCALLTYPE DisableVideoOutput() override;
    HRESULT STDMETHODCALLTYPE SetVideoOutputFrameMemoryAllocator(IDeckLinkMemoryAllocator*) override;
    HRESULT STDMETHODCALLTYPE CreateVideoFrame(int width, int height, int rowBytes, BMDPixelFormat pf,
                                               BMDFrameFlags flags, IDeckLinkMutableVideoFrame** out) override;
    HRESULT STDMETHODCALLTYPE CreateAncillaryData(BMDPixelFormat, IDeckLinkVideoFrameAncillary** out) override;
    HRESULT STDMETHODCALLTYPE DisplayVideoFrameSync(IDeckLinkVideoFrame* frame) override;
    HRESULT STDMETHODCALLTYPE ScheduleVideoFrame(IDeckLinkVideoFrame* frame, BMDTimeValue t, BMDTimeValue d,
                                                 BMDTimeScale s) override;
    HRESULT STDMETHODCALLTYPE SetScheduledFrameCompletionCallback(IDeckLinkVideoOutputCallback* cb) override;
    HRESULT STDMETHODCALLTYPE GetBufferedVideoFrameCount(unsigned int* n) override;
    HRESULT STDMETHODCALLTYPE EnableAudioOutput(BMDAudioSampleRate rate, BMDAudioSampleType type, unsigned int ch,
                                                BMDAudioOutputStreamType st) override;
    HRESULT STDMETHODCALLTYPE DisableAudioOutput() override;
    HRESULT STDMETHODCALLTYPE WriteAudioSamplesSync(void* buffer, unsigned int n, unsigned int* written) override;
    HRESULT STDMETHODCALLTYPE BeginAudioPreroll() override;
    HRESULT STDMETHODCALLTYPE EndAudioPreroll() override;
    HRESULT STDMETHODCALLTYPE ScheduleAudioSamples(void* buffer, unsigned int n, BMDTimeValue t, BMDTimeScale s,
                                                   unsigned int* written) override;
    HRESULT STDMETHODCALLTYPE GetBufferedAudioSampleFrameCount(unsigned int* n) override;
    HRESULT STDMETHODCALLTYPE FlushBufferedAudioSamples() override;
    HRESULT STDMETHODCALLTYPE SetAudioCallback(IDeckLinkAudioOutputCallback* cb) override;
    HRESULT STDMETHODCALLTYPE StartScheduledPlayback(BMDTimeValue t, BMDTimeScale s, double speed) override;
    HRESULT STDMETHODCALLTYPE StopScheduledPlayback(BMDTimeValue t, BMDTimeValue* actual, BMDTimeScale s) override;
    HRESULT STDMETHODCALLTYPE IsScheduledPlaybackRunning(BOOL* active) override;
    HRESULT STDMETHODCALLTYPE GetScheduledStreamTime(BMDTimeScale s, BMDTimeValue* t, double* speed) override;
    HRESULT STDMETHODCALLTYPE GetReferenceStatus(BMDReferenceStatus* status) override;
    HRESULT STDMETHODCALLTYPE GetHardwareReferenceClock(BMDTimeScale s, BMDTimeValue* hw, BMDTimeValue* inFrame,
                                                        BMDTimeValue* perFrame) override;
    HRESULT STDMETHODCALLTYPE GetFrameCompletionReferenceTimestamp(IDeckLinkVideoFrame* f, BMDTimeScale s,
                                                                   BMDTimeValue* ts) override;

private:
    DeviceImpl* m_dev;
};

class AttributesPart final : public IDeckLinkProfileAttributes {
public:
    explicit AttributesPart(DeviceImpl* d) : m_dev(d) {}
    THDMI_TEAROFF_IUNKNOWN
    HRESULT STDMETHODCALLTYPE GetFlag(BMDDeckLinkAttributeID id, BOOL* v) override;
    HRESULT STDMETHODCALLTYPE GetInt(BMDDeckLinkAttributeID id, LONGLONG* v) override;
    HRESULT STDMETHODCALLTYPE GetFloat(BMDDeckLinkAttributeID id, double* v) override;
    HRESULT STDMETHODCALLTYPE GetString(BMDDeckLinkAttributeID id, BSTR* v) override;

private:
    DeviceImpl* m_dev;
};

class ConfigurationPart final : public IDeckLinkConfiguration {
public:
    explicit ConfigurationPart(DeviceImpl* d) : m_dev(d) {}
    THDMI_TEAROFF_IUNKNOWN
    HRESULT STDMETHODCALLTYPE SetFlag(BMDDeckLinkConfigurationID id, BOOL v) override;
    HRESULT STDMETHODCALLTYPE GetFlag(BMDDeckLinkConfigurationID id, BOOL* v) override;
    HRESULT STDMETHODCALLTYPE SetInt(BMDDeckLinkConfigurationID id, LONGLONG v) override;
    HRESULT STDMETHODCALLTYPE GetInt(BMDDeckLinkConfigurationID id, LONGLONG* v) override;
    HRESULT STDMETHODCALLTYPE SetFloat(BMDDeckLinkConfigurationID id, double v) override;
    HRESULT STDMETHODCALLTYPE GetFloat(BMDDeckLinkConfigurationID id, double* v) override;
    HRESULT STDMETHODCALLTYPE SetString(BMDDeckLinkConfigurationID id, BSTR v) override;
    HRESULT STDMETHODCALLTYPE GetString(BMDDeckLinkConfigurationID id, BSTR* v) override;
    HRESULT STDMETHODCALLTYPE WriteConfigurationToPreferences() override;

private:
    DeviceImpl* m_dev;
    std::mutex m_mutex;
    std::map<unsigned, LONGLONG> m_ints;
    std::map<unsigned, double> m_floats;
    std::map<unsigned, std::wstring> m_strings;
};

class StatusPart final : public IDeckLinkStatus {
public:
    explicit StatusPart(DeviceImpl* d) : m_dev(d) {}
    THDMI_TEAROFF_IUNKNOWN
    HRESULT STDMETHODCALLTYPE GetFlag(BMDDeckLinkStatusID id, BOOL* v) override;
    HRESULT STDMETHODCALLTYPE GetInt(BMDDeckLinkStatusID id, LONGLONG* v) override;
    HRESULT STDMETHODCALLTYPE GetFloat(BMDDeckLinkStatusID id, double* v) override;
    HRESULT STDMETHODCALLTYPE GetString(BMDDeckLinkStatusID id, BSTR* v) override;
    HRESULT STDMETHODCALLTYPE GetBytes(BMDDeckLinkStatusID id, void* buffer, unsigned int* size) override;

private:
    DeviceImpl* m_dev;
};

class NotificationPart final : public IDeckLinkNotification {
public:
    explicit NotificationPart(DeviceImpl* d) : m_dev(d) {}
    ~NotificationPart()
    {
        for (auto& s : m_subs)
            s.second->Release();
    }
    THDMI_TEAROFF_IUNKNOWN
    HRESULT STDMETHODCALLTYPE Subscribe(BMDNotifications topic, IDeckLinkNotificationCallback* cb) override
    {
        if (!cb)
            return E_INVALIDARG;
        logf("Notification::Subscribe topic=0x%08x", unsigned(topic));
        std::lock_guard<std::mutex> lock(m_mutex);
        cb->AddRef();
        m_subs.push_back({topic, cb});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Unsubscribe(BMDNotifications topic, IDeckLinkNotificationCallback* cb) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_subs.begin(); it != m_subs.end(); ++it)
            if (it->first == topic && it->second == cb) {
                it->second->Release();
                m_subs.erase(it);
                return S_OK;
            }
        return E_INVALIDARG;
    }

private:
    DeviceImpl* m_dev;
    std::mutex m_mutex;
    std::vector<std::pair<BMDNotifications, IDeckLinkNotificationCallback*>> m_subs;
};

class DeviceImpl final : public ComObject<IDeckLink> {
public:
    explicit DeviceImpl(const DeviceInfo& info)
        : m_info(info), m_runtime(runtimeFor(info.index)), m_output(this), m_attributes(this), m_config(this),
          m_status(this), m_notification(this)
    {
        m_model = regString(HKEY_LOCAL_MACHINE, shm::kRegMachineKey, L"ModelName", L"Virtual HDMI Output");
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLink))
            *ppv = static_cast<IDeckLink*>(this);
        else if (IsEqualIID(riid, IID_IDeckLinkOutput))
            *ppv = static_cast<IDeckLinkOutput*>(&m_output);
        else if (IsEqualIID(riid, IID_IDeckLinkProfileAttributes))
            *ppv = static_cast<IDeckLinkProfileAttributes*>(&m_attributes);
        else if (IsEqualIID(riid, IID_IDeckLinkConfiguration))
            *ppv = static_cast<IDeckLinkConfiguration*>(&m_config);
        else if (IsEqualIID(riid, IID_IDeckLinkStatus))
            *ppv = static_cast<IDeckLinkStatus*>(&m_status);
        else if (IsEqualIID(riid, IID_IDeckLinkNotification))
            *ppv = static_cast<IDeckLinkNotification*>(&m_notification);
        if (*ppv) {
            AddRef();
            logRated(("devqi" + guidName(riid)).c_str(), "Device%d::QueryInterface %s -> S_OK", m_info.index,
                     guidName(riid).c_str());
            return S_OK;
        }
        logf("Device%d::QueryInterface %s -> E_NOINTERFACE", m_info.index, guidName(riid).c_str());
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetModelName(BSTR* name) override
    {
        if (!name)
            return E_POINTER;
        *name = bstr(m_model);
        logRated("model", "Device%d::GetModelName -> %s", m_info.index, narrow(m_model.c_str()).c_str());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDisplayName(BSTR* name) override
    {
        if (!name)
            return E_POINTER;
        *name = bstr(m_info.name);
        logRated("display", "Device%d::GetDisplayName -> %s", m_info.index, narrow(m_info.name.c_str()).c_str());
        return S_OK;
    }

    const DeviceInfo& info() const { return m_info; }
    const std::wstring& model() const { return m_model; }
    OutputRuntime& runtime() { return *m_runtime; }

private:
    DeviceInfo m_info;
    std::wstring m_model;
    std::shared_ptr<OutputRuntime> m_runtime;
    OutputPart m_output;
    AttributesPart m_attributes;
    ConfigurationPart m_config;
    StatusPart m_status;
    NotificationPart m_notification;
};

#define THDMI_TEAROFF_IMPL(cls)                                                                                  \
    HRESULT STDMETHODCALLTYPE cls::QueryInterface(REFIID riid, void** ppv) { return m_dev->QueryInterface(riid, ppv); } \
    ULONG STDMETHODCALLTYPE cls::AddRef() { return m_dev->AddRef(); }                                           \
    ULONG STDMETHODCALLTYPE cls::Release() { return m_dev->Release(); }

THDMI_TEAROFF_IMPL(OutputPart)
THDMI_TEAROFF_IMPL(AttributesPart)
THDMI_TEAROFF_IMPL(ConfigurationPart)
THDMI_TEAROFF_IMPL(StatusPart)
THDMI_TEAROFF_IMPL(NotificationPart)

// ---- IDeckLinkOutput
HRESULT OutputPart::DoesSupportVideoMode(BMDVideoConnection connection, BMDDisplayMode mode, BMDPixelFormat pf,
                                         BMDVideoOutputConversionMode conv, BMDSupportedVideoModeFlags flags,
                                         BMDDisplayMode* actual, BOOL* supported)
{
    if (!supported)
        return E_POINTER;
    const ModeInfo* m = findMode(mode);
    const bool ok = m && modeAllowed(*m) && (pf == bmdFormatUnspecified || pixelFormatSupported(pf))
                    && (conv == bmdNoVideoOutputConversion || conv == 0);
    *supported = ok ? TRUE : FALSE;
    if (actual)
        *actual = ok ? mode : bmdModeUnknown;
    logRated("supports", "Output%d DoesSupportVideoMode conn=0x%x %s %s conv=0x%x flags=0x%x -> %s",
             m_dev->info().index, unsigned(connection), modeName(mode).c_str(), pixelFormatName(pf).c_str(),
             unsigned(conv), unsigned(flags), ok ? "yes" : "no");
    return S_OK;
}
HRESULT OutputPart::GetDisplayMode(BMDDisplayMode mode, IDeckLinkDisplayMode** result)
{
    if (!result)
        return E_POINTER;
    *result = nullptr;
    const ModeInfo* m = findMode(mode);
    if (!m)
        return E_INVALIDARG;
    *result = new DisplayModeImpl(*m);
    return S_OK;
}
HRESULT OutputPart::GetDisplayModeIterator(IDeckLinkDisplayModeIterator** it)
{
    if (!it)
        return E_POINTER;
    logRated("modeiter", "Output%d GetDisplayModeIterator", m_dev->info().index);
    *it = new DisplayModeIteratorImpl();
    return S_OK;
}
HRESULT OutputPart::SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback*) { return S_OK; }
HRESULT OutputPart::EnableVideoOutput(BMDDisplayMode mode, BMDVideoOutputFlags flags)
{
    return m_dev->runtime().enableVideo(mode, flags);
}
HRESULT OutputPart::DisableVideoOutput() { return m_dev->runtime().disableVideo(); }
HRESULT OutputPart::SetVideoOutputFrameMemoryAllocator(IDeckLinkMemoryAllocator* a)
{
    logf("Output%d SetVideoOutputFrameMemoryAllocator %p (ignored, own buffers)", m_dev->info().index, (void*)a);
    return S_OK;
}
HRESULT OutputPart::CreateVideoFrame(int width, int height, int rowBytes, BMDPixelFormat pf, BMDFrameFlags flags,
                                     IDeckLinkMutableVideoFrame** out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    logRated("createframe", "Output%d CreateVideoFrame %dx%d row=%d %s", m_dev->info().index, width, height,
             rowBytes, pixelFormatName(pf).c_str());
    if (width <= 0 || height <= 0 || rowBytes < minRowBytes(pf, width) || width > 8192 || height > 4320)
        return E_INVALIDARG;
    auto* f = new VideoFrameImpl(width, height, rowBytes, pf, flags);
    if (!f->valid()) {
        f->Release();
        return E_OUTOFMEMORY;
    }
    *out = f;
    return S_OK;
}
HRESULT OutputPart::CreateAncillaryData(BMDPixelFormat, IDeckLinkVideoFrameAncillary** out)
{
    if (out)
        *out = nullptr;
    return E_NOTIMPL;
}
HRESULT OutputPart::DisplayVideoFrameSync(IDeckLinkVideoFrame* frame) { return m_dev->runtime().displaySync(frame); }
HRESULT OutputPart::ScheduleVideoFrame(IDeckLinkVideoFrame* frame, BMDTimeValue t, BMDTimeValue d, BMDTimeScale s)
{
    return m_dev->runtime().schedule(frame, t, d, s);
}
HRESULT OutputPart::SetScheduledFrameCompletionCallback(IDeckLinkVideoOutputCallback* cb)
{
    return m_dev->runtime().setVideoCallback(cb);
}
HRESULT OutputPart::GetBufferedVideoFrameCount(unsigned int* n) { return m_dev->runtime().bufferedFrames(n); }
HRESULT OutputPart::EnableAudioOutput(BMDAudioSampleRate rate, BMDAudioSampleType type, unsigned int ch,
                                      BMDAudioOutputStreamType st)
{
    return m_dev->runtime().enableAudio(rate, type, ch, st);
}
HRESULT OutputPart::DisableAudioOutput() { return m_dev->runtime().disableAudio(); }
HRESULT OutputPart::WriteAudioSamplesSync(void* buffer, unsigned int n, unsigned int* written)
{
    return m_dev->runtime().writeAudio(buffer, n, written, true);
}
HRESULT OutputPart::BeginAudioPreroll() { return m_dev->runtime().preroll(true); }
HRESULT OutputPart::EndAudioPreroll() { return m_dev->runtime().preroll(false); }
HRESULT OutputPart::ScheduleAudioSamples(void* buffer, unsigned int n, BMDTimeValue, BMDTimeScale, unsigned int* written)
{
    return m_dev->runtime().writeAudio(buffer, n, written, false);
}
HRESULT OutputPart::GetBufferedAudioSampleFrameCount(unsigned int* n) { return m_dev->runtime().bufferedAudio(n); }
HRESULT OutputPart::FlushBufferedAudioSamples() { return m_dev->runtime().flushAudio(); }
HRESULT OutputPart::SetAudioCallback(IDeckLinkAudioOutputCallback* cb) { return m_dev->runtime().setAudioCallback(cb); }
HRESULT OutputPart::StartScheduledPlayback(BMDTimeValue t, BMDTimeScale s, double speed)
{
    return m_dev->runtime().start(t, s, speed);
}
HRESULT OutputPart::StopScheduledPlayback(BMDTimeValue t, BMDTimeValue* actual, BMDTimeScale s)
{
    return m_dev->runtime().stop(t, actual, s);
}
HRESULT OutputPart::IsScheduledPlaybackRunning(BOOL* active) { return m_dev->runtime().isRunning(active); }
HRESULT OutputPart::GetScheduledStreamTime(BMDTimeScale s, BMDTimeValue* t, double* speed)
{
    return m_dev->runtime().streamTime(s, t, speed);
}
HRESULT OutputPart::GetReferenceStatus(BMDReferenceStatus* status)
{
    if (!status)
        return E_POINTER;
    *status = bmdReferenceNotSupportedByHardware;
    return S_OK;
}
HRESULT OutputPart::GetHardwareReferenceClock(BMDTimeScale s, BMDTimeValue* hw, BMDTimeValue* inFrame,
                                              BMDTimeValue* perFrame)
{
    return m_dev->runtime().hardwareClock(s, hw, inFrame, perFrame);
}
HRESULT OutputPart::GetFrameCompletionReferenceTimestamp(IDeckLinkVideoFrame* f, BMDTimeScale s, BMDTimeValue* ts)
{
    return m_dev->runtime().completionTimestamp(f, s, ts);
}

// ---- IDeckLinkProfileAttributes
HRESULT AttributesPart::GetFlag(BMDDeckLinkAttributeID id, BOOL* v)
{
    if (!v)
        return E_POINTER;
    HRESULT hr = S_OK;
    switch (id) {
    case BMDDeckLinkSupportsIdleOutput: *v = TRUE; break;
    case BMDDeckLinkSupportsInternalKeying:
    case BMDDeckLinkSupportsExternalKeying:
    case BMDDeckLinkSupportsInputFormatDetection:
    case BMDDeckLinkHasReferenceInput:
    case BMDDeckLinkHasSerialPort:
    case BMDDeckLinkHasAnalogVideoOutputGain:
    case BMDDeckLinkCanOnlyAdjustOverallVideoOutputGain:
    case BMDDeckLinkHasVideoInputAntiAliasingFilter:
    case BMDDeckLinkHasBypass:
    case BMDDeckLinkSupportsClockTimingAdjustment:
    case BMDDeckLinkSupportsFullFrameReferenceInputTimingOffset:
    case BMDDeckLinkSupportsSMPTELevelAOutput:
    case BMDDeckLinkSupportsAutoSwitchingPPsFOnInput:
    case BMDDeckLinkSupportsDualLinkSDI:
    case BMDDeckLinkSupportsQuadLinkSDI:
    case BMDDeckLinkVANCRequires10BitYUVVideoFrames:
    case BMDDeckLinkHasLTCTimecodeInput:
    case BMDDeckLinkSupportsHDRMetadata:
    case BMDDeckLinkSupportsColorspaceMetadata:
    case BMDDeckLinkSupportsHDMITimecode:
    case BMDDeckLinkSupportsHighFrameRateTimecode:
    case BMDDeckLinkSupportsSynchronizeToCaptureGroup:
    case BMDDeckLinkSupportsSynchronizeToPlaybackGroup: *v = FALSE; break;
    default: hr = E_INVALIDARG; break;
    }
    logRated(("attrf" + std::to_string(unsigned(id))).c_str(), "Device%d Attributes::GetFlag %s -> %s",
             m_dev->info().index, attrName(id).c_str(), SUCCEEDED(hr) ? (*v ? "TRUE" : "FALSE") : "E_INVALIDARG");
    return hr;
}
HRESULT AttributesPart::GetInt(BMDDeckLinkAttributeID id, LONGLONG* v)
{
    if (!v)
        return E_POINTER;
    const int idx = m_dev->info().index;
    HRESULT hr = S_OK;
    switch (id) {
    case BMDDeckLinkMaximumAudioChannels: *v = kMaxAudioChannels; break;
    case BMDDeckLinkMaximumAnalogAudioInputChannels:
    case BMDDeckLinkMaximumAnalogAudioOutputChannels:
    case BMDDeckLinkAudioInputRCAChannelCount:
    case BMDDeckLinkAudioInputXLRChannelCount:
    case BMDDeckLinkAudioOutputRCAChannelCount:
    case BMDDeckLinkAudioOutputXLRChannelCount:
    case BMDDeckLinkVideoInputConnections:
    case BMDDeckLinkAudioInputConnections:
    case BMDDeckLinkDeckControlConnections:
    case BMDDeckLinkSubDeviceIndex: *v = 0; break;
    case BMDDeckLinkNumberOfSubDevices: *v = 1; break;
    case BMDDeckLinkPersistentID: *v = 0x54480000LL + idx; break;
    case BMDDeckLinkDeviceGroupID: *v = 0x5448LL; break;
    case BMDDeckLinkTopologicalID: *v = 0x54480000LL + idx; break;
    case BMDDeckLinkVideoOutputConnections: *v = bmdVideoConnectionSDI | bmdVideoConnectionHDMI; break;
    case BMDDeckLinkAudioOutputConnections: *v = bmdAudioConnectionEmbedded; break;
    case BMDDeckLinkVideoIOSupport: *v = bmdDeviceSupportsPlayback; break;
    case BMDDeckLinkDeviceInterface: *v = bmdDeviceInterfaceUSB; break;
    case BMDDeckLinkProfileID: *v = bmdProfileOneSubDeviceHalfDuplex; break;
    case BMDDeckLinkDuplex: *v = bmdDuplexSimplex; break;
    case BMDDeckLinkMinimumPrerollFrames: *v = 3; break;
    case BMDDeckLinkSupportedDynamicRange: *v = bmdDynamicRangeSDR; break;
    default: hr = E_INVALIDARG; break;
    }
    logRated(("attri" + std::to_string(unsigned(id))).c_str(), "Device%d Attributes::GetInt %s -> %s %lld", idx,
             attrName(id).c_str(), SUCCEEDED(hr) ? "S_OK" : "E_INVALIDARG", SUCCEEDED(hr) ? (long long)*v : 0LL);
    return hr;
}
HRESULT AttributesPart::GetFloat(BMDDeckLinkAttributeID id, double* v)
{
    if (!v)
        return E_POINTER;
    logRated(("attrd" + std::to_string(unsigned(id))).c_str(), "Device%d Attributes::GetFloat %s -> E_NOTIMPL",
             m_dev->info().index, attrName(id).c_str());
    return E_NOTIMPL;
}
HRESULT AttributesPart::GetString(BMDDeckLinkAttributeID id, BSTR* v)
{
    if (!v)
        return E_POINTER;
    *v = nullptr;
    HRESULT hr = S_OK;
    switch (id) {
    case BMDDeckLinkVendorName: *v = bstr(L"Habster"); break;
    case BMDDeckLinkDisplayName: *v = bstr(m_dev->info().name); break;
    case BMDDeckLinkModelName: *v = bstr(m_dev->model()); break;
    case BMDDeckLinkDeviceHandle: *v = bstr(L"TeamsToHdmiOutput:" + std::to_wstring(m_dev->info().index)); break;
    default: hr = E_INVALIDARG; break;
    }
    logRated(("attrs" + std::to_string(unsigned(id))).c_str(), "Device%d Attributes::GetString %s -> %s",
             m_dev->info().index, attrName(id).c_str(), SUCCEEDED(hr) ? narrow(*v).c_str() : "E_INVALIDARG");
    return hr;
}

// ---- IDeckLinkConfiguration (values are kept, there is no hardware to configure)
bool knownConfig(unsigned id)
{
    return configName(id).rfind("bmdDeckLinkConfig", 0) == 0;
}
HRESULT ConfigurationPart::SetFlag(BMDDeckLinkConfigurationID id, BOOL v)
{
    logRated(("cfgsf" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::SetFlag %s = %d",
             m_dev->info().index, configName(id).c_str(), v);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ints[unsigned(id)] = v ? 1 : 0;
    return S_OK;
}
HRESULT ConfigurationPart::GetFlag(BMDDeckLinkConfigurationID id, BOOL* v)
{
    if (!v)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ints.find(unsigned(id));
    *v = it != m_ints.end() && it->second ? TRUE : FALSE;
    logRated(("cfggf" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::GetFlag %s -> %d",
             m_dev->info().index, configName(id).c_str(), *v);
    return it != m_ints.end() || knownConfig(unsigned(id)) ? S_OK : E_INVALIDARG;
}
HRESULT ConfigurationPart::SetInt(BMDDeckLinkConfigurationID id, LONGLONG v)
{
    logRated(("cfgsi" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::SetInt %s = %lld",
             m_dev->info().index, configName(id).c_str(), (long long)v);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ints[unsigned(id)] = v;
    return S_OK;
}
HRESULT ConfigurationPart::GetInt(BMDDeckLinkConfigurationID id, LONGLONG* v)
{
    if (!v)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ints.find(unsigned(id));
    if (it != m_ints.end())
        *v = it->second;
    else if (id == bmdDeckLinkConfigVideoOutputConnection)
        *v = bmdVideoConnectionSDI;
    else if (id == bmdDeckLinkConfigVideoOutputConversionMode)
        *v = bmdNoVideoOutputConversion;
    else
        *v = 0;
    logRated(("cfggi" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::GetInt %s -> %lld",
             m_dev->info().index, configName(id).c_str(), (long long)*v);
    return it != m_ints.end() || knownConfig(unsigned(id)) ? S_OK : E_INVALIDARG;
}
HRESULT ConfigurationPart::SetFloat(BMDDeckLinkConfigurationID id, double v)
{
    logRated(("cfgsd" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::SetFloat %s = %f",
             m_dev->info().index, configName(id).c_str(), v);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_floats[unsigned(id)] = v;
    return S_OK;
}
HRESULT ConfigurationPart::GetFloat(BMDDeckLinkConfigurationID id, double* v)
{
    if (!v)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_floats.find(unsigned(id));
    *v = it != m_floats.end() ? it->second : 0.0;
    return it != m_floats.end() || knownConfig(unsigned(id)) ? S_OK : E_INVALIDARG;
}
HRESULT ConfigurationPart::SetString(BMDDeckLinkConfigurationID id, BSTR v)
{
    logRated(("cfgss" + std::to_string(unsigned(id))).c_str(), "Device%d Configuration::SetString %s = %s",
             m_dev->info().index, configName(id).c_str(), narrow(v).c_str());
    std::lock_guard<std::mutex> lock(m_mutex);
    m_strings[unsigned(id)] = v ? v : L"";
    return S_OK;
}
HRESULT ConfigurationPart::GetString(BMDDeckLinkConfigurationID id, BSTR* v)
{
    if (!v)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_strings.find(unsigned(id));
    if (it != m_strings.end())
        *v = bstr(it->second);
    else if (id == bmdDeckLinkConfigDeviceInformationLabel)
        *v = bstr(m_dev->info().name);
    else
        *v = bstr(L"");
    return it != m_strings.end() || knownConfig(unsigned(id)) ? S_OK : E_INVALIDARG;
}
HRESULT ConfigurationPart::WriteConfigurationToPreferences() { return S_OK; }

// ---- IDeckLinkStatus
HRESULT StatusPart::GetFlag(BMDDeckLinkStatusID id, BOOL* v)
{
    if (!v)
        return E_POINTER;
    HRESULT hr = S_OK;
    switch (id) {
    case bmdDeckLinkStatusVideoInputSignalLocked:
    case bmdDeckLinkStatusReferenceSignalLocked: *v = FALSE; break;
    default: hr = E_INVALIDARG; break;
    }
    logRated(("stf" + std::to_string(unsigned(id))).c_str(), "Device%d Status::GetFlag %s -> 0x%08lx",
             m_dev->info().index, statusName(id).c_str(), hr);
    return hr;
}
HRESULT StatusPart::GetInt(BMDDeckLinkStatusID id, LONGLONG* v)
{
    if (!v)
        return E_POINTER;
    HRESULT hr = S_OK;
    OutputRuntime& rt = m_dev->runtime();
    switch (id) {
    case bmdDeckLinkStatusBusy: *v = rt.busyByOtherProcess() ? bmdDevicePlaybackBusy : 0; break;
    case bmdDeckLinkStatusCurrentVideoOutputMode: *v = rt.currentMode(); break;
    case bmdDeckLinkStatusCurrentVideoOutputFlags: *v = 0; break;
    case bmdDeckLinkStatusLastVideoOutputPixelFormat: *v = rt.lastPixelFormat(); break;
    case bmdDeckLinkStatusDeviceTemperature: *v = 40; break;
    case bmdDeckLinkStatusInterchangeablePanelType: *v = bmdPanelNotDetected; break;
    case bmdDeckLinkStatusPCIExpressLinkWidth:
    case bmdDeckLinkStatusPCIExpressLinkSpeed: hr = E_NOTIMPL; break;
    default: hr = E_INVALIDARG; break;
    }
    logRated(("sti" + std::to_string(unsigned(id))).c_str(), "Device%d Status::GetInt %s -> 0x%08lx %lld",
             m_dev->info().index, statusName(id).c_str(), hr, SUCCEEDED(hr) ? (long long)*v : 0LL);
    return hr;
}
HRESULT StatusPart::GetFloat(BMDDeckLinkStatusID id, double*)
{
    logRated(("std" + std::to_string(unsigned(id))).c_str(), "Device%d Status::GetFloat %s -> E_INVALIDARG",
             m_dev->info().index, statusName(id).c_str());
    return E_INVALIDARG;
}
HRESULT StatusPart::GetString(BMDDeckLinkStatusID id, BSTR* v)
{
    if (v)
        *v = nullptr;
    logRated(("sts" + std::to_string(unsigned(id))).c_str(), "Device%d Status::GetString %s -> E_INVALIDARG",
             m_dev->info().index, statusName(id).c_str());
    return E_INVALIDARG;
}
HRESULT StatusPart::GetBytes(BMDDeckLinkStatusID id, void*, unsigned int* size)
{
    if (size)
        *size = 0;
    logRated(("stb" + std::to_string(unsigned(id))).c_str(), "Device%d Status::GetBytes %s -> E_NOTIMPL",
             m_dev->info().index, statusName(id).c_str());
    return E_NOTIMPL;
}

// ------------------------------------------------------------------ API information
long long apiVersion()
{
    // With Desktop Video installed, report its version so both kinds of device fit together.
    static const long long chained = [] {
        long long v = 0;
        IDeckLinkAPIInformation* info = nullptr;
        if (SUCCEEDED(chainCreate(CLSID_CDeckLinkAPIInformation, IID_IDeckLinkAPIInformation,
                                  reinterpret_cast<void**>(&info)))
            && info) {
            LONGLONG x = 0;
            if (SUCCEEDED(info->GetInt(BMDDeckLinkAPIVersion, &x)))
                v = x;
            info->Release();
        }
        return v;
    }();
    if (chained)
        return chained;
    return regInt(HKEY_LOCAL_MACHINE, shm::kRegMachineKey, L"ApiVersion", 0x0e040100LL); // reports 14.4.1
}

class ApiInformationBase : public IDeckLinkAPIInformation {
public:
    HRESULT STDMETHODCALLTYPE GetFlag(BMDDeckLinkAPIInformationID id, BOOL*) override
    {
        logf("APIInformation::GetFlag %s -> E_INVALIDARG", apiInfoName(id).c_str());
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetInt(BMDDeckLinkAPIInformationID id, LONGLONG* v) override
    {
        if (!v)
            return E_POINTER;
        if (id == BMDDeckLinkAPIVersion) {
            *v = apiVersion();
            logf("APIInformation::GetInt BMDDeckLinkAPIVersion -> 0x%08llx", (unsigned long long)*v);
            return S_OK;
        }
        logf("APIInformation::GetInt %s -> E_INVALIDARG", apiInfoName(id).c_str());
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetFloat(BMDDeckLinkAPIInformationID id, double*) override
    {
        logf("APIInformation::GetFloat %s -> E_INVALIDARG", apiInfoName(id).c_str());
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetString(BMDDeckLinkAPIInformationID id, BSTR* v) override
    {
        if (!v)
            return E_POINTER;
        if (id == BMDDeckLinkAPIVersion) {
            const long long ver = apiVersion();
            wchar_t s[32];
            swprintf(s, 32, L"%d.%d.%d", int((ver >> 24) & 0xff), int((ver >> 16) & 0xff), int((ver >> 8) & 0xff));
            *v = SysAllocString(s);
            logf("APIInformation::GetString BMDDeckLinkAPIVersion -> %s", narrow(s).c_str());
            return S_OK;
        }
        *v = nullptr;
        logf("APIInformation::GetString %s -> E_INVALIDARG", apiInfoName(id).c_str());
        return E_INVALIDARG;
    }
};

class ApiInformationImpl final : public ComObject<ApiInformationBase> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkAPIInformation)) {
            *ppv = static_cast<IDeckLinkAPIInformation*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        THDMI_QI_LOG("APIInformation", riid);
        return E_NOINTERFACE;
    }
};

// ------------------------------------------------------------------ iterator (also answers IDeckLinkAPIInformation)
class IteratorImpl final : public ComObject<IDeckLinkIterator>, public ApiInformationBase {
public:
    explicit IteratorImpl(REFCLSID clsid) : m_devices(loadDevices())
    {
        // Real Blackmagic devices first (Desktop Video, when installed), then the virtual outputs.
        if (FAILED(chainCreate(clsid, IID_IDeckLinkIterator, reinterpret_cast<void**>(&m_real))))
            m_real = nullptr;
    }
    ~IteratorImpl() override
    {
        if (m_real)
            m_real->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkIterator))
            *ppv = static_cast<IDeckLinkIterator*>(this);
        else if (IsEqualIID(riid, IID_IDeckLinkAPIInformation))
            *ppv = static_cast<IDeckLinkAPIInformation*>(this);
        if (*ppv) {
            AddRef();
            return S_OK;
        }
        THDMI_QI_LOG("Iterator", riid);
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ComObject<IDeckLinkIterator>::AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return ComObject<IDeckLinkIterator>::Release(); }
    HRESULT STDMETHODCALLTYPE Next(IDeckLink** device) override
    {
        if (!device)
            return E_POINTER;
        *device = nullptr;
        if (m_real) {
            const HRESULT hr = m_real->Next(device);
            if (hr == S_OK && *device) {
                logf("Iterator::Next -> Blackmagic device (Desktop Video)");
                return S_OK;
            }
            *device = nullptr;
            m_real->Release();
            m_real = nullptr;
        }
        if (m_pos >= m_devices.size()) {
            logf("Iterator::Next -> S_FALSE (end, %zu devices)", m_devices.size());
            return S_FALSE;
        }
        logf("Iterator::Next -> device %d \"%s\"", m_devices[m_pos].index, narrow(m_devices[m_pos].name.c_str()).c_str());
        *device = new DeviceImpl(m_devices[m_pos++]);
        return S_OK;
    }

private:
    std::vector<DeviceInfo> m_devices;
    size_t m_pos = 0;
    IDeckLinkIterator* m_real = nullptr;
};

// ------------------------------------------------------------------ discovery
class DiscoveryImpl final : public ComObject<IDeckLinkDiscovery> {
public:
    explicit DiscoveryImpl(REFCLSID clsid)
    {
        if (FAILED(chainCreate(clsid, IID_IDeckLinkDiscovery, reinterpret_cast<void**>(&m_real))))
            m_real = nullptr;
    }
    ~DiscoveryImpl() override
    {
        UninstallDeviceNotifications();
        if (m_real)
            m_real->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkDiscovery)) {
            *ppv = static_cast<IDeckLinkDiscovery*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        THDMI_QI_LOG("Discovery", riid);
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE InstallDeviceNotifications(IDeckLinkDeviceNotificationCallback* cb) override
    {
        if (!cb)
            return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_cb)
            return E_FAIL;
        cb->AddRef();
        m_cb = cb;
        logf("Discovery::InstallDeviceNotifications%s", m_real ? " (with Desktop Video devices)" : "");
        if (m_real) {
            const HRESULT hr = m_real->InstallDeviceNotifications(cb);
            m_realInstalled = SUCCEEDED(hr);
            if (FAILED(hr))
                logf("Discovery: Desktop Video InstallDeviceNotifications -> 0x%08lx", hr);
        }
        // like the real driver: report the present devices asynchronously
        AddRef();
        std::thread([this] {
            Sleep(50);
            IDeckLinkDeviceNotificationCallback* cb = nullptr;
            {
                std::lock_guard<std::mutex> l(m_mutex);
                cb = m_cb;
                if (cb)
                    cb->AddRef();
            }
            if (cb) {
                for (const DeviceInfo& d : loadDevices()) {
                    IDeckLink* dev = new DeviceImpl(d);
                    {
                        std::lock_guard<std::mutex> l(m_mutex);
                        m_arrived.push_back(dev);
                        dev->AddRef();
                    }
                    logf("Discovery: DeckLinkDeviceArrived device %d", d.index);
                    cb->DeckLinkDeviceArrived(dev);
                    dev->Release();
                }
                cb->Release();
            }
            Release();
        }).detach();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UninstallDeviceNotifications() override
    {
        IDeckLinkDeviceNotificationCallback* cb = nullptr;
        std::vector<IDeckLink*> arrived;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            cb = m_cb;
            m_cb = nullptr;
            arrived.swap(m_arrived);
        }
        if (m_real && m_realInstalled) {
            m_real->UninstallDeviceNotifications();
            m_realInstalled = false;
        }
        if (cb) {
            logf("Discovery::UninstallDeviceNotifications");
            cb->Release();
        }
        for (IDeckLink* d : arrived)
            d->Release();
        return S_OK;
    }

private:
    std::mutex m_mutex;
    IDeckLinkDeviceNotificationCallback* m_cb = nullptr;
    std::vector<IDeckLink*> m_arrived;
    IDeckLinkDiscovery* m_real = nullptr;
    bool m_realInstalled = false;
};

// ------------------------------------------------------------------ video conversion (8 bit YUV <-> BGRA)
class VideoConversionImpl final : public ComObject<IDeckLinkVideoConversion> {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDeckLinkVideoConversion)) {
            *ppv = static_cast<IDeckLinkVideoConversion*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        THDMI_QI_LOG("VideoConversion", riid);
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ConvertFrame(IDeckLinkVideoFrame* src, IDeckLinkVideoFrame* dst) override
    {
        if (!src || !dst)
            return E_POINTER;
        const long w = src->GetWidth(), h = src->GetHeight();
        if (dst->GetWidth() != w || dst->GetHeight() != h)
            return E_INVALIDARG;
        void *sp = nullptr, *dp = nullptr;
        if (FAILED(src->GetBytes(&sp)) || FAILED(dst->GetBytes(&dp)) || !sp || !dp)
            return E_FAIL;
        const BMDPixelFormat sf = src->GetPixelFormat(), df = dst->GetPixelFormat();
        const long sr = src->GetRowBytes(), dr = dst->GetRowBytes();
        logRated("convert", "VideoConversion::ConvertFrame %ldx%ld %s -> %s", w, h, pixelFormatName(sf).c_str(),
                 pixelFormatName(df).c_str());
        if (sf == df) {
            for (long y = 0; y < h; ++y)
                memcpy(static_cast<uint8_t*>(dp) + y * dr, static_cast<uint8_t*>(sp) + y * sr, size_t(std::min(sr, dr)));
            return S_OK;
        }
        auto clamp8 = [](int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); };
        if ((sf == bmdFormat8BitBGRA || sf == bmdFormat8BitARGB) && df == bmdFormat8BitYUV) {
            const bool argb = sf == bmdFormat8BitARGB;
            for (long y = 0; y < h; ++y) {
                const uint8_t* s = static_cast<uint8_t*>(sp) + y * sr;
                uint8_t* d = static_cast<uint8_t*>(dp) + y * dr;
                for (long x = 0; x + 1 < w; x += 2) {
                    int r[2], g[2], b[2];
                    for (int i = 0; i < 2; ++i) {
                        const uint8_t* p = s + (x + i) * 4;
                        if (argb) { r[i] = p[1]; g[i] = p[2]; b[i] = p[3]; }
                        else { b[i] = p[0]; g[i] = p[1]; r[i] = p[2]; }
                    }
                    auto Y = [&](int i) { return clamp8(16 + ((47 * r[i] + 157 * g[i] + 16 * b[i] + 128) >> 8)); };
                    const int ra = (r[0] + r[1]) / 2, ga = (g[0] + g[1]) / 2, ba = (b[0] + b[1]) / 2;
                    d[x * 2 + 0] = clamp8(128 + ((-26 * ra - 87 * ga + 112 * ba + 128) >> 8));
                    d[x * 2 + 1] = Y(0);
                    d[x * 2 + 2] = clamp8(128 + ((112 * ra - 102 * ga - 10 * ba + 128) >> 8));
                    d[x * 2 + 3] = Y(1);
                }
            }
            return S_OK;
        }
        if (sf == bmdFormat8BitYUV && (df == bmdFormat8BitBGRA || df == bmdFormat8BitARGB)) {
            const bool argb = df == bmdFormat8BitARGB;
            for (long y = 0; y < h; ++y) {
                const uint8_t* s = static_cast<uint8_t*>(sp) + y * sr;
                uint8_t* d = static_cast<uint8_t*>(dp) + y * dr;
                for (long x = 0; x < w; ++x) {
                    const uint8_t* q = s + (x / 2) * 4;
                    const int Y = q[(x & 1) ? 3 : 1] - 16, U = q[0] - 128, V = q[2] - 128;
                    const uint8_t r = clamp8((298 * Y + 459 * V + 128) >> 8);
                    const uint8_t g = clamp8((298 * Y - 55 * U - 136 * V + 128) >> 8);
                    const uint8_t b = clamp8((298 * Y + 541 * U + 128) >> 8);
                    uint8_t* p = d + x * 4;
                    if (argb) { p[0] = 255; p[1] = r; p[2] = g; p[3] = b; }
                    else { p[0] = b; p[1] = g; p[2] = r; p[3] = 255; }
                }
            }
            return S_OK;
        }
        return E_NOTIMPL;
    }
};

} // namespace

// ------------------------------------------------------------------ public functions
std::vector<DeviceInfo> loadDevices()
{
    if (passThroughOnly())
        return {};
    long long count = regInt(HKEY_CURRENT_USER, shm::kRegKey, L"Count", 1);
    count = std::clamp<long long>(count, 1, shm::kMaxDevices);
    std::vector<DeviceInfo> list;
    for (int i = 1; i <= int(count); ++i) {
        DeviceInfo d;
        d.index = i;
        const std::wstring key = L"Name" + std::to_wstring(i);
        d.name = regString(HKEY_CURRENT_USER, shm::kRegKey, key.c_str(), L"HDMI Out " + std::to_wstring(i));
        if (d.name.empty())
            d.name = L"HDMI Out " + std::to_wstring(i);
        list.push_back(d);
    }
    return list;
}

const std::vector<ClassEntry>& registeredClasses()
{
    static const std::vector<ClassEntry> list = {
        {&CLSID_CDeckLinkIterator, L"CDeckLinkIterator"},
        {&CLSID_CDeckLinkDiscovery, L"CDeckLinkDiscovery"},
        {&CLSID_CDeckLinkAPIInformation, L"CDeckLinkAPIInformation"},
        {&CLSID_CDeckLinkVideoConversion, L"CDeckLinkVideoConversion"},
        {&CLSID_CDeckLinkIterator_v10_11, L"CDeckLinkIterator_v10_11"},
        {&CLSID_CDeckLinkDiscovery_v10_11, L"CDeckLinkDiscovery_v10_11"},
        {&CLSID_CDeckLinkIterator_v10_8, L"CDeckLinkIterator_v10_8"},
        {&CLSID_CDeckLinkDiscovery_v10_8, L"CDeckLinkDiscovery_v10_8"},
    };
    return list;
}

HRESULT createObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    // Classes without devices: the original driver's implementation, when there is one.
    if (IsEqualCLSID(clsid, CLSID_CDeckLinkAPIInformation) || IsEqualCLSID(clsid, CLSID_CDeckLinkVideoConversion)
        || passThroughOnly()) {
        const HRESULT hr = chainCreate(clsid, riid, ppv);
        if (SUCCEEDED(hr) || passThroughOnly()) {
            logf("CreateInstance %s via Desktop Video -> 0x%08lx", guidName(clsid).c_str(), hr);
            return hr;
        }
    }
    IUnknown* obj = nullptr;
    if (IsEqualCLSID(clsid, CLSID_CDeckLinkIterator) || IsEqualCLSID(clsid, CLSID_CDeckLinkIterator_v10_11)
        || IsEqualCLSID(clsid, CLSID_CDeckLinkIterator_v10_8))
        obj = static_cast<IDeckLinkIterator*>(new IteratorImpl(clsid));
    else if (IsEqualCLSID(clsid, CLSID_CDeckLinkDiscovery) || IsEqualCLSID(clsid, CLSID_CDeckLinkDiscovery_v10_11)
             || IsEqualCLSID(clsid, CLSID_CDeckLinkDiscovery_v10_8))
        obj = new DiscoveryImpl(clsid);
    else if (IsEqualCLSID(clsid, CLSID_CDeckLinkAPIInformation))
        obj = new ApiInformationImpl();
    else if (IsEqualCLSID(clsid, CLSID_CDeckLinkVideoConversion))
        obj = new VideoConversionImpl();
    if (!obj) {
        logf("CreateInstance: unknown class %s", guidName(clsid).c_str());
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    const HRESULT hr = obj->QueryInterface(riid, ppv);
    logf("CreateInstance %s for %s -> 0x%08lx", guidName(clsid).c_str(), guidName(riid).c_str(), hr);
    obj->Release();
    return hr;
}

} // namespace thdmi
