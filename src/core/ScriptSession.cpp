#include "ScriptSession.h"
#include "ConversationFileStore.h"

#include <QEventLoop>
#include <QFile>
#include <QJSEngine>
#include <QThread>

#include <condition_variable>
#include <mutex>
#include <utility>

namespace MyChatty {
namespace {

QJsonObject failure(const QString &message)
{
    return {{"success", false}, {"error", message}};
}

class ScriptHost : public QObject {
    Q_OBJECT
public:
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
    ScriptWorker(QString id, QString code, const SharedFolders &folders)
        : conversationId(std::move(id)), source(std::move(code)), sharedFolders(folders) {}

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
    std::mutex mutex;
    std::condition_variable changed;
    QList<Reply> replies;
    bool cancelled = false;
    QJSEngine *active = nullptr;

    void run() override
    {
        QJSEngine engine;
        {
            std::lock_guard lock(mutex);
            if (cancelled) {
                emit completed(failure("JavaScript cancelled"));
                return;
            }
            active = &engine;
        }
        const auto output = evaluate(engine);
        std::lock_guard lock(mutex);
        active = nullptr;
        emit completed(cancelled ? failure("JavaScript cancelled") : output);
    }

    QJsonObject evaluate(QJSEngine &engine)
    {
        if (source.trimmed().isEmpty())
            return failure("javascript_source_code is required");
        QFile bootstrap(":/ScriptEnvironment.js");
        if (!bootstrap.open(QIODevice::ReadOnly))
            return failure("Cannot load JavaScript environment");

        ScriptHost host;
        ConversationFileStore fs(conversationId);
        fs.setSharedFolders(sharedFolders);
        QJSEngine::setObjectOwnership(&host, QJSEngine::CppOwnership);
        QJSEngine::setObjectOwnership(&fs, QJSEngine::CppOwnership);
        auto initialize = engine.evaluate(QString::fromUtf8(bootstrap.readAll()), bootstrap.fileName());
        if (!initialize.isCallable())
            return failure(initialize.toString());
        auto observe = initialize.call({engine.globalObject(), engine.newQObject(&host), engine.newQObject(&fs)});
        if (!observe.isCallable())
            return failure(observe.toString());

        QJSValue result = engine.evaluate(source, "model-tool.js");
        if (result.isError())
            return failure(QStringLiteral("%1:%2: %3").arg(result.property("fileName").toString())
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
                    return failure("JavaScript promise rejected: " + outcome.property("error").toString());
                result = outcome.property("value");
                break;
            }
            if (host.callbacks.isEmpty()) {
                if (promise)
                    return failure("JavaScript promise did not settle");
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
                return failure(returned.toString());
        }
        QString prints = host.output();
        if (prints.isEmpty() && !result.isUndefined())
            prints = result.toString() + "\n";
        return {{"success", true}, {"prints", prints}};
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

void ScriptSession::start(const QString &source, const SharedFolders &folders)
{
    auto *worker = new ScriptWorker(m_conversationId, source, folders);
    m_worker = worker;
    // The thread cleans itself up after unwinding. Stop never joins it on
    // the GUI thread, even if a native filesystem operation is in progress.
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &ScriptWorker::fetchRequested, this, &ScriptSession::fetchRequested, Qt::QueuedConnection);
    connect(worker, &ScriptWorker::completed, this, &ScriptSession::completed, Qt::QueuedConnection);
    worker->start();
}

void ScriptSession::resume(int id, QVariantMap response, QString error)
{
    if (m_worker)
        m_worker->resume(id, std::move(response), std::move(error));
}

} // namespace MyChatty

#include "ScriptSession.moc"
