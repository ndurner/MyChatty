#pragma once

#include "ChatTypes.h"

#include <QJsonDocument>

namespace MyChatty {

class ChatSerializer {
public:
    static QJsonObject exportConversation(const QList<ChatMessage> &messages, const QString &systemPrompt);
    static QList<ChatMessage> importConversation(const QJsonObject &object, QString *systemPrompt = nullptr);
    static bool importConversation(const QJsonObject &object,
                                   QList<ChatMessage> *messages,
                                   QString *systemPrompt,
                                   QString *errorMessage);
    static QJsonObject messageToStoreJson(const ChatMessage &message);
    static ChatMessage messageFromStoreJson(const QJsonObject &object);
};

} // namespace MyChatty
