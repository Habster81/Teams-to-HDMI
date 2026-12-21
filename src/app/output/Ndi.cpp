// Teams-to-HDMIOutput-Tool - NDI sources as mixer inputs
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
// NDI(R) is a registered trademark of Vizrt NDI AB.
#include "Ndi.h"

#include "../../common/SharedProtocol.h"

#include <Processing.NDI.Lib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>

namespace thdmi {

namespace {
long long nowMs() { return (long long)GetTickCount64(); }

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
std::wstring widen(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
} // namespace

// ------------------------------------------------------------------ runtime
std::vector<std::wstring> NdiLib::defaultCandidates()
{
    std::vector<std::wstring> list;
    for (const wchar_t* var : {L"NDI_RUNTIME_DIR_V6", L"NDI_RUNTIME_DIR_V5"}) {
        wchar_t dir[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(var, dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            list.push_back(std::wstring(dir) + L"\\" + widen(NDILIB_LIBRARY_NAME));
    }
    list.push_back(widen(NDILIB_LIBRARY_NAME)); // PATH
    return list;
}

NdiLib& NdiLib::instance()
{
    // never destroyed: the runtime stays loaded until the process ends (no unload at static destruction)
    static NdiLib* lib = new NdiLib(defaultCandidates());
    return *lib;
}

NdiLib::NdiLib(const std::vector<std::wstring>& candidates)
{
    for (const std::wstring& path : candidates) {
        const bool full = path.find(L'\\') != std::wstring::npos;
        HMODULE m = full ? LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) : LoadLibraryW(path.c_str());
        if (!m)
            continue;
        using LoadV6 = const NDIlib_v6* (*)();
        using LoadV5 = const NDIlib_v5* (*)();
        const NDIlib_v6_3* api = nullptr;
        if (auto f6 = reinterpret_cast<LoadV6>(reinterpret_cast<void*>(GetProcAddress(m, "NDIlib_v6_load"))))
            api = f6();
        else if (auto f5 = reinterpret_cast<LoadV5>(reinterpret_cast<void*>(GetProcAddress(m, "NDIlib_v5_load"))))
            api = f5();
        if (api && api->initialize && api->initialize()) {
            m_module = m;
            m_api = api;
            m_path = path;
            return;
        }
        FreeLibrary(m); // not usable (e.g. the CPU is not supported)
    }
}

NdiLib::~NdiLib()
{
    if (m_api && m_api->destroy)
        m_api->destroy();
    if (m_module)
        FreeLibrary(static_cast<HMODULE>(m_module));
}

std::string NdiLib::version() const
{
    return m_api && m_api->version ? std::string(m_api->version()) : std::string();
}

// ------------------------------------------------------------------ source names
NdiKind classifyNdiSource(const std::string& name)
{
    const std::string n = lower(name);
    if (n.find("teams") == std::string::npos)
        return NdiKind::Other;
    if (n.find("active speaker") != std::string::npos)
        return NdiKind::TeamsActiveSpeaker;
    if (n.find("screen shar") != std::string::npos || n.find("shared screen") != std::string::npos
        || n.find("screenshar") != std::string::npos || n.find("content") != std::string::npos)
        return NdiKind::TeamsScreenShare;
    if (n.find("(ms teams - ") != std::string::npos)
        return NdiKind::TeamsParticipant;
    return NdiKind::TeamsOther;
}

std::vector<std::string> sortNdiSources(std::vector<std::string> names)
{
    const auto rank = [](const std::string& s) {
        switch (classifyNdiSource(s)) {
        case NdiKind::TeamsActiveSpeaker: return 0;
        case NdiKind::TeamsScreenShare: return 1;
        case NdiKind::TeamsParticipant: return 2;
        case NdiKind::TeamsOther: return 3;
        default: return 4;
        }
    };
    std::sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) {
        const int ra = rank(a), rb = rank(b);
        return ra != rb ? ra < rb : lower(a) < lower(b);
    });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    names.erase(std::remove(names.begin(), names.end(), std::string()), names.end());
    return names;
}

std::string pickActiveSpeaker(const std::vector<std::string>& sources, const std::string& host)
{
    std::string first;
    const std::string h = lower(host);
    for (const std::string& s : sources) {
        if (classifyNdiSource(s) != NdiKind::TeamsActiveSpeaker)
            continue;
        const std::string l = lower(s);
        if (!h.empty() && l.compare(0, h.size(), h) == 0 && l.size() > h.size() && l[h.size()] == ' ')
            return s;
        if (first.empty())
            first = s;
    }
    return first;
}

std::string localNdiHost()
{
    char name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD n = sizeof name;
    if (!GetComputerNameA(name, &n))
        return {};
    std::string s(name, n);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return s;
}

// ------------------------------------------------------------------ finder
NdiFinder& NdiFinder::instance()
{
    static NdiFinder* finder = new NdiFinder(); // never destroyed (see NdiLib::instance)
    return *finder;
}

NdiFinder::~NdiFinder()
{
    const NDIlib_v6_3* ndi = NdiLib::instance().api();
    if (m_find && ndi)
        ndi->find_destroy(static_cast<NDIlib_find_instance_t>(m_find));
}

bool NdiFinder::ensure()
{
    if (m_find)
        return true;
    const NDIlib_v6_3* ndi = NdiLib::instance().api();
    if (!ndi)
        return false;
    NDIlib_find_create_t settings;
    settings.show_local_sources = true;
    m_find = ndi->find_create_v2(&settings);
    return m_find != nullptr;
}

std::vector<std::string> NdiFinder::sources()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> list;
    if (!ensure())
        return list;
    const NDIlib_v6_3* ndi = NdiLib::instance().api();
    uint32_t n = 0;
    const NDIlib_source_t* s = ndi->find_get_current_sources(static_cast<NDIlib_find_instance_t>(m_find), &n);
    for (uint32_t i = 0; s && i < n; ++i)
        if (s[i].p_ndi_name)
            list.emplace_back(s[i].p_ndi_name);
    return sortNdiSources(std::move(list));
}

