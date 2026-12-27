#pragma once

#include "ChatTypes.h"

#include <QObject>
#include <QStringList>
#include <QVariant>

namespace MyChatty {

class ConversationFileStore : public QObject {
    Q_OBJECT
public:
    explicit ConversationFileStore(QString conversationId, QObject *parent = nullptr);

    QString rootPath() const;
    QString homePath() const;
    QString importAttachment(const Attachment &attachment) const;
    QString importDataAttachment(const QString &fileName, const QByteArray &bytes) const;

    Q_INVOKABLE bool isDirectory(const QString &path) const;
    Q_INVOKABLE bool makeDirectory(const QString &path, bool recursive);
    Q_INVOKABLE QStringList list(const QString &path = QStringLiteral("/")) const;
    Q_INVOKABLE QVariant readBytes(const QString &path) const;
    Q_INVOKABLE bool writeBytes(const QString &path, const QByteArray &bytes);
    Q_INVOKABLE QVariant readText(const QString &path) const;
    Q_INVOKABLE bool writeText(const QString &path, const QString &content);
    Q_INVOKABLE bool exists(const QString &path) const;
    Q_INVOKABLE bool remove(const QString &path);

private:
    enum class Access { Read, Write, Import };
    QString resolvePath(const QString &path, Access access = Access::Read, bool createParents = false) const;
    QString safeFileName(const QString &fileName) const;

    QString m_conversationId;
};

} // namespace MyChatty
