#pragma once

#include "ConversationFileStore.h"
#include "ConversationStore.h"
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QUrl>
#include <QVariantMap>

namespace MyChatty {

class ScriptWorker;

// One asynchronous evaluation. Destroying the session cancels the worker
// and discards any queued results, including late fetch requests.
class ScriptSession : public QObject {
    Q_OBJECT
public:
    struct Request {
        int id;
        QUrl url;
        int redirects = 0;
    };

    explicit ScriptSession(QString conversationId);
    ~ScriptSession() override;
    void start(const QString &source, const SharedFolders &folders = {}, const QList<Conversation> &threads = {});
    void resolveThreadAccess(bool approved);
    void cancel();
    void resume(int id, QVariantMap response, QString error = {});
    static bool validUrl(const QUrl &url);

signals:
    void threadAccessRequested(const QString &name, const QString &threadId);
    void fetchRequested(const QList<MyChatty::ScriptSession::Request> &requests);
    void completed(const QJsonObject &output);

private:
    QString m_conversationId;
    QPointer<ScriptWorker> m_worker;
};

} // namespace MyChatty
