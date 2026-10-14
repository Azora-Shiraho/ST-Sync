#include "app/spring.hpp"

#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace stsync::desktop {
namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr double kFixedStep = 1.0 / 240.0;  // seconds, integration substep
constexpr int kTimerIntervalMs = 8;         // ~120 Hz presentation clock
constexpr qint64 kMaxFrameNs = 64'000'000;  // clamp long stalls to 64 ms

}  // namespace

SpringAnimator::SpringAnimator(QObject* parent) : QObject(parent) {
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(kTimerIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, &SpringAnimator::tick);
}

void SpringAnimator::setResponse(double seconds) {
    m_response = std::clamp(seconds, 0.02, 3.0);
}

void SpringAnimator::setDampingRatio(double ratio) {
    m_damping = std::clamp(ratio, 0.05, 3.0);
}

void SpringAnimator::setImmediate(bool immediate) {
    m_immediate = immediate;
    if (m_immediate) {
        m_timer.stop();
        m_running = false;
        if (!qFuzzyCompare(m_value + 1.0, m_target + 1.0)) {
            m_value = m_target;
            m_velocity = 0.0;
            emit valueChanged(m_value);
        }
    }
}

void SpringAnimator::setSettleEpsilon(double epsilon) {
    m_settleEpsilon = std::clamp(epsilon, 1e-6, 1.0);
}

void SpringAnimator::jumpTo(double value) {
    m_timer.stop();
    m_running = false;
    m_velocity = 0.0;
    m_target = value;
    if (!qFuzzyCompare(m_value + 1.0, value + 1.0)) {
        m_value = value;
        emit valueChanged(m_value);
    }
}

void SpringAnimator::animateTo(double target) {
    m_target = target;
    if (m_immediate) {
        setImmediate(true);
        emit finished();
        return;
    }
    if (m_running) {
        // Already moving: only the target changed, value and velocity continue.
        return;
    }
    if (qFuzzyCompare(m_value + 1.0, target + 1.0) && qAbs(m_velocity) < 1e-6) {
        emit finished();
        return;
    }
    m_clock.start();
    m_lastNs = 0;
    m_running = true;
    m_timer.start();
}

void SpringAnimator::animateTo(double target, double initialVelocity) {
    m_velocity = initialVelocity;
    animateTo(target);
}

void SpringAnimator::stop() {
    m_timer.stop();
    m_running = false;
    m_velocity = 0.0;
}

void SpringAnimator::tick() {
    if (!m_running) {
        return;
    }
    const qint64 nowNs = m_clock.nsecsElapsed();
    qint64 deltaNs = m_lastNs == 0 ? kTimerIntervalMs * 1'000'000 : nowNs - m_lastNs;
    m_lastNs = nowNs;
    deltaNs = std::clamp<qint64>(deltaNs, 0, kMaxFrameNs);
    integrate(static_cast<double>(deltaNs) / 1e9);

    const double scale = std::max(1.0, qAbs(m_target));
    if (qAbs(m_value - m_target) < m_settleEpsilon * scale &&
        qAbs(m_velocity) < 0.02 * scale) {
        m_value = m_target;
        m_velocity = 0.0;
        m_timer.stop();
        m_running = false;
        emit valueChanged(m_value);
        emit finished();
    }
}

void SpringAnimator::integrate(double dt) {
    if (dt <= 0.0) {
        return;
    }
    // Mass 1: stiffness and damping follow Apple's two designer parameters.
    const double omega = kTwoPi / m_response;
    const double stiffness = omega * omega;
    const double damping = 4.0 * kTwoPi * m_damping / m_response;

    double remaining = dt;
    while (remaining > 1e-9) {
        const double step = std::min(remaining, kFixedStep);
        remaining -= step;
        const double acceleration =
            -stiffness * (m_value - m_target) - damping * m_velocity;
        m_velocity += acceleration * step;
        m_value += m_velocity * step;
    }
    emit valueChanged(m_value);
}

void VelocityTracker::reset() {
    m_samples.clear();
}

void VelocityTracker::addSample(double position, qint64 timestampNs) {
    m_samples.append({position, timestampNs});
    // Only the last ~120 ms matter for a release velocity.
    const qint64 cutoff = timestampNs - 120'000'000;
    while (m_samples.size() > 2 && m_samples.first().timestampNs < cutoff) {
        m_samples.removeFirst();
    }
}

double VelocityTracker::velocity() const {
    if (m_samples.size() < 2) {
        return 0.0;
    }
    const Sample& first = m_samples.first();
    const Sample& last = m_samples.last();
    const double elapsed = static_cast<double>(last.timestampNs - first.timestampNs) / 1e9;
    if (elapsed <= 1e-6) {
        return 0.0;
    }
    return (last.position - first.position) / elapsed;
}

double projectMomentum(double velocity, double decelerationRate) {
    const double rate = std::clamp(decelerationRate, 0.9, 0.9999);
    return (velocity / 1000.0) * rate / (1.0 - rate);
}

}  // namespace stsync::desktop