#pragma once
#include "ConnectorAuth.h"
#include "McpSession.h"
#include <QJsonArray>
#include <QVariantList>

namespace MyChatty {
class SettingsStore;

class ConnectorHub : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap source READ source NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString preview READ preview NOTIFY changed)
    Q_PROPERTY(QString summary READ summary NOTIFY changed)
    Q_PROPERTY(QString confirmation READ confirmation NOTIFY changed)
    Q_PROPERTY(QString authServer READ authServer NOTIFY changed)
    Q_PROPERTY(QString signInDetails READ signInDetails NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY changed)
    Q_PROPERTY(bool gateway READ gateway NOTIFY changed)
    Q_PROPERTY(QString configuration READ configuration NOTIFY changed)
    Q_PROPERTY(QString microsoftAccess READ microsoftAccess NOTIFY changed)
    Q_PROPERTY(QString microsoftName READ microsoftName NOTIFY changed)
    Q_PROPERTY(QVariantMap registration READ registration NOTIFY changed)
public:
    explicit ConnectorHub(SettingsStore *settings, QObject *parent = nullptr);
    QVariantMap source() const;
    QString status() const { return m_status; }
    QString preview() const { return m_preview; }
    QString confirmation() const { return m_confirmation; }
    QString authServer() const { return m_authServer; }
    QString signInDetails() const { return m_auth && !m_confirmation.isEmpty() ? m_auth->signInDetails() : QString{}; }
    QString summary() const;
    bool busy() const { return m_auth || m_fetch; }
    QVariantList rows() const;
    bool gateway() const;
    QString configuration() const;
    QJsonObject microsoftEntry() const;
    QString microsoftAccess() const;
    QString microsoftName() const;
    QVariantMap registration() const;
    QString microsoftIssue(const QString &tenant, const QString &client) const;
    QList<QJsonObject> tools() const;
    struct ToolApproval {
        QString label;
        McpSession::Approval mode = McpSession::Approval::Confirm;
        QPointer<McpSession> session;
        bool manualOnly() const { return mode != McpSession::Approval::Chat; }
    };
    ToolApproval toolApproval(const QString &alias) const;
    void execute(const QString &alias, const QJsonObject &args, McpSession::Completion done);
    void cancelCall();

    Q_INVOKABLE void bootstrap(QString url, QString issuer, QString client, QString scope);
    Q_INVOKABLE void importBootstrap(QUrl file);
    Q_INVOKABLE void apply(bool configureProvider);
    Q_INVOKABLE void signIn();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void confirm();
    Q_INVOKABLE void add(QString name, QString url, QString client);
    Q_INVOKABLE void importServers(QUrl file);
    Q_INVOKABLE void exportServers(QUrl file);
    Q_INVOKABLE void configure(QString name);
    Q_INVOKABLE void remove(QString name);
    Q_INVOKABLE void start(QString name);
    Q_INVOKABLE void disconnectServer(QString name);
    Q_INVOKABLE QString details(QString name) const;

    static QJsonObject parseBootstrap(QJsonObject input, QString &error);
    static QJsonObject parseServers(QJsonObject input, QString &error);
signals:
    void changed();

private:
    friend class ConnectorHubTestAccess;
    void setStatus(QString message);
    void fetch(Grant grant);
    void stage(QJsonObject doc);
    bool save(QJsonObject state);
    void authorize(std::function<void(Grant)> done);
    void merge(QJsonObject servers);
    QJsonObject entry(QString name) const;
    QString issue(QString name) const;
    bool expired() const;
    void authenticateServer(QString name, QString challenge);
    void selectMicrosoft(QJsonObject &state) const;
    void setGateway(Grant grant);
    void maintain();
    void refreshManaged();
    void acceptUpdate(QJsonObject doc);
    bool sharedSignIn() const;
    void renewServer(QString name);
    void rememberSession(const QString &name);
    void restoreSessions();
    void stopSession(QString name);
    void openSession(QString name, bool restart);
    void scheduleRestart(QString name);
    bool m_background = false;
    QDateTime m_recheck, m_gatewayRenewal;
    QMap<QString,Grant> m_serverGrants;
    QMap<QString,QString> m_connectionErrors;
    QMap<QString,QDateTime> m_restarted;
    QSet<QString> m_restartPending;
    QSet<QString> m_restorePending;
    QMap<QString,QPointer<ConnectorAuth>> m_renewing;
    SettingsStore *m_settings;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_fetch;
    ConnectorAuth *m_auth = nullptr;
    QString m_preview, m_status, m_confirmation, m_authServer;
    QJsonObject m_state, m_pending, m_source;
    QByteArray m_etag;
    Grant m_grant;
    QMap<QString, McpSession *> m_sessions;
    QPointer<McpSession> m_call;
    QTimer m_expiry;
};
}
