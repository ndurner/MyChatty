#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>

class QOAuth2AuthorizationCodeFlow;

namespace MyChatty {

// One account, one operation at a time. Never put credentials into ChatRequest or QML.
class Microsoft365 final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString tenantId READ tenantId NOTIFY changed)
    Q_PROPERTY(QString clientId READ clientId NOTIFY changed)
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
public:
    explicit Microsoft365(QNetworkAccessManager *network = nullptr);
    QString tenantId() const { return m_tenant; }
    QString clientId() const { return m_client; }
    bool connected() const { return m_connected; }
    bool busy() const { return !m_tool.isEmpty(); }
    QString status() const { return m_status; }

    Q_INVOKABLE void signIn(const QString &tenant, const QString &client);
    Q_INVOKABLE void checkConnection();
    Q_INVOKABLE void disconnectAccount();
    Q_INVOKABLE void cancel();

    std::function<QString(const QString &, const QString &)> accessIssue;
    std::function<QJsonObject()> registration;
    Q_INVOKABLE QString restriction() const;
    using Completion = std::function<void(const QJsonObject &)>;
    void execute(const QString &tool, const QJsonObject &args, Completion done);

signals:
    void changed();

private:
    QByteArray account() const;
    void authorize(bool interactive);
    void renewAccess(const QUrl &url, const QStringList &scopes);
    void finishAuthorization(const QString &access, const QByteArray &refresh,
                             const QDateTime &expiration, const QSet<QByteArray> &granted);
    void fetch();
    QStringList requestedScopes() const;
    bool permitted() const;
    void monitor(QNetworkReply *reply, bool checkDraft, bool redirected);
    void resetOperation();
    void finish(const QJsonObject &result);
    void fail(const QString &error);

    QNetworkAccessManager *m_network;
    QPointer<QNetworkReply> m_reply;
    QOAuth2AuthorizationCodeFlow *m_flow = nullptr;
    QTimer m_timeout;
    QString m_tenant;
    QString m_client;
    QString m_status;
    QString m_token;
    QDateTime m_expiration;
    bool m_connected = false;
    QStringList m_consent, m_requested;
    bool m_checkedDraft = false;
    bool m_retried = false;
    QString m_tool;
    QJsonObject m_args;
    Completion m_done;
};

} // namespace MyChatty
