// Teams-to-HDMIOutput-Tool - tests of the NDI inputs, no window, no network by default
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Always: loader with a missing runtime, source names and their order (fake list).
// With THDMI_NDI_LOOPBACK=1 and the NDI Runtime installed: sends a 1080p test picture as NDI source on this
// computer for a few seconds, receives it through NdiReceiver and measures the CPU time of receiving.
#include "../src/app/output/Ndi.h"
#include "../src/common/SharedProtocol.h"

#include <Processing.NDI.Lib.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace thdmi;

static int g_failed = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAILED line %d: %s\n", __LINE__, #c);          \
            ++g_failed;                                                  \
        }                                                                \
    } while (0)

static double processCpuMs()
{
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    const auto v = [](FILETIME f) { return double((ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 10000.0; };
    return v(k) + v(u);
}

static int loopback()
{
    NdiLib& lib = NdiLib::instance();
    if (!lib.available()) {
        std::printf("loopback: NDI Runtime not installed, skipped\n");
        return 0;
    }
    std::printf("loopback: runtime %s\n", lib.version().c_str());
    const NDIlib_v6_3* ndi = lib.api();
    NDIlib_send_create_t sc;
    sc.p_ndi_name = "THDMI loopback test";
    sc.clock_video = true;
    NDIlib_send_instance_t send = ndi->send_create(&sc);
    CHECK(send != nullptr);
    if (!send)
        return 1;
    const int w = 1920, h = 1080;
    std::vector<uint8_t> frame(size_t(w) * h * 2);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; x += 2) {
            uint8_t* p = &frame[(size_t(y) * w + x) * 2];
            p[0] = uint8_t(x * 255 / w); p[1] = uint8_t(16 + y * 219 / h); p[2] = 128; p[3] = p[1];
        }
    NDIlib_video_frame_v2_t vf;
    vf.xres = w;
    vf.yres = h;
    vf.FourCC = NDIlib_FourCC_video_type_UYVY;
    vf.frame_rate_N = 30000;
    vf.frame_rate_D = 1000;
    vf.p_data = frame.data();
    vf.line_stride_in_bytes = w * 2;
    std::atomic<bool> stop{false};
    std::atomic<double> sendCpu{0};
    std::thread sender([&] {
        while (!stop)
            ndi->send_send_video_v2(send, &vf); // clocked to 30 fps
    });
    // find the full name ("MACHINE (THDMI loopback test)")
    std::string name;
    for (int i = 0; i < 20 && name.empty(); ++i)
        for (const std::string& s : NdiFinder::instance().refresh(500))
            if (s.find("THDMI loopback test") != std::string::npos)
                name = s;
    CHECK(!name.empty());
    // sending alone, then sending and receiving: the difference is the receiving
    const auto measure = [](int ms) {
        const double c0 = processCpuMs();
        const auto t0 = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return (processCpuMs() - c0) / wall * 100.0; // % of one core
    };
    const double sendOnly = measure(3000);
    shm::Mapping map;
    CHECK(map.openPrivate());
    long long frames = 0;
    double both = 0;
    {
        NdiReceiver recv(map.base, map.frameEvent);
        recv.start(name, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // connect
        const long long f0 = map.block()->framesReceived;
        both = measure(5000);
        frames = map.block()->framesReceived - f0;
        const shm::VideoSlot& s = map.block()->videoSlots[map.block()->latestSlot % shm::kSlots];
        CHECK(s.width == 1920 && s.height == 1080 && s.format == shm::PixUYVY8);
        std::printf("loopback: %lld frames in 5 s, mode %s, error '%ls'\n", frames, map.block()->modeName, recv.error().c_str());
    }
    CHECK(frames > 100);
    stop = true;
    sender.join();
    ndi->send_destroy(send);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    std::printf("loopback: CPU sending only %.1f %% of a core, sending + receiving %.1f %%, receiving 1080p30 "
                "about %.1f %% of a core = %.2f %% of this computer (%lu logical processors)\n",
                sendOnly, both, both - sendOnly, (both - sendOnly) / si.dwNumberOfProcessors, si.dwNumberOfProcessors);
    return 0;
}

int main()
{
    // runtime missing: nothing is loaded, nothing crashes
    {
        NdiLib missing({L"C:\\does-not-exist\\Processing.NDI.Lib.x64.dll", L"thdmi-no-such-ndi-runtime.dll"});
        CHECK(!missing.available());
        CHECK(missing.api() == nullptr);
        CHECK(missing.version().empty());
        std::printf("missing runtime: not available, ok\n");
    }
    // the default search order: environment folders first, then PATH
    {
        const auto c = NdiLib::defaultCandidates();
        CHECK(!c.empty());
        CHECK(c.back() == L"Processing.NDI.Lib.x64.dll");
    }
    // names of a Teams computer, without network
    CHECK(classifyNdiSource("STUDIO-PC1 (MS Teams - Active Speaker)") == NdiKind::TeamsActiveSpeaker);
    CHECK(classifyNdiSource("STUDIO-PC1 (MS Teams - Screen Sharing)") == NdiKind::TeamsScreenShare);
    CHECK(classifyNdiSource("STUDIO-PC1 (MS Teams - Jane Doe)") == NdiKind::TeamsParticipant);
    CHECK(classifyNdiSource("STUDIO (OBS)") == NdiKind::Other);
    const std::vector<std::string> sorted = sortNdiSources({"STUDIO (OBS)", "STUDIO-PC1 (MS Teams - Zoe)",
                                                            "STUDIO-PC1 (MS Teams - Screen Sharing)", "",
                                                            "STUDIO-PC1 (MS Teams - Active Speaker)", "STUDIO-PC1 (MS Teams - Adam)",
                                                            "STUDIO (OBS)"});
    CHECK(sorted.size() == 5);
    if (sorted.size() == 5) {
        CHECK(sorted[0] == "STUDIO-PC1 (MS Teams - Active Speaker)");
        CHECK(sorted[1] == "STUDIO-PC1 (MS Teams - Screen Sharing)");
        CHECK(sorted[2] == "STUDIO-PC1 (MS Teams - Adam)");
        CHECK(sorted[3] == "STUDIO-PC1 (MS Teams - Zoe)");
        CHECK(sorted[4] == "STUDIO (OBS)");
    }
    // the Active Speaker source: this computer first, else the first one; none without Teams
    CHECK(pickActiveSpeaker(sorted, "STUDIO-PC1") == "STUDIO-PC1 (MS Teams - Active Speaker)");
    CHECK(pickActiveSpeaker({"STUDIO-PC1 (MS Teams - Active Speaker)", "STUDIO (MS Teams - Active Speaker)"}, "studio") == "STUDIO (MS Teams - Active Speaker)");
    CHECK(pickActiveSpeaker({"STUDIO-PC1 (MS Teams - Active Speaker)", "STUDIO-PC (MS Teams - Active Speaker)"}, "STUDIO-PC") == "STUDIO-PC (MS Teams - Active Speaker)");
    CHECK(pickActiveSpeaker({"OTHER (MS Teams - Active Speaker)"}, "STUDIO-PC1") == "OTHER (MS Teams - Active Speaker)");
    CHECK(pickActiveSpeaker({"STUDIO (OBS)", "STUDIO-PC1 (MS Teams - Jane Doe)"}, "STUDIO-PC1").empty());
    CHECK(!localNdiHost().empty());
    // private memory with the layout of a virtual device
    {
        shm::Mapping m;
        CHECK(m.openPrivate());
        CHECK(m.block()->magic == shm::kMagic && m.block()->latestSeq == 0 && m.frameEvent);
        uint32_t committed = 0;
        CHECK(shm::commitSlot(m.base, 1, 1920 * 1080 * 2, committed));
        shm::videoSlotData(m.base, 1)[1920 * 1080 * 2 - 1] = 7;
        m.close();
        CHECK(m.base == nullptr);
    }
    if (const char* e = std::getenv("THDMI_NDI_LOOPBACK"); e && *e == '1')
        loopback();
    std::printf(g_failed ? "%d FAILED\n" : "all NDI tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
