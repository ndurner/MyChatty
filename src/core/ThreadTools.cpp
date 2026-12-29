#include "ThreadTools.h"

#include <QJsonDocument>
#include <algorithm>

namespace MyChatty::ThreadTools {
namespace {

constexpr int PageBytes = 64 * 1024;

QJsonObject error(const QString &message)
{
    return {{"success", false}, {"error", message}};
}

QByteArray compact(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject metadata(const Conversation &c)
{
    return {{"id", c.id}, {"title", c.title.left(256)}, {"model", c.model.left(128)},
            {"createdAt", c.createdAt.toSecsSinceEpoch()}, {"updatedAt", c.updatedAt.toSecsSinceEpoch()}};
}

QJsonObject page(int limit, const QString &cursor)
{
    return {{"order", "newest_first"}, {"limit", limit}, {"hasMore", !cursor.isEmpty()},
            {"nextCursor", cursor.isEmpty() ? QJsonValue::Null : QJsonValue(cursor)}};
}

QJsonObject preview(const QString &text, int limit)
{
    QJsonObject result{{"text", text.left(limit)}, {"truncated", text.size() > limit}};
    if (text.size() > limit)
        result["originalChars"] = text.size();
    return result;
}

QString outputText(const QJsonValue &value)
{
    if (value.isString())
        return value.toString();
    QStringList parts;
    for (const auto &block : value.toArray()) {
        const auto text = block.toObject().value("text");
        if (text.isString())
            parts.append(text.toString());
    }
    return parts.join('\n');
}

// Project only visible text, attachment names and tool activity. Never replay
// provider envelopes, approvals, thinking blocks, image bytes or system prompts.
QList<QJsonObject> project(const QList<ChatMessage> &messages, int start, int end,
                           bool outputs, int chars)
{
    QList<QJsonObject> items;
    for (int i = start; i < end; ++i) {
        const auto &m = messages.at(i);
        if (m.isUser()) {
            QJsonArray content{QJsonObject{{"type", "text"}, {"text", m.text}}};
            for (const auto &file : m.attachments)
                content.append(QJsonObject{{"type", "attachment"}, {"name", file.fileName}});
            items.append(QJsonObject{{"type", "userMessage"}, {"id", m.id}, {"content", content}});
            continue;
        }
        if (!m.isAssistant())
            continue;
        if (!m.text.isEmpty())
            items.append(QJsonObject{{"type", "agentMessage"}, {"id", m.id}, {"text", m.text}});
        auto addCall = [&](const QString &id, const QJsonObject &fn) {
            const auto value = fn.contains("input") ? fn.value("input") : fn.value("arguments");
            const auto json = value.isString() ? value.toString() : QString::fromUtf8(compact(value.toObject()));
            QJsonObject call{{"type", "functionCall"}, {"id", id}, {"name", fn.value("name")}};
            if (json.size() > chars)
                call["argumentsPreview"] = preview(json, chars);
            else {
                const auto doc = QJsonDocument::fromJson(json.toUtf8());
                call["arguments"] = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(json);
            }
            items.append(call);
        };
        for (const auto &raw : m.rawOutputItems) {
            const auto obj = raw.toObject();
            const auto type = obj.value("type").toString();
            if (type == "tool_use")
                addCall(obj.value("id").toString(), obj);
            else if (type == "function_call")
                addCall(obj.value("call_id").toString(), obj);
            for (const auto &entry : obj.value("tool_calls").toArray()) {
                const auto call = entry.toObject();
                addCall(call.value("id").toString(), call.value("function").toObject());
            }
            if (type == "tool_result" || type == "function_call_output" || obj.value("role") == "tool") {
                const auto key = type == "tool_result" ? "tool_use_id" :
                                 type == "function_call_output" ? "call_id" : "tool_call_id";
                QJsonObject item{{"type", "functionCallOutput"}, {"id", m.id}, {"callId", obj.value(key)}};
                if (outputs)
                    item["output"] = preview(outputText(obj.value(type == "function_call_output"
                                                                  ? "output" : "content")), chars);
                items.append(item);
            }
        }
    }
    return items;
}

QJsonObject itemPage(const Conversation &c, int start, int end, const QJsonObject &args,
                     int before, int budget)
{
    const int limit = args.value("itemLimit").toInt(before < 0 ? 32 : 100);
    const int chars = args.value("maxOutputCharsPerItem").toInt(2000);
    const auto items = project(c.messages, start, end, args.value("includeOutputs").toBool(), chars);
    if (before < 0)
        before = items.size();
    if (before > items.size() || before <= 0)
        return error("Invalid item cursor.");
    const auto turnId = c.messages.at(start).id;
    QJsonArray result;
    int pos = before;
    while (pos > 0 && result.size() < limit) {
        auto item = items.at(pos - 1);
        int size = compact(item).size() + 1;
        if (size > budget) {
            if (!result.isEmpty())
                break;
            QString text = item.value("text").toString(item.value("name").toString());
            if (item.value("type") == "userMessage")
                text = item.value("content").toArray().first().toObject().value("text").toString();
            item = {{"type", item.value("type")}, {"id", item.value("id")}, {"truncated", true},
                    {"preview", text.left((budget - 256) / 6)}};
        }
        result.prepend(item);
        --pos;
        budget -= size;
    }
    QJsonObject response{{"items", result}};
    if (pos > 0)
        response["nextItemCursor"] = c.id + ":" + turnId + ":" + QString::number(pos);
    return response;
}

} // namespace

QList<QJsonObject> definitions()
{
    auto tool = [](const QString &name, const QString &description, QJsonObject properties, QJsonArray required) {
        return QJsonObject{{"name", name}, {"description", description},
            {"parameters", QJsonObject{{"type", "object"}, {"properties", properties},
                                       {"required", required}, {"additionalProperties", false}}}};
    };
    const QJsonObject string{{"type", "string"}};
    auto number = [](int min, int max, const QString &description) {
        return QJsonObject{{"type", "integer"}, {"minimum", min}, {"maximum", max}, {"description", description}};
    };
    return {
        tool("list_threads", "tools.list_threads(args) returns saved chats in threads, with page.nextCursor.", {
            {"cursor", string}, {"limit", number(1, 50, "Defaults to 20.")}}, {}),
        tool("read_thread", "tools.read_thread({threadId}) returns conversation history in turns (newest first). "
                            "Each turn has items: userMessage.content[].text, agentMessage.text and tool activity. "
                            "Pass nextItemCursor as itemCursor for older items in that turn (returns items directly).", {
            {"threadId", string}, {"cursor", string}, {"itemCursor", string},
            {"turnLimit", number(1, 10, "Defaults to 1.")},
            {"itemLimit", number(1, 100, "Defaults to 32, or 100 with itemCursor.")},
            {"includeTurns", QJsonObject{{"type", "boolean"}, {"description", "False for metadata only."}}},
            {"includeOutputs", QJsonObject{{"type", "boolean"}, {"description", "Tool outputs. Defaults to false."}}},
            {"maxOutputCharsPerItem", number(0, 20000, "Tool output or argument preview. Defaults to 2000.")}},
            {"threadId"})
    };
}

QJsonObject execute(const QList<Conversation> &threads, const QString &name, const QJsonObject &args)
{
    const auto cursor = args.value("cursor").toString();
    const auto itemCursor = args.value("itemCursor").toString();
    const auto id = args.value("threadId").toString();
    if (name != "read_thread" && name != "list_threads")
        return error("Unknown thread tool.");
    const auto schema = definitions().at(name == "read_thread" ? 1 : 0).value("parameters").toObject()
                            .value("properties").toObject();
    for (auto it = args.begin(); it != args.end(); ++it) {
        const auto field = schema.value(it.key()).toObject();
        const auto type = field.value("type");
        if (field.isEmpty() || (type == "string" && !it.value().isString())
            || (type == "boolean" && !it.value().isBool())
            || (type == "integer" && (it.value().toInt(-1) < field.value("minimum").toInt()
                                    || it.value().toInt(-1) > field.value("maximum").toInt())))
            return error("Invalid parameter: " + it.key());
    }
    if (name == "list_threads") {
        int start = 0;
        if (!cursor.isEmpty()) {
            while (start < threads.size() && threads.at(start).id != cursor)
                ++start;
            if (start == threads.size())
                return error("Invalid cursor.");
        }
        const int limit = args.value("limit").toInt(20);
        QJsonArray rows;
        int remaining = PageBytes - 512;
        while (start < threads.size() && rows.size() < limit) {
            const auto row = metadata(threads.at(start));
            remaining -= compact(row).size() + 1;
            if (remaining < 0)
                break;
            rows.append(row);
            ++start;
        }
        return {{"schemaVersion", 1}, {"threads", rows},
                {"page", page(limit, start < threads.size() ? threads.at(start).id : QString())}};
    }
    const auto found = std::find_if(threads.cbegin(), threads.cend(), [&](const auto &c) { return c.id == id; });
    if (id.isEmpty() || found == threads.cend())
        return error("Thread not found.");
    const auto &c = *found;
    const int limit = args.value("turnLimit").toInt(1);
    QList<int> starts;
    if (args.value("includeTurns").toBool(true)) {
        for (int i = 0; i < c.messages.size(); ++i)
            if (c.messages.at(i).isUser())
                starts.append(i);
    }
    const auto parts = itemCursor.split(':');
    if (!itemCursor.isEmpty() && (!cursor.isEmpty() || parts.size() != 3 || parts.first() != id))
        return error("Invalid item cursor.");
    int index = starts.size() - 1;
    const auto anchor = itemCursor.isEmpty() ? cursor : parts.at(1);
    if (!anchor.isEmpty()) {
        while (index >= 0 && c.messages.at(starts.at(index)).id != anchor)
            --index;
        if (index < 0)
            return error("Invalid turn cursor.");
    }
    auto endOfTurn = [&](int i) {
        return i + 1 < starts.size() ? starts.at(i + 1) : int(c.messages.size());
    };
    if (!itemCursor.isEmpty()) {
        const int before = parts.last().toInt();
        if (anchor.isEmpty() || before <= 0)
            return error("Invalid item cursor.");
        auto result = itemPage(c, starts.at(index), endOfTurn(index), args, before, PageBytes - 512);
        result["threadId"] = id;
        result["turnId"] = anchor;
        return result;
    }
    QJsonArray turns;
    int remaining = PageBytes - 4096;
    while (index >= 0 && turns.size() < limit && remaining >= 1024) {
        const int start = starts.at(index);
        auto turn = itemPage(c, start, endOfTurn(index), args, -1, remaining - 512);
        turn["id"] = c.messages.at(start).id;
        remaining -= compact(turn).size() + 1;
        turns.append(turn);
        --index;
    }
    return {{"schemaVersion", 1}, {"thread", metadata(c)}, {"turns", turns},
            {"page", page(limit, index >= 0 ? c.messages.at(starts.at(index)).id : QString())}};
}

} // namespace MyChatty::ThreadTools
