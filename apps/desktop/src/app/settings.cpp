#include "app/settings.hpp"
#include "runtime/app_state_paths.hpp"

#include <QCoreApplication>
#include <QFile>

#include <algorithm>

namespace stsync::desktop {
namespace {

constexpr auto kKeyTheme = "appearance/themeMode";
constexpr auto kKeyColorPreset = "appearance/colorPreset";
constexpr auto kKeyMotion = "appearance/motion";
constexpr auto kKeyTransparency = "appearance/transparency";
constexpr auto kKeyTextScale = "appearance/textScale";
constexpr auto kKeyLegacyHighContrast = "appearance/highContrast";
constexpr auto kKeyHighContrastMode = "appearance/highContrastMode";
constexpr auto kKeyTaskCenter = "ui/taskCenterExpanded";
constexpr auto kKeyOnboarding = "appearance/onboardingCompleted";
constexpr auto kKeyDownloadSource = "network/downloadSource";
constexpr auto kMirrorPresetSource = "mirror-preset-v1";
constexpr auto kKeyGitMirror = "network/gitMirror";
constexpr auto kKeyProxy = "network/proxy";
constexpr auto kKeyProfilePath = "profile/path";
constexpr auto kKeyProfileName = "profile/name";
constexpr auto kKeyProfileOrigin = "profile/origin";
constexpr auto kKeyPeerAddress = "connection/peerAddress";
constexpr auto kKeyConnection = "connection/state";

QString settingsFilePath() {
    const QString isolated = qEnvironmentVariable("STSYNC_SETTINGS_FILE");
    if (!isolated.isEmpty()) return isolated;
    if (qEnvironmentVariableIsSet("STSYNC_APP_STATE_DIR"))
        return QDir(app_state_directory(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("settings.ini"));
    const QSettings defaults(QSettings::IniFormat, QSettings::UserScope,
                             QCoreApplication::organizationName(),
                             QCoreApplication::applicationName());
    return defaults.fileName();
}

template <typename Enum>
Enum readEnum(const QSettings& store, const char* key, Enum fallback, int maxValue) {
    const int stored = store.value(QString::fromUtf8(key), static_cast<int>(fallback)).toInt();
    if (stored < 0 || stored > maxValue) {
        return fallback;
    }
    return static_cast<Enum>(stored);
}

}  // namespace

AppSettings& AppSettings::instance() {
    static AppSettings settings;
    return settings;
}

AppSettings::AppSettings()
    : m_store(settingsFilePath(), QSettings::IniFormat) {}

ThemeMode AppSettings::themeMode() const {
    return readEnum(m_store, kKeyTheme, ThemeMode::kSystem, 2);
}

void AppSettings::setThemeMode(ThemeMode mode) {
    m_store.setValue(QString::fromUtf8(kKeyTheme), static_cast<int>(mode));
    applyAppearance();
    emit changed();
}

ColorPreset AppSettings::colorPreset() const {
    return readEnum(m_store, kKeyColorPreset, ColorPreset::kDefault, kColorPresetCount - 1);
}

void AppSettings::setColorPreset(ColorPreset preset) {
    m_store.setValue(QString::fromUtf8(kKeyColorPreset), static_cast<int>(preset));
    applyAppearance();
    emit changed();
}

MotionOverride AppSettings::motionOverride() const {
    return readEnum(m_store, kKeyMotion, MotionOverride::kSystem, 2);
}

void AppSettings::setMotionOverride(MotionOverride value) {
    m_store.setValue(QString::fromUtf8(kKeyMotion), static_cast<int>(value));
    applyAppearance();
    emit changed();
}

TransparencyOverride AppSettings::transparencyOverride() const {
    return readEnum(m_store, kKeyTransparency, TransparencyOverride::kSystem, 2);
}

void AppSettings::setTransparencyOverride(TransparencyOverride value) {
    m_store.setValue(QString::fromUtf8(kKeyTransparency), static_cast<int>(value));
    applyAppearance();
    emit changed();
}

double AppSettings::textScale() const {
    const double stored = m_store.value(QString::fromUtf8(kKeyTextScale), 1.0).toDouble();
    return std::clamp(stored, 0.85, 1.5);
}

void AppSettings::setTextScale(double scale) {
    m_store.setValue(QString::fromUtf8(kKeyTextScale), std::clamp(scale, 0.85, 1.5));
    applyAppearance();
    emit changed();
}

bool AppSettings::taskCenterExpanded() const {
    return m_store.value(QString::fromUtf8(kKeyTaskCenter), false).toBool();
}

void AppSettings::setTaskCenterExpanded(bool expanded) {
    m_store.setValue(QString::fromUtf8(kKeyTaskCenter), expanded);
}

HighContrastMode AppSettings::highContrastMode() const {
    const QString key = QString::fromUtf8(kKeyHighContrastMode);
    if (m_store.contains(key)) {
        bool ok = false;
        const int value = m_store.value(key).toInt(&ok);
        if (ok && value >= static_cast<int>(HighContrastMode::kSystem) &&
            value <= static_cast<int>(HighContrastMode::kOff)) {
            return static_cast<HighContrastMode>(value);
        }
        return HighContrastMode::kSystem;
    }
    // Older false meant "do not force on", not "ignore the OS setting".
    return m_store.value(QString::fromUtf8(kKeyLegacyHighContrast), false).toBool()
               ? HighContrastMode::kOn : HighContrastMode::kSystem;
}

void AppSettings::setHighContrastMode(HighContrastMode mode) {
    m_store.setValue(QString::fromUtf8(kKeyHighContrastMode), static_cast<int>(mode));
    applyAppearance();
    emit changed();
}

bool AppSettings::highContrastOverride() const {
    return highContrastMode() == HighContrastMode::kOn;
}

void AppSettings::setHighContrastOverride(bool enabled) {
    setHighContrastMode(enabled ? HighContrastMode::kOn : HighContrastMode::kSystem);
}

bool AppSettings::onboardingCompleted() const {
    return m_store.value(QString::fromUtf8(kKeyOnboarding), false).toBool();
}

void AppSettings::setOnboardingCompleted(bool completed) {
    m_store.setValue(QString::fromUtf8(kKeyOnboarding), completed);
    emit changed();
}

bool AppSettings::isGuideDismissed(const QString& key) const {
    if (key.trimmed().isEmpty()) return false;
    return m_store.value(QStringLiteral("guides/dismissed/%1").arg(key.trimmed()), false).toBool();
}

void AppSettings::setGuideDismissed(const QString& key, bool dismissed) {
    if (key.trimmed().isEmpty()) return;
    m_store.setValue(QStringLiteral("guides/dismissed/%1").arg(key.trimmed()), dismissed);
}

QString AppSettings::downloadSource() const {
    const QString stored = m_store.value(QString::fromUtf8(kKeyDownloadSource),
                                         QStringLiteral("official")).toString();
    if (stored == QLatin1String(kMirrorPresetSource)) return QStringLiteral("mirror");
    // Existing mirror URLs belong to the user; keep using them as custom sources.
    if (stored == QLatin1String("mirror") && !gitMirror().trimmed().isEmpty())
        return QStringLiteral("custom");
    return stored;
}

void AppSettings::setDownloadSource(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyDownloadSource),
                     value == QLatin1String("mirror") ? QString::fromLatin1(kMirrorPresetSource)
                                                      : value);
    emit changed();
}

