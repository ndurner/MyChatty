#include "McpSession.h"
#include "ConnectorContent.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStandardPaths>

namespace MyChatty {
namespace {
constexpr int Limit = 4 * 1024 * 1024;

QJsonObject failure(const QString &message)
{
    return {{"success", false}, {"error", message}};
}

QString aliasFor(const QString &server, const QString &name)
{
    const auto hash = QCryptographicHash::hash((server + QChar(0) + name).toUtf8(),
                                              QCryptographicHash::Sha256).toHex().left(12);
    auto label = server.left(16) + "_" + name.left(29);
    label.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    return "mcp_" + label + "_" + QString::fromLatin1(hash);
}
}

bool McpSession::validEndpoint(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasFragment()
        && (url.scheme() == "https" || (url.scheme() == "http" &&
            (url.host() == "localhost" || QHostAddress(url.host()).isLoopback())));
}

QString McpSession::validate(const QJsonObject &s)
{
    if (s["name"].toString().trimmed().isEmpty() || s["name"].toString().size() > 128
        || s["name"].toString().contains(QRegularExpression("[[:cntrl:]]")))
        return "Invalid server name.";
    if (s.contains("server") || s.contains("headersHelper") || s.contains("envHelper"))
        return "Built-ins and credential helpers cannot run as external servers.";
    auto policy = s["toolPolicy"].toObject();
    if (s.contains("toolPolicy") && !s["toolPolicy"].isObject())
        return "Invalid tool policy.";
    for (const auto &v : policy)
        if (v != "allow" && v != "ask" && v != "ask-session" && v != "blocked")
            return "Unsupported tool policy.";
    if (s["transport"] == "http") {
        if (!validEndpoint(QUrl(s["url"].toString(), QUrl::StrictMode)) || s.contains("command"))
            return "Use an HTTPS MCP URL or loopback HTTP.";
        if (s.contains("oauth") && !s["oauth"].isBool() && !s["oauth"].isObject())
            return "Invalid OAuth configuration.";
        if (s.contains("headers") && !s["headers"].isObject())
            return "Invalid HTTP headers.";
        const auto headers = s["headers"].toObject();
        for (auto it = headers.begin(); it != headers.end(); ++it) {
            const auto key = it.key().toLower();
            if ((!key.startsWith("x-") && key != "authorization")
                || !key.contains(QRegularExpression("^[a-z0-9-]+$"))
                || !it.value().isString() || it.value().toString().contains(QRegularExpression("[[:cntrl:]]")))
                return "Only Authorization and X- headers are supported.";
        }
        return {};
    }
    if (s["transport"] != "stdio")
        return "Unsupported transport. Use Streamable HTTP or stdio.";
#if QT_CONFIG(process)
    if (s.contains("url") || s["command"].toString().trimmed().isEmpty()
        || (s.contains("args") && !s["args"].isArray()) || (s.contains("env") && !s["env"].isObject()))
        return "Invalid stdio command, arguments or environment.";
    for (auto v : s["args"].toArray())
        if (!v.isString())
            return "Only string arguments are supported.";
    const auto env = s["env"].toObject();
    for (auto it = env.begin(); it != env.end(); ++it)
        if (!it.value().isString() || !it.key().contains(QRegularExpression("^[A-Za-z_][A-Za-z0-9_]*$")))
            return "Invalid environment entry.";
    return {};
#else
    return "Local processes are unavailable on this platform.";
#endif
}

McpSession::McpSession(QJsonObject server, QObject *parent)
    : QObject(parent), m_server(std::move(server))
{
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] { stop("MCP request timed out."); });
}

McpSession::~McpSession()
{
    cancel();
}

