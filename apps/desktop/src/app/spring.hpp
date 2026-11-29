#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <QVector>

namespace stsync::desktop {

// An interruptible, velocity-preserving GUI-thread spring.
//
// The design document asks for animations that can be redirected from the value
// that is currently on screen, so no widget here uses a fixed-duration tween for
// a positional change: animateTo() reads the live value and the live velocity and
// continues from them. Apple's parameters are used directly (damping ratio and
// response in seconds); a critically damped spring with response r settles in
// about 1.05 * r seconds, which is why the token table in apps/desktop/docs/电脑端技术设计.md
// §5 maps one-to-one onto these responses.
class SpringAnimator : public QObject {
    Q_OBJECT

public:
    explicit SpringAnimator(QObject* parent = nullptr);
    ~SpringAnimator() override;

    // Wall-time integration is the default for all springs. Explicit false
    // retains the previous bounded positional stepping as a fallback.
    void setCatchUp(bool enabled) { m_catchUp = enabled; }
    void setResponse(double seconds);
    void setDampingRatio(double ratio);
    // Reduced motion: switch directly to the target instead of moving to it.
    void setImmediate(bool immediate);
    void setSettleEpsilon(double epsilon);

    double value() const { return m_value; }
    double velocity() const { return m_velocity; }
    double target() const { return m_target; }
    double response() const { return m_response; }
    double dampingRatio() const { return m_damping; }
    bool isImmediate() const { return m_immediate; }
    bool isAnimating() const { return m_running; }

    void jumpTo(double value);
    // Starts a new spring from the current value, keeping the current velocity.
    void animateTo(double target);
    // Used when a gesture hands its release velocity to the animation.
    void animateTo(double target, double initialVelocity);
    void stop();

signals:
    void valueChanged(double value);
    void finished();

private:
    friend class SpringFrameClock;
    void tick();
    void integrate(double dt);

    QElapsedTimer m_clock;
    double m_value = 0.0;
    double m_velocity = 0.0;
    double m_target = 0.0;
    double m_response = 0.35;
    double m_damping = 1.0;
    double m_settleEpsilon = 0.0015;
    qint64 m_lastNs = 0;
    bool m_running = false;
    bool m_immediate = false;
    bool m_catchUp = true;
};

// Keeps a short position history so a gesture can hand off its release
// velocity, and so a flick can be projected to its resting position.
class VelocityTracker {
public:
    void reset();
    void addSample(double position, qint64 timestampNs);
    // Units per second, or 0 when there are not enough recent samples.
    double velocity() const;

private:
    struct Sample {
        double position;
        qint64 timestampNs;
    };
    QVector<Sample> m_samples;
};

// Apple's exponential-decay momentum projection: the resting position a flick
// would reach, used to choose the landing target rather than the release point.
double projectMomentum(double velocity, double decelerationRate = 0.998);

}  // namespace stsync::desktop