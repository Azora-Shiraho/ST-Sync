#pragma once

#include <QHostAddress>
#include <QMap>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>

namespace stsync::desktop {
struct NativeCandidate {
    QString service, host;
    QHostAddress address;
    quint16 port{0};
};

// Bounded RFC 6762 IPv4 discovery on active interfaces, with an ephemeral-port
// fallback. DNS only supplies connection hints, never fingerprint or authority.
class NativeDiscovery : public QObject {
    Q_OBJECT
public:
    explicit NativeDiscovery(QObject* parent = nullptr);
    bool start();
    void stop();
    bool running() const { return m_timer.isActive(); }
    QList<NativeCandidate> candidates() const;
    quint16 query_id() const { return m_id; }
    // Same bounded ingress for socket reception and dedicated fixture tests.
    bool accept_response(const QByteArray& packet, quint16 source_port);
signals:
    void changed();
    void finished();
private:
    struct Record {
        QString name, target;
        QHostAddress address;
        quint16 type{0}, port{0};
        qint64 expires{0};
    };
    void query();
    void expire();
    QUdpSocket m_socket;
    QTimer m_timer;
    QMap<QString, Record> m_records;
    quint16 m_id;
    int m_queries{0};
};
}  // namespace stsync::desktop
