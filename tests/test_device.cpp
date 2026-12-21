// Teams-to-HDMIOutput-Tool - test: plays a short clip through the virtual device like Teams would
// and checks what arrives in the shared memory. Usage: test_device <path to TeamsHdmiOutputDevice.dll>
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "../src/common/SharedProtocol.h"
#include "../src/app/output/Convert.h"
#include "../src/app/output/PictureArea.h"
#include "../src/app/output/AudioSource.h"
#include "../src/app/output/Shader.h"

#include "DeckLinkAPI.h"

#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_failures = 0;
#define CHECK(cond)                                                                                             \
    do {                                                                                                        \
        if (!(cond)) {                                                                                          \
            std::printf("FAILED line %d: %s\n", __LINE__, #cond);                                                \
            ++g_failures;                                                                                       \
        }                                                                                                       \
    } while (0)

class Callback : public IDeckLinkVideoOutputCallback, public IDeckLinkAudioOutputCallback {
public:
    std::atomic<int> completed{0}, flushed{0}, audioCalls{0}, stopped{0};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** ppv) override
    {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE ScheduledFrameCompleted(IDeckLinkVideoFrame*, BMDOutputFrameCompletionResult r) override
    {
        if (r == bmdOutputFrameFlushed)
            ++flushed;
        else
            ++completed;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ScheduledPlaybackHasStopped() override
    {
        ++stopped;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RenderAudioSamples(BOOL) override
    {
        ++audioCalls;
        return S_OK;
    }
};

static void testConvert()
{
    // UYVY: black, white, mid grey; v210 white
    const uint8_t uyvy[8] = {128, 16, 128, 235, 128, 126, 128, 126};
    uint8_t out[16];
    thdmi::convertToBgra(uyvy, thdmi::shm::PixUYVY8, 4, 1, 8, out, 16);
    CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 255);
    CHECK(out[4] == 255 && out[5] == 255 && out[6] == 255);
    CHECK(out[8] > 120 && out[8] < 135 && out[9] == out[8]);
    uint32_t v210[4];
    const uint32_t Y = 940, C = 512;
    v210[0] = C | (Y << 10) | (C << 20);
    v210[1] = Y | (C << 10) | (Y << 20);
    v210[2] = C | (Y << 10) | (C << 20);
    v210[3] = Y | (C << 10) | (Y << 20);
    uint8_t out6[24];
    thdmi::convertToBgra(reinterpret_cast<uint8_t*>(v210), thdmi::shm::PixV210, 6, 1, 16, out6, 24);
    CHECK(out6[0] == 255 && out6[21] == 255);
}

// Renders a frame with the output shader into an offscreen texture (no window) and compares every pixel
// with the CPU conversion. Skipped when no Direct3D 11 device is available.
static void testGpuShader()
{
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 3, D3D11_SDK_VERSION, &dev,
                                 nullptr, &ctx))
        && FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 3, D3D11_SDK_VERSION, &dev,
                                    nullptr, &ctx))) {
        std::printf("gpu shader test skipped (no Direct3D 11)\n");
        return;
    }
    ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
    const char* src = thdmi::kOutputShader;
    HRESULT hr = D3DCompile(src, strlen(src), "output", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err);
    if (err) {
        std::printf("%s\n", static_cast<const char*>(err->GetBufferPointer()));
        err->Release();
        err = nullptr;
    }
    CHECK(SUCCEEDED(hr));
    hr = D3DCompile(src, strlen(src), "output", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err);
    if (err) {
        std::printf("%s\n", static_cast<const char*>(err->GetBufferPointer()));
        err->Release();
    }
    CHECK(SUCCEEDED(hr));
    if (!vsb || !psb) {
        ctx->Release();
        dev->Release();
        return;
    }
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    vsb->Release();
    psb->Release();

    const int W = 1920, H = 1080;
    struct Case {
        uint32_t fmt;
        int rowBytes;
        const char* name;
    } cases[] = {{thdmi::shm::PixUYVY8, W * 2, "UYVY"},
                 {thdmi::shm::PixV210, ((W + 47) / 48) * 128, "v210"},
                 {thdmi::shm::PixBGRA8, W * 4, "BGRA"},
                 {thdmi::shm::PixARGB8, W * 4, "ARGB"}};
    uint32_t rnd = 12345;
    for (const Case& c : cases) {
        std::vector<uint8_t> frame(size_t(c.rowBytes) * H);
        for (size_t i = 0; i < frame.size(); i += 4) {
            rnd = rnd * 1664525u + 1013904223u;
            uint32_t v = rnd;
            if (c.fmt == thdmi::shm::PixV210)
                v &= 0x3fffffff;
            memcpy(&frame[i], &v, 4);
        }
        std::vector<uint8_t> ref(size_t(W) * H * 4);
        thdmi::convertToBgra(frame.data(), c.fmt, W, H, c.rowBytes, ref.data(), W * 4);

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = UINT(c.rowBytes / 4);
        td.Height = H;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = {frame.data(), UINT(c.rowBytes), 0};
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        dev->CreateTexture2D(&td, &init, &tex);
        if (tex)
            dev->CreateShaderResourceView(tex, nullptr, &srv);
        td.Width = W;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ID3D11Texture2D* target = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        dev->CreateTexture2D(&td, nullptr, &target);
        if (target)
            dev->CreateRenderTargetView(target, nullptr, &rtv);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* staging = nullptr;
        dev->CreateTexture2D(&td, nullptr, &staging);
        const struct {
            float uvScale[2], uvOffset[2];
            uint32_t fmt, cw, ch, pad;
        } params = {{1, 1}, {0, 0}, c.fmt, uint32_t(W), uint32_t(H), 0};
        D3D11_BUFFER_DESC bd = {sizeof(params), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA pinit = {&params, 0, 0};
        ID3D11Buffer* cb = nullptr;
        dev->CreateBuffer(&bd, &pinit, &cb);
        CHECK(srv && rtv && staging && cb);
        if (srv && rtv && staging && cb) {
            D3D11_VIEWPORT vp = {0, 0, float(W), float(H), 0, 1};
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ctx->RSSetViewports(1, &vp);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetShader(ps, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetShaderResources(0, 1, &srv);
            ctx->Draw(3, 0);
            ctx->CopyResource(staging, target);
            D3D11_MAPPED_SUBRESOURCE m;
            int maxDiff = 0;
            long long off = 0;
            if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
                for (int y = 0; y < H; ++y) {
                    const uint8_t* g = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
                    const uint8_t* r = ref.data() + size_t(y) * W * 4;
                    for (int x = 0; x < W * 4; ++x) {
                        if ((x & 3) == 3)
                            continue; // alpha
                        const int d = std::abs(int(g[x]) - int(r[x]));
                        maxDiff = std::max(maxDiff, d);
                        off += d > 2 ? 1 : 0;
                    }
                }
                ctx->Unmap(staging, 0);
            }
            // v210 keeps 10 bit precision on the GPU, the CPU path rounds to 8 bit first: allow a little more
            const int allowed = c.fmt == thdmi::shm::PixV210 ? 4 : 2;
            std::printf("gpu shader %s: max difference to CPU conversion %d, values off by more than 2: %lld\n",
                        c.name, maxDiff, off);
            CHECK(maxDiff <= allowed);
        }
        for (IUnknown* u : std::initializer_list<IUnknown*>{cb, staging, rtv, target, srv, tex})
            if (u)
                u->Release();
    }
    vs->Release();
    ps->Release();
    ctx->Release();
    dev->Release();
}

