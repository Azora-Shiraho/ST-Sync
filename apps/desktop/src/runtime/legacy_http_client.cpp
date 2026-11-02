#include "runtime/legacy_http_client.hpp"
#include "runtime/verification_policy.hpp"

#include <cmath>
#include <set>
#include <QDir>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>
#include <QUrlQuery>

#include "stsync/core/relative_path.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {

Manifest parse_legacy_manifest(const QByteArray& body, const std::string& mapping_id,
                               const LegacyLimits& limits) {
    Manifest manifest;
    manifest.mapping_id = mapping_id;
    std::set<std::string> seen;
    const auto reject = [&manifest](const char* error) { manifest.errors.emplace_back(error); };
    if (body.size() > limits.response_bytes) {
        reject("兼容清单超过容量限制");
        return manifest;
    }
    for (const auto& line : body.split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        if (manifest.entries.size() >= limits.manifest_entries) {
            manifest.truncated = true;
            reject("兼容清单超过条目限制");
            break;
        }
        QJsonParseError parse_error;
        const auto document = QJsonDocument::fromJson(line, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
            reject("兼容清单包含非法 JSON");
            break;
        }
        const auto object = document.object();
        const auto path = object.value(QStringLiteral("p"));
        const auto bytes = object.value(QStringLiteral("s"));
        const auto hash = object.value(QStringLiteral("h"));
        const auto mtime = object.value(QStringLiteral("m"));
        const double size = bytes.toDouble(-1);
        const double milliseconds = mtime.toDouble(-1);
        ManifestEntry entry;
        entry.path = path.toString().toStdString();
        entry.digest = hash.toString().toStdString();
        const auto validation = core::normalize_relative_path(entry.path, core::PathRules::windows());
        const bool numeric = bytes.isDouble() && mtime.isDouble() && std::isfinite(size) &&
            std::isfinite(milliseconds) && size >= 0 && size <= 9007199254740991.0 &&
            std::floor(size) == size && milliseconds >= 0 && milliseconds <= 9007199254740.0;
        if (!path.isString() || !hash.isString() || !validation.ok() ||
            validation.path.value != entry.path || !numeric ||
            !core::ContentDigest::from_hex(entry.digest).valid() ||
            !seen.insert(core::fold_for_comparison(entry.path, core::PathRules::windows())).second) {
            reject("兼容清单包含非法路径、摘要、数值或重复目标");
            break;
        }
        entry.size_bytes = static_cast<std::uint64_t>(size);
        entry.mtime_ns = static_cast<std::uint64_t>(milliseconds * 1000000.0);
        manifest.total_bytes += entry.size_bytes;
        manifest.entries.push_back(std::move(entry));
    }
    return manifest;
}

LegacyHttpClient::LegacyHttpClient(QUrl base, LegacyLimits limits)
    : m_base(std::move(base)), m_limits(limits) {
    if (!m_base.path().endsWith(QLatin1Char('/'))) m_base.setPath(m_base.path() + QLatin1Char('/'));
}

void LegacyHttpClient::forget_credentials() {
    m_token.clear();
    m_verified = false;
}

bool LegacyHttpClient::authenticated_for(const QUrl& endpoint) const {
    constexpr auto flags = QUrl::NormalizePathSegments | QUrl::StripTrailingSlash;
    return m_verified && endpoint.adjusted(flags) == m_base.adjusted(flags);
}

