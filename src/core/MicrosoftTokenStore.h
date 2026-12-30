#pragma once

#include <QByteArray>

namespace MyChatty::MicrosoftTokenStore {
QByteArray read(const QByteArray &account);
bool write(const QByteArray &account, const QByteArray &token);
bool remove(const QByteArray &account);
} // namespace MyChatty::MicrosoftTokenStore
