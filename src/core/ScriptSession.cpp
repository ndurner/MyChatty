#include "ScriptSession.h"
#include "ConversationFileStore.h"
#include "ThreadTools.h"
#ifdef Q_OS_WIN
#include "ComTools.h"
#include <QScopeGuard>
#include <QtEndian>
#include <qt_windows.h>
#endif
#include <QBuffer>
#include <QImageReader>

#include <QEventLoop>
#include <QFile>
#include <QJSEngine>
#include <QJsonDocument>
#include <QThread>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>

namespace MyChatty {
namespace {

QJsonObject failure(const QString &message)
{
    return {{"success", false}, {"error", message}};
}

#ifdef Q_OS_WIN
QByteArray renderEmf(const QByteArray &bits)
{
    auto emf = SetEnhMetaFileBits(UINT(bits.size()), reinterpret_cast<const BYTE *>(bits.constData()));
    if (!emf)
        return {};
    auto release = qScopeGuard([&] { DeleteEnhMetaFile(emf); });
    ENHMETAHEADER header{};
    if (!GetEnhMetaFileHeader(emf, sizeof(header), &header))
        return {};
    // The EMF frame is measured in hundredths of a millimeter.
    const auto frame = header.rclFrame;
    const double w = double(frame.right) - frame.left, h = double(frame.bottom) - frame.top;
    if (w <= 0 || h <= 0)
        return {};
    const double scale = qMin(144.0 / 2540, 2400.0 / qMax(w, h));
    const int width = qMax(1, qRound(w * scale)), height = qMax(1, qRound(h * scale));
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    auto dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return {};
    auto deleteDc = qScopeGuard([&] { DeleteDC(dc); });
    void *pixels = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap)
        return {};
    auto previous = SelectObject(dc, bitmap);
    auto cleanup = qScopeGuard([&] { SelectObject(dc, previous); DeleteObject(bitmap); });
    RECT rect{0, 0, width, height};
    if (!previous || !PatBlt(dc, 0, 0, width, height, WHITENESS) || !PlayEnhMetaFile(dc, emf, &rect))
        return {};
    GdiFlush();
    QImage image(static_cast<uchar *>(pixels), width, height, QImage::Format_RGB32);
    QBuffer jpeg;
    jpeg.open(QIODevice::WriteOnly);
    if (!image.save(&jpeg, "JPEG", 92))
        return {};
    return jpeg.data();
}

#endif

class ScriptHost : public QObject {
    Q_OBJECT
public:
    std::function<QJsonObject(const QString &, const QJsonObject &)> execute;
    QJsonArray images;
    qsizetype imageBytes = 0;

    Q_INVOKABLE QString emitImage(QByteArray bytes)
    {
        if (images.size() >= 4)
            return "Image output exceeds 4 images or 8 MiB";
#ifdef Q_OS_WIN
        // EMR_HEADER contains the EMF signature at offset 40 and nBytes at 48.
        const auto *data = bytes.constData();
        if (bytes.size() >= 44 && qFromLittleEndian<quint32>(data) == EMR_HEADER
            && qFromLittleEndian<quint32>(data + 40) == ENHMETA_SIGNATURE) {
            if (bytes.size() > 32 * 1024 * 1024)
                return "EMF input exceeds 32 MiB";
            if (bytes.size() < 88 || qFromLittleEndian<quint32>(data + 48) != bytes.size())
                return "Invalid EMF length";
            bytes = renderEmf(bytes);
            if (bytes.isEmpty())
                return "Cannot render EMF";
        }
#endif
        if (bytes.size() > 8 * 1024 * 1024 - imageBytes)
            return "Image output exceeds 4 images or 8 MiB";
        const auto format = bytes.startsWith("\x89PNG\r\n\x1a\n") ? "png"
            : bytes.startsWith("\xff\xd8\xff") ? "jpeg" : "";
        if (!*format) {
#ifdef Q_OS_WIN
            return "Expected PNG, JPEG or EMF bytes";
#else
            return "Expected PNG or JPEG bytes";
#endif
        }
        QBuffer buffer;
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer, format);
        reader.setAutoDetectImageFormat(false);
        const auto size = reader.size();
        if (size.isEmpty() || qint64(size.width()) * size.height() > 16000000 || reader.read().isNull())
            return "Invalid image or more than 16 megapixels";
        imageBytes += bytes.size();
        images.append(QJsonObject{{"mime", QString("image/") + format},
                                  {"data", QString::fromLatin1(bytes.toBase64())}});
        return {};
    }