LegacyHttpClient::Reply LegacyHttpClient::request(const QString& relative, const QByteArray& body,
    const QByteArray& authorization, const std::function<bool()>& cancelled) {
    Reply result;
    if (!verification::network_allowed()) {
        result.error = QStringLiteral("离线自检禁止网络请求。");
        return result;
    }
    if (!m_base.isValid() || m_base.host().isEmpty() || !m_base.userInfo().isEmpty() ||
        m_base.hasQuery() || m_base.hasFragment() ||
        (m_base.scheme() != QStringLiteral("http") && m_base.scheme() != QStringLiteral("https"))) {
        result.error = QStringLiteral("兼容服务地址无效");
        return result;
    }
    if (cancelled && cancelled()) {
        result.error = QStringLiteral("兼容请求已取消");
        return result;
    }
    QNetworkAccessManager manager;
    QNetworkRequest request(m_base.resolved(QUrl(relative)));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Accept", "application/json, application/x-ndjson");
    if (!authorization.isEmpty()) request.setRawHeader("Authorization", authorization);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    auto* reply = body.isEmpty() ? manager.get(request) : manager.post(request, body);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QTimer cancel_poll;
    bool oversized = false;
    bool was_cancelled = false;
    bool timed_out = false;
    const auto consume = [&] {
        const auto chunk = reply->readAll();
        if (chunk.size() > m_limits.response_bytes - result.body.size()) {
            oversized = true;
            reply->abort();
        } else result.body += chunk;
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, consume);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { timed_out = true; reply->abort(); });
    QObject::connect(&cancel_poll, &QTimer::timeout, &loop, [&] {
        if (cancelled && cancelled()) { was_cancelled = true; reply->abort(); }
    });
    timeout.start(m_limits.timeout_ms);
    cancel_poll.start(25);
    if (!reply->isFinished()) loop.exec();
    consume();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.ok = !oversized && !was_cancelled && !timed_out &&
                reply->error() == QNetworkReply::NoError && status == 200;
    if (!result.ok) {
        result.body.clear();
        result.error = oversized ? QStringLiteral("兼容响应超过容量限制")
            : was_cancelled ? QStringLiteral("兼容请求已取消")
            : timed_out ? QStringLiteral("兼容请求超时")
            : status == 401 ? QStringLiteral("兼容服务认证失败")
            : QStringLiteral("兼容请求失败，HTTP %1").arg(status);
    }
    return result;
}

LegacyInspection LegacyHttpClient::inspect(const QString& username, const QByteArray& password,
    const std::string& mapping_id, const std::function<bool()>& cancelled) {
    forget_credentials();
    LegacyInspection report;
    const auto ping = request(QStringLiteral("api/v1/ping"), {}, {}, cancelled);
    const auto identity = QJsonDocument::fromJson(ping.body).object();
    if (!ping.ok || !identity.value("ok").toBool() || identity.value("name") != "stsync-agent" ||
        identity.value("apiVersion").toInt() != 1) {
        report.error = ping.ok ? QStringLiteral("服务身份或兼容版本不支持") : ping.error;
        return report;
    }
    QJsonObject credentials;
    credentials.insert(QStringLiteral("username"), username);
    credentials.insert(QStringLiteral("password"), QString::fromUtf8(password));
    const auto login = request(QStringLiteral("api/v1/login"),
        QJsonDocument(credentials).toJson(QJsonDocument::Compact), {}, cancelled);
    const auto session = QJsonDocument::fromJson(login.body).object();
    const auto token = session.value("token").toString().toUtf8();
    if (!login.ok || !session.value("ok").toBool() || token.isEmpty() || token.size() > 8192) {
        report.error = login.ok ? QStringLiteral("兼容认证结果无效") : login.error;
        return report;
    }
    const auto auth = QByteArray("Bearer ") + token;
    const auto status = request(QStringLiteral("api/v1/status"), {}, auth, cancelled);
    const auto state = QJsonDocument::fromJson(status.body).object();
    if (!status.ok || !state.value("ok").toBool() || state.value("name") != "stsync-agent" ||
        state.value("apiVersion").toInt() != 1 || !state.value("rootExists").toBool()) {
        report.error = status.ok ? QStringLiteral("兼容节点状态或目录无效") : status.error;
        return report;
    }
    const auto listing = request(QStringLiteral("api/v1/manifest"), {}, auth, cancelled);
    if (!listing.ok) { report.error = listing.error; return report; }
    report.manifest = parse_legacy_manifest(listing.body, mapping_id, m_limits);
    if (!report.manifest.ok()) {
        report.error = QString::fromStdString(report.manifest.errors.front());
        return report;
    }
    report.platform = state.value("platform").toString();
    report.reported_root = state.value("root").toString();
    report.capabilities.manifest_read = true;
    report.capabilities.file_read = true;
    report.ok = true;
    m_token = token;
    m_verified = true;
    return report;
}

