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

    MotionOverride motionOverride() const;
    void setMotionOverride(MotionOverride value);

    TransparencyOverride transparencyOverride() const;
    void setTransparencyOverride(TransparencyOverride value);

    double textScale() const;
    void setTextScale(double scale);

    // Experimental translucent materials. Solid surfaces stay the default.
    bool experimentalMaterials() const;
    void setExperimentalMaterials(bool enabled);

    // In-app high contrast: solid surfaces with explicit boundaries.
    bool highContrastOverride() const;
    void setHighContrastOverride(bool enabled);

    bool onboardingCompleted() const;
    void setOnboardingCompleted(bool completed);

    QString downloadSource() const;
    void setDownloadSource(const QString& value);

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

    // Applies every appearance value to the Theme singleton.
    void applyAppearance();

signals:
    void changed();
    void profileChanged();

private:
    AppSettings();

    QSettings m_store;
};

}  // namespace stsync::desktop