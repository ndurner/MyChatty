#include "ConnectorContent.h"

#include <QBuffer>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QXmlStreamReader>
#ifdef MYCHATTY_ZIP
#include <QtCore/private/qzipreader_p.h>
#endif
#ifdef MYCHATTY_PDF
#include <QPdfDocument>
#include <QPdfSelection>
#endif

namespace MyChatty::ConnectorContent {
namespace {
constexpr int MaxText = 100000;

QString officeText(QBuffer &buffer)
{
    QString text;
#ifdef MYCHATTY_ZIP
    QZipReader zip(&buffer);
    if (zip.count() > 4096) return {};
    QStringList parts, strings;
    int total = 0;
    const QRegularExpression allowed("^(word/document|ppt/slides/slide[0-9]+|xl/sharedStrings|xl/worksheets/sheet[0-9]+)\\.xml$");
    for (const auto &info : zip.fileInfoList()) {
        if (!info.isFile || !allowed.match(info.filePath).hasMatch()) continue;
        if (info.size < 0 || info.size > 2 * MaxBytes - total || parts.contains(info.filePath))
            return {};
        total += int(info.size);
        parts.append(info.filePath);
    }
    parts.sort(); // Shared strings precede worksheets.
    for (const auto &part : parts) {
        QXmlStreamReader xml(zip.fileData(part));
        QString value;
        bool shared = false;
        while (!xml.atEnd() && text.size() < MaxText) {
            xml.readNext();
            if (xml.isDTD() || xml.isEntityReference()) return {};
            const auto tag = xml.name();
            if (xml.isStartElement()) {
                if (tag == u"c") shared = xml.attributes().value("t") == u"s";
                if (tag == u"t" || tag == u"v") {
                    auto content = xml.readElementText();
                    if (part == "xl/sharedStrings.xml") value += content;
                    else if (shared && tag == u"v") text += strings.value(content.toInt());
                    else text += content;
                }
            } else if (xml.isEndElement()) {
                if (tag == u"p" || tag == u"row") text += '\n';
                if (tag == u"c") text += '\t';
                if (tag == u"si") {
                    if (strings.size() > 100000) return {};
                    strings.append(value);
                    value.clear();
                }
            }
        }
        if (xml.hasError()) return {};
        if (text.size() >= MaxText) break;
    }
#else
    Q_UNUSED(buffer)
#endif
    return text;
}

QJsonObject error(QString message)
{
    return {{"success",false},{"error",message}};
}
}

QJsonObject extract(const QByteArray &bytes, QString mime, const QString &filename)
{
    if (bytes.size() > MaxBytes) return error("Content exceeds 8 MiB.");
    mime = mime.section(';',0,0).trimmed().toLower();
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    if (mime.startsWith("image/")) {
        QImageReader reader(&buffer);
        const auto format = reader.format().toLower();
        const auto size = reader.size();
        if (!QList<QByteArray>{"png","jpeg","webp","gif"}.contains(format)
            || !size.isValid() || qint64(size.width())*size.height() > 24000000 || bytes.size() > 3000000)
            return error("Unsupported or oversized image.");
        QJsonObject image{{"mime","image/" + QString::fromLatin1(format)},
                          {"data",QString::fromLatin1(bytes.toBase64())}};
        return {{"success",true},{"images",QJsonArray{image}}};
    }

    QString text;
    if (bytes.startsWith("PK\003\004"))
        text = officeText(buffer);
#ifdef MYCHATTY_PDF
    else if (bytes.startsWith("%PDF-")) {
        QPdfDocument pdf;
        pdf.load(&buffer);
        for (int i = 0; i < pdf.pageCount() && i < 100 && text.size() < MaxText; ++i)
            text += pdf.getAllText(i).text() + '\n';
    }
#endif
    else if (mime.startsWith("text/") || mime == "application/json" || mime == "application/xml"
             || filename.contains(QRegularExpression("\\.(txt|md|json|csv|tsv|xml|log)$",QRegularExpression::CaseInsensitiveOption))
             || (!bytes.contains('\0') && bytes.isValidUtf8() && !bytes.startsWith("%PDF-"))) {
        text = QString::fromUtf8(bytes);
        if (mime == "text/html") text = QTextDocumentFragment::fromHtml(text).toPlainText();
    }
    if (text.isEmpty() && !bytes.isEmpty())
        return error("This file is empty, unsupported or contains no extractable text.");
    return {{"success",true},{"text",text.left(MaxText)},{"truncated",text.size() > MaxText}};
}

QJsonObject mcpResult(const QJsonObject &result)
{
    // Never pass arbitrary top-level keys (notably local image paths) to the
    // provider adapters. An embedded URI is data, never a request to fetch it.
    QJsonObject out{{"success",!result.value("isError").toBool() && !result.contains("error")}};
    QJsonArray images;
    int imageBytes = 0;
    auto normalize = [&](QJsonObject part) {
        const auto type = part.value("type").toString();
        if (type == "resource") {
            part = part.value("resource").toObject();
            part.insert("type","resource");
        }
        if (type == "image" || type == "audio" || part.contains("blob")) {
            const auto encoded = part.take(part.contains("blob") ? "blob" : "data").toString().toLatin1();
            auto bytes = QByteArray::fromBase64Encoding(encoded,QByteArray::AbortOnBase64DecodingErrors);
            if (!bytes) {
                part["error"] = "Invalid embedded content.";
                return part;
            }
            auto decoded = extract(bytes.decoded,part.value("mimeType").toString());
            if (decoded.contains("images")) {
                imageBytes += int(bytes.decoded.size());
                if (imageBytes <= 3000000 && images.size() < 6) {
                    images.append(decoded["images"].toArray().first());
                    part["imageNumber"] = images.size();
                } else part["error"] = "Image limit reached.";
            } else {
                part["extracted"] = decoded;
            }
        }
        return part;
    };
    for (const auto &key : {"content","contents","messages"}) {
        if (!result.value(key).isArray()) continue;
        QJsonArray items;
        for (auto v : result.value(key).toArray()) {
            auto part = v.toObject();
            if (QString(key) == "messages")
                part = {{"role",part.value("role")},{"content",normalize(part.value("content").toObject())}};
            else
                part = normalize(part);
            items.append(part);
        }
        out[key] = items;
    }
    for (const auto &key : {"structuredContent","resources","resourceTemplates","prompts","nextCursor","description","error"})
        if (result.contains(key)) out.insert(key,result.value(key));
    if (QJsonDocument(out).toJson(QJsonDocument::Compact).size() > 256*1024)
        return error("Tool response exceeds 256 KiB. Request a smaller result.");
    if (!images.isEmpty()) out["images"] = images;
    return out;
}
}
