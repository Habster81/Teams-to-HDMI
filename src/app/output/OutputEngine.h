// Teams-to-HDMIOutput-Tool - one output: shows the frames of a virtual device full screen on a monitor
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace thdmi {

// FitHeight: the full height is always visible (never cropped at the top/bottom), pillarbox when narrower
enum class Scaling { Fit = 0, Fill = 1, Stretch = 2, FitHeight = 3 };
enum class IdlePicture { Black = 0, TestPattern = 1, Hide = 2 };
// where the pixel format conversion runs; Auto measures GPU time, CPU load and dropped frames
enum class Processing { Auto = 0, PreferGpu = 1, PreferCpu = 2 };

// an NDI source as additional mixer input (after the Teams inputs), e.g. the Teams "Active Speaker" stream
struct NdiInputConfig {
    std::string source; // NDI name, e.g. "PC (MS Teams - Active Speaker)"; empty = Active Speaker of this PC
    int delayMs = 0;    // picture delay 0..500 ms, to line up with the Teams inputs
    bool operator==(const NdiInputConfig& o) const { return source == o.source && delayMs == o.delayMs; }
    bool operator!=(const NdiInputConfig& o) const { return !(*this == o); }
};
constexpr int kMaxNdiInputs = 1; // per HDMI output: the Teams "Active Speaker" (not offered as hardware output)

struct OutputConfig {
    int index = 1;             // number of this HDMI output (1..8)
    std::wstring name;         // name of the HDMI output
    std::vector<int> devices;  // its Teams inputs: virtual device numbers 1..10, at least one
    std::vector<NdiInputConfig> ndi; // NDI inputs; mixer inputs are devices, then ndi
    int mixMs = 0;             // transition between Teams inputs: 0 = cut, else crossfade (picture only)
    int audioInput = -1;       // sound from this input (index into devices), -1 = automatic; independent of the program
    std::wstring monitor;      // GDI device name, empty = not assigned
    std::wstring audioDevice;  // WASAPI endpoint id, empty = no audio
    Scaling scaling = Scaling::Fit;
    IdlePicture idle = IdlePicture::Black;
    int audioDelayMs = 60;
    bool enabled = true;
    Processing processing = Processing::Auto;
    std::wstring waitingText; // translated text of the test pattern, e.g. "Waiting for Teams"
};

struct InputStatus {
    bool teamsConnected = false;  // Teams has this virtual device enabled
    bool receiving = false;       // frames arrived during the last second
    std::string mode;
    int width = 0, height = 0;
    bool portrait = false;        // portrait picture (smartphone): shown fitted, whatever the scaling
    unsigned long writerPid = 0;  // Teams process that sends to this input
    int activeLeft = -1, activeRight = -1; // measured picture columns between black bars, -1 = unknown
    long long sharedBytes = 0;    // shared memory committed for this input
    bool ndi = false;             // NDI input (teamsConnected = receiver connected to the source)
    bool ndiActive = false;       // NDI receiver running (only while shown, fading, or the sound source)
    std::wstring error;           // e.g. "NDI Runtime not installed"
    std::string ndiSource;        // NDI source actually received
};

// the fields without "inputs" describe the program source
struct OutputStatus {
    int program = 0;              // index into OutputConfig::devices
    std::vector<InputStatus> inputs;
    bool teamsConnected = false;  // a Teams process has the virtual device enabled
    bool receiving = false;       // frames arrived during the last second
    std::wstring writerExe;
    std::string mode;             // e.g. 1080p50
    int width = 0, height = 0;
    uint32_t pixelFormat = 0;
    double fps = 0;               // measured
    bool portrait = false;        // program picture is portrait: fitted with black bars left and right
    double gpuMs = 0;             // GPU time per drawn frame (own timestamp queries)
    long long sharedBytes = 0;    // shared memory of all inputs of this output
    long long framesReceived = 0; // counted by the device
    long long framesShown = 0;
    long long framesDropped = 0;
    int audioChannels = 0;
    int audioInput = -1;          // input the sound comes from (index into devices), -1 = none
    bool audioFallback = false;   // the chosen input has no sound: another one is played
    bool windowVisible = false;
    bool cpuPath = false;         // conversion currently on the CPU (else in the GPU shader)
    bool boosted = false;         // scheduling priority raised because frames were missed under load
    long long framesSkipped = 0;  // frames of Teams this output did not show (it was too slow)
    std::wstring monitorError;    // monitor missing etc.
    std::wstring audioError;
    std::wstring renderError;
};

class AudioOutput;

class OutputEngine {
public:
    explicit OutputEngine(int index);
    ~OutputEngine();
    OutputEngine(const OutputEngine&) = delete;
    OutputEngine& operator=(const OutputEngine&) = delete;

    void apply(const OutputConfig& config); // starts, reconfigures or stops (enabled = false)
    void setProgram(int input);             // mixer: Teams input shown (index into devices), works paused too
    int program() const { return m_program; }
    OutputStatus status() const;
    void identify(); // shows the output number on the monitor for a few seconds

private:
    void run();
    struct Impl;

    const int m_index;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_configChanged{false};
    std::atomic<long long> m_identifyUntil{0};
    std::atomic<int> m_program{0};
    mutable std::mutex m_mutex;
    OutputConfig m_config;
    OutputStatus m_status;
    void* m_wakeEvent = nullptr;
};

} // namespace thdmi
