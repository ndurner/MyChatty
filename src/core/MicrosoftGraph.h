#pragma once
#include <QJsonObject>
#include <QStringList>
#include <QUrl>

namespace MyChatty::MicrosoftGraph {
struct Request {
    QUrl url;
    QByteArray method = "GET";
    QJsonObject body;
    bool download = false;
};
QStringList scopes(const QJsonObject &registration);
bool allowed(const QString &tool, const QJsonObject &args, const QJsonObject &registration);
QList<QJsonObject> tools(const QJsonObject &registration = {});
QString description(const QString &tool);
bool isTool(const QString &name);
bool writes(const QString &name);
bool draftMatches(const QString &tool, const QJsonObject &args, const QJsonObject &draft);
Request request(const QString &name, const QJsonObject &args);
QUrl requestUrl(const QString &name, const QJsonObject &args);
QJsonObject result(const QString &name, const QJsonObject &response, int limit);
}
