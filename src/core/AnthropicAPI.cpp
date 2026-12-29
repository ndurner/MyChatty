#include "AnthropicAPI.h"
#include "ApiProtocolAdapter.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QTimer>

namespace MyChatty {

AnthropicAPI::AnthropicAPI(QNetworkAccessManager *network) : ApiClient(network)
{
    connect(&m_parser, &SseParser::eventReceived, this,
            [this](const QString &, const QByteArray &data) { handleEvent(data); });
}

QNetworkRequest AnthropicAPI::networkRequest(const ChatRequest &request, bool discovery)
{
    QUrl url(request.anthropicBaseUrl.trimmed(), QUrl::StrictMode);
    const bool local = url.host() == "localhost" || QHostAddress(url.host()).isLoopback();
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
        || (url.scheme() != "https" && !(local && url.scheme() == "http")))
        return QNetworkRequest();
    QString path = url.path();
    while (path.endsWith('/'))
        path.chop(1);
    if (!path.endsWith("/v1"))
        path += "/v1";
    url.setPath(path + (discovery ? "/models" : "/messages"));
    auto req = jsonRequest(url, request.apiKey.trimmed());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (!request.anthropicBearer) {
        req.setRawHeader("Authorization", QByteArray());
        req.setRawHeader("x-api-key", request.apiKey.trimmed().toUtf8());
    }
    req.setRawHeader("anthropic-version", "2023-06-01");
    const auto workspace = request.anthropicWorkspaceId.trimmed();
    if (!workspace.isEmpty()) {
        for (const auto ch : workspace) {
            if (ch.unicode() < 0x21 || ch.unicode() > 0x7e)
                return QNetworkRequest();
        }
        req.setRawHeader("anthropic-workspace-id", workspace.toUtf8());
    }
    if (!discovery && request.anthropicSafeguards)
        req.setRawHeader("anthropic-beta", "dangerous-tool-use-2026-09-03");
    return req;
}

void AnthropicAPI::send(const ChatRequest &request)
{
    const auto req = networkRequest(request);
    if (!req.url().isValid() || request.model.apiModel.trimmed().isEmpty()) {
        QTimer::singleShot(0, this, [this] {
            emit failed("Check the base URL and workspace ID in Claude Platform settings, then select a model.");
            emit settled();
        });
        return;
    }
    m_result = {};
    m_error.clear();
    m_body.clear();
    m_started = m_openBlock = m_finalDelta = m_stopped = m_invalidToolInput = false;
    m_stream = request.stream;
    const auto payload = protocolAdapter(request.model.provider).buildPayload(request);
    m_reply = m_network->post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        const auto data = m_reply->readAll();
        if (m_stream && m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
            m_parser.feed(data);
        else
            m_body += data;
    });
    connect(m_reply, &QNetworkReply::finished, this, &AnthropicAPI::finish);
}