QString AppSettings::gitMirror() const {
    return m_store.value(QString::fromUtf8(kKeyGitMirror), QString()).toString();
}

void AppSettings::setGitMirror(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyGitMirror), value.trimmed());
    emit changed();
}

QString AppSettings::proxy() const {
    return m_store.value(QString::fromUtf8(kKeyProxy), QString()).toString();
}

void AppSettings::setProxy(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyProxy), value);
    emit changed();
}

QString AppSettings::profilePath() const {
    return m_store.value(QString::fromUtf8(kKeyProfilePath), QString()).toString();
}

void AppSettings::setProfilePath(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyProfilePath), value);
    emit profileChanged();
    emit changed();
}

QString AppSettings::profileName() const {
    const QString stored = m_store.value(QString::fromUtf8(kKeyProfileName), QString()).toString();
    if (!stored.isEmpty()) {
        return stored;
    }
    const QString path = profilePath();
    if (path.isEmpty()) {
        return QString();
    }
    const int cut = path.lastIndexOf(QLatin1Char('/'));
    const int cutAlt = path.lastIndexOf(QLatin1Char('\\'));
    return path.mid(std::max(cut, cutAlt) + 1);
}

void AppSettings::setProfileName(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyProfileName), value);
    emit profileChanged();
    emit changed();
}

