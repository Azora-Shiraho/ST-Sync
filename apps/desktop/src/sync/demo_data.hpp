#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include "sync/diff_model.hpp"

namespace stsync::desktop::demo {

// Preview data for scrolling, filtering and selection checks. It is generated
// only from the separate preview entry in the context toolbar and never flows
// into the business pages, which keep showing real (currently empty) state.
inline constexpr int kDefaultRecordCount = 32000;

QVector<DiffRecord> makeRecords(int count, quint32 seed = 20261014u);

QStringList makeLogLines(int count, quint32 seed);

}  // namespace stsync::desktop::demo