    Q_INVOKABLE QString toolCatalog() const
    {
        QJsonArray catalog;
        if (execute) {
            for (const auto &definition : ThreadTools::definitions())
                catalog.append(definition);
        }
        return QString::fromUtf8(QJsonDocument(catalog).toJson(QJsonDocument::Compact));
    }

    Q_INVOKABLE QString callTool(const QString &name, const QString &json) const
    {
        const auto args = QJsonDocument::fromJson(json.toUtf8());
        const auto result = execute && args.isObject()
            ? execute(name, args.object()) : failure("Expected a tool and an argument object.");
        return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    }

    Q_INVOKABLE QByteArray encode(const QString &text, const QString &encoding) const
    {
        if (encoding == "hex")
            return QByteArray::fromHex(text.toLatin1());
        if (encoding == "base64")
            return QByteArray::fromBase64(text.toLatin1());
        return text.toUtf8();
    }

    Q_INVOKABLE QString decode(const QByteArray &bytes, const QString &encoding) const
    {
        if (encoding == "hex")
            return QString::fromLatin1(bytes.toHex());
        if (encoding == "base64")
            return QString::fromLatin1(bytes.toBase64());
        return QString::fromUtf8(bytes);
    }

    Q_INVOKABLE void print(const QString &value)
    {
        m_output.append(value);
    }

    QString output() const
    {
        return m_output.join('\n') + (m_output.isEmpty() ? QString() : QStringLiteral("\n"));
    }

    Q_INVOKABLE bool fetch(const QString &rawUrl, const QJSValue &callback)
    {
        const QUrl url(rawUrl, QUrl::StrictMode);
        if (!ScriptSession::validUrl(url))
            return false;
        callbacks.insert(++lastId, callback);
        requests.append({lastId, url});
        return true;
    }

    QList<ScriptSession::Request> requests;
    QHash<int, QJSValue> callbacks;

private:
    int lastId = 0;
    QStringList m_output;
};

} // namespace

bool ScriptSession::validUrl(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty()
        && (url.scheme() == "https" || url.scheme() == "http");
}

class ScriptWorker final : public QThread {
    Q_OBJECT
public:
    ScriptWorker(QString id, QString code, const SharedFolders &folders, const QList<Conversation> &threads)
        : conversationId(std::move(id)), source(std::move(code)), sharedFolders(folders), threads(threads) {}

    void resolveThreadAccess(bool approved)
    {
        std::lock_guard lock(mutex);
        decision = approved;
        changed.notify_one();
    }

    // Called directly from the controller thread. A queued interrupt could
    // never run while evaluate() or a Promise callback is busy.
    void cancel()
    {
        std::lock_guard lock(mutex);
        cancelled = true;
        if (active)
            active->setInterrupted(true);
        changed.notify_one();
    }

    void resume(int id, QVariantMap data, QString error)
    {
        std::lock_guard lock(mutex);
        replies.append({id, std::move(data), std::move(error)});
        changed.notify_one();
    }

signals:
    void threadAccessRequested(const QString &name, const QString &threadId);
    void fetchRequested(const QList<MyChatty::ScriptSession::Request> &requests);
    void completed(const QJsonObject &output);

private:
    struct Reply {
        int id;
        QVariantMap data;
        QString error;
    };

    const QString conversationId;
    const QString source;
    const SharedFolders sharedFolders;
    const QList<Conversation> threads;
    std::optional<bool> decision;
    std::mutex mutex;
    std::condition_variable changed;
    QList<Reply> replies;
    bool cancelled = false;
    QJSEngine *active = nullptr;

    void run() override
    {
#ifdef Q_OS_WIN
        ComApartment apartment;
#endif
        QJSEngine engine;
        {
            std::lock_guard lock(mutex);
            if (cancelled) {
                emit completed(failure("JavaScript cancelled"));
                return;
            }
            active = &engine;
        }
#ifdef Q_OS_WIN
        ComTools automation(engine, apartment);
        QJSEngine::setObjectOwnership(&automation, QJSEngine::CppOwnership);
        const auto output = evaluate(engine, engine.newQObject(&automation));
#else
        const auto output = evaluate(engine);
#endif
        std::lock_guard lock(mutex);
        active = nullptr;
        emit completed(cancelled ? failure("JavaScript cancelled") : output);
    }