// CPU time per 1080p frame of the output program: before (convert to BGRA on the CPU) and now (copy the raw
// frame into the texture, the shader converts). Informational, no pass/fail.
static void benchmarkUpload()
{
    const int W = 1920, H = 1080, N = 100;
    std::vector<uint8_t> src(size_t(W) * H * 2, 128), dst(size_t(W) * H * 4);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    for (int i = 0; i < N; ++i)
        thdmi::convertToBgra(src.data(), thdmi::shm::PixUYVY8, W, H, W * 2, dst.data(), W * 4);
    QueryPerformanceCounter(&b);
    const double convertMs = double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart) / N;
    QueryPerformanceCounter(&a);
    for (int i = 0; i < N; ++i)
        memcpy(dst.data(), src.data(), src.size());
    QueryPerformanceCounter(&b);
    const double copyMs = double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart) / N;
    std::printf("1080p UYVY per frame: CPU conversion %.2f ms (%.0f %% of one core at 50 fps), "
                "raw copy for the GPU shader %.2f ms (%.0f %% of one core at 50 fps)\n",
                convertMs, convertMs * 5.0, copyMs, copyMs * 5.0);
}

int main(int argc, char** argv)
{
    testConvert();
    testGpuShader();
    benchmarkUpload();
    if (argc < 2) {
        std::printf("conversion tests done (%d failures); no DLL given, device test skipped\n", g_failures);
        return g_failures ? 1 : 0;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE dll = LoadLibraryA(argv[1]);
    CHECK(dll != nullptr);
    if (!dll)
        return 1;
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    auto getClassObject = reinterpret_cast<GetClassObject>(GetProcAddress(dll, "DllGetClassObject"));
    CHECK(getClassObject != nullptr);
    IClassFactory* factory = nullptr;
    CHECK(SUCCEEDED(getClassObject(CLSID_CDeckLinkIterator, IID_IClassFactory, reinterpret_cast<void**>(&factory))));
    IDeckLinkIterator* it = nullptr;
    CHECK(SUCCEEDED(factory->CreateInstance(nullptr, IID_IDeckLinkIterator, reinterpret_cast<void**>(&it))));
    factory->Release();

    IDeckLinkAPIInformation* info = nullptr;
    CHECK(SUCCEEDED(it->QueryInterface(IID_IDeckLinkAPIInformation, reinterpret_cast<void**>(&info))));
    LONGLONG version = 0;
    CHECK(SUCCEEDED(info->GetInt(BMDDeckLinkAPIVersion, &version)) && version > 0x0c000000);
    info->Release();

    IDeckLink* device = nullptr;
    CHECK(it->Next(&device) == S_OK);
    BSTR name = nullptr;
    CHECK(SUCCEEDED(device->GetDisplayName(&name)));
    std::printf("device: %ls\n", name);
    SysFreeString(name);

    IDeckLinkProfileAttributes* attr = nullptr;
    CHECK(SUCCEEDED(device->QueryInterface(IID_IDeckLinkProfileAttributes, reinterpret_cast<void**>(&attr))));
    LONGLONG io = 0;
    CHECK(SUCCEEDED(attr->GetInt(BMDDeckLinkVideoIOSupport, &io)) && (io & bmdDeviceSupportsPlayback));
    attr->Release();

    IDeckLinkOutput* out = nullptr;
    CHECK(SUCCEEDED(device->QueryInterface(IID_IDeckLinkOutput, reinterpret_cast<void**>(&out))));
    BOOL supported = FALSE;
    BMDDisplayMode actual = bmdModeUnknown;
    CHECK(SUCCEEDED(out->DoesSupportVideoMode(bmdVideoConnectionUnspecified, bmdModeHD1080p50, bmdFormat8BitYUV,
                                              bmdNoVideoOutputConversion, bmdSupportedVideoModeDefault, &actual,
                                              &supported)));
    CHECK(supported && actual == bmdModeHD1080p50);

    // reader side, like the output program
    thdmi::shm::Mapping map;
    CHECK(map.open(1));
    const long long seqBefore = map.block()->latestSeq;

    Callback cb;
    CHECK(SUCCEEDED(out->SetScheduledFrameCompletionCallback(&cb)));
    CHECK(SUCCEEDED(out->SetAudioCallback(&cb)));
    CHECK(SUCCEEDED(out->EnableVideoOutput(bmdModeHD1080p50, bmdVideoOutputFlagDefault)));
    CHECK(SUCCEEDED(out->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType16bitInteger, 2,
                                           bmdAudioOutputStreamContinuous)));
    CHECK(map.block()->writerPid == LONG(GetCurrentProcessId()));
    std::vector<IDeckLinkMutableVideoFrame*> frames;
    for (int i = 0; i < 25; ++i) {
        IDeckLinkMutableVideoFrame* f = nullptr;
        CHECK(SUCCEEDED(out->CreateVideoFrame(1920, 1080, 1920 * 2, bmdFormat8BitYUV, bmdFrameFlagDefault, &f)));
        void* bytes = nullptr;
        f->GetBytes(&bytes);
        memset(bytes, i * 8, 1920 * 2 * 1080);
        CHECK(SUCCEEDED(out->ScheduleVideoFrame(f, i * 1000, 1000, 50000)));
        frames.push_back(f);
    }
    std::vector<int16_t> samples(48000 * 2 / 2, 1000); // 0.5 s stereo
    unsigned written = 0;
    CHECK(SUCCEEDED(out->BeginAudioPreroll()));
    CHECK(SUCCEEDED(out->ScheduleAudioSamples(samples.data(), 24000, 0, 48000, &written)) && written == 24000);
    CHECK(SUCCEEDED(out->EndAudioPreroll()));
    CHECK(SUCCEEDED(out->StartScheduledPlayback(0, 50000, 1.0)));
    Sleep(300);
    const long long seqMid = map.block()->latestSeq;
    CHECK(seqMid - seqBefore >= 8 && seqMid - seqBefore <= 20);
    CHECK(map.block()->state == thdmi::shm::StatePlaying);
    CHECK(map.block()->audioWritePos >= 48 * 200);
    CHECK(map.block()->videoSlots[map.block()->latestSlot].format == thdmi::shm::PixUYVY8);
    {
        // memory committed on demand: the reader commits the slot in its own view and sees the frame
        const int slot = int(map.block()->latestSlot % thdmi::shm::kSlots);
        const thdmi::shm::VideoSlot& s = map.block()->videoSlots[slot];
        uint32_t committed = 0;
        CHECK(thdmi::shm::commitSlot(map.base, slot, uint64_t(s.rowBytes) * s.height, committed));
        const uint8_t* px = thdmi::shm::videoSlotData(map.base, slot);
        CHECK(px[0] == px[size_t(s.rowBytes) * s.height - 1]); // every test frame is one value
        const long long shared = map.block()->committedBytes;
        std::printf("shared memory committed by the device: %.1f MB (reserved %.1f MB)\n", shared / 1048576.0,
                    thdmi::shm::kMappingBytes / 1048576.0);
        // header + 3 slots of 1080p UYVY (about 4 MB each) + stereo audio ring
        CHECK(shared > 3LL * 1920 * 2 * 1080 && shared < 16LL * 1048576);
    }
    Sleep(400);
    BMDTimeValue stoppedAt = 0;
    CHECK(SUCCEEDED(out->StopScheduledPlayback(0, &stoppedAt, 50000)));
    Sleep(100);
    std::printf("frames published: %lld, completed: %d, flushed: %d, audio callbacks: %d, audio frames: %lld\n",
                (long long)(map.block()->latestSeq - seqBefore), cb.completed.load(), cb.flushed.load(),
                cb.audioCalls.load(), (long long)map.block()->audioWritePos);
    CHECK(cb.completed + cb.flushed == 25);
    CHECK(cb.completed >= 20);
    CHECK(cb.stopped == 1);
    CHECK(cb.audioCalls > 5);
    CHECK(SUCCEEDED(out->DisableAudioOutput()));
    CHECK(SUCCEEDED(out->DisableVideoOutput()));
    CHECK(map.block()->writerPid == 0);
    for (auto* f : frames)
        f->Release();
    out->Release();
    device->Release();
    it->Release();
    Sleep(100);
    // portrait detection: a smartphone picture with black bars inside a 1080p frame
    {
        const int w = 1920, h = 1080;
        std::vector<uint8_t> uyvy(size_t(w) * 2 * h);
        for (size_t i = 0; i < uyvy.size(); i += 2) {
            uyvy[i] = 128; // chroma
            uyvy[i + 1] = 16; // black (limited range)
        }
        CHECK(thdmi::activeWidth(uyvy.data(), thdmi::shm::PixUYVY8, w, h, w * 2) == -1); // all black: no decision
        const int x0 = (w - 608) / 2;
        for (int y = 0; y < h; ++y)
            for (int x = x0; x < x0 + 608; ++x)
                uyvy[size_t(y) * w * 2 + size_t(x) * 2 + 1] = 120;
        const int a = thdmi::activeWidth(uyvy.data(), thdmi::shm::PixUYVY8, w, h, w * 2);
        std::printf("portrait test: active width %d of %d\n", a, w);
        CHECK(a >= 600 && a <= 616);
        CHECK(thdmi::looksPortrait(a, w, h));
        CHECK(!thdmi::looksPortrait(w, w, h)); // full landscape picture
        CHECK(thdmi::looksPortrait(-1, 1080, 1920)); // portrait frame
        // the same in BGRA
        std::vector<uint8_t> bgra(size_t(w) * 4 * h, 0);
        for (int y = 0; y < h; ++y)
            for (int x = 200; x < w - 200; ++x)
                bgra[size_t(y) * w * 4 + size_t(x) * 4 + 1] = 200;
        const int b2 = thdmi::activeWidth(bgra.data(), thdmi::shm::PixBGRA8, w, h, w * 4);
        CHECK(b2 >= w - 410 && b2 <= w - 396 && !thdmi::looksPortrait(b2, w, h));
        // BGRA pillarbox with a portrait picture (dark grey bars of a compressed stream count as black)
        std::fill(bgra.begin(), bgra.end(), uint8_t(12));
        for (int y = 0; y < h; ++y)
            for (int x = 656; x < 656 + 608; ++x)
                bgra[size_t(y) * w * 4 + size_t(x) * 4 + 2] = 220;
        const thdmi::ActiveArea ab = thdmi::findActiveArea(bgra.data(), thdmi::shm::PixBGRA8, w, h, w * 4);
        std::printf("BGRA pillarbox: columns %d..%d symmetric %d\n", ab.left, ab.right, int(ab.symmetric));
        CHECK(ab.symmetric && thdmi::looksPortrait(thdmi::activeWidth(bgra.data(), thdmi::shm::PixBGRA8, w, h, w * 4), w, h));
        // a dark landscape scene with a bright object on one side is not a pillarbox
        std::fill(bgra.begin(), bgra.end(), uint8_t(0));
        for (int y = 0; y < h; ++y)
            for (int x = 1500; x < 1800; ++x)
                bgra[size_t(y) * w * 4 + size_t(x) * 4 + 1] = 200;
        CHECK(!thdmi::findActiveArea(bgra.data(), thdmi::shm::PixBGRA8, w, h, w * 4).symmetric);
        CHECK(!thdmi::looksPortrait(thdmi::activeWidth(bgra.data(), thdmi::shm::PixBGRA8, w, h, w * 4), w, h));
        // v210 (10 bit): black Y 64, picture Y 600 in the middle 608 columns
        const int row210 = ((w + 47) / 48) * 128;
        std::vector<uint8_t> v210(size_t(row210) * h, 0);
        for (int y = 0; y < h; ++y) {
            uint8_t* row = v210.data() + size_t(y) * row210;
            for (int blk = 0; blk < w / 6; ++blk) {
                uint32_t yv[6];
                for (int k = 0; k < 6; ++k) {
                    const int x = blk * 6 + k;
                    yv[k] = (x >= 656 && x < 656 + 608) ? 600u : 64u;
                }
                const uint32_t c = 512;
                const uint32_t words[4] = {c | yv[0] << 10 | c << 20, yv[1] | c << 10 | yv[2] << 20,
                                           c | yv[3] << 10 | c << 20, yv[4] | c << 10 | yv[5] << 20};
                std::memcpy(row + size_t(blk) * 16, words, 16);
            }
        }
        const thdmi::ActiveArea av = thdmi::findActiveArea(v210.data(), thdmi::shm::PixV210, w, h, row210);
        std::printf("v210 pillarbox: columns %d..%d symmetric %d\n", av.left, av.right, int(av.symmetric));
        CHECK(av.left == 656 && av.right == 656 + 607 && av.symmetric);
        CHECK(thdmi::looksPortrait(av.width(), w, h));
        // UYVY: exact columns
        const thdmi::ActiveArea au = thdmi::findActiveArea(uyvy.data(), thdmi::shm::PixUYVY8, w, h, w * 2);
        CHECK(au.left == x0 && au.right == x0 + 607 && au.symmetric);
    }
    // sound source: fixed input with fallback, synthetic shared-memory audio blocks of three inputs
    {
        std::vector<thdmi::shm::DeviceBlock> blocks(3);
        for (auto& b : blocks) {
            std::memset(static_cast<void*>(&b), 0, sizeof b);
            b.audioChannels = 8;
        }
        thdmi::AudioSourcePicker picker;
        std::vector<thdmi::AudioInputState> st(3);
        long long t = 0;
        const auto step = [&](bool a0, bool a1, bool a2) { // 100 ms; true = this input delivers sound
            const bool on[3] = {a0, a1, a2};
            for (int i = 0; i < 3; ++i) {
                blocks[size_t(i)].audioEnabled = 1;
                if (on[i])
                    blocks[size_t(i)].audioWritePos += 4800;
                st[size_t(i)] = thdmi::audioStateOf(&blocks[size_t(i)]);
            }
            t += 100;
            return picker.update(t, st);
        };
        // automatic: the first input with sound, and it stays there while the program changes
        picker.setPreferred(-1);
        step(false, true, true);
        CHECK(step(false, true, true) == 1);
        CHECK(step(true, true, true) == 1); // input 1 starts sending later: no hopping
        // chosen input 3 (index 2): taken at once
        picker.setPreferred(2);
        CHECK(step(true, true, true) == 2 && !picker.fallback());
        // input 3 goes silent: after 500 ms the first input with sound takes over (fallback)
        int sel = 2;
        for (int i = 0; i < 4; ++i)
            sel = step(true, true, false);
        CHECK(sel == 2); // 400 ms silent: still waiting
        for (int i = 0; i < 3; ++i)
            sel = step(true, true, false);
        CHECK(sel == 0 && picker.fallback());
        // input 3 sends again: back only after 2 s
        for (int i = 0; i < 15; ++i)
            sel = step(true, true, true);
        CHECK(sel == 0);
        for (int i = 0; i < 8; ++i)
            sel = step(true, true, true);
        CHECK(sel == 2 && !picker.fallback());
        // nothing sends: the current input is kept
        for (int i = 0; i < 10; ++i)
            sel = step(false, false, false);
        CHECK(sel == 2);
        std::printf("audio source: fallback and return OK\n");
    }
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
