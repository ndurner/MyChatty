#include "ChatMessageModel.h"

#include "ApiProtocolAdapter.h"
#include "MarkdownRenderer.h"

#include <QJsonDocument>
#include <QRegularExpression>

namespace MyChatty {
namespace {

QString compactJson(const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull()) {
        return {};
    }
    if (value.isString()) {
        const QJsonDocument doc = QJsonDocument::fromJson(value.toString().toUtf8());
        if (doc.isObject() || doc.isArray()) {
            return QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
        }
        return value.toString();
    }
    if (value.isObject()) {
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    }
    if (value.isArray()) {
        return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    }
    return value.toVariant().toString();
}

QString toolLabel(const QString &name)
{
    if (name.startsWith("mcp_")) {
        static const QRegularExpression alias("^mcp_(.+)_[0-9a-f]{12}$");
        const auto match = alias.match(name);
        if (match.hasMatch()) return match.captured(1).replace('_',' ');
    }
    if (name == "get_me")
        return QStringLiteral("Microsoft 365 profile");
    if (name == "outlook_email_search")
        return QStringLiteral("Outlook search");
    if (name == "web_search_exa")
        return QStringLiteral("Exa Search");
    if (name == QStringLiteral("eval_javascript")) {
        return QStringLiteral("Code Interpreter");
    }
    if (name == QStringLiteral("open_web_page")) {
        return QStringLiteral("Open Web Page");
    }
    if (name == QStringLiteral("read_web_page_text")) {
        return QStringLiteral("Read Web Page");
    }
    if (name == QStringLiteral("get_next_web_page_screenshot")) {
        return QStringLiteral("Web Page Screenshot");
    }
    if (name == QStringLiteral("openrouter:web_search") || name == QStringLiteral("web_search")) {
        return QStringLiteral("Web Search");
    }
    return name.isEmpty() ? QStringLiteral("Tool") : name;
}

bool isToolOutputItem(const QJsonObject &item)
{
    return item.value("type") == "tool_result" || item.value("type") == "web_search_tool_result"
        || item.value("type").toString() == QStringLiteral("function_call_output")
        || item.value("role").toString() == QStringLiteral("tool");
}

bool isToolOnlyMessage(const ChatMessage &message)
{
    if (!message.isAssistant()
        || !message.text.trimmed().isEmpty()
        || !message.reasoning.trimmed().isEmpty()
        || message.rawOutputItems.isEmpty()
        || !message.attachments.isEmpty()) {
        return false;
    }
    for (const QJsonValue &itemValue : message.rawOutputItems) {
        if (!isToolOutputItem(itemValue.toObject())) {
            return false;
        }
    }
    return true;
}

QVariantList toolCallsForMessage(const QList<ChatMessage> &messages, int row)
{
    QVariantList rows;
    QHash<QString, int> rowForCallId;
    QJsonArray displayItems = messages.at(row).toolIndicators;
    for (const QJsonValue &item : messages.at(row).rawOutputItems) {
        displayItems.append(item);
    }
    for (int i = row + 1; i < messages.size() && messages.at(row).approval.isEmpty(); ++i) {
        if (!messages.at(i).approval.isEmpty())
            continue;
        if (!isToolOnlyMessage(messages.at(i)))
            break;
        for (const QJsonValue &item : messages.at(i).rawOutputItems) {
            displayItems.append(item);
        }
    }

    for (const QJsonValue &itemValue : displayItems) {
        const QJsonObject item = itemValue.toObject();
        if (item.value("type").toString() == QStringLiteral("server_tool_call")
            || item.value("type").toString() == QStringLiteral("web_search_call")) {
            const QString name = item.value("name").toString(QStringLiteral("web_search"));
            QVariantMap row;
            row["name"] = name;
            row["label"] = toolLabel(name);
            row["arguments"] = compactJson(item.contains("input") ? item.value("input") : item.value("arguments"));
            row["output"] = compactJson(item.value("output"));
            row["isOutput"] = false;
            row["hasOutput"] = !row.value("output").toString().isEmpty();
            row["callId"] = item.value("id").toString();
            rows.append(row);
            continue;
        }
        if (item.value("type") == "function_call" || item.value("type") == "tool_use"
            || item.value("type") == "server_tool_use") {
            const QString name = AnthropicMessagesProtocolAdapter::localToolName(item);
            const QString callId = item.value("call_id").toString(item.value("id").toString());
            QVariantMap row;
            row["name"] = name;
            row["label"] = toolLabel(name);
            row["arguments"] = compactJson(item.contains("input") ? item.value("input") : item.value("arguments"));
            row["output"] = {};
            row["isOutput"] = false;
            row["hasOutput"] = false;
            row["callId"] = callId;
            if (!callId.isEmpty()) {
                rowForCallId.insert(callId, rows.size());
            }
            rows.append(row);
        }

        const QJsonArray calls = item.value("tool_calls").toArray();
        for (const QJsonValue &callValue : calls) {
            const QJsonObject call = callValue.toObject();
            const QJsonObject function = call.value("function").toObject();
            const QString name = function.value("name").toString();
            const QString callId = call.value("id").toString();
            QVariantMap row;
            row["name"] = name;
            row["label"] = toolLabel(name);
            row["arguments"] = compactJson(function.value("arguments"));
            row["output"] = {};
            row["isOutput"] = false;
            row["hasOutput"] = false;
            row["callId"] = callId;
            if (!callId.isEmpty()) {
                rowForCallId.insert(callId, rows.size());
            }
            rows.append(row);
        }

        if (isToolOutputItem(item)) {
            const QString callId = item.value("call_id").toString(item.value("tool_call_id").toString(item.value("tool_use_id").toString()));
            const auto content = item.contains("output") ? item.value("output") : item.value("content");
            auto parts = content.toArray();
            // Keep the full image in provider history, out of the text inspector.
            for (qsizetype i = 0; i < parts.size(); ++i) {
                const auto type = parts.at(i).toObject().value("type").toString();
                if (type == "image" || type == "input_image" || type == "image_url")
                    parts[i] = QJsonObject{{"type", type}, {"text", "[image]"}};
            }
            const QString output = compactJson(content.isArray() ? QJsonValue(parts) : content);
            if (!callId.isEmpty() && rowForCallId.contains(callId)) {
                QVariantMap row = rows.at(rowForCallId.value(callId)).toMap();
                row["output"] = output;
                row["hasOutput"] = true;
                rows[rowForCallId.value(callId)] = row;
            } else {
                QVariantMap row;
                row["name"] = QStringLiteral("tool_output");
                row["label"] = QStringLiteral("Tool result");
                row["arguments"] = {};
                row["output"] = output;
                row["isOutput"] = true;
                row["hasOutput"] = true;
                row["callId"] = callId;
                rows.append(row);
            }
        }
    }
    // Restrict matches to the assistant message that proposed the call.
    // Providers may reuse call IDs in later turns.
    for (const auto &value : messages.at(row).toolReviews) {
        const auto review = value.toObject();
        const int index = rowForCallId.value(review.value("callId").toString(), -1);
        const double score = review.value("safetyScore").toDouble(-1);
        const auto outcome = review.value("outcome").toString();
        const bool categorical = outcome == "not_flagged" || outcome == "flagged" || outcome == "unavailable";
        if (index < 0 || (!categorical && (score < 0 || score > 1)))
            continue;
        auto call = rows.at(index).toMap();
        auto reviews = call.value("reviews").toList();
        reviews.append(review.toVariantMap());
        call["reviews"] = reviews;
        if (!categorical)
            call["minimumSafetyScore"] = qMin(call.value("minimumSafetyScore", 1.0).toDouble(), score);
        rows[index] = call;
    }
    return rows;
}

} // namespace

