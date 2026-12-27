#include "ChatSerializer.h"

#include <QJsonDocument>

namespace MyChatty {

static QJsonObject exportAttachmentPart(const Attachment &attachment, const QString &data)
{
    if (attachment.isImage()) {
        return {
            {"type", "image_url"},
            {"image_url", QJsonObject{{"url", data}}},
            {"origin", attachment.origin},
        };
    }
    return {
        {"type", "file"},
        {"file", QJsonObject{
            {"url", data},
            {"name", attachment.fileName},
            {"mime_type", attachment.mimeType},
            {"origin", attachment.origin},
        }},
    };
}

QJsonObject ChatSerializer::exportConversation(const QList<ChatMessage> &messages, const QString &systemPrompt)
{
    QJsonArray exportedMessages;
    if (!systemPrompt.trimmed().isEmpty()) {
        exportedMessages.append(QJsonObject{
            {"role", "system"},
            {"content", systemPrompt.trimmed()},
        });
    }

    for (const ChatMessage &message : messages) {
        if (message.text.isEmpty() && message.attachments.isEmpty()) {
            continue;
        }

        if (message.isUser() && !message.attachments.isEmpty()) {
            QJsonArray content;
            if (!message.text.trimmed().isEmpty()) {
                content.append(QJsonObject{{"type", "text"}, {"text", message.text}});
            }
            for (const Attachment &attachment : message.attachments) {
                const QString data = attachment.dataUrl();
                if (data.isEmpty()) {
                    continue;
                }
                content.append(exportAttachmentPart(attachment, data));
            }
            if (content.isEmpty()) {
                continue;
            }
            exportedMessages.append(QJsonObject{{"role", message.role}, {"content", content}});
        } else {
            exportedMessages.append(QJsonObject{{"role", message.role}, {"content", message.text}});
        }
    }

    return QJsonObject{{"messages", exportedMessages}};
}

namespace {

constexpr qint64 MaxEmbeddedFileBytes = 15 * 1000 * 1000;
constexpr qint64 MaxEmbeddedImageBytes = 100 * 1000 * 1000;

bool decodeDataUrl(const QString &dataUrl, qint64 maxBytes, QByteArray *bytes, QString *mimeType)
{
    if (!dataUrl.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        return false;
    }
    const qsizetype comma = dataUrl.indexOf(',');
    if (comma < 0) {
        return false;
    }
    const QString metadata = dataUrl.mid(5, comma - 5);
    if (!metadata.endsWith(QStringLiteral(";base64"), Qt::CaseInsensitive)) {
        return false;
    }
    const QByteArray encoded = dataUrl.mid(comma + 1).toLatin1();
    const QByteArray decoded = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if ((decoded.isEmpty() && !encoded.isEmpty()) || decoded.size() > maxBytes) {
        return false;
    }
    *bytes = decoded;
    *mimeType = metadata.left(metadata.size() - 7);
    if (mimeType->isEmpty()) {
        *mimeType = QStringLiteral("application/octet-stream");
    }
    return true;
}

bool attachmentFromPart(const QJsonObject &part, Attachment *attachment, QString *errorMessage)
{
    const QString type = part.value(QStringLiteral("type")).toString();
    QString dataUrl;
    QString fileName;
    QString declaredMimeType;
    if (type == QStringLiteral("image_url")) {
        dataUrl = part.value(QStringLiteral("image_url")).toObject().value(QStringLiteral("url")).toString();
        fileName = QStringLiteral("image");
    } else if (type == QStringLiteral("file")) {
        const QJsonObject file = part.value(QStringLiteral("file")).toObject();
        dataUrl = file.value(QStringLiteral("url")).toString();
        fileName = file.value(QStringLiteral("name")).toString(QStringLiteral("attachment"));
        declaredMimeType = file.value(QStringLiteral("mime_type")).toString();
    } else {
        return false;
    }

    QByteArray bytes;
    QString mimeType;
    const qint64 maxBytes = type == QStringLiteral("image_url")
        ? MaxEmbeddedImageBytes : MaxEmbeddedFileBytes;
    if (!decodeDataUrl(dataUrl, maxBytes, &bytes, &mimeType)) {
        *errorMessage = type == QStringLiteral("image_url")
            ? QStringLiteral("An embedded image is not a valid base64 data URL or exceeds 100 MB.")
            : QStringLiteral("An embedded file is not a valid base64 data URL or exceeds 15 MB.");
        return false;
    }
    if (!declaredMimeType.isEmpty()) {
        mimeType = declaredMimeType;
    }

    attachment->id = newId(QStringLiteral("att"));
    attachment->url = QUrl(dataUrl);
    attachment->fileName = fileName;
    attachment->mimeType = mimeType;
    attachment->origin = QStringLiteral("import");
    return true;
}

} // namespace

bool ChatSerializer::importConversation(const QJsonObject &object,
                                        QList<ChatMessage> *messages,
                                        QString *systemPrompt,
                                        QString *errorMessage)
{
    if (messages) {
        messages->clear();
    }
    if (systemPrompt) {
        systemPrompt->clear();
    }
    if (errorMessage) {
        errorMessage->clear();
    }
    if (!object.contains(QStringLiteral("messages")) || !object.value(QStringLiteral("messages")).isArray()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("This is not a current oai_chat export (expected a messages array).");
        }
        return false;
    }

