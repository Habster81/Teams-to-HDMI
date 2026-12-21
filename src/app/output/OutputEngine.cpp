// Teams-to-HDMIOutput-Tool - one output: shows the frames of a virtual device full screen on a monitor
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Runs on its own thread with its own window and message loop: a borderless, top-most window that
// covers the chosen monitor, Direct3D 11 with a flip-model swap chain and v-sync. Frames come from
// the shared memory of the virtual device and are uploaded as they are; the pixel shader converts them
// (GPU path). The CPU path converts to BGRA while uploading; Processing::Auto picks the path from load.
#include "OutputEngine.h"

#include "AudioOutput.h"
#include "AudioSource.h"
#include "Ndi.h"
#include "Convert.h"
#include "DeviceSetup.h"
#include "Displays.h"
#include "PictureArea.h"
#include "ResourceMonitor.h"
#include "Shader.h"
#include "../../common/SharedProtocol.h"

#include <avrt.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <share.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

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

long long nowMs() { return (long long)GetTickCount64(); }

// rare events of the outputs (e.g. portrait detected) in %ProgramData%\Teams-to-HDMIOutput-Tool\logs\outputs.log
void logLine(const wchar_t* fmt, ...)
{
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    const std::wstring dir = logFolder();
    if (dir.empty())
        return;
    FILE* f = _wfsopen((dir + L"\\outputs.log").c_str(), L"a, ccs=UTF-8", _SH_DENYNO);
    if (!f)
        return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fwprintf(f, L"%04d-%02d-%02d %02d:%02d:%02d.%03d ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfwprintf(f, fmt, ap);
    va_end(ap);
    fputwc(L'\n', f);
    fclose(f);
}

const wchar_t* kWindowClass = L"TeamsToHdmiOutputWindow";

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(nullptr); // no mouse pointer on the program output
            return TRUE;
        }
        break;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_CLOSE:
        return 0; // closed by the program only
    case WM_ERASEBKGND:
        return 1;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void registerWindowClass()
{
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = nullptr;
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);
    });
}

// process priority class is shared by all outputs: raised while at least one of them needs it
std::atomic<int> g_boostedOutputs{0};
void setBoost(bool on, bool& current, HANDLE mmTask)
{
    if (on == current)
        return;
    current = on;
    if (mmTask)
        AvSetMmThreadPriority(mmTask, on ? AVRT_PRIORITY_HIGH : AVRT_PRIORITY_NORMAL);
    const int n = on ? ++g_boostedOutputs : --g_boostedOutputs;
    if (on && n == 1)
        SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    else if (!on && n == 0)
        SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS); // never REALTIME
}

