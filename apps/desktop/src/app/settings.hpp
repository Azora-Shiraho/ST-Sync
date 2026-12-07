#pragma once

#include <QObject>
#include <QSettings>
#include <QString>

#include "app/theme.hpp"

namespace stsync::desktop {

// User configuration. Values stored here are the only ones the interface
// writes; the preview data used by the sync table never touches this store.
class AppSettings : public QObject {
    Q_OBJECT

public:
    static AppSettings& instance();

    ThemeMode themeMode() const;
    void setThemeMode(ThemeMode mode);

    ColorPreset colorPreset() const;
    void setColorPreset(ColorPreset preset);

    MotionOverride motionOverride() const;
    void setMotionOverride(MotionOverride value);

    TransparencyOverride transparencyOverride() const;
    void setTransparencyOverride(TransparencyOverride value);

    double textScale() const;
    void setTextScale(double scale);

    // In-app high contrast: solid surfaces with explicit boundaries.
    HighContrastMode highContrastMode() const;
    void setHighContrastMode(HighContrastMode mode);
    bool highContrastOverride() const;
    void setHighContrastOverride(bool enabled);

    // Remembered task-area expansion. The default is collapsed; a task starting
    // or an explicit user action expands it.
    bool taskCenterExpanded() const;
    void setTaskCenterExpanded(bool expanded);

    bool onboardingCompleted() const;
    void setOnboardingCompleted(bool completed);

    bool isGuideDismissed(const QString& key) const;
    void setGuideDismissed(const QString& key, bool dismissed);

    QString downloadSource() const;
    void setDownloadSource(const QString& value);
    QString gitMirror() const;
    void setGitMirror(const QString& value);

    QString proxy() const;
    void setProxy(const QString& value);

    QString profilePath() const;
    void setProfilePath(const QString& value);

    QString profileName() const;
    void setProfileName(const QString& value);

    // One of "existing", "github" or "peer"; empty when no folder is set up yet.
    QString profileOrigin() const;
    void setProfileOrigin(const QString& value);

    QString peerAddress() const;
    void setPeerAddress(const QString& value);

    // Displayed connection state: "connected", "offline" or "unpaired".
    QString connectionState() const;
    void setConnectionState(const QString& value);

    // Unix timestamp (seconds) of the last completed paired sync; 0 if never synced.
    qint64 lastSyncEpochSecs() const;
    void setLastSyncEpochSecs(qint64 epochSecs);

    // Strict LAN-only guard (default true); can be relaxed in Developer Options.
    bool strictLanOnly() const;
    void setStrictLanOnly(bool enabled);

    // Unfiltered full sync including caches & hidden files (default false; effective when this device is the sync host).
    bool fullUnfilteredSync() const;
    void setFullUnfilteredSync(bool enabled);

    // npm registry mirror URL (empty means official https://registry.npmjs.org).
    QString npmRegistry() const;
    void setNpmRegistry(const QString& value);

    // Applies every appearance value to the Theme singleton.
    void applyAppearance();

    // Clears all persisted ST-Sync preferences (never touches SillyTavern user data).
    void clearAll();

signals:
    void changed();
    void profileChanged();

private:
    AppSettings();

    QSettings m_store;
};

}  // namespace stsync::desktop
