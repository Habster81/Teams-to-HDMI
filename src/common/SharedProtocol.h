// Teams-to-HDMIOutput-Tool - shared memory protocol between the virtual device (DLL loaded by Teams)
// and the output program (renders on the HDMI monitor).
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>

namespace thdmi::shm {

// One file mapping per virtual device:
//   [DeviceBlock, padded to kHeaderBytes][kSlots video slots of kSlotBytes][audio ring]
// Writer: the virtual device inside the Teams process. Reader: the output program.
// Video uses a sequence number per slot (seqlock); audio is a single-producer ring of int32 samples.
//
// Memory: the mapping only reserves address space (SEC_RESERVE). The header is committed when it is
// opened, a video slot only as far as the frames written to it need, the audio ring only for the
// channels Teams delivers. An input that never receives anything costs the header (64 KB) only.
// Both sides commit a range before they touch it (committing pages that are committed already is free).

constexpr uint32_t kMagic = 0x494D4854; // "THMI"
constexpr uint32_t kVersion = 2;        // 2: committed on demand (SEC_RESERVE)
constexpr int kMaxDevices = 10; // virtual devices (Teams inputs) over all HDMI outputs
constexpr uint32_t kMaxWidth = 1920;
constexpr uint32_t kMaxHeight = 1080;
constexpr uint32_t kSlotBytes = kMaxWidth * kMaxHeight * 4; // largest format: 8 bit BGRA/ARGB
constexpr int kSlots = 3;
constexpr uint32_t kAudioRingFrames = 48000 * 2; // 2 s
constexpr uint32_t kAudioMaxChannels = 16;
constexpr uint32_t kHeaderBytes = 64 * 1024;
constexpr uint64_t kVideoBytes = uint64_t(kSlots) * kSlotBytes;
constexpr uint64_t kAudioBytes = uint64_t(kAudioRingFrames) * kAudioMaxChannels * sizeof(int32_t);
constexpr uint64_t kMappingBytes = kHeaderBytes + kVideoBytes + kAudioBytes;
constexpr uint32_t kHeartbeatTimeoutMs = 2500;

enum PixelFormat : uint32_t { PixNone = 0, PixUYVY8 = 1, PixV210 = 2, PixBGRA8 = 3, PixARGB8 = 4 };
enum DeviceState : uint32_t { StateIdle = 0, StateEnabled = 1, StatePlaying = 2 };

struct VideoSlot {
    volatile LONG64 seq;  // odd while writing, even when complete (seqlock)
    uint32_t width;
    uint32_t height;
    uint32_t rowBytes;
    uint32_t format;      // PixelFormat
    int64_t tick;         // GetTickCount64 when published
    uint32_t reserved[6];
};

struct DeviceBlock {
    uint32_t magic;
    uint32_t version;
    // ---- written by the virtual device (Teams process)
    volatile LONG writerPid;        // process that currently has the output enabled, 0 = none
    volatile LONG state;            // DeviceState
    volatile LONG64 writerHeartbeat; // GetTickCount64
    uint32_t displayMode;           // BMDDisplayMode code
    uint32_t width, height;
    uint32_t fpsNum, fpsDen;        // frames per second = fpsNum / fpsDen
    uint32_t interlaced;
    uint32_t pixelFormat;           // last frame
    volatile LONG64 framesReceived;
    volatile LONG64 framesDropped;
    volatile LONG64 latestSeq;      // sequence number of the newest complete frame, 0 = none
    volatile LONG64 latestSlot;
    VideoSlot videoSlots[kSlots];
    volatile LONG audioEnabled;
    uint32_t audioChannels;         // channels as delivered by Teams (stored as int32 in the ring)
    uint32_t audioSampleType;       // 16 or 32 bit as delivered
    uint32_t audioRate;             // 48000
    volatile LONG64 audioFormatGen; // increments whenever the audio format changes
    volatile LONG64 audioWritePos;  // total sample frames written (monotonic)
    char modeName[48];
    wchar_t writerExe[64];
    volatile LONG64 committedBytes; // shared memory committed so far (header, slots, audio), for display
    // ---- written by the output program
    volatile LONG readerPid;
    volatile LONG readerFlags;
    volatile LONG64 readerHeartbeat;
};
static_assert(sizeof(DeviceBlock) < kHeaderBytes, "header too large");

inline void mappingName(wchar_t* out, size_t n, int device /*1-based*/)
{
    swprintf(out, n, L"Local\\TeamsToHdmiOutput_Device%d_v%u", device, kVersion);
}
inline void frameEventName(wchar_t* out, size_t n, int device)
{
    swprintf(out, n, L"Local\\TeamsToHdmiOutput_Frame%d_v%u", device, kVersion);
}

inline uint8_t* videoSlotData(void* base, int slot)
{
    return static_cast<uint8_t*>(base) + kHeaderBytes + uint64_t(slot) * kSlotBytes;
}
inline int32_t* audioRing(void* base)
{
    return reinterpret_cast<int32_t*>(static_cast<uint8_t*>(base) + kHeaderBytes + kVideoBytes);
}

// Commits a range of the mapping in this view (SEC_RESERVE); true when it can be accessed.
inline bool commitRange(void* address, uint64_t bytes)
{
    return bytes == 0 || VirtualAlloc(address, SIZE_T(bytes), MEM_COMMIT, PAGE_READWRITE) != nullptr;
}
inline uint64_t pageRound(uint64_t bytes) { return (bytes + 0xffff) & ~uint64_t(0xffff); } // 64 KB steps
// Video slot: commits at least `bytes`; `committed` is the caller's record for this slot.
inline bool commitSlot(void* base, int slot, uint64_t bytes, uint32_t& committed)
{
    if (bytes <= committed)
        return true;
    const uint64_t want = pageRound(bytes) > kSlotBytes ? kSlotBytes : pageRound(bytes);
    if (!commitRange(videoSlotData(base, slot), want))
        return false;
    committed = uint32_t(want);
    return true;
}
// Audio ring for `channels` int32 channels (the ring is laid out with this stride).
inline bool commitAudio(void* base, uint32_t channels, uint32_t& committedChannels)
{
    if (channels <= committedChannels)
        return true;
    if (channels > kAudioMaxChannels)
        return false;
    if (!commitRange(audioRing(base), uint64_t(kAudioRingFrames) * channels * sizeof(int32_t)))
        return false;
    committedChannels = channels;
    return true;
}

// Opens (or creates) the mapping of one device. Both sides call this; whoever comes first creates it.
struct Mapping {
    HANDLE file = nullptr;
    HANDLE frameEvent = nullptr;
    void* base = nullptr;
    bool privateMemory = false; // openPrivate: same layout in process memory (NDI inputs)
    DeviceBlock* block() const { return static_cast<DeviceBlock*>(base); }

