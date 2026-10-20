#include "runtime/tavern_card.hpp"

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include <algorithm>
#include <initializer_list>
#include <optional>

namespace stsync::desktop {
namespace {

bool has_fields(const QJsonObject& object, std::initializer_list<const char*> fields) {
    return std::all_of(fields.begin(), fields.end(), [&object](const char* field) {
        return object.contains(QLatin1String(field));
    });
}

bool valid_card(const QJsonObject& card) {
    const QString spec = card.value(QStringLiteral("spec")).toString();
    if (spec == QLatin1String("chara_card_v3")) {
        const QJsonValue version_value = card.value(QStringLiteral("spec_version"));
        bool converted = false;
        const double version = version_value.isString()
                                   ? version_value.toString().toDouble(&converted)
                                   : version_value.toDouble(-1.0);
        if (version_value.isDouble()) converted = true;
        return converted && version >= 3.0 && version < 4.0 &&
               card.value(QStringLiteral("data")).isObject();
    }
    if (spec == QLatin1String("chara_card_v2")) {
        if (card.value(QStringLiteral("spec_version")).toString() != QLatin1String("2.0")) {
            return false;
        }
        const QJsonValue data_value = card.value(QStringLiteral("data"));
        if (!data_value.isObject()) return false;
        const QJsonObject data = data_value.toObject();
        if (!has_fields(data, {"name", "description", "personality", "scenario",
                               "first_mes", "mes_example", "creator_notes",
                               "system_prompt", "post_history_instructions",
                               "alternate_greetings", "tags", "creator",
                               "character_version", "extensions"}) ||
            !data.value(QStringLiteral("alternate_greetings")).isArray() ||
            !data.value(QStringLiteral("tags")).isArray() ||
            !data.value(QStringLiteral("extensions")).isObject()) {
            return false;
        }
        const QJsonValue book_value = data.value(QStringLiteral("character_book"));
        if (book_value.isUndefined() || book_value.isNull()) return true;
        if (!book_value.isObject()) return false;
        const QJsonObject book = book_value.toObject();
        return has_fields(book, {"extensions", "entries"}) &&
               book.value(QStringLiteral("extensions")).isObject() &&
               book.value(QStringLiteral("entries")).isArray();
    }
    return has_fields(card, {"name", "description", "personality", "scenario",
                             "first_mes", "mes_example"});
}

quint32 update_crc32(quint32 crc, const QByteArray& bytes) {
    for (const char value : bytes) {
        crc ^= static_cast<quint8>(value);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0u ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    return crc;
}

bool read_chunk(QFile& file, const QByteArray& type, quint32 length,
                QByteArray* captured_data) {
    constexpr qint64 kChunkBufferBytes = 1 << 16;
    quint32 crc = update_crc32(0xffffffffu, type);
    if (captured_data != nullptr) captured_data->clear();
    quint64 remaining = length;
    while (remaining > 0) {
        const qint64 chunk_size = static_cast<qint64>(
            std::min<quint64>(remaining, static_cast<quint64>(kChunkBufferBytes)));
        const QByteArray bytes = file.read(chunk_size);
        if (bytes.size() != chunk_size) return false;
        crc = update_crc32(crc, bytes);
        if (captured_data != nullptr) captured_data->append(bytes);
        remaining -= static_cast<quint64>(bytes.size());
    }
    const QByteArray checksum = file.read(4);
    if (checksum.size() != 4) return false;
    const auto byte = [&checksum](int index) {
        return static_cast<quint32>(static_cast<unsigned char>(checksum.at(index)));
    };
    const quint32 expected = (byte(0) << 24) | (byte(1) << 16) |
                             (byte(2) << 8) | byte(3);
    return (crc ^ 0xffffffffu) == expected;
}

std::optional<QJsonObject> decode_card(const QByteArray& text_chunk) {
    const qsizetype separator = text_chunk.indexOf('\0');
    if (separator <= 0) return std::nullopt;
    const QByteArray decoded = QByteArray::fromBase64(text_chunk.mid(separator + 1));
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(decoded, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
    return document.object();
}

}  // namespace

bool is_supported_tavern_character_card_png(const QString& path) {
    QFile file(path);
    constexpr qint64 kMaxPngBytes = 256LL * 1024 * 1024;
    constexpr quint32 kMaxTextChunkBytes = 32u * 1024u * 1024u;
    if (!file.open(QIODevice::ReadOnly) || file.size() < 8 || file.size() > kMaxPngBytes) {
        return false;
    }
    if (file.read(8) != QByteArray::fromHex("89504e470d0a1a0a")) return false;

    std::optional<QJsonObject> chara_card;
    std::optional<QJsonObject> ccv3_card;
    bool saw_chara = false;
    bool saw_ccv3 = false;
    bool first_chunk = true;
    bool valid_ihdr = false;
    bool valid_iend = false;
    while (file.pos() + 12 <= file.size()) {
        const QByteArray header = file.read(8);
        if (header.size() != 8) return false;
        const auto byte = [&header](int index) {
            return static_cast<quint32>(static_cast<unsigned char>(header.at(index)));
        };
        const quint32 length = (byte(0) << 24) | (byte(1) << 16) | (byte(2) << 8) | byte(3);
        const QByteArray type = header.mid(4, 4);
        if (first_chunk) {
            if (type != QByteArrayLiteral("IHDR") || length != 13) return false;
            valid_ihdr = true;
            first_chunk = false;
        } else if (type == QByteArrayLiteral("IHDR")) {
            return false;
        }
        if (type == QByteArrayLiteral("IEND") && length != 0) return false;
        if (length > static_cast<quint64>(file.size() - file.pos() - 4)) return false;
        QByteArray data;
        if (type == QByteArrayLiteral("tEXt")) {
            if (length > kMaxTextChunkBytes) return false;
            if (!read_chunk(file, type, length, &data)) return false;
            const qsizetype separator = data.indexOf('\0');
            if (separator > 0) {
                const QByteArray keyword = data.left(separator).toLower();
                if (keyword == QByteArrayLiteral("chara") && !saw_chara) {
                    saw_chara = true;
                    chara_card = decode_card(data);
                } else if (keyword == QByteArrayLiteral("ccv3") && !saw_ccv3) {
                    saw_ccv3 = true;
                    ccv3_card = decode_card(data);
                }
            }
        } else if (!read_chunk(file, type, length, nullptr)) {
            return false;
        }
        if (type == QByteArrayLiteral("IEND")) {
            valid_iend = true;
            break;
        }
    }
    if (!valid_ihdr || !valid_iend) return false;
    if (saw_ccv3) return ccv3_card.has_value() && valid_card(*ccv3_card);
    return saw_chara && chara_card.has_value() && valid_card(*chara_card);
}

}  // namespace stsync::desktop
