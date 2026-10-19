#pragma once

#include <QString>
#include <QStringList>

namespace stsync::desktop {

class MainWindow;

struct SelfCheckReport {
    QStringList lines;
    int passed = 0;
    int failed = 0;
    bool ok() const { return failed == 0; }
    QString toText() const;
};

// Runs scripted interaction checks against the real window: page switching,
// theme switching, text scaling, reduced motion, the preview data set, filters,
// the interruptible detail spring, instant press feedback, the task area,
// keyboard navigation, selectable text and the setup field validation.
SelfCheckReport runSelfCheck(MainWindow* window, bool withDemoData);
SelfCheckReport runVisualCheck(MainWindow* window, const QString& directory);

}  // namespace stsync::desktop
