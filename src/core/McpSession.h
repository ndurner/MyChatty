#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>
#if QT_CONFIG(process)
#include <QProcess>
#endif

namespace MyChatty {

// One initialized server. Calls are serialized by the chat approval queue.
class McpSession final : public QObject {
    Q_OBJECT
public:
    using Completion = std::function<void(QJsonObject)>;
    explicit McpSession(QJsonObject server, QObject *parent = nullptr);
    ~McpSession() override;
    void start(QString bearer = {});
    void call(const QString &name, const QJsonObject &args, Completion done);
    void cancel();
    void renew(QString token) { m_token = std::move(token); }
    bool ready() const { return m_ready; }
    QMap<QString, QJsonObject> tools() const { return m_tools; }
    QString original(const QString &alias) const { return m_names.value(alias); }
    enum class Approval { Chat, Confirm, TrustFirst, AskSession };
    Approval approval(const QString &alias, bool managed) const;
    void trustTool(const QString &alias) { m_trustedTools.insert(alias); }
    static bool validEndpoint(const QUrl &url);
    static QString validate(const QJsonObject &server);

signals:
    void initialized();
    void sessionLost();
    void failed(QString error);
    void authenticationRequired(QString challenge);

private:
    void initialize();
    void offer(const QString &method, const QString &description, const QString &required = {});
    void list(const QString &cursor = {});
    void request(QString method, QJsonObject params, Completion done);
    void send(QJsonObject message, bool notification = false);
    void handle(const QByteArray &line);
    void readHttp(QNetworkReply *reply, bool finished);
    void stop(QString reason);
    const QJsonObject m_server;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_reply;
#if QT_CONFIG(process)
    QProcess m_process;
#endif
    QTimer m_timeout;
    QByteArray m_buffer, m_session, m_version;
    QString m_token;
    Completion m_done;
    int m_id = 0, m_pages = 0;
    bool m_ready = false, m_stopped = false;
    QMap<QString, QJsonObject> m_tools;
    QMap<QString, QString> m_names, m_methods;
    QMap<QString, bool> m_readOnly;
    QSet<QString> m_trustedTools;
    bool m_hasTools = false;
};
}
