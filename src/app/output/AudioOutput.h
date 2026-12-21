// Teams-to-HDMIOutput-Tool - plays the audio of one virtual device on an audio output (WASAPI);
// channels 1 and 2 of the Teams stream as stereo (Teams repeats the mix on channels 3 and 4)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace thdmi {

namespace shm {
struct DeviceBlock;
}

class AudioOutput {
public:
    AudioOutput() = default;
    ~AudioOutput() { stop(); }

    // base: mapped shared memory of the device (stays valid while this runs)
    void start(void* base, const std::wstring& endpointId, int delayMs);
    void stop();
    // switch to the audio of another device (fixed audio source with fallback): a short fade out of the
    // old and fade in of the new one, no crossfade (the inputs carry time-shifted copies of the same mix).
    // Every base handed in must stay mapped while this runs.
    void setSource(void* base);
    bool running() const { return m_running; }
    std::wstring error() const;
    int channels() const { return m_channels; }

private:
    void run();
    void setError(const std::wstring& e);

    void* m_base = nullptr;
    std::atomic<void*> m_target{nullptr};
    std::wstring m_endpoint;
    int m_delayMs = 60;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_running{false};
    std::atomic<int> m_channels{0};
    mutable std::mutex m_mutex;
    std::wstring m_error;
};

} // namespace thdmi
