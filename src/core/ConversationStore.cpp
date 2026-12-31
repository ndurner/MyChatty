#include "ConversationStore.h"

#include "ChatSerializer.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace MyChatty {

static QJsonObject conversationToJson(const Conversation &conversation)
{
    QJsonArray messages;
    for (const ChatMessage &message : conversation.messages) {
        messages.append(ChatSerializer::messageToStoreJson(message));
    }
    return {
        {"id", conversation.id},
        {"title", conversation.title},
        {"provider", conversation.provider},
        {"model", conversation.model},
        {"providerCategory", conversation.providerCategory},
        {"effort", conversation.effort},
        {"baseEffort", conversation.baseEffort},
        {"reasoningMode", conversation.reasoningMode},
        {"systemPrompt", conversation.systemPrompt},
        {"createdAt", conversation.createdAt.toUTC().toString(Qt::ISODateWithMs)},
        {"updatedAt", conversation.updatedAt.toUTC().toString(Qt::ISODateWithMs)},
        {"messages", messages},
    };
}

static Conversation conversationFromJson(const QJsonObject &object)
{
    Conversation conversation;
    conversation.id = object.value("id").toString(newId("conv"));
    conversation.title = object.value("title").toString("New chat");
    conversation.provider = object.value("provider").toString();
    conversation.model = object.value("model").toString("Gemma 4 Free");
    conversation.providerCategory = object.value("providerCategory").toString();
    if (conversation.provider.isEmpty()) {
        conversation.provider = ModelCatalog::modelForDisplayName(conversation.model).providerLabel;
    }
    conversation.effort = object.value("effort").toString("Medium");
    conversation.baseEffort = object.value("baseEffort").toString();
    conversation.reasoningMode = object.value("reasoningMode").toString("Standard");
    conversation.systemPrompt = object.value("systemPrompt").toString();
    if (!object.contains("reasoningMode")
        && conversation.effort.compare(QStringLiteral("Pro"), Qt::CaseInsensitive) == 0) {
        const ModelInfo model = ModelCatalog::modelForProviderAndDisplayName(
            conversation.provider, conversation.model);
        if (ModelCatalog::supportsProReasoning(model)) {
            conversation.reasoningMode = QStringLiteral("Pro");
            conversation.effort = QStringLiteral("Medium");
        } else {
            conversation.effort = model.provider == ApiProvider::OpenAIResponses
                ? QStringLiteral("High")
                : QStringLiteral("Extra High");
        }
    }
    conversation.createdAt = QDateTime::fromString(object.value("createdAt").toString(), Qt::ISODateWithMs);
    conversation.updatedAt = QDateTime::fromString(object.value("updatedAt").toString(), Qt::ISODateWithMs);
    if (!conversation.createdAt.isValid()) {
        conversation.createdAt = QDateTime::currentDateTimeUtc();
    }
    if (!conversation.updatedAt.isValid()) {
        conversation.updatedAt = conversation.createdAt;
    }
    for (const auto &messageValue : object.value("messages").toArray()) {
        conversation.messages.append(ChatSerializer::messageFromStoreJson(messageValue.toObject()));
    }
    return conversation;
}

QString ConversationStore::storagePath()
{
    if (QStandardPaths::isTestModeEnabled()) {
        static const QTemporaryDir history;
        return history.filePath("conversations.json");
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + "/conversations.json";
}

QList<Conversation> ConversationStore::load()
{
    QFile file(storagePath());
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    QList<Conversation> conversations;
    for (const auto &value : doc.object().value("conversations").toArray()) {
        conversations.append(conversationFromJson(value.toObject()));
    }
    std::sort(conversations.begin(), conversations.end(), [](const Conversation &a, const Conversation &b) {
        return a.updatedAt > b.updatedAt;
    });
    return conversations;
}

bool ConversationStore::saveAll(const QList<Conversation> &conversations)
{
    QJsonArray array;
    for (const Conversation &conversation : conversations) {
        array.append(conversationToJson(conversation));
    }
    QSaveFile file(storagePath());
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const auto json = QJsonDocument(QJsonObject{{"conversations", array}}).toJson(QJsonDocument::Indented);
    return file.write(json) == json.size() && file.commit();
}

bool ConversationStore::upsert(const Conversation &conversation)
{
    QList<Conversation> conversations = load();
    updateRecents(conversations, conversation);
    return saveAll(conversations);
}

void ConversationStore::updateRecents(QList<Conversation> &conversations, const Conversation &conversation)
{
    bool replaced = false;
    for (Conversation &existing : conversations) {
        if (existing.id == conversation.id) {
            existing = conversation;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        conversations.prepend(conversation);
    }
    std::sort(conversations.begin(), conversations.end(), [](const Conversation &a, const Conversation &b) {
        return a.updatedAt > b.updatedAt;
    });
    while (conversations.size() > 100) {
        conversations.removeLast();
    }
}

QVariantList ConversationStore::recentsAsVariant(const QList<Conversation> &conversations)
{
    QVariantList rows;
    for (const Conversation &conversation : conversations) {
        QVariantMap row;
        row["id"] = conversation.id;
        row["title"] = conversation.title;
        row["updatedAt"] = conversation.updatedAt.toLocalTime().toString("MMM d, h:mm");
        rows.append(row);
    }
    return rows;
}

} // namespace MyChatty
