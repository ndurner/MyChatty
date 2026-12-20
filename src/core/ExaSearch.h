#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>

namespace MyChatty {

// One short-lived MCP session per search. Destroying it cancels any in-flight request.
class ExaSearch final : public QObject {
    Q_OBJECT
public:
    explicit ExaSearch(QNetworkAccessManager *network) : m_network(network) {}
    ~ExaSearch() override;
    void start(const QString &query, const QString &key);
    static QJsonObject parseResponse(const QByteArray &body, int id);
    static QJsonObject searchRequest(const QString &query);

signals:
    void finished(const QJsonObject &output);

private:
    void post(const QJsonObject &payload);
    QNetworkAccessManager *m_network;
    QPointer<QNetworkReply> m_reply;
    QString m_query;
    QByteArray m_key;
    QByteArray m_session;
    QByteArray m_version;
};

} // namespace MyChatty
