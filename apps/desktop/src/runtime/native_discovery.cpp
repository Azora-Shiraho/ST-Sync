#include "runtime/native_discovery.hpp"
#include "runtime/verification_policy.hpp"

#include <QDateTime>
#include <QNetworkProxy>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <QStringDecoder>
#include <QtEndian>
#include <algorithm>

namespace stsync::desktop {
namespace {
constexpr auto service_name = "_stsync._tcp.local";
quint16 u16(const QByteArray& packet, qsizetype offset) {
    return qFromBigEndian<quint16>(packet.constData() + offset);
}
bool name(const QByteArray& packet, qsizetype& offset, QString* result) {
    qsizetype cursor = offset;
    bool jumped = false;
    QByteArray full;
    for (int hops = 0; hops < 128; ++hops) {
        if (cursor >= packet.size()) return false;
        const auto length = static_cast<quint8>(packet[cursor++]);
        if ((length & 0xc0) == 0xc0) {
            if (cursor >= packet.size()) return false;
            const auto pointer = ((length & 0x3f) << 8) | static_cast<quint8>(packet[cursor++]);
            if (!jumped) offset = cursor;
            if (pointer >= cursor - 2) return false;
            cursor = pointer;
            jumped = true;
        } else {
            if (length > 63 || cursor + length > packet.size()) return false;
            if (length == 0) {
                if (!jumped) offset = cursor;
                QStringDecoder decoder(QStringDecoder::Utf8);
                const QString decoded = decoder(full);
                *result = decoded.toLower();
                return !decoder.hasError();
            }
            if (!full.isEmpty()) full += '.';
            full += packet.mid(cursor, length);
            if (full.size() > 253) return false;
            cursor += length;
        }
    }
    return false;
}
void append16(QByteArray& packet, quint16 value) {
    packet.append(static_cast<char>(value >> 8));
    packet.append(static_cast<char>(value & 255));
}
}

NativeDiscovery::NativeDiscovery(QObject* parent) : QObject(parent),
    m_id(static_cast<quint16>(QRandomGenerator::global()->bounded(1, 65536))) {
    m_socket.setProxy(QNetworkProxy::NoProxy);
    connect(&m_socket, &QUdpSocket::readyRead, this, [this] {
        int budget = 64;
        while (m_socket.hasPendingDatagrams() && budget-- > 0) {
            if (m_socket.pendingDatagramSize() > 9000) { m_socket.readDatagram(nullptr, 0); continue; }
            QByteArray packet(static_cast<qsizetype>(m_socket.pendingDatagramSize()), '\0');
            quint16 port = 0;
            const auto size = m_socket.readDatagram(packet.data(), packet.size(), nullptr, &port);
            if (size >= 0) accept_response(packet, port);
        }
    });
    connect(&m_timer, &QTimer::timeout, this, [this] {
        expire();
        if (m_queries < 5) query();
        else {
            stop();
            emit finished();
        }
    });
}

bool NativeDiscovery::start() {
    if (!verification::network_allowed()) return false;
    stop();
    m_records.clear();
    m_queries = 0;
    m_id = static_cast<quint16>(QRandomGenerator::global()->bounded(1, 65536));
    emit changed();
    if (m_socket.bind(QHostAddress::AnyIPv4, 5353, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        m_id = 0;
        for (const auto& interface : QNetworkInterface::allInterfaces()) {
            if (interface.flags().testFlag(QNetworkInterface::IsUp) &&
                interface.flags().testFlag(QNetworkInterface::CanMulticast) &&
                !interface.flags().testFlag(QNetworkInterface::IsLoopBack))
                m_socket.joinMulticastGroup(QHostAddress("224.0.0.251"), interface);
        }
    } else if (!m_socket.bind(QHostAddress::AnyIPv4, 0)) return false;
    m_socket.setSocketOption(QAbstractSocket::MulticastTtlOption, 255);
    query();
    m_timer.start(3000);
    return true;
}

void NativeDiscovery::stop() { m_timer.stop(); m_socket.close(); }

void NativeDiscovery::query() {
    QByteArray packet;
    append16(packet, m_id);
    append16(packet, 0);
    append16(packet, 1);
    packet += QByteArray(6, '\0');
    for (const auto& label : QByteArray(service_name).split('.')) {
        packet.append(static_cast<char>(label.size())); packet += label;
    }
    packet.append('\0');
    append16(packet, 12); append16(packet, 1);
    // A VPN or virtual adapter can own the default multicast route. Query each
    // active IPv4 multicast interface so physical LAN discovery remains usable.
    for (const auto& interface : QNetworkInterface::allInterfaces()) {
        const auto flags = interface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
            !flags.testFlag(QNetworkInterface::CanMulticast) || flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
        bool ipv4 = false;
        for (const auto& entry : interface.addressEntries())
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol) ipv4 = true;
        if (!ipv4) continue;
        m_socket.setMulticastInterface(interface);
        m_socket.writeDatagram(packet, QHostAddress("224.0.0.251"), 5353);
    }
    ++m_queries;
}

bool NativeDiscovery::accept_response(const QByteArray& packet, quint16 source_port) {
    if (source_port != 5353 || packet.size() < 12 || packet.size() > 9000 ||
        u16(packet, 0) != m_id || (u16(packet, 2) & 0xfa0f) != 0x8000) return false;
    const auto questions = u16(packet, 4);
    const auto count = static_cast<int>(u16(packet, 6)) + u16(packet, 8) + u16(packet, 10);
    if (questions > 16 || count > 256) return false;
    qsizetype offset = 12;
    QString ignored;
    for (int i = 0; i < questions; ++i) {
        if (!name(packet, offset, &ignored) || offset + 4 > packet.size()) return false;
        offset += 4;
    }
    QList<Record> parsed;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < count; ++i) {
        Record record;
        if (!name(packet, offset, &record.name) || offset + 10 > packet.size()) return false;
        record.type = u16(packet, offset);
        const auto family = u16(packet, offset + 2) & 0x7fff;
        const auto ttl = qFromBigEndian<quint32>(packet.constData() + offset + 4);
        const auto length = u16(packet, offset + 8);
        offset += 10;
        const auto end = offset + length;
        if (end > packet.size()) return false;
        record.expires = now + static_cast<qint64>(std::min(ttl, 120u)) * 1000;
        if (family == 1 && record.type == 12) {
            if (!name(packet, offset, &record.target) || offset != end) return false;
        } else if (family == 1 && record.type == 33) {
            if (length < 7) return false;
            record.port = u16(packet, offset + 4);
            offset += 6;
            if (!name(packet, offset, &record.target) || offset != end) return false;
        } else if (family == 1 && record.type == 1 && length == 4) {
            record.address = QHostAddress(qFromBigEndian<quint32>(packet.constData() + offset));
        } else if (family == 1 && record.type == 28 && length == 16) {
            Q_IPV6ADDR address{};
            std::copy_n(reinterpret_cast<const quint8*>(packet.constData() + offset), 16, address.c);
            record.address = QHostAddress(address);
        } else { offset = end; continue; }
        parsed.append(record);
        offset = end;
    }
    if (offset != packet.size()) return false;
    expire();
    for (const auto& record : parsed) {
        const auto key = record.name + '/' + QString::number(record.type) + '/' + record.target + '/' +
            record.address.toString() + '/' + QString::number(record.port);
        if (record.expires <= now) m_records.remove(key);
        else if (m_records.size() < 256 || m_records.contains(key)) m_records.insert(key, record);
    }
    emit changed();
    return true;
}