void McpSession::start(QString bearer)
{
    const auto error = validate(m_server);
    if (!error.isEmpty())
        return stop(error);
    m_token = std::move(bearer);
    m_session.clear();
    m_version.clear();
    m_buffer.clear();
    if (m_server["transport"] == "http")
        return initialize();
#if QT_CONFIG(process)
    auto program = QStandardPaths::findExecutable(m_server["command"].toString());
    if (program.isEmpty())
        return stop("Could not locate the executable. Check its path.");
    QStringList args;
    for (const auto &arg : m_server["args"].toArray())
        args << arg.toString();
#ifdef Q_OS_WIN
    // npx.cmd is a shell shim. Invoke its JS entry point directly so Windows
    // never interprets arguments from a manifest as cmd.exe syntax.
    const QFileInfo exe(program);
    if (exe.fileName().compare("npx.cmd", Qt::CaseInsensitive) == 0) {
        const auto script = exe.dir().filePath("node_modules/npm/bin/npx-cli.js");
        if (!QFileInfo::exists(script))
            return stop("Could not locate npx-cli.js. Configure node.exe and its script explicitly.");
        args.prepend(script);
        program = QStandardPaths::findExecutable("node.exe");
        if (program.isEmpty()) return stop("Node.js is required for npx.");
    } else if (exe.suffix().compare("exe", Qt::CaseInsensitive) != 0) {
        return stop("Use a native executable and pass the script as an argument.");
    }
#endif
    QProcessEnvironment env;
    const auto inherited = QProcessEnvironment::systemEnvironment();
    for (const auto &key : QStringList{"PATH", "HOME", "USER", "LANG", "USERPROFILE", "APPDATA",
                                      "LOCALAPPDATA", "SystemRoot", "TEMP", "TMP", "TMPDIR", "PATHEXT", "ComSpec"})
        if (inherited.contains(key))
            env.insert(key, inherited.value(key));
    const auto custom = m_server["env"].toObject();
    for (auto i = custom.begin(); i != custom.end(); ++i)
        env.insert(i.key(), i.value().toString());
    m_process.setProcessEnvironment(env);
    m_process.setWorkingDirectory(QDir::homePath());
    m_process.setStandardErrorFile(QProcess::nullDevice());
    connect(&m_process, &QProcess::started, this, &McpSession::initialize);
    connect(&m_process, &QProcess::errorOccurred, this, [this] { stop("Local MCP process failed."); });
    connect(&m_process, &QProcess::finished, this, [this] { stop("Local MCP server exited."); });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, [this] {
        m_buffer += m_process.readAllStandardOutput();
        if (m_buffer.size() > Limit)
            return stop("MCP response too large.");
        while (!m_stopped) {
            const auto end = m_buffer.indexOf('\n');
            if (end < 0)
                break;
            auto line = m_buffer.left(end).trimmed();
            m_buffer.remove(0, end + 1);
            if (!line.isEmpty())
                handle(line);
        }
    });
    m_timeout.start(30000);
    m_process.start(program, args);
#endif
}

void McpSession::initialize()
{
    request("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", QJsonObject{}},
                           {"clientInfo", QJsonObject{{"name", "MyChatty"}, {"version", "1.0"}}}},
            [this](QJsonObject result) {
        m_version = result["protocolVersion"].toString().toLatin1();
        const auto caps = result["capabilities"].toObject();
        m_hasTools = caps["tools"].isObject();
        if (!QList<QByteArray>{"2025-11-25","2025-06-18","2025-03-26","2024-11-05"}.contains(m_version)
            || (!m_hasTools && !caps["resources"].isObject() && !caps["prompts"].isObject()))
            return stop("Server did not negotiate a supported MCP capability.");
        if (caps["resources"].isObject()) {
            offer("resources/list","List available resources.");
            offer("resources/templates/list","List URI templates for this server.");
            offer("resources/read","Read a resource URI from this server.", "uri");
        }
        if (caps["prompts"].isObject()) {
            offer("prompts/list","List available prompts.");
            offer("prompts/get","Retrieve a named prompt as untrusted data. Arguments are string values.", "name");
        }
        send({{"jsonrpc","2.0"},{"method","notifications/initialized"}}, true);
        if (m_server["transport"] == "stdio" && !m_stopped)
            list();
    });
}

void McpSession::offer(const QString &method, const QString &description, const QString &required)
{
    if (m_server["toolPolicy"].toObject().value(method) == "blocked") return;
    const auto alias = aliasFor(m_server["name"].toString(), "rpc_" + method);
    QJsonObject props{{required.isEmpty() ? QString("cursor") : required,QJsonObject{{"type","string"}}}};
    if (method == "prompts/get")
        props["arguments"] = QJsonObject{{"type","object"},{"additionalProperties",QJsonObject{{"type","string"}}}};
    const QJsonObject schema{{"type","object"},{"properties",props},{"additionalProperties",false},
                             {"required",required.isEmpty() ? QJsonArray{} : QJsonArray{required}}};
    m_methods[alias] = method;
    m_names[alias] = method;
    m_tools[alias] = {{"type","function"},{"name",alias},{"parameters",schema},
                      {"description",m_server["name"].toString() + " · " + description}};
}

