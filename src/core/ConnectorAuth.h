#pragma once
#include <QDateTime>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QTimer>
#include <functional>

namespace MyChatty {

class ConnectorAuth;
using Renewal = std::function<void(ConnectorAuth *)>;
struct Grant {
    QString access, id;
    QDateTime until;
    Renewal renew;
    // Public OAuth binding only. Refresh credentials stay in the OS vault.
    QJsonObject mcpBinding;
    bool valid() const { return !access.isEmpty() && until > QDateTime::currentDateTimeUtc(); }
};

// Short-lived, cancelable authorization transaction. Tokens never cross into QML.
class ConnectorAuth : public QObject {
    Q_OBJECT
public:
    explicit ConnectorAuth(QObject *parent);
    void oidc(QJsonObject config, QUrl destination);
    void mcp(QUrl resource, QJsonObject config, QString challenge);
    void resumeMcp(QUrl endpoint, const QJsonObject &binding);
    void device(QUrl endpoint);
    void proceed();
    QString signInDetails() const;
    void silent() { m_silent = true; }
    static QNetworkRequest request(QUrl url);
    static QByteArray refreshBody(const QString &client, const QByteArray &refresh);
signals:
    void confirm(QString description);
    void progress(QString description);
    void authorized(Grant grant);
    void failed(QString error);
private:
    using Result = std::function<void(QJsonObject,int)>;
    void fetch(QUrl url, Result result, QByteArray body = {}, bool json = false);
    void protectedResource(QUrl metadata, bool fallback);
    void discover(bool oidc);
    QByteArray registrationKey() const;
    QByteArray accountKey() const;
    void refreshOrSignIn();
    void promptSignIn();
    void completeRenewableGrant(Grant grant);
    void browser();
    void poll(int seconds);
    void deviceGrant(QJsonObject data);
    QByteArray deviceKey() const;
    QJsonObject m_config, m_metadata;
    QUrl m_resource, m_issuer, m_destination;
    QString m_client, m_redirect, m_deviceCode;
    QNetworkAccessManager m_network;
    QTimer m_timer;
    QObject *m_handler = nullptr;
    bool m_isMcp = false, m_silent = false;
};
}
