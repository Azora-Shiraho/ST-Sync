#include <test_support.hpp>
#include "app/spring.hpp"
#include "app/spring_frame_schedule.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QPointer>
#include <QTimer>
#include <cmath>
#include <limits>

namespace {
void application() {
    if (!QCoreApplication::instance())
        qFatal("Animation tests require the main-scoped QCoreApplication");
}

struct Sample { double value; double seconds; int firstFrameMs; };

Sample sample(double damping, int firstStall, int middleStall) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setCatchUp(true);
    spring.setResponse(.11);
    spring.setDampingRatio(damping);
    QElapsedTimer clock;
    clock.start();
    int firstFrame = -1;
    double lastSeconds = 0;
    QObject::connect(&spring, &stsync::desktop::SpringAnimator::valueChanged, &spring, [&](double) {
        lastSeconds = static_cast<double>(clock.nsecsElapsed()) / 1e9;
        if (firstFrame < 0) firstFrame = static_cast<int>(clock.elapsed());
    });
    QEventLoop loop;
    QTimer::singleShot(0, &loop, [firstStall] { QThread::msleep(firstStall); });
    if (middleStall) QTimer::singleShot(40, &loop, [middleStall] { QThread::msleep(middleStall); });
    QTimer::singleShot(280, &loop, &QEventLoop::quit);
    spring.animateTo(1);
    loop.exec();
    return {spring.value(), lastSeconds, firstFrame};
}

// Independent fine-step RK4 reference of the existing acceleration equation.
double reference(double damping, double seconds) {
    constexpr double omega = 6.283185307179586 / .11;
    double x = 0, v = 0;
    const auto acceleration = [damping](double position, double speed) {
        return -omega * omega * (position - 1) - 4 * omega * damping * speed;
    };
    while (seconds > 1e-10) {
        const double h = std::min(seconds, .00001);
        seconds -= h;
        const double a = acceleration(x, v);
        const double b = acceleration(x + h * v / 2, v + h * a / 2);
        const double c = acceleration(x + h * (v + h * a / 2) / 2, v + h * b / 2);
        const double d = acceleration(x + h * (v + h * b / 2), v + h * c);
        x += h * (v + 2 * (v + h * a / 2) + 2 * (v + h * b / 2) + (v + h * c)) / 6;
        v += h * (a + 2 * b + 2 * c + d) / 6;
    }
    return x;
}
}

STSYNC_TEST(spring_accounts_for_delayed_first_frame_and_busy_middle_frame) {
    for (const auto& stall : {std::pair{0, 0}, std::pair{180, 0}, std::pair{240, 0}, std::pair{0, 180}}) {
        const auto result = sample(1, stall.first, stall.second);
        STSYNC_CHECK(result.value > .9);
        STSYNC_CHECK(std::abs(result.value - reference(1, result.seconds)) < .02);
        if (stall.first) STSYNC_CHECK(result.firstFrameMs >= stall.first);
    }
}

STSYNC_TEST(spring_elapsed_solution_preserves_all_damping_branches) {
    for (const double damping : {.1, .5, 1., 3.}) {
        const auto result = sample(damping, 180, 0);
        STSYNC_CHECK(std::isfinite(result.value));
        STSYNC_CHECK(std::abs(result.value - reference(damping, result.seconds)) < .02);
    }
}

STSYNC_TEST(spring_redirect_preserves_displayed_value_and_velocity) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setCatchUp(true);
    spring.setResponse(.11);
    spring.animateTo(1, 2);
    const double value = spring.value();
    const double velocity = spring.velocity();
    spring.animateTo(-1);
    STSYNC_CHECK(spring.value() == value);
    STSYNC_CHECK(spring.velocity() == velocity);
    spring.setImmediate(true);
    STSYNC_CHECK(spring.value() == -1 && !spring.isAnimating());
}

