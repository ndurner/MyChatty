#include "ExaSearch.h"
#include "SseParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>

namespace MyChatty {

ExaSearch::~ExaSearch()
{
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
    }
}

QJsonObject ExaSearch::searchRequest(const QString &query)
{
    return {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "web_search_exa"},
                                   {"arguments", QJsonObject{{"query", query}}}}}};
}

QJsonObject ExaSearch::parseResponse(const QByteArray &body, int id)
{
    QJsonObject message;
    auto read = [&](const QByteArray &json) {
        const auto obj = QJsonDocument::fromJson(json).object();
        if (obj.value("id").toInt(-1) == id)
            message = obj;
    };
    read(body);
    if (message.isEmpty()) {
        SseParser parser;
        connect(&parser, &SseParser::eventReceived, [&](const QString &, const QByteArray &data) { read(data); });
        parser.feed(body);
        parser.finish();
    }
    return message;
}

void ExaSearch::start(const QString &query, const QString &key)
{
    m_query = query;
    m_key = key.trimmed().isEmpty() ? qgetenv("EXA_API_KEY").trimmed() : key.trimmed().toUtf8();
    post({{"jsonrpc", "2.0"}, {"method", "initialize"}, {"id", 1},
          {"params", QJsonObject{{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{}},
                                 {"clientInfo", QJsonObject{{"name", "MyChatty"}, {"version", "1.0"}}}}}});
}

void ExaSearch::post(const QJsonObject &payload)
{
    QNetworkRequest req(QUrl(QStringLiteral("https://mcp.exa.ai/mcp")));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setTransferTimeout(45000);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("Accept", "application/json, text/event-stream");
    if (!m_key.isEmpty())
        req.setRawHeader("x-api-key", m_key);
    if (!m_session.isEmpty())
        req.setRawHeader("Mcp-Session-Id", m_session);
    if (!m_version.isEmpty())
        req.setRawHeader("MCP-Protocol-Version", m_version);
    auto *reply = m_network->post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, id = payload.value("id").toInt()] {
        m_reply = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto message = parseResponse(reply->readAll(), id);
        const auto result = message.value("result").toObject();
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300
            || (id && result.isEmpty())) {
            emit finished({{"success", false}, {"error", message.value("error").toObject().value("message")
                .toString(QStringLiteral("Exa search failed (HTTP %1).").arg(status))}});
        } else if (id == 1) {
            m_session = reply->rawHeader("Mcp-Session-Id");
            m_version = result.value("protocolVersion").toString().toUtf8();
            post({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
        } else if (id == 0) {
            post(searchRequest(m_query));
        } else {
            QStringList texts;
            for (const auto &part : result.value("content").toArray()) {
                if (part.toObject().value("type") == "text")
                    texts.append(part.toObject().value("text").toString());
            }
            emit finished({{"success", !result.value("isError").toBool() && !texts.isEmpty()},
                           {"text", texts.join('\n')}, {"structuredContent", result.value("structuredContent")}});
        }
    });
}

} // namespace MyChatty
