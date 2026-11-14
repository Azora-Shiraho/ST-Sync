#pragma once
#include <QString>
#include <memory>
#include <functional>
namespace stsync::desktop {
QString canonical_managed_source_root(const QString& path);
// Source identity only, not dependency, writer, or publication authority.
class VerifiedManagedCandidate final {
public:
    static std::shared_ptr<const VerifiedManagedCandidate> verify(
        const QString& root,const QString& instance,const QString& profile,
        const QString& entry,QString* error,
        const std::function<bool()>& cancelled = {});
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
};
}
