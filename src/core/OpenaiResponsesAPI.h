#pragma once

#include "ApiClient.h"
#include <QSet>
#include <QWebSocket>

namespace MyChatty {

class OpenaiResponsesAPI : public ApiClient {
    Q_OBJECT
public:
    explicit OpenaiResponsesAPI(QObject *parent = nullptr);
    explicit OpenaiResponsesAPI(QNetworkAccessManager *network, QObject *parent = nullptr);

    void send(const ChatRequest &request) override;
    bool supportsPersistentConnection() const override;
    bool steer(const QString &text) override;
    void cancel() override;

private slots:
    void handleEvent(const QString &eventName, const QByteArray &data);
    void handleWebSocketMessage(const QString &message);

private:
    void completeIfNeeded();
    void absorbCompletedResponse(const QJsonObject &response);
    void appendReasoningSnapshot(const QString &text);
    void ensureWebSocket(const QString &apiKey);
    void sendPendingRequest();
    QJsonObject requestEvent(const ChatRequest &request);
    bool completedResponseNeedsToolContinuation(const QJsonObject &response);
    bool sendPendingSteer();
    void failWebSocket(const QString &message);

    ChatResult m_result;
    QString m_pendingError;
    std::unique_ptr<QWebSocket> m_webSocket;
    QJsonObject m_pendingRequestEvent;
    QString m_apiKey;
    QString m_activeResponseId;
    QString m_steeredToolParentId;
    QSet<QString> m_steeredToolCallIds;
    QStringList m_submittedSteers;
    int m_steeredContinuationsPending = 0;
    bool m_steerSent = false;
    bool m_steeringSupported = false;
    bool m_requestActive = false;
    bool m_done = false;
};

} // namespace MyChatty
