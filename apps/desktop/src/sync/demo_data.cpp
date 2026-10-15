#include "sync/demo_data.hpp"

#include <QRandomGenerator>
#include <QDateTime>

#include <cstddef>
#include <string>

#include "stsync/core/sha256.hpp"

using stsync::core::ChangeKind;
using stsync::core::DecisionChoice;
using stsync::core::SyncAction;
using stsync::core::SyncDirection;

namespace stsync::desktop::demo {
namespace {

const QStringList& roots() {
    static const QStringList values{
        QStringLiteral("data/default-user/characters/"),
        QStringLiteral("data/default-user/chats/"),
        QStringLiteral("data/default-user/worlds/"),
        QStringLiteral("data/default-user/groups/"),
        QStringLiteral("data/default-user/backgrounds/"),
        QStringLiteral("data/default-user/User Avatars/"),
        QStringLiteral("extensions/third-party/"),
        QStringLiteral("public/scripts/extensions/"),
        QStringLiteral("data/default-user/settings.json"),
        QStringLiteral("data/default-user/Quick Replies/"),
    };
    return values;
}

const QStringList& stems() {
    static const QStringList values{
        QStringLiteral("白鹭与旧书店"),
        QStringLiteral("深夜列车"),
        QStringLiteral("雾港纪事"),
        QStringLiteral("角色卡-长名字测试-第二版"),
        QStringLiteral("🌙 夜间对话"),
        QStringLiteral("🍜 食堂日常"),
        QStringLiteral("设定集·第一卷·增补"),
        QStringLiteral("存档-2026-10-14"),
        QStringLiteral("中文长路径验证用目录"),
        QStringLiteral("emoji-🎭-mixed"),
        QStringLiteral("session-01"),
        QStringLiteral("批量裁决样例"),
    };
    return values;
}

const QStringList& deepTail() {
    static const QStringList values{
        QStringLiteral("第一卷/第二章/详细设定/补充材料/读者注释/修订记录（含批注）.json"),
        QStringLiteral("附录/术语表/跨版本对照/2026-10 修订/最终版.md"),
        QStringLiteral("备份/归档/历史记录/已合并/待复核/差异说明.txt"),
        QStringLiteral("插件配置/作用域/全局/覆盖记录/最近一次更新说明.md"),
    };
    return values;
}

const QStringList& suffixes() {
    static const QStringList values{
        QStringLiteral(".png"), QStringLiteral(".json"), QStringLiteral(".jsonl"),
        QStringLiteral(".md"),   QStringLiteral(".webp"), QStringLiteral(".yaml"),
    };
    return values;
}

// A believable preview digest: a real SHA-256 over deterministic content, so
// the detail panel never shows an all-zero placeholder that looks like a bug.
QString makeDigest(const QString& seedText) {
    const QByteArray bytes = seedText.toUtf8();
    const std::string hex = stsync::core::sha256_hex(bytes.constData(),
                                                     static_cast<std::size_t>(bytes.size()));
    return QStringLiteral("sha256:") + QString::fromStdString(hex);
}

DiffRecord makeConflict(QRandomGenerator& rng, const QString& path, int kind) {
    DiffRecord record;
    record.path = path;
    if (kind == 0) {
        record.action = SyncAction::kConflictContent;
    } else if (kind == 1) {
        record.action = SyncAction::kConflictSameName;
        record.localChange = ChangeKind::kAdded;
        record.remoteChange = ChangeKind::kAdded;
    } else {
        record.action = SyncAction::kConflictDeleteModify;
    }
    record.direction = SyncDirection::kBoth;
    record.requiresDecision = true;
    record.decision = DecisionChoice::kUnresolved;
    record.localSize = rng.bounded(400, 900000);
    record.remoteSize = rng.bounded(400, 900000);
    record.reasonCode = QStringLiteral("conflict/sample");
    record.note = QStringLiteral("模拟冲突：两端都有变化，裁决前不执行写入");
    return record;
}

}  // namespace

QVector<DiffRecord> makeRecords(int count, quint32 seed) {
    QVector<DiffRecord> records;
    if (count <= 0) {
        return records;
    }
    records.reserve(count);
    QRandomGenerator rng(seed);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    for (int i = 0; i < count; ++i) {
        const QString root = roots().at(rng.bounded(roots().size()));
        QString path;
        if (root.endsWith(QLatin1String(".json"))) {
            path = root;
        } else {
            const int shape = rng.bounded(10);
            if (shape < 2) {
                // Long Chinese path with several directory levels.
                path = root + stems().at(rng.bounded(stems().size())) + QLatin1Char('/') +
                       deepTail().at(rng.bounded(deepTail().size()));
            } else {
                path = root + stems().at(rng.bounded(stems().size())) + QLatin1Char('/') +
                       stems().at(rng.bounded(stems().size())) + QStringLiteral("-%1")
                           .arg(rng.bounded(1000, 9999)) +
                       suffixes().at(rng.bounded(suffixes().size()));
            }
        }

        const int roll = rng.bounded(100);
        DiffRecord record;
        if (roll < 28) {
            record.action = SyncAction::kConfirmIdentical;
            record.direction = SyncDirection::kNone;
            record.executable = false;
            record.localChange = ChangeKind::kUnchanged;
            record.remoteChange = ChangeKind::kUnchanged;
            record.localSize = rng.bounded(200, 4000000);
            record.remoteSize = record.localSize;
        } else if (roll < 46) {
            record.action = SyncAction::kCopyLocalToRemote;
            record.direction = SyncDirection::kToRemote;
            record.executable = true;
            record.localChange = ChangeKind::kAdded;
            record.remoteChange = ChangeKind::kUnknown;
            record.localSize = rng.bounded(200, 4000000);
            record.remoteSize = -1;
        } else if (roll < 62) {
            record.action = SyncAction::kCopyRemoteToLocal;
            record.direction = SyncDirection::kToLocal;
            record.executable = true;
            record.localChange = ChangeKind::kUnknown;
            record.remoteChange = ChangeKind::kAdded;
            record.localSize = -1;
            record.remoteSize = rng.bounded(200, 4000000);
        } else if (roll < 70) {
            record.action = SyncAction::kPropagateDeleteToRemote;
            record.direction = SyncDirection::kToRemote;
            record.executable = true;
            record.localChange = ChangeKind::kDeleted;
            record.remoteChange = ChangeKind::kUnknown;
            record.localSize = -1;
            record.remoteSize = rng.bounded(200, 900000);
        } else if (roll < 76) {
            record.action = SyncAction::kPropagateDeleteToLocal;
            record.direction = SyncDirection::kToLocal;
            record.executable = true;
            record.localChange = ChangeKind::kUnknown;
            record.remoteChange = ChangeKind::kDeleted;
            record.localSize = rng.bounded(200, 900000);
            record.remoteSize = -1;
        } else if (roll < 82) {
            record.action = SyncAction::kConfirmDeletion;
            record.direction = SyncDirection::kNone;
            record.localChange = ChangeKind::kDeleted;
            record.remoteChange = ChangeKind::kDeleted;
            record.localSize = -1;
            record.remoteSize = -1;
        } else if (roll < 94) {
            record = makeConflict(rng, path, rng.bounded(3));
        } else {
            record.action = SyncAction::kNone;
            record.direction = SyncDirection::kNone;
            record.localChange = ChangeKind::kUnknown;
            record.remoteChange = ChangeKind::kUnknown;
            record.localSize = -1;
            record.remoteSize = -1;
            record.note = QStringLiteral("模拟未处理项");
        }

        record.path = path;
        record.localMtimeMs = now - static_cast<qint64>(rng.bounded(1, 86400 * 90)) * 1000;
        record.remoteMtimeMs = record.remoteSize < 0
                                   ? 0
                                   : now - static_cast<qint64>(rng.bounded(1, 86400 * 90)) * 1000;
        if (record.localSize >= 0) {
            record.localDigest = makeDigest(QStringLiteral("local|%1|%2").arg(path).arg(i));
        }
        if (record.remoteSize >= 0) {
            record.remoteDigest =
                makeDigest(QStringLiteral("remote|%1|%2|%3").arg(path).arg(i).arg(record.localDigest));
        }
        record.needsRecheck = rng.bounded(100) < 3;
        records.append(record);
    }
    return records;
}

QStringList makeLogLines(int count, quint32 seed) {
    QStringList lines;
    if (count <= 0) {
        return lines;
    }
    lines.reserve(count);
    QRandomGenerator rng(seed);
    QDateTime stamp = QDateTime::currentDateTime().addSecs(-count * 3);

    static const QStringList levels{QStringLiteral("信息"), QStringLiteral("警告"),
                                    QStringLiteral("错误")};
    static const QStringList sources{QStringLiteral("任务"), QStringLiteral("连接"),
                                     QStringLiteral("同步"), QStringLiteral("界面")};
    static const QStringList messages{
        QStringLiteral("扫描进度 %1/32000，列表与选择状态保持不变"),
        QStringLiteral("待裁决冲突 %1 项，执行前重新核验两端状态"),
        QStringLiteral("写入暂存目录：%1"),
        QStringLiteral("打开目录失败：访问被拒绝（%1）"),
        QStringLiteral("哈希校验失败，保留原文件并进入待重试：%1"),
        QStringLiteral("连接中断，已落盘内容等待确认：%1"),
        QStringLiteral("任务取消，清理自己创建的进程树：%1"),
        QStringLiteral("界面缩放调整完成，行高与间距按文字大小重算"),
    };

    for (int i = 0; i < count; ++i) {
        stamp = stamp.addSecs(rng.bounded(1, 5));
        const int level = rng.bounded(100) < 8 ? 2 : (rng.bounded(100) < 30 ? 1 : 0);
        const QString message =
            messages.at(rng.bounded(messages.size()))
                .arg(QStringLiteral("data/default-user/characters/%1/%2.png")
                         .arg(stems().at(rng.bounded(stems().size())))
                         .arg(rng.bounded(1000, 9999)));
        lines.append(QStringLiteral("[%1] [%2] [%3] %4")
                         .arg(stamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")),
                              levels.at(level), sources.at(rng.bounded(sources.size())), message));
    }
    return lines;
}

}  // namespace stsync::desktop::demo