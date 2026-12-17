#include "folderconfig.h"

#include "folderindex.h"
#include "protocol.h"
#include "versionvector.h"

#include <QJsonArray>

namespace FolderSync {

namespace {

QString typeName(FolderType t)
{
    switch (t) {
    case FolderType::SendOnly:
        return QStringLiteral("send");
    case FolderType::ReceiveOnly:
        return QStringLiteral("receive");
    case FolderType::SendReceive:
        break;
    }
    return QStringLiteral("both");
}

} // namespace

QString cleanLabel(const QString &label)
{
    return Protocol::cleanNick(label).trimmed().left(MaxLabelLength);
}

QJsonObject Folder::toJson() const
{
    return {{"id", id},
            {"label", label},
            {"root", root},
            {"type", typeName(type)},
            {"devices", QJsonArray::fromStringList(devices)},
            {"paused", paused}};
}

std::optional<Folder> Folder::fromJson(const QJsonObject &o)
{
    Folder f;
    f.id = o.value("id").toString();
    f.label = cleanLabel(o.value("label").toString());
    f.root = o.value("root").toString();
    const QString type = o.value("type").toString();
    f.type = type == "send" ? FolderType::SendOnly : type == "receive" ? FolderType::ReceiveOnly : FolderType::SendReceive;
    f.paused = o.value("paused").toBool();
    for (const QJsonValue &v : o.value("devices").toArray()) {
        const QString d = v.toString();
        if (!d.isEmpty() && d.size() <= MaxDeviceIdLength && !f.devices.contains(d) && f.devices.size() < MaxFolderDevices)
            f.devices << d;
    }
    if (!Index::isFolderId(f.id) || f.root.isEmpty())
        return std::nullopt;
    return f;
}

} // namespace FolderSync
