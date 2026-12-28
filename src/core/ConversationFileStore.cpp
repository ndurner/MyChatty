#include "ConversationFileStore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <utility>

namespace MyChatty {
namespace {

bool saveBytes(const QString &path, const QByteArray &bytes)
{
    if (path.isEmpty())
        return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QString filesRoot()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("conversation-files"));
}

} // namespace

ConversationFileStore::ConversationFileStore(QString conversationId, QObject *parent)
    : QObject(parent)
    , m_conversationId(std::move(conversationId))
{
}

QString ConversationFileStore::rootPath() const
{
    static const QRegularExpression safeId(QStringLiteral("^[a-zA-Z0-9_-][a-zA-Z0-9_.-]*$"));
    QString id = m_conversationId;
    if (!safeId.match(id).hasMatch())
        id = "." + QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex());
    return QDir(filesRoot()).filePath(id);
}

QString ConversationFileStore::homePath() const
{
    return QDir(rootPath()).filePath(QStringLiteral("home"));
}

QString ConversationFileStore::safeFileName(const QString &fileName) const
{
    QString name = QFileInfo(fileName).fileName();
    name.replace(QRegularExpression(QStringLiteral("[/\\\\:]")), QStringLiteral("_"));
    return name.isEmpty() || name == "." || name == ".." ? QStringLiteral("attachment") : name;
}

QString ConversationFileStore::resolvePath(const QString &path, Access access, bool createParents,
                                           bool *mountDirectory) const
{
    // Resolve only virtual POSIX paths. Never give a host path to the script.
    if (path.isEmpty() || path.contains(QChar::Null) || path.contains('\\') || path.contains(':'))
        return {};
    QStringList parts;
    for (const auto &part : path.split('/', Qt::SkipEmptyParts)) {
        if (part == ".")
            continue;
        if (part == "..") {
            if (parts.isEmpty())
                return {};
            parts.removeLast();
        } else {
            parts.append(part);
        }
    }
    if (access != Access::Read && parts.isEmpty())
        return {};
    if (access == Access::Write && parts.first().compare("uploads", Qt::CaseInsensitive) == 0)
        return {};

    QString current = homePath();
    if (!m_sharedFolders.isEmpty() && parts.value(0) == "mnt") {
        if (parts.size() == 1) {
            if (mountDirectory)
                *mountDirectory = true;
            return {};
        }
        const auto folder = m_sharedFolders.constFind(parts.at(1));
        if (folder == m_sharedFolders.cend()
            || (access != Access::Read && parts.size() == 2))
            return {};
        current = folder.value();
        const QFileInfo root(current);
        if (!root.isDir() || root.canonicalFilePath() != current)
            return {};
        parts.removeFirst();
        parts.removeFirst();
    } else if (QFileInfo(filesRoot()).isSymLink() || QFileInfo(rootPath()).isSymLink()
               || QFileInfo(current).isSymLink()) {
        return {};
    }
    for (const auto &part : std::as_const(parts)) {
#ifdef Q_OS_WIN
        if (part.endsWith(' ') || part.endsWith('.'))
            return {};
#endif
        current = QDir(current).filePath(part);
        const QFileInfo entry(current);
        if (entry.isSymLink() || entry.isJunction())
            return {};
    }
    if (createParents && !QDir().mkpath(QFileInfo(current).absolutePath()))
        return {};
    return current;
}

QString ConversationFileStore::importAttachment(const Attachment &attachment) const
{
    if (attachment.localPath.isEmpty()) {
        return {};
    }
    QFile source(attachment.localPath);
    if (!source.open(QIODevice::ReadOnly)) {
        return {};
    }

    const QString relative = QStringLiteral("/uploads/%1").arg(safeFileName(attachment.fileName));
    const QString targetPath = resolvePath(relative, Access::Import, true);
    return saveBytes(targetPath, source.readAll()) ? relative : QString();
}

