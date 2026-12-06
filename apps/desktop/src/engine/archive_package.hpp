#pragma once

#include <QString>
#include <QStringList>

#include "engine/profile.hpp"

namespace stsync::desktop {

struct ArchiveManifestInfo {
    bool valid{false};
    QString format;
    int version{0};
    QString kind;
    QString layout;
    QString createdAt;
    QString sourceDevice;
    QString platform;
    QString tavernVersion;
    QString tavernSubpath;
    QString error;
};

struct ArchiveExportOptions {
    QString layout;  // "full" or "data-only"
    QString kind{QStringLiteral("backup")};
    QString outputPath;
};

QString suggested_archive_filename(const QString& kind, const QString& layout,
                                   const QString& tavernVersion);

bool export_stsync_archive(const Profile& profile, const ArchiveExportOptions& options,
                           QString* error);

ArchiveManifestInfo inspect_stsync_archive(const QString& archivePath);

bool import_stsync_archive(const QString& archivePath, const QString& targetDirectory,
                           ArchiveManifestInfo* outManifest, QString* error);

}  // namespace stsync::desktop
