#pragma once
#include <QString>
#include <memory>
#include <functional>
#include <QMap>
#include <QSet>
#include <QByteArray>
namespace stsync::desktop {
class ManagedProgramGuard;
QString canonical_managed_source_root(const QString& path);
class ManagedSnapshotVerifier final {
public:
    bool directory(const QString& path);
    bool file(const QString& path, quint64 bytes, const QByteArray& sha256);
    bool finish();
private:
    friend class VerifiedManagedCandidate;
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
    friend struct ManagedCandidateTestAccess;
#endif
    struct File { quint64 bytes; QByteArray sha256; };
    QMap<QString,File> m_files;
    QSet<QString> m_directories,m_seen_files,m_seen_directories;
    bool m_failed{false};
};
// Source identity only, not dependency, writer, or publication authority.
class VerifiedManagedCandidate final {
public:
    static std::shared_ptr<const VerifiedManagedCandidate> verify(
        const QString& root,const QString& instance,const QString& profile,
        const QString& entry,QString* error,
        const std::function<bool()>& cancelled = {},
        std::shared_ptr<ManagedProgramGuard> guard = {});
    std::shared_ptr<const VerifiedManagedCandidate> prepare_capture(
        QString* error,const std::function<bool()>& cancelled) const;
    bool capture_current(const QString& root,const QString& instance,const QString& profile) const;
    std::shared_ptr<ManagedSnapshotVerifier> snapshot_verifier() const;
    bool matches_current(const QString& root,const QString& instance,const QString& profile,
                         const QString& entry,QString* error) const;
    bool dependenciesQualified() const { return !m_dependencyClosure.isEmpty(); }
    const QString& dependencyClosureSha256() const { return m_dependencyClosure; }
    QString dependencyPolicy() const { return QStringLiteral("all-lock-packages-no-lifecycle-v1"); }
    const QString& baselineSha256() const { return m_baseline; }
    const QString& upstream() const { return m_upstream; }
    const QString& supportedProfile() const { return m_supported; }
    const QString& sourceRoot() const { return m_root; }
    const QString& instanceId() const { return m_instance; }
    const QString& profileId() const { return m_profile; }
private:
    VerifiedManagedCandidate() = default;
    QString m_baseline,m_upstream,m_root,m_instance,m_profile,m_dependencyClosure;
    QString m_supported{QStringLiteral("pinned-tracked-source-only-v1")};
    std::shared_ptr<ManagedProgramGuard> m_guard;
    QMap<QString,ManagedSnapshotVerifier::File> m_files;
    QSet<QString> m_directories;
};
}