std::vector<std::string> NdiFinder::refresh(int timeoutMs)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!ensure())
            return {};
        const NDIlib_v6_3* ndi = NdiLib::instance().api();
        ndi->find_wait_for_sources(static_cast<NDIlib_find_instance_t>(m_find), uint32_t(std::max(0, timeoutMs)));
    }
    return sources();
}

// ------------------------------------------------------------------ receiver
NdiReceiver::NdiReceiver(void* base, void* frameEvent) : m_base(base), m_event(frameEvent) {}

NdiReceiver::~NdiReceiver() { stop(); }

std::string NdiReceiver::source() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_source;
}

std::string NdiReceiver::resolved() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_resolved;
}

std::wstring NdiReceiver::error() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_error;
}

void NdiReceiver::setError(const std::wstring& e)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_error = e;
}

void NdiReceiver::start(const std::string& source, int delayMs)
{
    delayMs = std::clamp(delayMs, 0, 500);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_thread.joinable() && source == m_source && delayMs == m_delayMs)
            return;
    }
    stop();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_source = source;
        m_delayMs = delayMs;
    }
    if (!NdiLib::instance().available()) {
        setError(L"NDI Runtime not installed");
        return;
    }
    setError({});
    m_stop = false;
    m_thread = std::thread([this, source, delayMs] { run(source, delayMs); });
}

void NdiReceiver::stop()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
}

