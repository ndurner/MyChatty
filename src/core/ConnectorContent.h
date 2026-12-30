#pragma once
#include <QJsonObject>
#include <QByteArray>

namespace MyChatty::ConnectorContent {
constexpr int MaxBytes = 8 * 1024 * 1024;
QJsonObject extract(const QByteArray &bytes, QString mime, const QString &filename = {});
QJsonObject mcpResult(const QJsonObject &result);
}
