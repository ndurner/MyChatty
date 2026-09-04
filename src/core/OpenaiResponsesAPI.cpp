#include "OpenaiResponsesAPI.h"

#include <QJsonDocument>
#include <QNetworkRequest>

namespace MyChatty {

OpenaiResponsesAPI::OpenaiResponsesAPI(QObject *parent)
    : ApiClient(parent)
{
}

OpenaiResponsesAPI::OpenaiResponsesAPI(QNetworkAccessManager *network, QObject *parent)
    : ApiClient(network, parent)
{
}

void OpenaiResponsesAPI::send(const ChatRequest &request)
{
    if (m_requestActive) {
        emit failed(QStringLiteral("An OpenAI response is already in progress."));
        emit settled();
        return;
    }

    const bool isSteeredToolContinuation = !m_steeredToolParentId.isEmpty();
    m_done = false;
    m_requestActive = true;
    m_result = {};
    m_pendingError.clear();
    m_activeResponseId.clear();
    m_steeringSupported = ModelCatalog::supportsMidTurnSteering(request.model);
    if (!isSteeredToolContinuation) {
        m_submittedSteers.clear();
        m_steeredContinuationsPending = 0;
        m_steerSent = false;
    }

    m_pendingRequestEvent = requestEvent(request);
    ensureWebSocket(request.apiKey);
    sendPendingRequest();
}

bool OpenaiResponsesAPI::supportsPersistentConnection() const
{
    return true;
}

QJsonObject OpenaiResponsesAPI::requestEvent(const ChatRequest &request)
{
    if (m_steeredToolParentId.isEmpty()) {
        return buildOpenaiResponsesWebSocketEvent(request);
    }
    const QJsonObject event = buildOpenaiResponsesToolContinuationEvent(
        request, m_steeredToolParentId, m_steeredToolCallIds.values());
    m_steeredToolParentId.clear();
    m_steeredToolCallIds.clear();
    return event;
}

void OpenaiResponsesAPI::ensureWebSocket(const QString &apiKey)
{
    if (m_webSocket && m_apiKey == apiKey
        && m_webSocket->state() != QAbstractSocket::UnconnectedState
        && m_webSocket->state() != QAbstractSocket::ClosingState) {
        return;
    }

    if (m_webSocket) {
        m_webSocket->disconnect(this);
        m_webSocket->close();
        m_webSocket.reset();
    }
    m_apiKey = apiKey;
    m_webSocket = std::make_unique<QWebSocket>();
    connect(m_webSocket.get(), &QWebSocket::connected,
            this, &OpenaiResponsesAPI::sendPendingRequest);
    connect(m_webSocket.get(), &QWebSocket::textMessageReceived,
            this, &OpenaiResponsesAPI::handleWebSocketMessage);
    connect(m_webSocket.get(), &QWebSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (m_webSocket) {
            failWebSocket(m_webSocket->errorString());
        }
    });
    connect(m_webSocket.get(), &QWebSocket::disconnected, this, [this]() {
        if (m_requestActive && !m_done) {
            failWebSocket(QStringLiteral("OpenAI WebSocket closed before the response finished."));
        }
    });

    QNetworkRequest socketRequest(QUrl(QStringLiteral("wss://api.openai.com/v1/responses")));
    socketRequest.setRawHeader("Authorization", (QStringLiteral("Bearer ") + apiKey).toUtf8());
    m_webSocket->open(socketRequest);
}

void OpenaiResponsesAPI::sendPendingRequest()
{
    if (!m_webSocket || m_webSocket->state() != QAbstractSocket::ConnectedState
        || m_pendingRequestEvent.isEmpty()) {
        return;
    }
    const QString message = QString::fromUtf8(
        QJsonDocument(m_pendingRequestEvent).toJson(QJsonDocument::Compact));
    if (m_webSocket->sendTextMessage(message) < 0) {
        failWebSocket(QStringLiteral("Could not send the OpenAI WebSocket request."));
        return;
    }
    m_pendingRequestEvent = {};
}

bool OpenaiResponsesAPI::steer(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (!m_steeringSupported || !m_requestActive || !m_webSocket || trimmed.isEmpty()
        || (m_webSocket->state() != QAbstractSocket::ConnectedState
            && m_webSocket->state() != QAbstractSocket::ConnectingState)
        || !m_submittedSteers.isEmpty() || m_steeredContinuationsPending > 0) {
        return false;
    }
    m_submittedSteers.append(trimmed);
    if (m_activeResponseId.isEmpty() || sendPendingSteer()) {
        return true;
    }
    m_submittedSteers.removeLast();
    return false;
}

