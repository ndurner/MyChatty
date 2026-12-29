#pragma once

#include "ChatTypes.h"

#include <QMap>
#include <QObject>
#include <QStringList>
#include <QVariant>

namespace MyChatty {

using SharedFolders = QMap<QString, QString>; // mount name -> canonical local directory

class ConversationFileStore : public QObject {
    Q_OBJECT
public:
    explicit ConversationFileStore(QString conversationId, QObject *parent = nullptr);

    void setSharedFolders(const SharedFolders &folders) { m_sharedFolders = folders; }
    QString rootPath() const;
    QString homePath() const;
    QString importAttachment(const Attachment &attachment) const;
    QString importDataAttachment(const QString &fileName, const QByteArray &bytes) const;

    Q_INVOKABLE QVariantMap pathCatalog() const;
    Q_INVOKABLE bool isDirectory(const QString &path) const;
    Q_INVOKABLE QVariantMap stat(const QString &path) const;
    Q_INVOKABLE bool makeDirectory(const QString &path, bool recursive);
    Q_INVOKABLE QStringList list(const QString &path = QStringLiteral("/workspace")) const;
    Q_INVOKABLE QVariant readBytes(const QString &path) const;
    Q_INVOKABLE bool writeBytes(const QString &path, const QByteArray &bytes);
    Q_INVOKABLE QVariant readText(const QString &path) const;
    Q_INVOKABLE bool writeText(const QString &path, const QString &content);
    Q_INVOKABLE bool exists(const QString &path) const;
    Q_INVOKABLE bool remove(const QString &path);

private:
    enum class Access { Read, Write, Import };
    enum class VirtualDirectory { None, Root, Mounts };
    QString resolvePath(const QString &path, Access access = Access::Read, bool createParents = false,
                        VirtualDirectory *directory = nullptr) const;
    QString safeFileName(const QString &fileName) const;

    SharedFolders m_sharedFolders;
    QString m_conversationId;
};

} // namespace MyChatty
