#include "app/spring.hpp"
#include "app/spring_frame_schedule.hpp"

#include <QtGlobal>
#include <QCoreApplication>
#include <QHash>
#include <QPointer>

#include <algorithm>
#include <cmath>

namespace stsync::desktop {
namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr qint64 kLegacyInitialStepNs = 8'000'000;  // Explicit bounded-step compatibility.

}  // namespace

// One active-only spring clock per application. Absolute 144 Hz deadlines avoid
// fixed-millisecond rounding drift; this is not display vsync or application FPS.
class SpringFrameClock final : public QObject {
public:
    explicit SpringFrameClock(QObject* parent) : QObject(parent), timer(this) {
        timer.setTimerType(Qt::PreciseTimer);
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this] {
            dispatching = true;
            const auto current = active.values();
            // A valueChanged receiver can stop/delete another animator.
            for (const auto& animator : current) {
                if (animator && active.contains(animator.data())) animator->tick();
            }
            dispatching = false;
            if (!active.isEmpty()) scheduleNext();
        });
    }
    void add(SpringAnimator* animator) {
        const bool wasIdle = active.isEmpty();
        active.insert(animator, QPointer<SpringAnimator>(animator));
        if (wasIdle) epoch.start();
        // Receivers may restart animations and enter a nested event loop. Let
        // the outer dispatch finish before arming another single-shot timeout.
        if (!dispatching && !timer.isActive()) scheduleNext();
    }
    void remove(SpringAnimator* animator) {
        active.remove(animator);
        if (active.isEmpty()) timer.stop();
    }
private:
    void scheduleNext() {
        timer.start(detail::springFrameDelayMs(epoch.nsecsElapsed()));
    }

    QTimer timer;
    QElapsedTimer epoch;
    bool dispatching = false;
    QHash<SpringAnimator*, QPointer<SpringAnimator>> active;
};

namespace {
SpringFrameClock* frameClock(bool create = true) {
    static QPointer<SpringFrameClock> clock;
    if (!clock && create) clock = new SpringFrameClock(QCoreApplication::instance());
    return clock.data();
}
void removeFromClock(SpringAnimator* animator) {
    if (auto* clock = frameClock(false)) clock->remove(animator);
}
}

SpringAnimator::SpringAnimator(QObject* parent) : QObject(parent) {}
SpringAnimator::~SpringAnimator() { removeFromClock(this); }

void SpringAnimator::setResponse(double seconds) {
    m_response = std::clamp(seconds, 0.02, 3.0);
}

void SpringAnimator::setDampingRatio(double ratio) {
    m_damping = std::clamp(ratio, 0.05, 3.0);
}

void SpringAnimator::setImmediate(bool immediate) {
    m_immediate = immediate;
    if (m_immediate) {
        removeFromClock(this);
        m_running = false;
        m_velocity = 0.0;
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
    removeFromClock(this);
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
        // Reduced-motion valueChanged is synchronous too: a receiver may delete
        // the animator or redirect it before this call resumes.
        QPointer<SpringAnimator> guard(this);
        setImmediate(true);
        if (guard && m_immediate && !m_running &&
            qFuzzyCompare(m_target + 1.0, target + 1.0)) emit finished();
        return;
    }
    if (m_running) {
        // Retarget from the currently displayed value and velocity, not from
        // an unpresented interval before this input (which may be stalled).
        if (m_catchUp) m_lastNs = m_clock.nsecsElapsed();
        return;
    }
    if (qFuzzyCompare(m_value + 1.0, target + 1.0) && qAbs(m_velocity) < 1e-6) {
        emit finished();
        return;
    }
    m_clock.start();
    m_lastNs = 0;
    m_running = true;
    frameClock()->add(this);
}

void SpringAnimator::animateTo(double target, double initialVelocity) {
    m_velocity = initialVelocity;
    animateTo(target);
}

void SpringAnimator::stop() {
    removeFromClock(this);
    m_running = false;
    m_velocity = 0.0;
}

void SpringAnimator::tick() {
    if (!m_running) {
        return;
    }
    const qint64 nowNs = m_clock.nsecsElapsed();
    qint64 deltaNs = !m_catchUp && m_lastNs == 0 ? kLegacyInitialStepNs : nowNs - m_lastNs;
    deltaNs = m_catchUp ? std::max<qint64>(0, deltaNs) : std::clamp<qint64>(deltaNs, 0, 64'000'000);
    m_lastNs = nowNs;
    integrate(static_cast<double>(deltaNs) / 1e9);

    const double scale = std::max(1.0, qAbs(m_target));
    const bool settled = qAbs(m_value - m_target) < m_settleEpsilon * scale &&
        qAbs(m_velocity) < 0.02 * scale;
    if (settled) {
        m_value = m_target;
        m_velocity = 0.0;
        removeFromClock(this);
        m_running = false;
    }
    // Present only once per shared frame, including the final settled frame.
    // A receiver may delete or retarget this animator synchronously.
    QPointer<SpringAnimator> guard(this);
    emit valueChanged(m_value);
    if (guard && settled && !m_running && qFuzzyCompare(m_value + 1.0, m_target + 1.0))
        emit finished();
}

void SpringAnimator::integrate(double dt) {
    if (dt <= 0.0) {
        return;
    }
    if (!m_catchUp) {
        // Preserve the original positional path and its bounded frame steps.
        const double omega = kTwoPi / m_response;
        const double stiffness = omega * omega;
        const double damping = 4.0 * kTwoPi * m_damping / m_response;
        double remaining = dt;
        while (remaining > 1e-9) {
            const double step = std::min(remaining, 1.0 / 240.0);
            remaining -= step;
            const double acceleration = -stiffness * (m_value - m_target) - damping * m_velocity;
            m_velocity += acceleration * step;
            m_value += m_velocity * step;
        }
        return;
    }
    // Solve the existing mass/stiffness/damping equation over the complete
    // elapsed interval. Substepping with a clamped frame delta permanently
    // lost time under delayed first frames or a busy GUI event loop.
    // Stable decaying roots avoid both unbounded catch-up loops and overflow
    // after long pauses; the response/damping coefficients remain unchanged.
    const double omega = kTwoPi / m_response;
    const double alpha = 2.0 * omega * m_damping;
    const double displacement = m_value - m_target;
    const double velocity = m_velocity;
    double next = 0.0;
    if (qAbs(alpha - omega) <= omega * 1e-6) {
        const double decay = std::exp(-omega * dt);
        const double tangent = velocity + omega * displacement;
        next = decay * (displacement + tangent * dt);
        m_velocity = decay * (velocity - omega * tangent * dt);
    } else if (alpha < omega) {
        const double frequency = std::sqrt(omega * omega - alpha * alpha);
        const double decay = std::exp(-alpha * dt);
        const double cosine = std::cos(frequency * dt);
        const double sine = std::sin(frequency * dt);
        next = decay * (displacement * cosine + (velocity + alpha * displacement) / frequency * sine);
        m_velocity = decay * (velocity * cosine -
            (alpha * velocity + omega * omega * displacement) / frequency * sine);
    } else {
        const double root = std::sqrt(alpha * alpha - omega * omega);
        const double fast = -(alpha + root);
        const double slow = -omega * omega / (alpha + root);
        const double slowWeight = (velocity - fast * displacement) / (slow - fast);
        const double fastWeight = displacement - slowWeight;
        const double slowPart = slowWeight * std::exp(slow * dt);
        const double fastPart = fastWeight * std::exp(fast * dt);
        next = slowPart + fastPart;
        m_velocity = slow * slowPart + fast * fastPart;
    }
    m_value = m_target + next;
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