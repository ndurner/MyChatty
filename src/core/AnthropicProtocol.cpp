#include "ApiProtocolAdapter.h"
#include "AnthropicAPI.h"

#include <QFile>
#include <QSet>
#include <QSysInfo>
#include <algorithm>
#include <QJsonDocument>

namespace MyChatty {
namespace {

// Claude Platform on AWS returns safeguard verdicts for the MCP-style name.
constexpr auto JavaScriptWireName = "mcp__mychatty__eval_javascript";

QJsonObject binaryBlock(const QString &type, const QString &mime, const QByteArray &bytes)
{
    return {{"type", type}, {"source", QJsonObject{
        {"type", "base64"}, {"media_type", mime}, {"data", QString::fromLatin1(bytes.toBase64())}
    }}};
}

QJsonArray userContent(const ChatMessage &message, const ModelInfo &model)
{
    QJsonArray content;
    if (!message.text.trimmed().isEmpty())
        content.append(QJsonObject{{"type", "text"}, {"text", message.text}});
    for (const auto &file : message.attachments) {
        const bool pdf = file.mimeType == "application/pdf" || file.fileName.endsWith(".pdf", Qt::CaseInsensitive);
        if ((pdf && model.supportsFiles) || (file.isImage() && model.supportsImages)) {
            const auto bytes = file.readBytes();
            if (!bytes.isEmpty()) {
                content.append(binaryBlock(pdf ? "document" : "image", pdf ? "application/pdf" : file.mimeType, bytes));
                continue;
            }
        }
        QString text = QStringLiteral("Attachment unavailable: %1").arg(file.fileName);
        if (file.isTextLike())
            text = QStringLiteral("Attached file: %1\n\n%2").arg(file.fileName, file.readText());
        content.append(QJsonObject{{"type", "text"}, {"text", text}});
    }
    return content;
}

QJsonArray historyForMessages(const ChatRequest &request)
{
    QJsonArray messages;
    QJsonArray outputs;
    const auto flushOutputs = [&] {
        if (!outputs.isEmpty()) {
            messages.append(QJsonObject{{"role", "user"}, {"content", outputs}});
            outputs = {};
        }
    };
    for (const ChatMessage &message : request.history) {
        if (!message.approval.isEmpty())
            continue;
        QJsonArray content;
        if (message.isUser()) {
            content = userContent(message, request.model);
        } else if (message.rawOutputItems.size() == 1
                   && message.rawOutputItems.first().toObject().value("type") == "tool_result") {
            outputs.append(message.rawOutputItems.first());
            continue;
        } else if (message.rawResponse.value("type") == "message") {
            // Preserve block order, signed thinking, server tools and citations verbatim.
            content = message.rawOutputItems;
        } else if (message.isAssistant() && !message.text.trimmed().isEmpty()) {
            content.append(QJsonObject{{"type", "text"}, {"text", message.text}});
        }
        if (!content.isEmpty()) {
            flushOutputs();
            messages.append(QJsonObject{{"role", message.role}, {"content", content}});
        }
    }
    flushOutputs();
    return messages;
}

} // namespace

QString AnthropicMessagesProtocolAdapter::localToolName(const QJsonObject &block)
{
    const auto name = block.value("name").toString();
    if (block.value("type") == "tool_use" && name == JavaScriptWireName)
        return QStringLiteral("eval_javascript");
    return name;
}

QJsonObject AnthropicMessagesProtocolAdapter::buildPayload(const ChatRequest &request) const
{
    const int defaultBudget = request.model.maxOutputTokens > 0 ? request.model.maxOutputTokens : 8192;
    QJsonObject body{
        {"model", request.model.apiModel}, {"messages", historyForMessages(request)},
        {"max_tokens", request.maxOutputTokens > 0 ? request.maxOutputTokens : defaultBudget},
        {"stream", request.stream}
    };
    if (!request.customInstructions.trimmed().isEmpty())
        body["system"] = request.customInstructions;
    const QString effort = ModelCatalog::reasoningEffort(request.model, request.effort);
    if (!effort.isEmpty())
        body["output_config"] = QJsonObject{{"effort", effort}};

    QJsonArray tools;
    for (auto tool : localFunctionTools(request)) {
        if (tool.value("name") == "eval_javascript")
            tool["name"] = JavaScriptWireName;
        tool.remove("type");
        tool["input_schema"] = tool.take("parameters");
        tools.append(tool);
    }
    const auto serverTools = request.model.capabilities.value("server_tools").toObject();
    if (request.enableWebSearch && !request.useExaSearch
        && serverTools.value("web_search").toObject().value("supported").toBool()) {
        tools.append(QJsonObject{{"type", "web_search_20250305"}, {"name", "web_search"}});
    }
    if (!tools.isEmpty())
        body["tools"] = tools;
    if (request.anthropicSafeguards) {
        // The gateway requires "windows" for drive paths. Qt's kernel names
        // on Windows and macOS are "winnt" and "darwin".
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        const QString platform = QSysInfo::productType();
#else
        const QString platform = QSysInfo::kernelType();
#endif
        QJsonObject context{{"permission_mode", "auto"}, {"platform", platform},
                            {"trusted_directories", QJsonArray::fromStringList(request.trustedDirectories)}};
        if (request.trustedDirectories.contains("/workspace"))
            context["live_cwd"] = "/workspace";
        body["safeguards"] = QJsonArray{QJsonObject{
            {"type", "dangerous_tool_use"}, {"classifier_context", context}
        }};
    }
    return body;
}

QList<ToolCall> AnthropicMessagesProtocolAdapter::extractToolCalls(const ChatResult &result) const
{
    QList<ToolCall> calls;
    if (result.rawResponse.value("stop_reason") != "tool_use")
        return calls;
    QSet<QString> ids;
    for (const auto &value : result.rawOutputItems) {
        const auto block = value.toObject();
        if (block.value("type") != "tool_use")
            continue;
        ToolCall call{block.value("id").toString(), localToolName(block), block.value("input").toObject()};
        if (call.id.isEmpty() || ids.contains(call.id) || call.name.isEmpty() || !block.value("input").isObject())
            return {};
        ids.insert(call.id);
        calls.append(call);
    }

    QJsonObject verdicts;
    bool available = false;
    int matches = 0;
    for (const auto &value : result.rawResponse.value("safeguard_results").toArray()) {
        const auto review = value.toObject();
        if (review.value("type") != "dangerous_tool_use")
            continue;
        ++matches;
        const auto status = review.value("status").toObject();
        available = status.value("type") == "available";
        if (available)
            verdicts = status.value("tool_uses").toObject();
    }
    const bool complete = matches == 1 && verdicts.size() == ids.size()
        && std::all_of(ids.cbegin(), ids.cend(), [&](const QString &id) { return verdicts.contains(id); });
    for (auto &call : calls) {
        const auto verdict = verdicts.value(call.id).toObject();
        const bool evaluated = complete && verdict.value("type") == "evaluated";
        if (evaluated && verdict.value("outcome") == "not_flagged") {
            call.serverVerdict = ToolCall::Verdict::NotFlagged;
            continue;
        }
        call.reviewReason = matches == 1 && available && verdicts.isEmpty()
            ? QStringLiteral("Claude returned no safety verdicts. Review this action before running it.")
            : QStringLiteral("No matching safety verdict. Review this action before running it.");
        if (evaluated && verdict.value("outcome") == "flagged") {
            call.serverVerdict = ToolCall::Verdict::Flagged;
            call.reviewReason = QStringLiteral("Flagged by server review. ") + verdict.value("explanation").toString();
        }
    }
    return calls;
}

QJsonObject AnthropicMessagesProtocolAdapter::serializeToolOutput(const QString &callId, const QJsonObject &output) const
{
    auto data = output;
    const auto images = data.take("images").toArray();
    const QString path = data.take("image_path").toString();
    const QString mime = data.take("image_mime_type").toString("image/png");
    data.remove("image_detail");
    const auto text = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    QJsonObject result{{"type", "tool_result"}, {"tool_use_id", callId}, {"content", text}};
    if (!output.value("success").toBool(true))
        result["is_error"] = true;
    if (!images.isEmpty()) {
        QJsonArray blocks{QJsonObject{{"type", "text"}, {"text", text}}};
        for (const auto &entry : images) {
            const auto image = entry.toObject();
            blocks.append(QJsonObject{{"type", "image"}, {"source", QJsonObject{
                {"type", "base64"}, {"media_type", image.value("mime")}, {"data", image.value("data")}}}});
        }
        result["content"] = blocks;
    } else if (!path.isEmpty()) {
        QFile image(path);
        if (image.open(QIODevice::ReadOnly)) {
            result["content"] = QJsonArray{QJsonObject{{"type", "text"}, {"text", text}},
                                           binaryBlock("image", mime, image.readAll())};
        }
    }
    return result;
}

std::unique_ptr<ApiClient> AnthropicMessagesProtocolAdapter::createClient(QNetworkAccessManager *network) const
{
    return std::make_unique<AnthropicAPI>(network);
}

} // namespace MyChatty