    QList<ChatMessage> importedMessages;
    const QJsonArray exportedMessages = object.value("messages").toArray();
    for (const auto &value : exportedMessages) {
        if (!value.isObject()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("A message in the export is not an object.");
            }
            return false;
        }
        const QJsonObject source = value.toObject();
        const QString role = source.value("role").toString();
        if (role != QStringLiteral("system") && role != QStringLiteral("user")
            && role != QStringLiteral("assistant")) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("The export contains an unsupported message role.");
            }
            return false;
        }
        if (role == "system") {
            if (!source.value(QStringLiteral("content")).isString()) {
                if (errorMessage) {
                    *errorMessage = QStringLiteral("The system message must contain text.");
                }
                return false;
            }
            if (systemPrompt) {
                *systemPrompt = source.value("content").toString();
            }
            continue;
        }

        ChatMessage message;
        message.id = newId("msg");
        message.role = role;
        message.createdAt = QDateTime::currentDateTimeUtc();

        const QJsonValue content = source.value("content");
        if (content.isString()) {
            message.text = content.toString();
        } else if (content.isArray()) {
            QStringList textParts;
            for (const auto &partValue : content.toArray()) {
                if (!partValue.isObject()) {
                    if (errorMessage) {
                        *errorMessage = QStringLiteral("A message content part is not an object.");
                    }
                    return false;
                }
                const QJsonObject part = partValue.toObject();
                if (part.value("type").toString() == "text" || part.value("type").toString() == "input_text") {
                    const QString text = part.value(QStringLiteral("text")).toString(
                        part.value(QStringLiteral("content")).toString());
                    if (!text.isEmpty()) {
                        textParts.append(text);
                    }
                } else if (part.value(QStringLiteral("type")).toString() == QStringLiteral("image_url")
                           || part.value(QStringLiteral("type")).toString() == QStringLiteral("file")) {
                    Attachment attachment;
                    QString attachmentError;
                    if (!attachmentFromPart(part, &attachment, &attachmentError)) {
                        if (errorMessage) {
                            *errorMessage = attachmentError;
                        }
                        return false;
                    }
                    message.attachments.append(attachment);
                } else {
                    if (errorMessage) {
                        *errorMessage = QStringLiteral("The export contains an unsupported message content type.");
                    }
                    return false;
                }
            }
            message.text = textParts.join("\n");
        } else {
            if (errorMessage) {
                *errorMessage = QStringLiteral("A message must contain text or a content array.");
            }
            return false;
        }
        importedMessages.append(message);
    }
    if (importedMessages.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The export contains no conversation messages.");
        }
        return false;
    }
    if (messages) {
        *messages = importedMessages;
    }
    return true;
}

QList<ChatMessage> ChatSerializer::importConversation(const QJsonObject &object, QString *systemPrompt)
{
    QList<ChatMessage> messages;
    importConversation(object, &messages, systemPrompt, nullptr);
    return messages;
}

QJsonObject ChatSerializer::messageToStoreJson(const ChatMessage &message)
{
    QJsonArray attachments;
    for (const Attachment &attachment : message.attachments) {
        attachments.append(attachment.toJsonMetadata());
    }
    return {
        {"id", message.id},
        {"role", message.role},
        {"text", message.text},
        {"createdAt", message.createdAt.toUTC().toString(Qt::ISODateWithMs)},
        {"reasoning", message.reasoning},
        {"reasoningEffort", message.reasoningEffort},
        {"approval", message.approval},
        {"attachments", attachments},
        {"rawOutputItems", message.rawOutputItems},
        {"toolIndicators", message.toolIndicators},
        {"toolReviews", message.toolReviews},
        {"rawResponse", message.rawResponse},
    };
}

ChatMessage ChatSerializer::messageFromStoreJson(const QJsonObject &object)
{
    ChatMessage message;
    message.id = object.value("id").toString(newId("msg"));
    message.role = object.value("role").toString();
    message.text = object.value("text").toString();
    message.createdAt = QDateTime::fromString(object.value("createdAt").toString(), Qt::ISODateWithMs);
    if (!message.createdAt.isValid()) {
        message.createdAt = QDateTime::currentDateTimeUtc();
    }
    message.reasoning = object.value("reasoning").toString();
    message.reasoningEffort = object.value("reasoningEffort").toString();
    message.approval = object.value("approval").toObject();
    message.rawOutputItems = object.value("rawOutputItems").toArray();
    message.toolIndicators = object.value("toolIndicators").toArray();
    message.toolReviews = object.contains("toolReviews") ? object.value("toolReviews").toArray()
                                                        : object.value("lunaReviews").toArray();
    message.rawResponse = object.value("rawResponse").toObject();

    for (const auto &attachmentValue : object.value("attachments").toArray()) {
        const QJsonObject source = attachmentValue.toObject();
        Attachment attachment;
        attachment.id = source.value("id").toString(newId("att"));
        attachment.url = QUrl(source.value("url").toString());
        attachment.localPath = source.value("path").toString();
        attachment.fileName = source.value("fileName").toString();
        attachment.mimeType = source.value("mimeType").toString();
        attachment.origin = source.value("origin").toString();
        message.attachments.append(attachment);
    }
    return message;
}

} // namespace MyChatty