// SMPTE-like colour bars with a text box, drawn with GDI into a BGRA buffer.
std::vector<uint8_t> makePattern(int w, int h, const std::wstring& title, const std::wstring& line2, bool bigNumber,
                                 int number)
{
    std::vector<uint8_t> out(size_t(w) * h * 4, 0);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        DeleteDC(dc);
        return out;
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    const COLORREF bars[7] = {RGB(191, 191, 191), RGB(191, 191, 0), RGB(0, 191, 191), RGB(0, 191, 0),
                              RGB(191, 0, 191), RGB(191, 0, 0), RGB(0, 0, 191)};
    for (int i = 0; i < 7; ++i) {
        RECT r = {w * i / 7, 0, w * (i + 1) / 7, h * 2 / 3};
        HBRUSH b = CreateSolidBrush(bars[i]);
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
    RECT lower = {0, h * 2 / 3, w, h};
    FillRect(dc, &lower, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    for (int i = 0; i < 4; ++i) { // grey steps
        RECT r = {w * i / 8, h * 2 / 3, w * (i + 1) / 8, h * 3 / 4};
        HBRUSH b = CreateSolidBrush(RGB(64 * i + 16, 64 * i + 16, 64 * i + 16));
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
    RECT box = {w / 6, h / 4, w * 5 / 6, h * 5 / 8};
    HBRUSH boxBrush = CreateSolidBrush(RGB(16, 16, 20));
    FillRect(dc, &box, boxBrush);
    DeleteObject(boxBrush);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 235, 235));
    if (bigNumber) {
        HFONT f = CreateFontW(-(h / 3), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                              L"Segoe UI");
        HGDIOBJ of = SelectObject(dc, f);
        wchar_t n[8];
        swprintf(n, 8, L"%d", number);
        RECT r = box;
        r.bottom = box.top + (box.bottom - box.top) * 3 / 4;
        DrawTextW(dc, n, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, of);
        DeleteObject(f);
        HFONT f2 = CreateFontW(-(h / 22), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                               L"Segoe UI");
        of = SelectObject(dc, f2);
        RECT r2 = box;
        r2.top = r.bottom;
        DrawTextW(dc, title.c_str(), -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of);
        DeleteObject(f2);
    } else {
        HFONT f = CreateFontW(-(h / 14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                              L"Segoe UI");
        HGDIOBJ of = SelectObject(dc, f);
        RECT r = box;
        r.bottom = (box.top + box.bottom) / 2;
        DrawTextW(dc, title.c_str(), -1, &r, DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of);
        DeleteObject(f);
        HFONT f2 = CreateFontW(-(h / 26), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                               L"Segoe UI");
        of = SelectObject(dc, f2);
        SetTextColor(dc, RGB(170, 170, 178));
        RECT r2 = box;
        r2.top = (box.top + box.bottom) / 2 + h / 60;
        DrawTextW(dc, line2.c_str(), -1, &r2, DT_CENTER | DT_TOP | DT_WORDBREAK);
        SelectObject(dc, of);
        DeleteObject(f2);
    }
    GdiFlush();
    memcpy(out.data(), bits, out.size());
    for (size_t i = 3; i < out.size(); i += 4)
        out[i] = 255;
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return out;
}

} // namespace

// ------------------------------------------------------------------ renderer (window + D3D11)
struct OutputEngine::Impl {
    HWND hwnd = nullptr;
    MonitorInfo monitor;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain1* swap = nullptr;
    HANDLE frameWait = nullptr; // waitable swap chain: signalled when a new frame can be queued
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11Buffer* params = nullptr;
    ID3D11BlendState* blend = nullptr; // crossfade: new = factor, old = 1 - factor
    // layer 0: program source; layer 1: previous source while a crossfade runs
    struct Layer {
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        int texW = 0, texH = 0;
        int contentW = 0, contentH = 0;
        uint32_t contentFmt = shm::PixBGRA8;
        bool valid = false; // holds a picture of a Teams source
        bool portrait = false; // portrait picture: always fitted, never filled or stretched
        void release()
        {
            valid = false;
            portrait = false;
            safeRelease(srv);
            safeRelease(tex);
            texW = texH = contentW = contentH = 0;
        }
    };
    Layer layers[2];
    bool visible = false;
    std::wstring error;
    // GPU time per drawn frame (timestamp queries, read a few frames later without stalling)
    static constexpr int kQueries = 4;
    ID3D11Query* qDisjoint[kQueries] = {};
    ID3D11Query* qStart[kQueries] = {};
    ID3D11Query* qEnd[kQueries] = {};
    int qWrite = 0, qRead = 0;
    double gpuMsSum = 0;
    int gpuMsCount = 0;

    ~Impl() { destroy(); }

    void destroy()
    {
        for (int i = 0; i < kQueries; ++i) {
            safeRelease(qDisjoint[i]);
            safeRelease(qStart[i]);
            safeRelease(qEnd[i]);
        }
        qWrite = qRead = 0;
        layers[0].release();
        layers[1].release();
        safeRelease(blend);
        safeRelease(params);
        safeRelease(sampler);
        safeRelease(ps);
        safeRelease(vs);
        safeRelease(rtv);
        if (frameWait)
            CloseHandle(frameWait);
        frameWait = nullptr;
        safeRelease(swap);
        safeRelease(ctx);
        safeRelease(device);
        if (hwnd)
            DestroyWindow(hwnd);
        hwnd = nullptr;
        visible = false;
    }

    bool create(const MonitorInfo& m)
    {
        destroy();
        monitor = m;
        registerWindowClass();
        hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWindowClass,
                               L"Teams-to-HDMIOutput-Tool output", WS_POPUP, m.x, m.y, m.width, m.height, nullptr,
                               nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) {
            error = L"window could not be created";
            return false;
        }
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       levels, 3, D3D11_SDK_VERSION, &device, nullptr, &ctx);
        if (FAILED(hr))
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   3, D3D11_SDK_VERSION, &device, nullptr, &ctx);
        if (FAILED(hr)) {
            error = L"Direct3D 11 is not available";
            return false;
        }
        IDXGIDevice* dxgiDevice = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory2* factory = nullptr;
        device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
        IDXGIDevice1* dxgiDevice1 = nullptr;
        device->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(&dxgiDevice1));
        if (dxgiDevice1) {
            dxgiDevice1->SetMaximumFrameLatency(1); // one frame in flight: low latency, no queued work
            dxgiDevice1->Release();
        }
        if (dxgiDevice)
            dxgiDevice->GetAdapter(&adapter);
        if (adapter)
            adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
        if (factory) {
            DXGI_SWAP_CHAIN_DESC1 sd = {};
            sd.Width = UINT(m.width);
            sd.Height = UINT(m.height);
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            // frame latency waitable object: the thread waits before it renders, never inside Present
            sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &swap);
            if (FAILED(hr)) {
                sd.Flags = 0;
                hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &swap);
            }
            if (FAILED(hr)) {
                sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
                sd.BufferCount = 1;
                hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &swap);
            }
            if (SUCCEEDED(hr) && sd.Flags) {
                IDXGISwapChain2* swap2 = nullptr;
                if (SUCCEEDED(swap->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void**>(&swap2)))) {
                    swap2->SetMaximumFrameLatency(1);
                    frameWait = swap2->GetFrameLatencyWaitableObject();
                    swap2->Release();
                }
            }
            if (SUCCEEDED(hr))
                factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        }
        safeRelease(factory);
        safeRelease(adapter);
        safeRelease(dxgiDevice);
        if (!swap) {
            error = L"swap chain could not be created";
            return false;
        }
        ID3D11Texture2D* back = nullptr;
        swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
        if (back) {
            device->CreateRenderTargetView(back, nullptr, &rtv);
            back->Release();
        }
        ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
        hr = D3DCompile(kOutputShader, strlen(kOutputShader), "output", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err);
        safeRelease(err);
        if (SUCCEEDED(hr))
            hr = D3DCompile(kOutputShader, strlen(kOutputShader), "output", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err);
        safeRelease(err);
        if (SUCCEEDED(hr))
            hr = device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
        if (SUCCEEDED(hr))
            hr = device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
        safeRelease(vsb);
        safeRelease(psb);
        if (FAILED(hr) || !rtv) {
            error = L"shaders could not be created (d3dcompiler_47.dll)";
            return false;
        }
        D3D11_SAMPLER_DESC smp = {};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&smp, &sampler);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 32;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&bd, nullptr, &params);
        D3D11_BLEND_DESC bl = {};
        bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_BLEND_FACTOR;
        bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_BLEND_FACTOR;
        bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        device->CreateBlendState(&bl, &blend);
        for (int i = 0; i < kQueries; ++i) {
            D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            device->CreateQuery(&qd, &qDisjoint[i]);
            qd.Query = D3D11_QUERY_TIMESTAMP;
            device->CreateQuery(&qd, &qStart[i]);
            device->CreateQuery(&qd, &qEnd[i]);
        }
        error.clear();
        return true;
    }

    bool ensureTexture(Layer& L, int w, int h)
    {
        if (L.tex && L.texW == w && L.texH == h)
            return true;
        L.release();
        ID3D11Texture2D*& tex = L.tex;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = UINT(w);
        td.Height = UINT(h);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_UINT; // raw words, decoded in the shader
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &tex)))
            return false;
        device->CreateShaderResourceView(tex, nullptr, &L.srv);
        L.texW = w;
        L.texH = h;
        return L.srv != nullptr;
    }

    // a crossfade starts: the picture on screen becomes the old layer
    void swapLayers() { std::swap(layers[0], layers[1]); }

    // GPU path: copies the rows unchanged (one Map, row memcpy). CPU path: converts to BGRA into the texture.
    bool upload(int layer, const uint8_t* src, uint32_t format, int w, int h, int rowBytes, bool cpuConvert)
    {
        if (format == shm::PixBGRA8)
            cpuConvert = false; // nothing to convert either way
        Layer& L = layers[layer];
        const int texWidth = std::max(w, (rowBytes + 3) / 4);
        if (!device || !ensureTexture(L, texWidth, h))
            return false;
        D3D11_MAPPED_SUBRESOURCE map;
        if (FAILED(ctx->Map(L.tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            return false;
        bool ok = true;
        auto* dst = static_cast<uint8_t*>(map.pData);
        if (cpuConvert) {
            ok = convertToBgra(src, format, w, h, rowBytes, dst, int(map.RowPitch));
        } else {
            const size_t n = std::min<size_t>(size_t(rowBytes), map.RowPitch);
            if (n == map.RowPitch && size_t(rowBytes) == map.RowPitch)
                memcpy(dst, src, n * size_t(h));
            else
                for (int y = 0; y < h; ++y)
                    memcpy(dst + size_t(y) * map.RowPitch, src + size_t(y) * size_t(rowBytes), n);
        }
        ctx->Unmap(L.tex, 0);
        L.contentW = w;
        L.contentH = h;
        L.contentFmt = cpuConvert ? uint32_t(shm::PixBGRA8) : format;
        L.valid = ok;
        L.portrait = false; // set by the caller for Teams pictures
        return ok;
    }

    // average GPU milliseconds of the frames finished since the last call (0 = nothing measured)
    double takeGpuMs()
    {
        while (ctx && qRead != qWrite) {
            const int i = qRead % kQueries;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
            UINT64 t0 = 0, t1 = 0;
            if (ctx->GetData(qDisjoint[i], &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
                || ctx->GetData(qStart[i], &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
                || ctx->GetData(qEnd[i], &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
                break; // not finished yet
            if (!dj.Disjoint && dj.Frequency && t1 >= t0) {
                gpuMsSum += double(t1 - t0) * 1000.0 / double(dj.Frequency);
                ++gpuMsCount;
            }
            ++qRead;
        }
        const double avg = gpuMsCount ? gpuMsSum / gpuMsCount : 0;
        gpuMsSum = 0;
        gpuMsCount = 0;
        return avg;
    }

    void show(bool on)
    {
        if (!hwnd || visible == on)
            return;
        if (on) {
            SetWindowPos(hwnd, HWND_TOPMOST, monitor.x, monitor.y, monitor.width, monitor.height,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            ShowWindow(hwnd, SW_HIDE);
        }
        visible = on;
    }

    // one layer, scaled into its viewport; blendFactor < 0: opaque, else crossfade over what is there
    void drawLayer(const Layer& L, Scaling scaling, float blendFactor)
    {
        if (!L.srv || L.contentW <= 0 || L.contentH <= 0)
            return;
        if (L.portrait && scaling != Scaling::FitHeight)
            scaling = Scaling::Fit; // portrait: black bars left and right instead of a zoomed face
        const float W = float(monitor.width), H = float(monitor.height);
        const float srcAspect = float(L.contentW) / float(L.contentH), dstAspect = W / H;
        D3D11_VIEWPORT vp = {0, 0, W, H, 0, 1};
        float uvScale[2] = {1, 1}, uvOffset[2] = {0, 0}; // uv = position (0..1 visible) * scale + offset
        if (scaling == Scaling::Fit) {
            if (srcAspect > dstAspect) {
                vp.Height = W / srcAspect;
                vp.TopLeftY = (H - vp.Height) / 2;
            } else {
                vp.Width = H * srcAspect;
                vp.TopLeftX = (W - vp.Width) / 2;
            }
        } else if (scaling == Scaling::FitHeight) {
            // full height always visible, never cropped at the top or bottom; wider pictures are cropped at the sides
            const float vw = H * srcAspect;
            if (vw <= W) {
                vp.Width = vw;
                vp.TopLeftX = (W - vw) / 2;
            } else {
                const float part = W / vw;
                uvScale[0] = part;
                uvOffset[0] = (1 - part) / 2;
            }
        } else if (scaling == Scaling::Fill) {
            if (srcAspect > dstAspect) {
                const float part = dstAspect / srcAspect;
                uvScale[0] = part;
                uvOffset[0] = (1 - part) / 2;
            } else {
                const float part = srcAspect / dstAspect;
                uvScale[1] = part;
                uvOffset[1] = (1 - part) / 2;
            }
        }
        vp.TopLeftX = std::floor(vp.TopLeftX);
        vp.TopLeftY = std::floor(vp.TopLeftY);
        vp.Width = std::round(vp.Width);
        vp.Height = std::round(vp.Height);
        D3D11_MAPPED_SUBRESOURCE map;
        if (SUCCEEDED(ctx->Map(params, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            float* f = static_cast<float*>(map.pData);
            f[0] = uvScale[0];
            f[1] = uvScale[1];
            f[2] = uvOffset[0];
            f[3] = uvOffset[1];
            uint32_t* u = reinterpret_cast<uint32_t*>(f + 4);
            u[0] = L.contentFmt;
            u[1] = uint32_t(L.contentW);
            u[2] = uint32_t(L.contentH);
            u[3] = 0;
            ctx->Unmap(params, 0);
        }
        if (blendFactor >= 0 && blend) {
            const float factor[4] = {blendFactor, blendFactor, blendFactor, 1};
            ctx->OMSetBlendState(blend, factor, 0xffffffff);
        } else {
            ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        }
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &params);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &params);
        ctx->PSSetShaderResources(0, 1, &L.srv);
        ctx->Draw(3, 0);
    }

    // mix < 1: crossfade from layer 1 (old source) to layer 0 (program), both converted on the GPU
    void draw(Scaling scaling, bool black, float mix = 1.0f)
    {
        if (!swap || !rtv)
            return;
        if (frameWait)
            WaitForSingleObjectEx(frameWait, 100, FALSE); // the previous frame has left the queue
        const bool timing = qDisjoint[0] && qWrite - qRead < kQueries;
        const int qi = qWrite % kQueries;
        if (timing) {
            ctx->Begin(qDisjoint[qi]);
            ctx->End(qStart[qi]);
        }
        const float clear[4] = {0, 0, 0, 1};
        ctx->ClearRenderTargetView(rtv, clear);
        if (!black) {
            if (mix < 1.0f && layers[1].valid) {
                drawLayer(layers[1], scaling, -1);
                if (layers[0].valid)
                    drawLayer(layers[0], scaling, std::clamp(mix, 0.0f, 1.0f));
            } else {
                drawLayer(layers[0], scaling, -1);
            }
        }
        if (timing) {
            ctx->End(qEnd[qi]);
            ctx->End(qDisjoint[qi]);
            ++qWrite;
        }
        const HRESULT hr = swap->Present(1, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
            error = L"graphics device lost";
    }
};
// ------------------------------------------------------------------ engine
OutputEngine::OutputEngine(int index) : m_index(index)
{
    m_wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

OutputEngine::~OutputEngine()
{
    m_stop = true;
    if (m_wakeEvent)
        SetEvent(static_cast<HANDLE>(m_wakeEvent));
    if (m_thread.joinable())
        m_thread.join();
    if (m_wakeEvent)
        CloseHandle(static_cast<HANDLE>(m_wakeEvent));
}

void OutputEngine::apply(const OutputConfig& config)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config = config;
        m_config.index = m_index;
    }
    if (!config.enabled) {
        if (m_thread.joinable()) {
            m_stop = true;
            SetEvent(static_cast<HANDLE>(m_wakeEvent));
            m_thread.join();
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status = OutputStatus{};
        return;
    }
    m_configChanged = true;
    if (!m_thread.joinable()) {
        m_stop = false;
        m_thread = std::thread([this] { run(); });
    }
    SetEvent(static_cast<HANDLE>(m_wakeEvent));
}

OutputStatus OutputEngine::status() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void OutputEngine::identify()
{
    m_identifyUntil = nowMs() + 4000;
    if (m_wakeEvent)
        SetEvent(static_cast<HANDLE>(m_wakeEvent));
}

void OutputEngine::setProgram(int input)
{
    m_program = std::max(0, input);
    if (m_wakeEvent)
        SetEvent(static_cast<HANDLE>(m_wakeEvent));
}

void OutputEngine::run()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // one mapping per Teams input of this output; reopened when the inputs change
    struct Input {
        int device = 0;
        std::unique_ptr<shm::Mapping> map;
        long long lastSeq = 0;
        long long lastChangeMs = 0;
        uint32_t slotCommitted[shm::kSlots] = {}; // committed in this view (memory on demand)
        bool portrait = false;   // picture is portrait: always fitted
        int portraitVotes = 0;   // hysteresis: several samples must agree before it changes
        long long lastDetectMs = 0;
        ActiveArea area;         // last measured picture area (diagnostics)
        // NDI input: private memory with the same layout, filled by a receiver thread (declared after
        // map, so it is destroyed first)
        bool isNdi = false;
        NdiInputConfig ndiCfg;
        std::unique_ptr<NdiReceiver> recv;
        long long ndiUsedMs = 0; // last time it was shown, faded or the sound source
        bool mapped() const { return map && map->base; }
        // slot data readable in this view; nullptr when the slot is invalid
        const uint8_t* slotData(int slot, const shm::VideoSlot& s)
        {
            if ((s.seq & 1) || !s.width || !s.height || s.width > 8192 || uint64_t(s.rowBytes) * s.height > shm::kSlotBytes)
                return nullptr;
            if (!shm::commitSlot(map->base, slot, uint64_t(s.rowBytes) * s.height, slotCommitted[slot]))
                return nullptr;
            return shm::videoSlotData(map->base, slot);
        }
    };
    std::vector<Input> inputs;
    Impl r;
    AudioOutput audio;
    OutputConfig cfg;
    std::wstring audioDevice;
    int audioDelay = -1;
    // sound: one fixed input per HDMI output (Teams sends the same mix on all), with fallback
    AudioSourcePicker audioPicker;
    std::vector<AudioInputState> audioStates;
    int audioSel = -1;
    int program = -1;              // input shown now
    int fadeFrom = -1;             // input fading out while a crossfade runs
    long long fadeStartMs = 0, fadeMs = 0;
    long long lastFrameMs = 0, lastIdleDrawMs = 0, lastMonitorCheckMs = 0;
    long long framesShown = 0;
    std::deque<long long> frameTimes;
    std::vector<uint8_t> pattern;
    bool patternIsIdentify = false;
    long long patternForIdentifyUntil = -1;
    bool wasReceiving = false;

    // scheduling: above normal + MMCSS "Playback"; raised further only while frames are missed under load
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    DWORD mmTaskIndex = 0;
    HANDLE mmTask = AvSetMmThreadCharacteristicsW(L"Playback", &mmTaskIndex);
    bool boosted = false;
    long long lastSkipMs = 0;
    // load balancing between shader (GPU) and Convert.cpp (CPU)
    bool cpuPath = false;
    systemCpuLoad();
    double lastGpuMs = 0;
    long long lastBalanceMs = nowMs(), lastSwitchMs = 0;
    long long framesSkipped = 0, skippedAtBalance = 0;
    double framePeriodMs = 20;

    const auto baseOf = [&](int i) -> void* {
        return i >= 0 && i < int(inputs.size()) && inputs[size_t(i)].mapped() ? inputs[size_t(i)].map->base : nullptr;
    };
    // newest complete frame of an input into a layer; false when there is none
    const auto uploadLatest = [&](int i, int layer) -> bool {
        void* base = baseOf(i);
        if (!base || !r.hwnd)
            return false;
        Input& in = inputs[size_t(i)];
        shm::DeviceBlock* b = static_cast<shm::DeviceBlock*>(base);
        const int slot = int(b->latestSlot % shm::kSlots);
        const shm::VideoSlot& s = b->videoSlots[slot];
        const uint8_t* data = in.slotData(slot, s);
        if (!data || !r.upload(layer, data, s.format, int(s.width), int(s.height), int(s.rowBytes), cpuPath))
            return false;
        r.layers[layer].portrait = in.portrait || s.height > s.width;
        return true;
    };

    while (!m_stop) {
        const long long now = nowMs();
        // ---- configuration
        if (m_configChanged.exchange(false)) {
            OutputConfig next;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                next = m_config;
            }
            const bool monitorChanged = next.monitor != cfg.monitor;
            const bool textChanged = next.waitingText != cfg.waitingText || next.name != cfg.name;
            const bool inputsChanged = next.devices != cfg.devices || next.ndi.size() != cfg.ndi.size();
            cfg = next;
            if (cfg.devices.empty())
                cfg.devices.push_back(m_index);
            if (cfg.processing == Processing::PreferGpu)
                cpuPath = false;
            else if (cfg.processing == Processing::PreferCpu)
                cpuPath = true;
            r.takeGpuMs(); // measurements of the old setting do not count
            if (monitorChanged || !r.hwnd) {
                MonitorInfo m;
                if (!cfg.monitor.empty() && findMonitor(cfg.monitor, &m))
                    r.create(m);
                else
                    r.destroy();
                pattern.clear();
            }
            if (textChanged)
                pattern.clear();
            if (inputsChanged || inputs.empty()) {
                audio.stop(); // it reads the mappings that are replaced now
                audioDevice.clear();
                for (Input& in : inputs)
                    if (in.mapped() && DWORD(in.map->block()->readerPid) == GetCurrentProcessId())
                        InterlockedExchange(&in.map->block()->readerPid, 0);
                inputs.clear();
                for (int d : cfg.devices) {
                    Input in;
                    in.device = d;
                    in.map = std::make_unique<shm::Mapping>();
                    if (d >= 1 && d <= shm::kMaxDevices && in.map->open(d)) {
                        in.lastSeq = in.map->block()->latestSeq;
                        InterlockedExchange(&in.map->block()->readerPid, LONG(GetCurrentProcessId()));
                    }
                    inputs.push_back(std::move(in));
                }
                for (const NdiInputConfig& nc : cfg.ndi) {
                    Input in;
                    in.isNdi = true;
                    in.ndiCfg = nc;
                    in.map = std::make_unique<shm::Mapping>();
                    if (in.map->openPrivate())
                        in.recv = std::make_unique<NdiReceiver>(in.map->base, in.map->frameEvent);
                    inputs.push_back(std::move(in));
                }
                program = -1; // picked again below
                fadeFrom = -1;
            } else {
                // NDI source or delay changed: the receiver reconnects when the input is used next
                for (size_t k = 0; k < cfg.ndi.size(); ++k) {
                    Input& in = inputs[cfg.devices.size() + k];
                    if (in.ndiCfg != cfg.ndi[k]) {
                        in.ndiCfg = cfg.ndi[k];
                        if (in.recv && in.recv->running())
                            in.recv->start(in.ndiCfg.source, in.ndiCfg.delayMs);
                    }
                }
            }
            audioPicker.setPreferred(cfg.audioInput);
            if (cfg.audioDevice != audioDevice || cfg.audioDelayMs != audioDelay) {
                audioDevice = cfg.audioDevice;
                audioDelay = cfg.audioDelayMs;
                audioStates.resize(inputs.size());
                for (size_t k = 0; k < inputs.size(); ++k)
                    audioStates[k] = audioStateOf(baseOf(int(k)));
                audioSel = audioPicker.update(now, audioStates);
                audio.start(baseOf(audioSel), audioDevice, audioDelay);
            }
            lastIdleDrawMs = 0;
        }
        // monitor plugged in / out or resolution changed
        if (now - lastMonitorCheckMs > 1500) {
            lastMonitorCheckMs = now;
            MonitorInfo m;
            const bool present = !cfg.monitor.empty() && findMonitor(cfg.monitor, &m);
            if (present && (!r.hwnd || m.x != r.monitor.x || m.y != r.monitor.y || m.width != r.monitor.width
                            || m.height != r.monitor.height || !r.error.empty())) {
                r.create(m);
                pattern.clear();
                lastIdleDrawMs = 0;
            } else if (!present && r.hwnd) {
                r.destroy();
            }
        }

        // ---- program source (mixer): cut, or crossfade when a picture is on screen and the new source has one
        const int wanted = std::clamp(m_program.load(), 0, int(inputs.size()) - 1);
        if (wanted != program) {
            const bool newHasSignal = [&] {
                void* base = baseOf(wanted);
                return base && static_cast<shm::DeviceBlock*>(base)->latestSeq > 0 && now - inputs[size_t(wanted)].lastChangeMs < 1000;
            }();
            if (program >= 0 && cfg.mixMs > 0 && wasReceiving && newHasSignal && r.layers[0].valid) {
                r.swapLayers(); // what is on screen now fades out from layer 1
                fadeFrom = program;
                fadeStartMs = now;
                fadeMs = cfg.mixMs;
            } else {
                fadeFrom = -1;
            }
            r.layers[0].valid = false;
            program = wanted;
            if (newHasSignal && uploadLatest(program, 0)) {
                inputs[size_t(program)].lastSeq = static_cast<shm::DeviceBlock*>(baseOf(program))->latestSeq;
                lastFrameMs = now;
            }
            frameTimes.clear();
            lastIdleDrawMs = 0;
        }
        // ---- NDI inputs receive only while shown, fading or the sound source, and 10 s after that
        for (size_t i = 0; i < inputs.size(); ++i) {
            Input& in = inputs[i];
            if (!in.isNdi || !in.recv)
                continue;
            const bool used = int(i) == program || int(i) == fadeFrom || int(i) == cfg.audioInput
                              || (cfg.audioInput < 0 && int(i) == audioSel);
            if (used)
                in.ndiUsedMs = now;
            if (in.ndiUsedMs > 0 && now - in.ndiUsedMs < 10000)
                in.recv->start(in.ndiCfg.source, in.ndiCfg.delayMs); // no-op while connected to it
            else if (in.recv->running())
                in.recv->stop();
        }
        bool fadeEnded = false; // draw the program once more at full strength
        if (fadeFrom >= 0 && now - fadeStartMs >= fadeMs) {
            fadeFrom = -1;
            fadeEnded = true;
        }

        // ---- wait for a frame of the program (and of the fading source), a wake-up or a timeout
        HANDLE handles[3];
        DWORD n = 0;
        if (Input* p = program >= 0 ? &inputs[size_t(program)] : nullptr; p && p->mapped())
            handles[n++] = p->map->frameEvent;
        if (fadeFrom >= 0 && inputs[size_t(fadeFrom)].mapped())
            handles[n++] = inputs[size_t(fadeFrom)].map->frameEvent;
        handles[n++] = static_cast<HANDLE>(m_wakeEvent);
        // a crossfade is drawn on every v-sync; otherwise the timeout only drives status and monitor checks
        MsgWaitForMultipleObjects(n, handles, FALSE, fadeFrom >= 0 ? 5 : 100, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (m_stop)
            break;

        // ---- state of all inputs (heartbeat for every one, so Teams keeps sending to each)
        OutputStatus st;
        bool portraitChanged = false;
        st.program = std::max(0, program);
        st.inputs.resize(inputs.size());
        const ULONGLONG tick = GetTickCount64();
        for (size_t i = 0; i < inputs.size(); ++i) {
            Input& in = inputs[i];
            InputStatus& is = st.inputs[i];
            if (!in.mapped())
                continue;
            shm::DeviceBlock* b = in.map->block();
            InterlockedExchange64(&b->readerHeartbeat, LONG64(tick));
            const ULONGLONG age = tick - ULONGLONG(b->writerHeartbeat);
            is.teamsConnected = b->writerPid != 0 && b->state != shm::StateIdle && age < shm::kHeartbeatTimeoutMs;
            if (in.isNdi) {
                is.ndi = true;
                is.ndiActive = in.recv && in.recv->running();
                is.teamsConnected = is.ndiActive && b->state == shm::StatePlaying;
                is.error = in.recv ? in.recv->error() : std::wstring(L"NDI input could not be created");
                if (in.recv)
                    is.ndiSource = in.recv->resolved();
            }
            if (is.teamsConnected)
                is.mode = std::string(b->modeName, strnlen(b->modeName, sizeof(b->modeName)));
            if (int(i) != program && int(i) != fadeFrom && b->latestSeq != in.lastSeq) {
                in.lastSeq = b->latestSeq;
                in.lastChangeMs = now; // not shown: only noted, so the source buttons can show the signal
            }
            const int slot = int(b->latestSlot % shm::kSlots);
            const shm::VideoSlot& s = b->videoSlots[slot];
            is.width = int(s.width);
            is.height = int(s.height);
            is.writerPid = is.teamsConnected ? static_cast<unsigned long>(b->writerPid) : 0;
            is.sharedBytes = b->committedBytes;
            // portrait picture? 16 rows of the newest frame, 4 times a second, only while it receives
            const bool live = in.lastChangeMs > 0 && now - in.lastChangeMs < 1000;
            if (live && now - in.lastDetectMs >= 250) {
                in.lastDetectMs = now;
                if (const uint8_t* data = in.slotData(slot, s)) {
                    in.area = findActiveArea(data, s.format, int(s.width), int(s.height), int(s.rowBytes));
                    const int active = !in.area.valid() ? -1 : in.area.symmetric ? in.area.width() : int(s.width);
                    const bool frameIsPortrait = s.height > s.width;
                    if (active > 0 || frameIsPortrait) { // all black (dark scene): no decision
                        const bool p = looksPortrait(active, int(s.width), int(s.height));
                        in.portraitVotes = p != in.portrait ? in.portraitVotes + 1 : 0;
                        if (in.portraitVotes >= 3 || (frameIsPortrait && !in.portrait)) {
                            in.portrait = p;
                            in.portraitVotes = 0;
                            logLine(L"output %d input %d: %ls, frame %ux%u format %u, picture columns %d..%d (%d wide, %ls)",
                                    m_index, int(i) + 1, p ? L"portrait - fitted" : L"landscape", s.width, s.height,
                                    s.format, in.area.left, in.area.right, in.area.width(),
                                    in.area.symmetric ? L"bars symmetric" : L"not symmetric");
                            if (int(i) == program && r.layers[0].valid) {
                                r.layers[0].portrait = p || frameIsPortrait;
                                portraitChanged = true;
                            }
                        }
                    }
                }
            }
            is.portrait = in.portrait || s.height > s.width;
            is.activeLeft = in.area.left;
            is.activeRight = in.area.right;
        }
        shm::DeviceBlock* b = program >= 0 && inputs[size_t(program)].mapped() ? inputs[size_t(program)].map->block() : nullptr;
        if (b) {
            const InputStatus& ps = st.inputs[size_t(program)];
            st.teamsConnected = ps.teamsConnected;
            if (st.teamsConnected) {
                st.writerExe = std::wstring(b->writerExe, wcsnlen(b->writerExe, 64));
                st.mode = ps.mode;
            }
            st.framesReceived = b->framesReceived;
            st.framesDropped = b->framesDropped;
        }

        // ---- new frames: program into layer 0, the fading source into layer 1
        const bool identifying = now < m_identifyUntil.load();
        bool redraw = (fadeEnded || portraitChanged) && r.layers[0].valid;
        if (fadeFrom >= 0) {
            Input& in = inputs[size_t(fadeFrom)];
            if (in.mapped() && in.map->block()->latestSeq != in.lastSeq) {
                in.lastSeq = in.map->block()->latestSeq;
                in.lastChangeMs = now;
                uploadLatest(fadeFrom, 1);
            }
            redraw = true;
        }
        if (b && b->latestSeq != inputs[size_t(program)].lastSeq) {
            Input& in = inputs[size_t(program)];
            const long long gap = b->latestSeq - in.lastSeq - 1;
            if (gap > 0 && gap < 1000 && lastFrameMs > 0 && now - lastFrameMs < 1000) {
                framesSkipped += gap; // Teams published faster than this output could show
                lastSkipMs = now;
            }
            in.lastSeq = b->latestSeq;
            in.lastChangeMs = now;
            if (b->fpsNum && b->fpsDen)
                framePeriodMs = 1000.0 * double(b->fpsDen) / double(b->fpsNum);
            const shm::VideoSlot& s = b->videoSlots[b->latestSlot % shm::kSlots];
            if (!(s.seq & 1) && s.width && s.height) {
                st.width = int(s.width);
                st.height = int(s.height);
                st.pixelFormat = s.format;
                if (!identifying && uploadLatest(program, 0)) {
                    redraw = true;
                    ++framesShown;
                }
                lastFrameMs = now;
                frameTimes.push_back(now);
            }
        }
        // ---- sound source: never touched by program switches or transitions, only by its own fallback
        audioStates.resize(inputs.size());
        for (size_t k = 0; k < inputs.size(); ++k)
            audioStates[k] = audioStateOf(baseOf(int(k)));
        const int sel = audioPicker.update(now, audioStates);
        if (sel != audioSel) {
            audioSel = sel;
            audio.setSource(baseOf(sel));
        }
        st.audioInput = audioSel;
        st.audioFallback = audioPicker.fallback();
        for (size_t i = 0; i < inputs.size(); ++i)
            st.inputs[i].receiving = inputs[i].lastChangeMs > 0 && now - inputs[i].lastChangeMs < 1000;
        if (redraw && !identifying && r.hwnd) {
            r.show(true);
            const float t = fadeFrom >= 0 ? float(now - fadeStartMs) / float(std::max<long long>(1, fadeMs)) : 1.0f;
            r.draw(cfg.scaling, false, t);
        }
        while (!frameTimes.empty() && now - frameTimes.front() > 1000)
            frameTimes.pop_front();
        st.receiving = now - lastFrameMs < 1000 && lastFrameMs > 0;
        if (wasReceiving && !st.receiving)
            lastIdleDrawMs = 0; // signal lost: replace the last frame by the idle picture now
        wasReceiving = st.receiving;

        // ---- identify / idle picture: drawn once when it changes (flip model keeps it on screen),
        // refreshed every 5 s only as a safety net
        if (r.hwnd && fadeFrom < 0 && (identifying || !st.receiving)
            && (now - lastIdleDrawMs > 5000 || identifying != patternIsIdentify
                || (identifying && patternForIdentifyUntil != m_identifyUntil))) {
            lastIdleDrawMs = now;
            const int pw = std::max(640, r.monitor.width), ph = std::max(360, r.monitor.height);
            if (identifying) {
                if (!patternIsIdentify || pattern.empty() || patternForIdentifyUntil != m_identifyUntil) {
                    pattern = makePattern(pw, ph, cfg.name, L"", true, m_index);
                    patternIsIdentify = true;
                    patternForIdentifyUntil = m_identifyUntil;
                }
                r.upload(0, pattern.data(), shm::PixBGRA8, pw, ph, pw * 4, false);
                r.show(true);
                r.draw(Scaling::Stretch, false);
            } else if (cfg.idle == IdlePicture::Hide) {
                r.show(false);
            } else if (cfg.idle == IdlePicture::TestPattern) {
                if (patternIsIdentify || pattern.empty()) {
                    pattern = makePattern(pw, ph, cfg.name, cfg.waitingText, false, m_index);
                    patternIsIdentify = false;
                }
                r.upload(0, pattern.data(), shm::PixBGRA8, pw, ph, pw * 4, false);
                r.show(true);
                r.draw(Scaling::Stretch, false);
            } else {
                patternIsIdentify = false;
                r.show(true);
                r.draw(cfg.scaling, true);
            }
            r.layers[0].valid = false; // a pattern is no source picture to crossfade from
        }

        // ---- load balancing and priority, every 2 s
        if (now - lastBalanceMs >= 2000) {
            lastBalanceMs = now;
            const double cpuLoad = systemCpuLoad();
            const double gpuMs = r.takeGpuMs();
            lastGpuMs = gpuMs;
            const long long newSkips = framesSkipped - skippedAtBalance;
            skippedAtBalance = framesSkipped;
            const bool canSwitch = now - lastSwitchMs >= 10000; // hysteresis: no flip-flopping
            if (cfg.processing == Processing::Auto && st.receiving && canSwitch) {
                // GPU clearly the bottleneck: shader time near the frame period and frames missed, CPU has room
                const bool gpuBusy = gpuMs > framePeriodMs * 0.75 && newSkips > 0;
                if (!cpuPath && gpuBusy && cpuLoad < 60) {
                    cpuPath = true;
                    lastSwitchMs = now;
                } else if (cpuPath && (cpuLoad > 75 || newSkips > 0 || now - lastSwitchMs >= 120000)) {
                    // CPU busy or too slow; after 2 min try the GPU again (it may have recovered)
                    cpuPath = false;
                    lastSwitchMs = now;
                }
            }
            if (newSkips > 0 && cpuLoad > 70)
                setBoost(true, boosted, mmTask);
            else if (boosted && now - lastSkipMs > 30000)
                setBoost(false, boosted, mmTask);
        }

        // ---- status for the window
        st.fps = double(frameTimes.size());
        st.gpuMs = lastGpuMs;
        for (const InputStatus& is : st.inputs)
            st.sharedBytes += is.sharedBytes;
        if (program >= 0 && program < int(st.inputs.size()))
            st.portrait = st.inputs[size_t(program)].portrait;
        st.cpuPath = cpuPath;
        st.boosted = boosted;
        st.framesSkipped = framesSkipped;
        st.framesShown = framesShown;
        st.audioChannels = audio.channels();
        st.windowVisible = r.visible;
        if (cfg.monitor.empty())
            st.monitorError = L"no monitor";
        else if (!r.hwnd)
            st.monitorError = L"monitor not connected";
        st.renderError = r.error;
        st.audioError = audio.error();
        if (!st.teamsConnected && b && !st.receiving) {
            st.width = 0;
            st.height = 0;
        } else if (st.width == 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            st.width = m_status.width;
            st.height = m_status.height;
            st.pixelFormat = m_status.pixelFormat;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_status = st;
        }
    }
    audio.stop();
    for (Input& in : inputs)
        if (in.mapped() && DWORD(in.map->block()->readerPid) == GetCurrentProcessId())
            InterlockedExchange(&in.map->block()->readerPid, 0);
    r.destroy(); // paused/stopped: window and swap chain are released, the thread ends (0 % CPU)
    setBoost(false, boosted, mmTask);
    if (mmTask)
        AvRevertMmThreadCharacteristics(mmTask);
    CoUninitialize();
}

} // namespace thdmi