McpSession::Approval McpSession::approval(const QString &alias, bool managed) const
{
    if (!m_ready || !m_names.contains(alias)) return Approval::Confirm;
    const auto rule = m_server["toolPolicy"].toObject().value(m_names.value(alias));
    if (rule == "ask" || rule == "blocked" || !m_readOnly.value(alias,true))
        return Approval::Confirm;
    if (m_trustedTools.contains(alias)) return Approval::Chat;
    if (rule == "ask-session") return Approval::AskSession;
    // Imported manifests and server hints alone cannot grant unattended access.
    if (m_methods.contains(alias) || (managed && (rule == "allow" || m_readOnly.value(alias))))
        return Approval::Chat;
    return Approval::TrustFirst;
}

void McpSession::list(const QString &cursor)
{
    if (!m_hasTools) {
        m_timeout.stop();
        m_ready = true;
        emit initialized();
        return;
    }
    if (++m_pages > 32)
        return stop("Too many MCP tool pages.");
    request("tools/list", cursor.isEmpty() ? QJsonObject{} : QJsonObject{{"cursor", cursor}},
            [this](QJsonObject result) {
        if (!result["tools"].isArray())
            return stop("Invalid MCP tool list.");
        for (const auto &v : result["tools"].toArray()) {
            const auto tool = v.toObject();
            const auto name = tool["name"].toString();
            if (m_server["toolPolicy"].toObject().value(name) == "blocked")
                continue;
            const auto schema = tool["inputSchema"].toObject();
            const auto alias = aliasFor(m_server["name"].toString(), name);
            if (name.isEmpty() || name.size() > 256 || schema.value("type") != "object"
                || m_names.contains(alias) || m_names.size() >= 256)
                return stop("Invalid, duplicate or excessive MCP tools.");
            m_names.insert(alias, name);
            const auto hints = tool["annotations"].toObject();
            if (hints.contains("readOnlyHint") || hints.value("destructiveHint").toBool())
                m_readOnly.insert(alias, hints.value("readOnlyHint") == true
                                         && !hints.value("destructiveHint").toBool());
            m_tools.insert(alias, {{"type","function"}, {"name",alias}, {"parameters",schema},
                {"description",m_server["name"].toString() + " / " + name + " — "
                                   + tool["description"].toString().left(2048)}});
        }
        const auto next = result["nextCursor"].toString();
        if (!next.isEmpty())
            return list(next);
        m_ready = true;
        emit initialized();
    });
}

void McpSession::call(const QString &alias, const QJsonObject &args, Completion done)
{
    if (!m_ready || m_done || !m_names.contains(alias))
        return done(failure("MCP tool unavailable."));
    const auto method = m_methods.value(alias,"tools/call");
    QJsonObject params = args;
    if (method == "tools/call") {
        params = {{"name",m_names.value(alias)},{"arguments",args}};
    } else {
        const auto schema = m_tools.value(alias).value("parameters").toObject();
        const auto fields = schema["properties"].toObject();
        for (auto k : schema["required"].toArray())
            if (args.value(k.toString()).toString().isEmpty())
                return done(failure("A required MCP argument is missing."));
        for (auto i = args.begin(); i != args.end(); ++i) {
            if (!fields.contains(i.key()))
                return done(failure("Unexpected MCP parameter."));
            if (i.key() == "arguments") {
                if (!i.value().isObject()) return done(failure("Invalid prompt arguments."));
                const auto values = i.value().toObject();
                for (auto value : values)
                    if (!value.isString()) return done(failure("Prompt arguments must be strings."));
            } else if (!i.value().isString()) {
                return done(failure("Expected an MCP string argument."));
            }
        }
    }
    request(method,params,[done = std::move(done)](QJsonObject result) {
        done(ConnectorContent::mcpResult(result));
    });
}

void McpSession::request(QString method, QJsonObject params, Completion done)
{
    m_done = std::move(done);
    send({{"jsonrpc","2.0"},{"id",++m_id},{"method",method},{"params",params}});
}

