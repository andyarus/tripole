#pragma once

#include <QJsonObject>
#include <QString>

namespace lab {
// Requires QGuiApplication. Pass {} when there is no earlier comparable run.
// The target must not exist. Throws lab::Error on invalid data or I/O failure.
void writeProtocol(const QString& filename, const QJsonObject& run,
                   const QJsonObject& previous, const QJsonObject& fullWave);
}