QString ConversationFileStore::importDataAttachment(const QString &fileName, const QByteArray &bytes) const
{
    QString name = safeFileName(fileName);
    QString relative = QStringLiteral("/uploads/%1").arg(name);
    QString targetPath = resolvePath(relative, Access::Import, true);
    for (int suffix = 2; QFileInfo::exists(targetPath); ++suffix) {
        const QFileInfo info(name);
        name = QStringLiteral("%1-%2%3").arg(info.completeBaseName(), QString::number(suffix),
                                             info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix());
        relative = QStringLiteral("/uploads/%1").arg(name);
        targetPath = resolvePath(relative, Access::Import, true);
    }
    return saveBytes(targetPath, bytes) ? targetPath : QString();
}

bool ConversationFileStore::isDirectory(const QString &path) const
{
    bool mountDirectory = false;
    const QString absolute = resolvePath(path, Access::Read, false, &mountDirectory);
    return mountDirectory || (!absolute.isEmpty() && (absolute == homePath() || QFileInfo(absolute).isDir()));
}

QVariantMap ConversationFileStore::stat(const QString &path) const
{
    bool mountDirectory = false;
    const QString absolute = resolvePath(path, Access::Read, false, &mountDirectory);
    if (mountDirectory || (absolute == homePath() && !QFileInfo::exists(absolute)))
        return {{"directory", true}, {"file", false}, {"size", 0}, {"mtimeMs", 0}, {"birthtimeMs", 0}};
    if (absolute.isEmpty())
        return {};
    const QFileInfo info(absolute);
    if (!info.exists())
        return {};
    const auto birth = info.birthTime();
    return {{"directory", info.isDir()}, {"file", info.isFile()}, {"size", info.size()},
            {"mtimeMs", info.lastModified().toMSecsSinceEpoch()},
            {"birthtimeMs", birth.isValid() ? birth.toMSecsSinceEpoch() : 0}};
}

bool ConversationFileStore::makeDirectory(const QString &path, bool recursive)
{
    const QString absolute = resolvePath(path, Access::Write);
    if (absolute.isEmpty())
        return recursive && isDirectory(path);
    if (recursive)
        return QDir().mkpath(absolute);
    const QFileInfo target(absolute);
    if (target.absolutePath() == homePath() && !QDir().mkpath(homePath()))
        return false;
    return QDir().mkdir(absolute);
}

QStringList ConversationFileStore::list(const QString &path) const
{
    bool mountDirectory = false;
    const QString absolute = resolvePath(path, Access::Read, false, &mountDirectory);
    if (mountDirectory)
        return m_sharedFolders.keys();
    if (absolute.isEmpty())
        return {};
    auto entries = QDir(absolute).entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden
                                            | QDir::NoSymLinks, QDir::Name);
    if (absolute == homePath() && !m_sharedFolders.isEmpty() && !entries.contains("mnt")) {
        entries.append("mnt");
        entries.sort();
    }
    return entries;
}

QVariant ConversationFileStore::readBytes(const QString &path) const
{
    const QString absolute = resolvePath(path);
    if (absolute.isEmpty() || !QFileInfo(absolute).isFile())
        return {};
    QFile file(absolute);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return {};
    return bytes.isNull() ? QByteArray("") : bytes;
}

bool ConversationFileStore::writeBytes(const QString &path, const QByteArray &bytes)
{
    return saveBytes(resolvePath(path, Access::Write, true), bytes);
}

QVariant ConversationFileStore::readText(const QString &path) const
{
    const QVariant bytes = readBytes(path);
    return bytes.isValid() ? QVariant(QString::fromUtf8(bytes.toByteArray())) : QVariant();
}

bool ConversationFileStore::writeText(const QString &path, const QString &content)
{
    return writeBytes(path, content.toUtf8());
}

bool ConversationFileStore::exists(const QString &path) const
{
    bool mountDirectory = false;
    const QString absolute = resolvePath(path, Access::Read, false, &mountDirectory);
    return mountDirectory || (!absolute.isEmpty() && (absolute == homePath() || QFileInfo::exists(absolute)));
}

bool ConversationFileStore::remove(const QString &path)
{
    const QString absolute = resolvePath(path, Access::Write);
    return !absolute.isEmpty() && QFile::remove(absolute);
}

} // namespace MyChatty
