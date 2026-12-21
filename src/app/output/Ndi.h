// Teams-to-HDMIOutput-Tool - NDI sources as mixer inputs (e.g. the "Active Speaker" stream of Teams)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// The NDI Runtime (Processing.NDI.Lib.x64.dll, free, installed separately) is loaded at run time.
// Without it nothing fails: NDI inputs show that the runtime is missing.
// NDI(R) is a registered trademark of Vizrt NDI AB.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct NDIlib_v6_3; // NDIlib_v6 / NDIlib_v5 (same function table)

namespace thdmi {

constexpr const char* kNdiRuntimeUrl = "http://ndi.link/NDIRedistV6"; // official runtime download (NDI SDK)
constexpr const char* kNdiToolsUrl = "https://ndi.video/tools/";     // free NDI Tools, include the runtime

// ---- runtime
class NdiLib {
public:
    // the process-wide runtime, loaded on first use (environment NDI_RUNTIME_DIR_V6, _V5, then PATH)
    static NdiLib& instance();
    // for tests: try only these files (full paths or names)
    explicit NdiLib(const std::vector<std::wstring>& candidates);
    ~NdiLib();
    NdiLib(const NdiLib&) = delete;
    NdiLib& operator=(const NdiLib&) = delete;

    bool available() const { return m_api != nullptr; }
    const NDIlib_v6_3* api() const { return m_api; }
    std::wstring loadedFrom() const { return m_path; }
    std::string version() const;
    static std::vector<std::wstring> defaultCandidates();

private:
    void* m_module = nullptr;
    const NDIlib_v6_3* m_api = nullptr;
    std::wstring m_path;
};

// ---- names of the sources on the network
enum class NdiKind { Other, TeamsActiveSpeaker, TeamsScreenShare, TeamsParticipant, TeamsOther };
// "PC (MS Teams - Active Speaker)" -> TeamsActiveSpeaker, "PC (MS Teams - Jane Doe)" -> TeamsParticipant
NdiKind classifyNdiSource(const std::string& name);
// list for a picker: Teams streams first (active speaker, screen sharing, participants), then others,
// each group sorted by name, duplicates removed
std::vector<std::string> sortNdiSources(std::vector<std::string> names);
// the Teams "Active Speaker" source to use: the one of "host" (this computer) if there is one, else the
// first one; empty when there is none
std::string pickActiveSpeaker(const std::vector<std::string>& sources, const std::string& host);
std::string localNdiHost(); // computer name as NDI writes it (upper case)

// Watches the network for NDI sources; started on first use and kept while the program runs.
class NdiFinder {
public:
    static NdiFinder& instance();
    ~NdiFinder();
    std::vector<std::string> sources(); // current list (non-blocking), sorted
    // waits up to timeoutMs for the list to change (for a refresh button)
    std::vector<std::string> refresh(int timeoutMs);

private:
    bool ensure();
    std::mutex m_mutex;
    void* m_find = nullptr;
};

// ---- one receiver: writes the frames of an NDI source into memory with the layout of a virtual
// device (shm::DeviceBlock), so the output reads it exactly like a Teams input
class NdiReceiver {
public:
    explicit NdiReceiver(void* base, void* frameEvent);
    ~NdiReceiver();
    NdiReceiver(const NdiReceiver&) = delete;
    NdiReceiver& operator=(const NdiReceiver&) = delete;

    // (re)connects when the source changed; empty source = the Teams Active Speaker of this computer (searched)
    void start(const std::string& source, int delayMs);
    void stop();                                        // disconnects, the thread ends
    bool running() const { return m_thread.joinable(); }
    std::string source() const;   // as set (empty = automatic)
    std::string resolved() const; // the source actually received
    std::wstring error() const;

private:
    void run(std::string source, int delayMs);
    void publish(const uint8_t* data, uint32_t format, int w, int h, int stride, int fpsN, int fpsD);
    void setError(const std::wstring& e);

    void* m_base;
    void* m_event;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::string m_source;
    std::string m_resolved;
    int m_delayMs = 0;
    mutable std::mutex m_mutex;
    std::wstring m_error;
    uint32_t m_slotCommitted[3] = {};
    uint32_t m_audioCommitted = 0;
    uint32_t m_lastW = 0, m_lastH = 0, m_lastFmt = 0;
};

} // namespace thdmi
