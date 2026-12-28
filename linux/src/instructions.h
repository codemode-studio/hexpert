#pragma once

#include <QHash>
#include <QSet>
#include <QString>

// Shared with the Mac. Sources/HexpertCore/Instructions.swift describes the file format.
namespace Instructions {
enum class File { Assistant, Meeting, Private };
QString render(File file, const QHash<QString, QString> &values = {}, QSet<QString> conditions = {});
}
