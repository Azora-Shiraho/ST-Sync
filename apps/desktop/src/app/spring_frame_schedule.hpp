#pragma once

#include <QtGlobal>

namespace stsync::desktop::detail {

inline constexpr qint64 kSpringFrameRate = 144;

// Delay to the next absolute 144 Hz deadline, rounded up for QTimer. Recompute
// from elapsed time after every callback: late frames are skipped, never replayed.
// Reduce to one second before multiplying so a long-running clock cannot overflow.
inline constexpr int springFrameDelayMs(qint64 elapsedNs) {
    constexpr qint64 secondNs = 1'000'000'000;
    constexpr qint64 millisecondNs = 1'000'000;
    const qint64 withinSecond = elapsedNs > 0 ? elapsedNs % secondNs : 0;
    const qint64 nextFrame = withinSecond * kSpringFrameRate / secondNs + 1;
    const qint64 deadline = (nextFrame * secondNs + kSpringFrameRate - 1) / kSpringFrameRate;
    return static_cast<int>((deadline - withinSecond + millisecondNs - 1) / millisecondNs);
}

}  // namespace stsync::desktop::detail