bool OpenaiResponsesAPI::sendPendingSteer()
{
    if (!m_webSocket || m_activeResponseId.isEmpty() || m_submittedSteers.isEmpty() || m_steerSent) {
        return false;
    }
    const QJsonObject event = buildOpenaiSteerEvent(m_activeResponseId, m_submittedSteers.first());
    if (m_webSocket->sendTextMessage(QString::fromUtf8(QJsonDocument(event).toJson(QJsonDocument::Compact))) < 0) {
        return false;
    }
    m_steerSent = true;
    return true;
}

void OpenaiResponsesAPI::cancel()
{
    m_done = true;
    m_requestActive = false;
    m_pendingRequestEvent = {};
    if (m_webSocket) {
        m_webSocket->close();
    }
    emit settled();
}

bool OpenaiResponsesAPI::completedResponseNeedsToolContinuation(const QJsonObject &response)
{
    if (m_steeredContinuationsPending <= 0) {
        return false;
    }
    QSet<QString> callIds;
    for (const QJsonValue &value : response.value(QStringLiteral("output")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString type = item.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("function_call") || type == QStringLiteral("custom_tool_call")) {
            const QString callId = item.value(QStringLiteral("call_id")).toString(
                item.value(QStringLiteral("id")).toString());
            if (!callId.isEmpty()) {
                callIds.insert(callId);
            }
        }
    }
    if (callIds.isEmpty()) {
        return false;
    }
    m_steeredToolParentId = response.value(QStringLiteral("id")).toString();
    m_steeredToolCallIds = callIds;
    return !m_steeredToolParentId.isEmpty();
}

void OpenaiResponsesAPI::handleWebSocketMessage(const QString &message)
{
    const QJsonDocument doc = QJsonDocument::fromJson(message.toUtf8());
    if (!doc.isObject()) {
        return;
    }
    const QJsonObject object = doc.object();
    const QString type = object.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("response.created")) {
        m_activeResponseId = object.value(QStringLiteral("response")).toObject().value(QStringLiteral("id")).toString();
        if (m_steeredContinuationsPending > 0) {
            --m_steeredContinuationsPending;
            m_result = {};
        }
        if (!m_submittedSteers.isEmpty() && !m_steerSent) {
            if (!sendPendingSteer()) {
                const QString text = m_submittedSteers.takeFirst();
                emit steeringFailed(text, QStringLiteral("Could not send the steering update."));
            }
        }
    } else if (type == QStringLiteral("response.steer.accepted")) {
        ++m_steeredContinuationsPending;
        if (!m_submittedSteers.isEmpty()) {
            emit steeringAccepted(m_submittedSteers.takeFirst());
        }
        m_steerSent = false;
    } else if (type == QStringLiteral("response.steer.failed")) {
        const QJsonObject steerObject = object.value(QStringLiteral("steer")).toObject();
        QString text = steerObject.value(QStringLiteral("input")).toString();
        if (text.isEmpty() && !m_submittedSteers.isEmpty()) {
            text = m_submittedSteers.takeFirst();
        } else {
            m_submittedSteers.removeOne(text);
        }
        m_steerSent = false;
        const QString error = object.value(QStringLiteral("error")).toObject()
                                  .value(QStringLiteral("message")).toString(QStringLiteral("Steering was rejected."));
        emit steeringFailed(text, error);
    }

    if (type == QStringLiteral("response.incomplete")) {
        const QJsonObject response = object.value(QStringLiteral("response")).toObject();
        const QString reason = response.value(QStringLiteral("incomplete_details")).toObject()
                                   .value(QStringLiteral("reason")).toString();
        if (reason == QStringLiteral("steered")) {
            m_result.rawEvents.append(object);
            return;
        }
        failWebSocket(reason.isEmpty()
                          ? QStringLiteral("OpenAI returned an incomplete response.")
                          : QStringLiteral("OpenAI response incomplete: %1").arg(reason));
        return;
    }
    if (type == QStringLiteral("response.completed")) {
        const QJsonObject response = object.value(QStringLiteral("response")).toObject();
        if (response.value(QStringLiteral("id")).toString() != m_activeResponseId) {
            m_result.rawEvents.append(object);
            return;
        }
        if (completedResponseNeedsToolContinuation(response)) {
            handleEvent(type, message.toUtf8());
            completeIfNeeded();
            return;
        }
        if (m_steeredContinuationsPending > 0 || !m_submittedSteers.isEmpty()) {
            m_result.rawEvents.append(object);
            return;
        }
    }

    handleEvent(type, message.toUtf8());
    if (type == QStringLiteral("response.completed") && m_pendingError.isEmpty()) {
        completeIfNeeded();
    } else if ((type == QStringLiteral("response.failed") || type == QStringLiteral("error"))
               && !m_pendingError.isEmpty()) {
        failWebSocket(m_pendingError);
    }
}

