#pragma once

#include "ConversationStore.h"

namespace MyChatty::ThreadTools {

QList<QJsonObject> definitions();
QJsonObject execute(const QList<Conversation> &threads, const QString &name, const QJsonObject &args);

} // namespace MyChatty::ThreadTools