    bool open(int device)
    {
        close();
        wchar_t name[128];
        mappingName(name, 128, device);
        file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE,
                                  DWORD(kMappingBytes >> 32), DWORD(kMappingBytes & 0xffffffffu), name);
        if (!file)
            return false;
        const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
        base = MapViewOfFile(file, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!base || !commitRange(base, kHeaderBytes)) {
            close();
            return false;
        }
        wchar_t ev[128];
        frameEventName(ev, 128, device);
        frameEvent = CreateEventW(nullptr, FALSE, FALSE, ev); // auto reset
        DeviceBlock* b = block();
        if (created || b->magic != kMagic || b->version != kVersion) {
            ZeroMemory(b, sizeof(DeviceBlock));
            b->version = kVersion;
            b->committedBytes = kHeaderBytes;
            MemoryBarrier();
            b->magic = kMagic;
        }
        return true;
    }
    // Same layout without a file mapping, for a source inside this program (NDI receiver):
    // address space reserved, committed on demand like the shared one; unnamed frame event.
    bool openPrivate()
    {
        close();
        base = VirtualAlloc(nullptr, SIZE_T(kMappingBytes), MEM_RESERVE, PAGE_READWRITE);
        if (!base)
            return false;
        privateMemory = true;
        if (!commitRange(base, kHeaderBytes)) {
            close();
            return false;
        }
        frameEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        DeviceBlock* b = block();
        ZeroMemory(b, sizeof(DeviceBlock));
        b->version = kVersion;
        b->committedBytes = kHeaderBytes;
        b->magic = kMagic;
        return true;
    }
    void close()
    {
        if (base && privateMemory)
            VirtualFree(base, 0, MEM_RELEASE);
        else if (base)
            UnmapViewOfFile(base);
        privateMemory = false;
        if (file)
            CloseHandle(file);
        if (frameEvent)
            CloseHandle(frameEvent);
        base = nullptr;
        file = nullptr;
        frameEvent = nullptr;
    }
    ~Mapping() { close(); }
};

inline bool processAlive(DWORD pid)
{
    if (!pid)
        return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h)
        return GetLastError() == ERROR_ACCESS_DENIED; // exists but not accessible
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

// Registry: the output program stores the device list here, the virtual device reads it.
// HKCU\Software\Habster\Teams-to-HDMIOutput-Tool\Devices  Count (DWORD or string), Name1..Name10 (string)
constexpr const wchar_t* kRegKey = L"Software\\Habster\\Teams-to-HDMIOutput-Tool\\Devices";
// HKLM\Software\Teams-to-HDMIOutput-Tool  InstallDir, ApiVersion (DWORD, optional override), Logging (DWORD)
constexpr const wchar_t* kRegMachineKey = L"Software\\Teams-to-HDMIOutput-Tool";
constexpr const wchar_t* kLogDir = L"Teams-to-HDMIOutput-Tool\\logs"; // below %ProgramData%

} // namespace thdmi::shm