void NdiReceiver::publish(const uint8_t* data, uint32_t format, int w, int h, int stride, int fpsN, int fpsD)
{
    auto* b = static_cast<shm::DeviceBlock*>(m_base);
    if (w <= 0 || h <= 0 || stride <= 0 || uint64_t(stride) * uint64_t(h) > shm::kSlotBytes) {
        setError(L"NDI picture larger than 1920x1080 (4K sources are not supported)");
        return;
    }
    const int slot = int((b->latestSlot + 1) % shm::kSlots);
    if (!shm::commitSlot(m_base, slot, uint64_t(stride) * uint64_t(h), m_slotCommitted[slot]))
        return;
    uint64_t committed = shm::kHeaderBytes + uint64_t(m_audioCommitted) * shm::kAudioRingFrames * sizeof(int32_t);
    for (uint32_t c : m_slotCommitted)
        committed += c;
    b->committedBytes = LONG64(committed);
    shm::VideoSlot& s = b->videoSlots[slot];
    const LONG64 seq = s.seq;
    InterlockedExchange64(&s.seq, seq + 1);
    memcpy(shm::videoSlotData(m_base, slot), data, size_t(stride) * size_t(h));
    s.width = uint32_t(w);
    s.height = uint32_t(h);
    s.rowBytes = uint32_t(stride);
    s.format = format;
    s.tick = int64_t(GetTickCount64());
    InterlockedExchange64(&s.seq, seq + 2);
    InterlockedExchange64(&b->latestSlot, slot);
    InterlockedIncrement64(&b->latestSeq);
    InterlockedIncrement64(&b->framesReceived);
    b->pixelFormat = format;
    if (uint32_t(w) != m_lastW || uint32_t(h) != m_lastH || format != m_lastFmt || b->fpsNum != uint32_t(fpsN)) {
        m_lastW = uint32_t(w);
        m_lastH = uint32_t(h);
        m_lastFmt = format;
        b->width = uint32_t(w);
        b->height = uint32_t(h);
        b->fpsNum = uint32_t(std::max(0, fpsN));
        b->fpsDen = uint32_t(std::max(1, fpsD));
        const double fps = fpsD > 0 ? double(fpsN) / double(fpsD) : 0;
        snprintf(b->modeName, sizeof b->modeName, "NDI %dx%d %.4gp", w, h, fps);
    }
    if (m_event)
        SetEvent(static_cast<HANDLE>(m_event));
}