STSYNC_TEST(spring_stalled_retarget_does_not_apply_new_target_to_past_time) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setCatchUp(true);
    spring.setResponse(.11);
    spring.animateTo(1);
    QThread::msleep(180);
    STSYNC_CHECK(spring.value() == 0);
    spring.animateTo(-1);
    STSYNC_CHECK(spring.value() == 0 && spring.velocity() == 0);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(std::abs(spring.value()) < .1);
}


STSYNC_TEST(spring_default_uses_real_elapsed_time_without_opt_in) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setResponse(.11);
    spring.animateTo(1);
    QThread::msleep(180);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(spring.value() > .8);
    STSYNC_CHECK(std::isfinite(spring.value()));
}

STSYNC_TEST(shared_spring_clock_survives_removal_and_restarts_after_idle) {
    application();
    stsync::desktop::SpringAnimator survivor;
    auto* removed = new stsync::desktop::SpringAnimator;
    survivor.setResponse(.11);
    removed->setResponse(.11);
    QObject::connect(&survivor, &stsync::desktop::SpringAnimator::valueChanged,
                     &survivor, [&](double) {
        delete removed;
        removed = nullptr;
    });
    removed->animateTo(1);
    survivor.animateTo(1);
    QThread::msleep(40);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(removed == nullptr && survivor.value() > 0);
    survivor.stop();
    const double stopped = survivor.value();
    QThread::msleep(20);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(survivor.value() == stopped);
    survivor.animateTo(-1);
    QThread::msleep(40);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(survivor.value() < stopped);
    survivor.setImmediate(true);
    STSYNC_CHECK(survivor.value() == -1 && survivor.velocity() == 0);
    STSYNC_CHECK(!survivor.isAnimating());
}

STSYNC_TEST(spring_bounded_step_fallback_remains_available) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setCatchUp(false);
    spring.setResponse(.11);
    spring.animateTo(1);
    QThread::msleep(180);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(spring.value() >= 0 && spring.value() < .5);
    spring.jumpTo(.5);
    STSYNC_CHECK(spring.value() == .5 && !spring.isAnimating());
}


STSYNC_TEST(spring_immediate_value_receiver_can_destroy_the_animator) {
    application();
    QObject receiver;
    QPointer<stsync::desktop::SpringAnimator> spring = new stsync::desktop::SpringAnimator;
    spring->setImmediate(true);
    int changed = 0;
    int finished = 0;
    QObject::connect(spring.data(), &stsync::desktop::SpringAnimator::finished,
                     &receiver, [&] { ++finished; });
    QObject::connect(spring.data(), &stsync::desktop::SpringAnimator::valueChanged,
                     &receiver, [&](double) {
        ++changed;
        delete spring.data();
    });
    spring->animateTo(1);
    STSYNC_CHECK(spring.isNull());
    STSYNC_CHECK(changed == 1 && finished == 0);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}

STSYNC_TEST(spring_frame_value_receiver_can_destroy_the_animator) {
    application();
    QObject receiver;
    QPointer<stsync::desktop::SpringAnimator> spring = new stsync::desktop::SpringAnimator;
    QObject::connect(spring.data(), &stsync::desktop::SpringAnimator::valueChanged,
                     &receiver, [&](double) { delete spring.data(); });
    spring->animateTo(1);
    QThread::msleep(30);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK(spring.isNull());
    // Destroying the last registered animator must stop the shared clock.
    QThread::msleep(20);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}