QString AppSettings::profileOrigin() const {
    return m_store.value(QString::fromUtf8(kKeyProfileOrigin), QString()).toString();
}

void AppSettings::setProfileOrigin(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyProfileOrigin), value);
    emit profileChanged();
    emit changed();
}

QString AppSettings::peerAddress() const {
    return m_store.value(QString::fromUtf8(kKeyPeerAddress), QString()).toString();
}

void AppSettings::setPeerAddress(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyPeerAddress), value);
    emit changed();
}

QString AppSettings::connectionState() const {
    return m_store.value(QString::fromUtf8(kKeyConnection), QStringLiteral("offline")).toString();
}

void AppSettings::setConnectionState(const QString& value) {
    m_store.setValue(QString::fromUtf8(kKeyConnection), value);
    emit changed();
}

qint64 AppSettings::lastSyncEpochSecs() const {
    return m_store.value(QStringLiteral("sync/lastCompletedEpochSecs"), 0).toLongLong();
}

void AppSettings::setLastSyncEpochSecs(qint64 epochSecs) {
    if (lastSyncEpochSecs() == epochSecs) return;
    m_store.setValue(QStringLiteral("sync/lastCompletedEpochSecs"), epochSecs);
    emit changed();
}

bool AppSettings::strictLanOnly() const {
    return m_store.value(QStringLiteral("security/strictLanOnly"), true).toBool();
}

void AppSettings::setStrictLanOnly(bool enabled) {
    if (strictLanOnly() == enabled) return;
    m_store.setValue(QStringLiteral("security/strictLanOnly"), enabled);
    emit changed();
}

bool AppSettings::fullUnfilteredSync() const {
    return m_store.value(QStringLiteral("sync/fullUnfilteredSync"), false).toBool();
}

void AppSettings::setFullUnfilteredSync(bool enabled) {
    if (fullUnfilteredSync() == enabled) return;
    m_store.setValue(QStringLiteral("sync/fullUnfilteredSync"), enabled);
    emit changed();
}

QString AppSettings::npmRegistry() const {
    return m_store.value(QStringLiteral("network/npmRegistry"), QString()).toString();
}

void AppSettings::setNpmRegistry(const QString& value) {
    const QString trimmed = value.trimmed();
    if (npmRegistry() == trimmed) return;
    m_store.setValue(QStringLiteral("network/npmRegistry"), trimmed);
    emit changed();
}

void AppSettings::applyAppearance() {
    Theme& theme = Theme::instance();
    theme.setColorPreset(colorPreset());
    theme.setHighContrastMode(highContrastMode());
    theme.apply(themeMode(), motionOverride(), transparencyOverride(), textScale());
}

void AppSettings::clearAll() {
    const QString iniPath = m_store.fileName();
    m_store.clear();
    m_store.sync();
    if (!iniPath.isEmpty()) {
        QFile::remove(iniPath);
    }
}

}  // namespace stsync::desktop