void OpenaiResponsesAPI::failWebSocket(const QString &message)
{
    if (m_done) {
        return;
    }
    m_done = true;
    m_requestActive = false;
    emit failed(message.isEmpty() ? QStringLiteral("OpenAI WebSocket request failed.") : message);
    emit settled();
    if (m_webSocket && m_webSocket->state() != QAbstractSocket::UnconnectedState) {
        m_webSocket->close();
    }
}

void OpenaiResponsesAPI::handleEvent(const QString &eventName, const QByteArray &data)
{
    if (data.trimmed() == "[DONE]") {
        return;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        return;
    }
    const QJsonObject object = doc.object();
    m_result.rawEvents.append(object);

    const QString type = object.value("type").toString(eventName);
    if (type == "response.output_text.delta") {
        const QString delta = object.value("delta").toString();
        if (!delta.isEmpty()) {
            m_result.text += delta;
            emit textDelta(delta);
        }
    } else if (type == "response.reasoning_summary_text.delta"
               || type == "response.reasoning_text.delta") {
        const QString delta = object.value("delta").toString();
        if (!delta.isEmpty()) {
            m_result.reasoning += delta;
            emit reasoningDelta(delta);
        }
    } else if (type == "response.output_item.added" || type == "response.output_item.done") {
        const QJsonObject item = object.value("item").toObject();
        const QString itemType = item.value("type").toString();
        if (itemType == "reasoning") {
            const QJsonArray summary = item.value("summary").toArray();
            for (const auto &summaryItem : summary) {
                const QJsonObject summaryObject = summaryItem.toObject();
                if (summaryObject.value("type").toString() == "summary_text") {
                    appendReasoningSnapshot(summaryObject.value("text").toString());
                }
            }
        } else if (itemType.contains("call") || itemType.contains("tool")) {
            emit toolEvent(item);
        }
    } else if (type.contains("web_search_call") || type.contains("function_call") || type.contains("tool")) {
        emit toolEvent(object);
    } else if (type == "response.completed") {
        absorbCompletedResponse(object.value("response").toObject());
    } else if (type == "response.failed" || type == "error") {
        QJsonObject error = object.value("error").toObject();
        if (error.isEmpty()) {
            error = object.value("response").toObject().value("error").toObject();
        }
        const QString message = error.value("message").toString(object.value("message").toString());
        m_pendingError = message.isEmpty() ? QStringLiteral("OpenAI request failed") : message;
    }
}

void OpenaiResponsesAPI::completeIfNeeded()
{
    if (m_done) {
        return;
    }
    m_done = true;
    m_requestActive = false;
    emit completed(m_result);
    emit settled();
}

void OpenaiResponsesAPI::appendReasoningSnapshot(const QString &text)
{
    if (text.isEmpty() || m_result.reasoning.endsWith(text)) {
        return;
    }

    const QString delta = text.startsWith(m_result.reasoning)
        ? text.mid(m_result.reasoning.size())
        : text;
    if (delta.isEmpty()) {
        return;
    }
    m_result.reasoning += delta;
    emit reasoningDelta(delta);
}

void OpenaiResponsesAPI::absorbCompletedResponse(const QJsonObject &response)
{
    if (response.isEmpty()) {
        return;
    }
    m_result.rawResponse = response;
    m_result.rawOutputItems = response.value("output").toArray();
    m_result.usage = response.value("usage").toObject();

    if (m_result.text.isEmpty()) {
        for (const auto &itemValue : m_result.rawOutputItems) {
            const QJsonObject item = itemValue.toObject();
            if (item.value("type").toString() != "message") {
                continue;
            }
            const QJsonArray content = item.value("content").toArray();
            for (const auto &partValue : content) {
                const QJsonObject part = partValue.toObject();
                if (part.value("type").toString() == "output_text") {
                    const QString text = part.value("text").toString();
                    m_result.text += text;
                    emit textDelta(text);
                }
            }
        }
    }
}

} // namespace MyChatty