bool LegacyHttpClient::fetch_verified(const ManifestEntry& entry, const QString& staging_file,
    QString* error, const std::function<bool()>& cancelled,
    const std::function<void(std::uint64_t, std::uint64_t)>& progress) {
    if (error) error->clear();
    const auto fail = [error](const QString& message) { if (error) *error = message; return false; };
    if (!verification::network_allowed()) return fail(QStringLiteral("离线自检禁止网络请求。"));
    if (!m_verified) return fail(QStringLiteral("请先认证并核对节点"));
    const auto path = core::normalize_relative_path(entry.path, core::PathRules::windows());
    if (entry.size_bytes > m_limits.file_bytes || !path.ok() || path.path.value != entry.path ||
        !core::ContentDigest::from_hex(entry.digest).valid()) {
        return fail(QStringLiteral("文件路径或大小不在兼容读取范围内"));
    }
    if (cancelled && cancelled()) return fail(QStringLiteral("接收已取消"));
    QSaveFile output(staging_file);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) return fail(QStringLiteral("无法写入专用暂存文件"));
    QUrl relative(QStringLiteral("api/v1/file"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("p"), QString::fromStdString(entry.path));
    relative.setQuery(query);
    QNetworkAccessManager manager;
    QNetworkRequest request(m_base.resolved(relative));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", QByteArray("Bearer ") + m_token);
    auto* reply = manager.get(request);
    reply->setReadBufferSize(512 * 1024);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QTimer cancel_poll;
    QString failure;
    std::uint64_t received = 0;
    core::Sha256 hash;
    const auto abort = [&](const QString& message) {
        if (!failure.isEmpty()) return;
        failure = message;
        reply->abort();
    };
    const auto consume = [&] {
        while (failure.isEmpty() && reply->bytesAvailable() > 0) {
            if (cancelled && cancelled()) { abort(QStringLiteral("接收已取消")); break; }
            const auto chunk = reply->read(256 * 1024);
            if (chunk.isEmpty()) break;
            const auto count = static_cast<std::uint64_t>(chunk.size());
            if (count > entry.size_bytes - received) {
                abort(QStringLiteral("接收内容超过清单长度"));
                break;
            }
            if (output.write(chunk) != chunk.size()) {
                abort(QStringLiteral("暂存文件写入失败"));
                break;
            }
            hash.update(chunk.constData(), static_cast<std::size_t>(chunk.size()));
            received += count;
            timeout.start(m_limits.timeout_ms);  // idle timeout, not total transfer duration
            if (progress) progress(received, entry.size_bytes);
        }
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, consume);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { abort(QStringLiteral("接收等待数据超时")); });
    QObject::connect(&cancel_poll, &QTimer::timeout, &loop, [&] {
        if (cancelled && cancelled()) abort(QStringLiteral("接收已取消"));
    });
    timeout.start(m_limits.timeout_ms);
    cancel_poll.start(25);
    if (!reply->isFinished()) loop.exec();
    consume();
    if (!failure.isEmpty()) return fail(failure);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || status != 200)
        return fail(QStringLiteral("兼容文件接收失败，HTTP %1").arg(status));
    if (received != entry.size_bytes || core::to_lower_hex(hash.finish()) != entry.digest)
        return fail(QStringLiteral("接收内容的长度或摘要与清单不符"));
    if (cancelled && cancelled()) return fail(QStringLiteral("接收已取消"));
    if (!output.commit()) return fail(QStringLiteral("暂存文件原子保存失败"));
    return true;
}

}  // namespace stsync::desktop