void NativeDiscovery::expire() {
    const auto now = QDateTime::currentMSecsSinceEpoch();
    bool changed_records = false;
    for (auto it = m_records.begin(); it != m_records.end();) {
        if (it->expires <= now) { it = m_records.erase(it); changed_records = true; }
        else ++it;
    }
    if (changed_records) emit changed();
}

QList<NativeCandidate> NativeDiscovery::candidates() const {
    QList<NativeCandidate> result;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& pointer : m_records) {
        if (pointer.type != 12 || pointer.name != service_name || pointer.expires <= now ||
            !pointer.target.endsWith(QStringLiteral("._stsync._tcp.local"))) continue;
        for (const auto& service : m_records) {
            if (service.type != 33 || service.name != pointer.target || service.port == 0 || service.expires <= now) continue;
            for (const auto& address : m_records) {
                if ((address.type != 1 && address.type != 28) || address.name != service.target ||
                    address.expires <= now || address.address.isNull() || address.address.isMulticast() ||
                    address.address == QHostAddress::AnyIPv4 || address.address == QHostAddress::AnyIPv6 ||
                    address.address.isLoopback() || address.address.isLinkLocal()) continue;
                result.append({pointer.target, service.target, address.address, service.port});
            }
        }
    }
    return result;
}
}  // namespace stsync::desktop