    QJsonObject evaluate(QJSEngine &engine, const QJSValue &automation = {})
    {
        if (source.trimmed().isEmpty())
            return failure("javascript_source_code is required");
        QFile bootstrap(":/ScriptEnvironment.js");
        if (!bootstrap.open(QIODevice::ReadOnly))
            return failure("Cannot load JavaScript environment");

        ConversationFileStore fs(conversationId);
        fs.setSharedFolders(sharedFolders);
        ScriptHost host;
        if (!threads.isEmpty()) {
            host.execute = [this](const QString &name, const QJsonObject &args) {
                const auto id = args.value("threadId").toString();
                if (name == "read_thread" && id.isEmpty())
                    return failure("threadId is required.");
                // Pause only the worker. Fetch replies can queue while the UI asks for access.
                std::unique_lock lock(mutex);
                if (cancelled)
                    return failure("JavaScript cancelled");
                decision.reset();
                emit threadAccessRequested(name, id);
                changed.wait(lock, [this] { return cancelled || decision.has_value(); });
                if (cancelled || !*decision)
                    return failure("Conversation access denied.");
                lock.unlock();
                return ThreadTools::execute(threads, name, args);
            };
        }
        QJSEngine::setObjectOwnership(&host, QJSEngine::CppOwnership);
        QJSEngine::setObjectOwnership(&fs, QJSEngine::CppOwnership);
        auto initialize = engine.evaluate(QString::fromUtf8(bootstrap.readAll()), bootstrap.fileName());
        if (!initialize.isCallable())
            return failure(initialize.toString());
        auto observe = initialize.call({engine.globalObject(), engine.newQObject(&host), engine.newQObject(&fs), automation});
        if (!observe.isCallable())
            return failure(observe.toString());

        auto scriptError = [&host](const QString &message) {
            auto output = failure(message);
            const auto prints = host.output();
            if (!prints.isEmpty())
                output["prints"] = prints;
            return output;
        };
        QJSValue result = engine.evaluate(source, "model-tool.js");
        if (result.isError())
            return scriptError(QStringLiteral("%1:%2: %3").arg(result.property("fileName").toString())
                .arg(result.property("lineNumber").toInt()).arg(result.toString()));

        const bool promise = result.isObject() && result.property("then").isCallable();
        QJSValue outcome;
        if (promise)
            outcome = observe.call({result});

        QEventLoop jobs;
        for (;;) {
            // Promise callbacks and all QJSValues stay on this thread.
            while (!engine.isInterrupted() && jobs.processEvents()) {}
            if (engine.isInterrupted())
                return {};
            if (promise && outcome.property("done").toBool()) {
                if (outcome.property("failed").toBool())
                    return scriptError("JavaScript promise rejected: " + outcome.property("error").toString());
                result = outcome.property("value");
                break;
            }
            if (host.callbacks.isEmpty()) {
                if (promise)
                    return scriptError("JavaScript promise did not settle");
                break;
            }

            if (!host.requests.isEmpty())
                emit fetchRequested(std::exchange(host.requests, {}));

            // Several downloads may finish before the next callback runs.
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return cancelled || !replies.isEmpty(); });
            if (cancelled)
                return {};
            auto reply = replies.takeFirst();
            lock.unlock();

            auto callback = host.callbacks.take(reply.id);
            const auto returned = callback.call({engine.toScriptValue(reply.data), QJSValue(reply.error)});
            if (returned.isError())
                return scriptError(returned.toString());
        }
        QString prints = host.output();
        if (prints.isEmpty() && !result.isUndefined())
            prints = result.toString() + "\n";
        QJsonObject output{{"success", true}, {"prints", prints}};
        if (!host.images.isEmpty())
            output["images"] = host.images;
        return output;
    }
};

ScriptSession::ScriptSession(QString conversationId)
    : m_conversationId(std::move(conversationId))
{
}

ScriptSession::~ScriptSession()
{
    cancel();
}

void ScriptSession::cancel()
{
    if (m_worker)
        m_worker->cancel();
}

void ScriptSession::start(const QString &source, const SharedFolders &folders, const QList<Conversation> &threads)
{
    auto *worker = new ScriptWorker(m_conversationId, source, folders, threads);
    m_worker = worker;
    // The thread cleans itself up after unwinding. Stop never joins it on
    // the GUI thread, even if a native filesystem operation is in progress.
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &ScriptWorker::threadAccessRequested, this, &ScriptSession::threadAccessRequested, Qt::QueuedConnection);
    connect(worker, &ScriptWorker::fetchRequested, this, &ScriptSession::fetchRequested, Qt::QueuedConnection);
    connect(worker, &ScriptWorker::completed, this, &ScriptSession::completed, Qt::QueuedConnection);
    worker->start();
}

void ScriptSession::resolveThreadAccess(bool approved)
{
    if (m_worker)
        m_worker->resolveThreadAccess(approved);
}

void ScriptSession::resume(int id, QVariantMap response, QString error)
{
    if (m_worker)
        m_worker->resume(id, std::move(response), std::move(error));
}

} // namespace MyChatty

#include "ScriptSession.moc"