void NdiReceiver::run(std::string source, int delayMs)
{
    const NDIlib_v6_3* ndi = NdiLib::instance().api();
    // automatic: wait until Teams offers its Active Speaker source (preferably the one of this computer)
    if (source.empty()) {
        const std::string host = localNdiHost();
        setError(L"searching for the Teams Active Speaker source");
        while (!m_stop && source.empty()) {
            source = pickActiveSpeaker(NdiFinder::instance().sources(), host);
            for (int i = 0; i < 10 && !m_stop && source.empty(); ++i)
                Sleep(100);
        }
        if (m_stop)
            return;
        setError({});
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_resolved = source;
    }
    auto* b = static_cast<shm::DeviceBlock*>(m_base);
    NDIlib_source_t src;
    src.p_ndi_name = source.c_str();
    NDIlib_recv_create_v3_t rc;
    rc.source_to_connect_to = src;
    rc.color_format = NDIlib_recv_color_format_UYVY_BGRA; // no conversion in NDI: UYVY, BGRA only with alpha
    rc.bandwidth = NDIlib_recv_bandwidth_highest;
    rc.allow_video_fields = false; // progressive frames only
    rc.p_ndi_recv_name = "Teams-to-HDMIOutput-Tool";
    NDIlib_recv_instance_t recv = ndi->recv_create_v3(&rc);
    if (!recv) {
        setError(L"NDI receiver could not be created");
        return;
    }
    // video delay (to line up with the Teams inputs): frames wait in a small queue, buffers are reused
    struct Held {
        std::vector<uint8_t> data;
        uint32_t format = 0;
        int w = 0, h = 0, stride = 0, fpsN = 0, fpsD = 1;
        long long due = 0;
    };
    std::deque<Held> queue;
    std::vector<Held> pool;
    std::vector<int32_t> interleaved;
    unsigned audioCh = 0;
    bool audioWarned = false;
    InterlockedExchange(&b->writerPid, LONG(GetCurrentProcessId()));
    InterlockedExchange(&b->state, shm::StateEnabled);
    while (!m_stop) {
        const long long now = nowMs();
        InterlockedExchange64(&b->writerHeartbeat, LONG64(GetTickCount64()));
        InterlockedExchange(&b->state, ndi->recv_get_no_connections(recv) > 0 ? shm::StatePlaying : shm::StateEnabled);
        // publish the newest frame that is due, drop older due ones
        if (!queue.empty() && queue.front().due <= now) {
            while (queue.size() > 1 && queue[1].due <= now) {
                pool.push_back(std::move(queue.front()));
                queue.pop_front();
            }
            Held& f = queue.front();
            publish(f.data.data(), f.format, f.w, f.h, f.stride, f.fpsN, f.fpsD);
            pool.push_back(std::move(f));
            queue.pop_front();
        }
        uint32_t timeout = 100;
        if (!queue.empty())
            timeout = uint32_t(std::clamp<long long>(queue.front().due - now, 0, 100));
        NDIlib_video_frame_v2_t v;
        NDIlib_audio_frame_v3_t a;
        switch (ndi->recv_capture_v3(recv, &v, &a, nullptr, timeout)) {
        case NDIlib_frame_type_video: {
            uint32_t fmt = 0;
            if (v.FourCC == NDIlib_FourCC_video_type_UYVY)
                fmt = shm::PixUYVY8;
            else if (v.FourCC == NDIlib_FourCC_video_type_BGRA || v.FourCC == NDIlib_FourCC_video_type_BGRX)
                fmt = shm::PixBGRA8;
            if (!fmt) {
                setError(L"NDI picture format not supported");
            } else if (delayMs <= 0) {
                publish(v.p_data, fmt, v.xres, v.yres, v.line_stride_in_bytes, v.frame_rate_N, v.frame_rate_D);
            } else {
                Held f;
                if (!pool.empty()) {
                    f = std::move(pool.back());
                    pool.pop_back();
                }
                const size_t bytes = size_t(std::max(0, v.line_stride_in_bytes)) * size_t(std::max(0, v.yres));
                f.data.assign(v.p_data, v.p_data + bytes);
                f.format = fmt;
                f.w = v.xres;
                f.h = v.yres;
                f.stride = v.line_stride_in_bytes;
                f.fpsN = v.frame_rate_N;
                f.fpsD = v.frame_rate_D;
                f.due = now + delayMs;
                queue.push_back(std::move(f));
                while (queue.size() > 64) { // safety net (about 1 s at 60 fps)
                    pool.push_back(std::move(queue.front()));
                    queue.pop_front();
                }
            }
            ndi->recv_free_video_v2(recv, &v);
            break;
        }
        case NDIlib_frame_type_audio: {
            const unsigned ch = unsigned(std::clamp(a.no_channels, 0, int(shm::kAudioMaxChannels)));
            if (a.sample_rate != 48000 || a.FourCC != NDIlib_FourCC_audio_type_FLTP || ch == 0) {
                if (!audioWarned)
                    setError(L"NDI sound is not 48 kHz: not played");
                audioWarned = true;
            } else {
                if (ch != audioCh) {
                    if (!shm::commitAudio(m_base, ch, m_audioCommitted)) {
                        ndi->recv_free_audio_v3(recv, &a);
                        break;
                    }
                    audioCh = ch;
                    b->audioChannels = ch;
                    b->audioSampleType = 32;
                    b->audioRate = 48000;
                    InterlockedIncrement64(&b->audioFormatGen);
                    InterlockedExchange(&b->audioEnabled, 1);
                }
                const int n = std::max(0, a.no_samples);
                interleaved.resize(size_t(n) * ch);
                for (unsigned c = 0; c < ch; ++c) {
                    const float* p = reinterpret_cast<const float*>(a.p_data + size_t(c) * size_t(a.channel_stride_in_bytes));
                    for (int i = 0; i < n; ++i) {
                        const float x = std::clamp(p[i], -1.0f, 1.0f);
                        interleaved[size_t(i) * ch + c] = int32_t(std::lround(double(x) * 2147483647.0));
                    }
                }
                int32_t* ring = shm::audioRing(m_base);
                const long long pos = b->audioWritePos;
                for (int i = 0; i < n; ++i)
                    memcpy(ring + size_t((unsigned long long)(pos + i) % shm::kAudioRingFrames) * ch,
                           &interleaved[size_t(i) * ch], ch * sizeof(int32_t));
                InterlockedExchange64(&b->audioWritePos, pos + n);
            }
            ndi->recv_free_audio_v3(recv, &a);
            break;
        }
        case NDIlib_frame_type_error:
            setError(L"NDI connection lost");
            break;
        default:
            break;
        }
    }
    ndi->recv_destroy(recv);
    InterlockedExchange(&b->audioEnabled, 0);
    InterlockedExchange(&b->state, shm::StateIdle);
    InterlockedExchange(&b->writerPid, 0);
}

} // namespace thdmi
