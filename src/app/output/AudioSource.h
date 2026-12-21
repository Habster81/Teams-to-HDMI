// Teams-to-HDMIOutput-Tool - which Teams input an HDMI output takes its sound from
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Teams sends the same meeting mix on every hardware output (also with "isolated audio", which only
// applies to NDI). Following the picture would only switch between time-shifted copies of the same
// sound, so every HDMI output plays the sound of one fixed input: the chosen one, or in "automatic"
// the first input with sound. When it stops delivering (no new samples for 500 ms) the next input
// with sound takes over; the chosen input gets the sound back once it has delivered again for 2 s.
#pragma once

#include "../../common/SharedProtocol.h"

#include <vector>

namespace thdmi {

struct AudioInputState {
    bool enabled = false;      // Teams has audio enabled on this input
    long long writePos = 0;    // samples written so far
};

inline AudioInputState audioStateOf(const void* base)
{
    AudioInputState s;
    if (!base)
        return s;
    const auto* b = static_cast<const shm::DeviceBlock*>(base);
    s.enabled = b->audioEnabled != 0 && b->audioChannels > 0;
    s.writePos = b->audioWritePos;
    return s;
}

class AudioSourcePicker {
public:
    static constexpr long long kSilentMs = 500;   // no new samples for this long: the input does not deliver
    static constexpr long long kReturnMs = 2000;  // the chosen input must deliver this long to get the sound back

    // preferred: input index (from 0) or -1 = automatic
    void setPreferred(int preferred)
    {
        if (preferred != m_preferred) {
            m_preferred = preferred;
            m_force = true; // a new setting applies at once
        }
    }
    int preferred() const { return m_preferred; }

    // call regularly (every 100 ms or more often); returns the input to play, -1 = none yet
    int update(long long nowMs, const std::vector<AudioInputState>& inputs)
    {
        if (m_inputs.size() != inputs.size()) {
            m_inputs.assign(inputs.size(), Track{});
            m_current = -1;
            m_force = true;
        }
        for (size_t i = 0; i < inputs.size(); ++i) {
            Track& t = m_inputs[i];
            if (!t.seen) { // first look: only remember the position
                t.seen = true;
                t.lastPos = inputs[i].writePos;
                continue;
            }
            if (inputs[i].enabled && inputs[i].writePos != t.lastPos) {
                if (!t.delivering(nowMs))
                    t.since = nowMs;
                t.lastAdvance = nowMs;
            }
            t.lastPos = inputs[i].writePos;
            if (!inputs[i].enabled)
                t.lastAdvance = -1;
        }
        const int n = int(inputs.size());
        const int pref = m_preferred >= 0 && m_preferred < n ? m_preferred : -1;
        const auto delivering = [&](int i) { return i >= 0 && i < n && m_inputs[size_t(i)].delivering(nowMs); };
        const auto firstDelivering = [&](int except) {
            for (int i = 0; i < n; ++i)
                if (i != except && delivering(i))
                    return i;
            return -1;
        };
        int next = m_current;
        if (m_force || m_current < 0 || m_current >= n) {
            // start / new setting: the chosen input, else whatever has sound, else the chosen one anyway
            next = pref >= 0 ? (delivering(pref) || firstDelivering(-1) < 0 ? pref : firstDelivering(-1))
                             : (firstDelivering(-1) >= 0 ? firstDelivering(-1) : (n > 0 ? 0 : -1));
            m_force = false;
        } else if (pref >= 0 && m_current != pref && delivering(pref)
                   && nowMs - m_inputs[size_t(pref)].since >= kReturnMs) {
            next = pref; // the chosen input delivers again: back to it
        } else if (!delivering(m_current)) {
            const int other = firstDelivering(m_current);
            if (other >= 0)
                next = other; // fallback; with nothing delivering the current one is kept
        }
        m_current = next;
        return m_current;
    }

    int current() const { return m_current; }
    // playing another input than the chosen one because the chosen one has no sound
    bool fallback() const { return m_preferred >= 0 && m_current >= 0 && m_current != m_preferred; }

private:
    struct Track {
        bool seen = false;
        long long lastPos = 0;
        long long lastAdvance = -1; // last time new samples arrived, -1 = never / disabled
        long long since = 0;        // start of the current delivering period
        bool delivering(long long now) const { return lastAdvance >= 0 && now - lastAdvance <= kSilentMs; }
    };
    std::vector<Track> m_inputs;
    int m_preferred = -1;
    int m_current = -1;
    bool m_force = true;
};

} // namespace thdmi