STSYNC_TEST(spring_deadlines_average_144_without_fixed_millisecond_drift) {
    using stsync::desktop::detail::springFrameDelayMs;
    qint64 elapsedNs = 0;
    int shortIntervals = 0;
    for (int frame = 1; frame <= 1440; ++frame) {
        const int delay = springFrameDelayMs(elapsedNs);
        STSYNC_CHECK(delay == 6 || delay == 7);
        if (delay == 6) ++shortIntervals;
        elapsedNs += static_cast<qint64>(delay) * 1'000'000;
        const qint64 ideal = (static_cast<qint64>(frame) * 1'000'000'000 + 143) / 144;
        STSYNC_CHECK(elapsedNs >= ideal && elapsedNs - ideal < 1'000'000);
    }
    STSYNC_CHECK_EQ(elapsedNs, 10'000'000'000LL);
    STSYNC_CHECK_EQ(shortIntervals, 80);
}

STSYNC_TEST(spring_deadlines_skip_stalls_and_remain_bounded_after_long_uptime) {
    using stsync::desktop::detail::springFrameDelayMs;
    STSYNC_CHECK_EQ(springFrameDelayMs(0), 7);
    STSYNC_CHECK_EQ(springFrameDelayMs(40'000'000), 2);
    STSYNC_CHECK_EQ(springFrameDelayMs(180'000'000), 1);
    // The nanosecond immediately before a rational deadline must not arm zero.
    STSYNC_CHECK_EQ(springFrameDelayMs(6'944'444), 1);
    STSYNC_CHECK_EQ(springFrameDelayMs(6'944'445), 7);
    for (qint64 now : {1'000'000'000LL, 3'600'000'000'000LL,
                       std::numeric_limits<qint64>::max()}) {
        const int delay = springFrameDelayMs(now);
        STSYNC_CHECK(delay >= 1 && delay <= 7);
        STSYNC_CHECK_EQ(delay, springFrameDelayMs(now % 1'000'000'000));
    }
}

STSYNC_TEST(spring_clock_is_inactive_after_stop_and_restarts_on_a_fresh_epoch) {
    application();
    stsync::desktop::SpringAnimator spring;
    spring.setResponse(3);
    int updates = 0;
    QObject::connect(&spring, &stsync::desktop::SpringAnimator::valueChanged,
                     &spring, [&](double) { ++updates; });
    spring.animateTo(1);
    const auto timers = QCoreApplication::instance()->findChildren<QTimer*>();
    STSYNC_CHECK_EQ(timers.size(), 1);
    if (timers.size() != 1) return;
    QTimer* const timer = timers.front();
    STSYNC_CHECK(timer->isSingleShot() && timer->isActive());
    spring.stop();
    STSYNC_CHECK(!timer->isActive());
    QThread::msleep(30);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK_EQ(updates, 0);
    spring.animateTo(1);
    STSYNC_CHECK(timer->isActive());
    STSYNC_CHECK(timer->interval() >= 1 && timer->interval() <= 7);
    QThread::msleep(80);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    // One current value after a blocked loop, not a burst of missed callbacks.
    STSYNC_CHECK_EQ(updates, 1);
    spring.setImmediate(true);
    STSYNC_CHECK(!timer->isActive());
}

STSYNC_TEST(spring_clock_defers_restarted_dispatch_until_nested_receiver_returns) {
    application();
    stsync::desktop::SpringAnimator original;
    stsync::desktop::SpringAnimator replacement;
    original.setResponse(3);
    replacement.setResponse(3);
    bool insideReceiver = false;
    int replacementUpdates = 0;
    int nestedUpdates = 0;
    QObject::connect(&replacement, &stsync::desktop::SpringAnimator::valueChanged,
                     &replacement, [&](double) {
        ++replacementUpdates;
        if (insideReceiver) ++nestedUpdates;
    });
    QObject::connect(&original, &stsync::desktop::SpringAnimator::valueChanged,
                     &original, [&](double) {
        original.stop();
        replacement.animateTo(1);
        insideReceiver = true;
        QEventLoop nested;
        QTimer::singleShot(25, &nested, &QEventLoop::quit);
        nested.exec();
        insideReceiver = false;
    });
    original.animateTo(1);
    QThread::msleep(15);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK_EQ(nestedUpdates, 0);
    STSYNC_CHECK_EQ(replacementUpdates, 0);
    QThread::msleep(15);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    STSYNC_CHECK_EQ(replacementUpdates, 1);
    replacement.stop();
}
