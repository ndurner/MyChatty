#pragma once

#include "ChatTypes.h"

#include <QObject>
#include <QVariantList>

namespace MyChatty {

struct Conversation {
    QString id;
    QString title;
    QString provider;
    QString model;
    QString providerCategory;
    QString effort;
    QString baseEffort;
    QString reasoningMode = QStringLiteral("Standard");
    QString systemPrompt;
    QDateTime createdAt;
    QDateTime updatedAt;
    QList<ChatMessage> messages;
};

class ConversationStore {
public:
    static QList<Conversation> load();
    static bool saveAll(const QList<Conversation> &conversations);
    static bool upsert(const Conversation &conversation);
    static void updateRecents(QList<Conversation> &conversations, const Conversation &conversation);
    static QString storagePath();
    static QVariantList recentsAsVariant(const QList<Conversation> &conversations);
};

} // namespace MyChatty