ChatMessageModel::ChatMessageModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int ChatMessageModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_messages.size();
}

QVariant ChatMessageModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_messages.size()) {
        return {};
    }
    const ChatMessage &message = m_messages.at(index.row());
    switch (role) {
    case IdRole:
        return message.id;
    case RoleNameRole:
        return message.role;
    case TextRole:
        return message.text;
    case HtmlRole:
        return MarkdownRenderer::render(message.text);
    case BlocksRole:
        return MarkdownRenderer::renderBlocks(message.text);
    case ToolCallsRole:
        return toolCallsForMessage(m_messages, index.row());
    case ToolOnlyRole:
        return isToolOnlyMessage(message);
    case OutputLimitReachedRole:
        return message.isAssistant() && message.rawResponse.value("stop_reason") == "max_tokens";
    case ApprovalRole:
        return message.approval.toVariantMap();
    case ReasoningRole:
        return message.reasoning;
    case IsUserRole:
        return message.isUser();
    case IsAssistantRole:
        return message.isAssistant();
    case AttachmentsRole: {
        QVariantList rows;
        for (const Attachment &attachment : message.attachments) {
            rows.append(attachment.toVariant());
        }
        return rows;
    }
    case TimestampRole:
        return message.createdAt.toLocalTime().toString("dddd h:mm");
    case StreamingRole:
        return message.streaming;
    default:
        return {};
    }
}

QHash<int, QByteArray> ChatMessageModel::roleNames() const
{
    return {
        {IdRole, "messageId"},
        {RoleNameRole, "roleName"},
        {TextRole, "text"},
        {HtmlRole, "html"},
        {ReasoningRole, "reasoning"},
        {IsUserRole, "isUser"},
        {IsAssistantRole, "isAssistant"},
        {AttachmentsRole, "attachments"},
        {TimestampRole, "timestamp"},
        {StreamingRole, "streaming"},
        {BlocksRole, "blocks"},
        {ToolCallsRole, "toolCalls"},
        {ToolOnlyRole, "toolOnly"},
        {ApprovalRole, "approval"},
        {OutputLimitReachedRole, "outputLimitReached"},
    };
}

const QList<ChatMessage> &ChatMessageModel::messages() const
{
    return m_messages;
}

QList<ChatMessage> &ChatMessageModel::messages()
{
    return m_messages;
}

void ChatMessageModel::setMessages(const QList<ChatMessage> &messages)
{
    beginResetModel();
    m_messages = messages;
    endResetModel();
}

void ChatMessageModel::append(const ChatMessage &message)
{
    const int row = m_messages.size();
    beginInsertRows({}, row, row);
    m_messages.append(message);
    endInsertRows();
    if (isToolOnlyMessage(message)) {
        for (int previous = row - 1; previous >= 0; --previous) {
            if (m_messages.at(previous).approval.isEmpty() && !isToolOnlyMessage(m_messages.at(previous))) {
                const QModelIndex idx = index(previous);
                emit dataChanged(idx, idx, {ToolCallsRole});
                break;
            }
        }
    }
}

void ChatMessageModel::update(int row, const ChatMessage &message)
{
    if (row < 0 || row >= m_messages.size()) {
        return;
    }
    m_messages[row] = message;
    const QModelIndex idx = index(row);
    emit dataChanged(idx, idx);
}

void ChatMessageModel::removeAfter(int row)
{
    if (row < -1 || row >= m_messages.size() - 1) {
        return;
    }
    const int first = row + 1;
    const int last = m_messages.size() - 1;
    beginRemoveRows({}, first, last);
    m_messages.erase(m_messages.begin() + first, m_messages.end());
    endRemoveRows();
}

void ChatMessageModel::clear()
{
    beginResetModel();
    m_messages.clear();
    endResetModel();
}

} // namespace MyChatty