void AnthropicAPI::handleEvent(const QByteArray &data)
{
    if (!m_error.isEmpty())
        return;
    const auto event = QJsonDocument::fromJson(data).object();
    const auto type = event.value("type").toString();
    if (type == "ping")
        return;
    m_result.rawEvents.append(event);
    auto &response = m_result.rawResponse;
    auto &blocks = m_result.rawOutputItems;
    const auto malformed = [this] { m_error = QStringLiteral("Invalid Claude Platform event sequence."); };
    if (type == "error") {
        m_error = networkErrorText(nullptr, data);
    } else if (type.isEmpty() || m_stopped) {
        malformed();
    } else if (type == "message_start") {
        if (m_started)
            return malformed();
        m_started = true;
        response = event.value("message").toObject();
        m_result.usage = response.value("usage").toObject();
    } else if (!m_started) {
        malformed();
    } else if (type == "content_block_start") {
        if (m_openBlock || m_finalDelta || event.value("index").toInt(-1) != blocks.size())
            return malformed();
        m_openBlock = true;
        m_input.clear();
        blocks.append(event.value("content_block"));
    } else if (type == "content_block_delta" || type == "content_block_stop") {
        if (!m_openBlock || event.value("index").toInt(-1) != blocks.size() - 1)
            return malformed();
        auto block = blocks.last().toObject();
        const auto delta = event.value("delta").toObject();
        const auto kind = delta.value("type").toString();
        if (type == "content_block_stop") {
            m_openBlock = false;
            if (!m_input.isEmpty()) {
                const auto doc = QJsonDocument::fromJson(m_input);
                // The stop reason arrives later and can explain a partial JSON argument.
                if (doc.isObject())
                    block["input"] = doc.object();
                else
                    m_invalidToolInput = true;
            }
        } else if (kind == "input_json_delta") {
            if (!delta.value("partial_json").isString())
                return malformed();
            m_input += delta.value("partial_json").toString().toUtf8();
        } else if (kind == "citations_delta") {
            auto citations = block.value("citations").toArray();
            citations.append(delta.value("citation"));
            block["citations"] = citations;
        } else if (kind == "text_delta" || kind == "thinking_delta" || kind == "signature_delta") {
            const auto key = kind.chopped(6);
            const auto fragment = delta.value(key).toString();
            block[key] = block.value(key).toString() + fragment;
            if (kind == "text_delta")
                emit textDelta(fragment);
            if (kind == "thinking_delta")
                emit reasoningDelta(fragment);
        }
        blocks.replace(blocks.size() - 1, block);
    } else if (type == "message_delta") {
        if (m_openBlock || m_finalDelta)
            return malformed();
        const auto delta = event.value("delta").toObject();
        m_finalDelta = !delta.value("stop_reason").toString().isEmpty();
        for (auto it = delta.begin(); it != delta.end(); ++it)
            response[it.key()] = it.value();
        const auto usage = event.value("usage").toObject();
        for (auto it = usage.begin(); it != usage.end(); ++it)
            m_result.usage[it.key()] = it.value();
    } else if (type == "message_stop") {
        if (!m_finalDelta || m_openBlock)
            return malformed();
        m_stopped = true;
        response["content"] = blocks;
        response["usage"] = m_result.usage;
    }
}

void AnthropicAPI::finish()
{
    auto *reply = m_reply.data();
    m_reply = nullptr;
    reply->deleteLater();
    m_body += reply->readAll();
    if (reply->error() != QNetworkReply::NoError
        || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        m_error = networkErrorText(reply, m_body);
    } else if (m_stream) {
        m_parser.feed(m_body);
        m_parser.finish();
        if (!m_stopped && m_error.isEmpty())
            m_error = "Incomplete Claude Platform stream.";
    } else {
        m_result.rawResponse = QJsonDocument::fromJson(m_body).object();
        m_result.rawOutputItems = m_result.rawResponse.value("content").toArray();
        m_result.usage = m_result.rawResponse.value("usage").toObject();
        if (m_result.rawResponse.contains("error"))
            m_error = networkErrorText(reply, m_body);
    }
    const auto &response = m_result.rawResponse;
    if (m_error.isEmpty() && (response.value("type") != "message" || !response.value("content").isArray()))
        m_error = "Invalid Claude Platform message.";
    int calls = 0;
    for (const auto &value : m_result.rawOutputItems) {
        const auto block = value.toObject();
        if (block.value("type") == "text")
            m_result.text += block.value("text").toString();
        if (block.value("type") == "thinking")
            m_result.reasoning += block.value("thinking").toString();
        if (block.value("type") == "tool_use")
            ++calls;
    }
    if (m_error.isEmpty() && (calls || m_invalidToolInput) && response.value("stop_reason") == "max_tokens")
        m_error = "Response cut short. The model reached its output token limit. No tools were run.";
    if (m_error.isEmpty() && m_invalidToolInput)
        m_error = "Invalid tool input. No tools were run.";
    if (m_error.isEmpty() && (calls || response.value("stop_reason") == "tool_use")
        && (!calls || AnthropicMessagesProtocolAdapter().extractToolCalls(m_result).size() != calls))
        m_error = "Incomplete or invalid tool call. No tools were run.";
    if (m_error.isEmpty()) {
        if (!m_stream) {
            emit textDelta(m_result.text);
            emit reasoningDelta(m_result.reasoning);
        }
        emit completed(m_result);
    } else {
        emit failed(m_error);
    }
    emit settled();
}

} // namespace MyChatty