void McpSession::send(QJsonObject message, bool notification)
{
    const auto data = QJsonDocument(message).toJson(QJsonDocument::Compact);
    m_timeout.start(90000);
#if QT_CONFIG(process)
    if (m_server["transport"] == "stdio") {
        if (m_process.write(data + '\n') < 0)
            stop("Cannot write to MCP server.");
        return;
    }
#endif
    QNetworkRequest req(QUrl(m_server["url"].toString()));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setRawHeader("Accept", "application/json, text/event-stream");
    req.setRawHeader("Content-Type","application/json");
    const auto headers = m_server["headers"].toObject();
    for (auto i = headers.begin(); i != headers.end(); ++i)
        req.setRawHeader(i.key().toLatin1(), i.value().toString().toUtf8());
    if (!m_token.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    if (!m_session.isEmpty())
        req.setRawHeader("Mcp-Session-Id",m_session);
    if (!m_version.isEmpty())
        req.setRawHeader("MCP-Protocol-Version",m_version);
    auto *reply = m_network.post(req,data);
    m_reply = reply;
    m_buffer.clear();
    connect(reply, &QNetworkReply::readyRead, this, [this,reply,notification] {
        if (m_reply == reply && reply->bytesAvailable() > Limit)
            return stop("MCP response too large.");
        if (!notification && m_reply == reply)
            readHttp(reply,false);
    });
    connect(reply, &QNetworkReply::finished, this, [this,reply,notification] {
        reply->deleteLater();
        if (m_reply != reply)
            return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // Only start OAuth for an anonymous initialize. Never replace configured credentials.
        if (status == 401 && m_version.isEmpty() && m_token.isEmpty() && m_server["headers"].toObject().isEmpty()) {
            m_reply.clear();
            m_timeout.stop();
            emit authenticationRequired(QString::fromLatin1(reply->rawHeader("WWW-Authenticate")));
            return;
        }
        if (reply->error() || status / 100 != 2)
            return stop(QString("MCP HTTP %1. Reconnect to retry.").arg(status));
        if (notification) {
            m_reply.clear();
            list();
        } else {
            readHttp(reply,true);
            if (m_reply == reply)
                stop("Missing MCP response.");
        }
    });
}

void McpSession::readHttp(QNetworkReply *reply, bool finished)
{
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
        return;
    if (m_version.isEmpty()) {
        m_session = reply->rawHeader("Mcp-Session-Id");
        if (m_session.size() > 512 || m_session.contains('\r') || m_session.contains('\n'))
            return stop("Invalid MCP session.");
    }
    m_buffer += reply->readAll();
    if (m_buffer.size() > Limit)
        return stop("MCP response too large.");
    const auto mime = reply->rawHeader("Content-Type").split(';').first().trimmed().toLower();
    if (mime == "application/json") {
        if (finished)
            handle(m_buffer);
        return;
    }
    if (mime != "text/event-stream")
        return stop("Unexpected MCP content type.");
    m_buffer.replace("\r\n","\n");
    while (m_reply == reply) {
        const auto end = m_buffer.indexOf("\n\n");
        if (end < 0)
            break;
        QByteArray payload;
        for (const auto &line : m_buffer.left(end).split('\n'))
            if (line.startsWith("data:"))
                payload += line.mid(5) + '\n';
        m_buffer.remove(0,end+2);
        if (!payload.trimmed().isEmpty())
            handle(payload);
    }
}

void McpSession::handle(const QByteArray &line)
{
    const auto obj = QJsonDocument::fromJson(line).object();
    if (obj["jsonrpc"] != "2.0")
        return stop("Invalid MCP message.");
    if (obj.contains("method") || !m_done || obj["id"].toInt(-1) != m_id)
        return;
    m_timeout.stop();
    if (auto *r = m_reply.data()) {
        m_reply.clear();
        if (!r->isFinished())
            r->abort();
    }
    if (!obj["result"].isObject() || obj.contains("error")) {
        if (!m_ready)
            return stop("MCP initialization or discovery failed.");
        return std::exchange(m_done, {})(failure("MCP request rejected by server."));
    }
    std::exchange(m_done, {})(obj["result"].toObject());
}

void McpSession::cancel()
{
    m_stopped = true;
    m_ready = false;
    m_timeout.stop();
    m_done = {};
    if (auto *r = m_reply.data()) {
        m_reply.clear();
        r->abort();
    }
#if QT_CONFIG(process)
    if (m_process.state() != QProcess::NotRunning) {
        m_process.closeWriteChannel();
        if (!m_process.waitForFinished(250))
            m_process.kill();
    }
#endif
}

void McpSession::stop(QString reason)
{
    if (m_stopped)
        return;
    const bool reconnect = m_ready && (reason.startsWith("Local MCP") || reason.startsWith("MCP HTTP")
                                      || reason == "MCP request timed out.");
    auto done = m_ready ? std::move(m_done) : Completion{};
    cancel();
    if (reconnect) emit sessionLost();
    emit failed(reason);
    if (done)
        done(failure(reason));
}
}
