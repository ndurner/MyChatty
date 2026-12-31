#include "AnthropicAPI.h"
#include "ApiClient.h"
#include <QNetworkReply>
#include "ApiProtocolAdapter.h"
#include "ChatSerializer.h"
#include "ChatController.h"
#include "ConversationFileStore.h"
#include "ChatTypes.h"
#include "MarkdownRenderer.h"
#include "ModelCatalog.h"
#include "MicrosoftGraph.h"
#include "ConnectorContent.h"
#ifdef MYCHATTY_MICROSOFT365
#include "MicrosoftTokenStore.h"
#endif
#include <QUrlQuery>
#include "DecisionReview.h"
#include "OpenaiResponsesAPI.h"
#include "SseParser.h"
#include "ScriptSession.h"
#include "WebPageText.h"
#include "ThreadTools.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QTcpSocket>
#include <QTcpServer>
#include <QGuiApplication>
#include <iostream>
#include <QImage>
#include <QJsonDocument>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QSettings>
#include <QScopeGuard>
#include <QSemaphore>
#include <QUuid>
#include <QStandardPaths>
#include <QTest>
#include <QTemporaryDir>
#include <QTemporaryFile>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace MyChatty;

static QByteArray fixtureMcpReply(const QJsonObject &msg)
{
    auto tool = [](QString name) {
        return QJsonObject{{"name",name},{"inputSchema",QJsonObject{{"type","object"},{"properties",QJsonObject{}}}}};
    };
    QJsonObject result;
    if (msg["method"] == "initialize")
        result = {{"protocolVersion","2025-11-25"},{"capabilities",QJsonObject{{"tools",QJsonObject{}},
                  {"resources",QJsonObject{}},{"prompts",QJsonObject{}}}}};
    if (msg["method"] == "resources/read")
        result = {{"contents",QJsonArray{QJsonObject{{"text","resource text"}}}}};
    if (msg["method"] == "prompts/get")
        result = {{"messages",QJsonArray{QJsonObject{{"role","user"},{"content",QJsonObject{{"type","text"},{"text","prompt text"}}}}}}};
    if (msg["method"] == "tools/list") {
        auto read = tool("lookup");
        read["annotations"] = QJsonObject{{"readOnlyHint",true}};
        auto change = tool("update");
        change["annotations"] = QJsonObject{{"readOnlyHint",false}};
        result = {{"tools",QJsonArray{tool("echo"),tool("write"),read,change,tool("restricted"),tool("once")}}};
    }
    if (msg["method"] == "tools/call")
        result = {{"structuredContent",msg["params"].toObject()["arguments"]}};
    return QJsonDocument(QJsonObject{{"jsonrpc","2.0"},{"id",msg["id"]},{"result",result}}).toJson(QJsonDocument::Compact);
}

static QJsonObject fixtureMcpPolicy()
{
    return {{"write","blocked"},{"echo","allow"},{"update","allow"},
            {"restricted","ask"},{"once","ask-session"}};
}

static void checkMcpApprovals(McpSession &session, const QString &alias, const QString &server);

static void checkMcp(McpSession &session, const QString &server)
{
    QSignalSpy failure(&session,&McpSession::failed);
    session.start();
    QTRY_VERIFY(session.ready() || !failure.isEmpty());
    QVERIFY2(failure.isEmpty(),qPrintable(failure.value(0).value(0).toString()));
    QCOMPARE(session.tools().size(),10);
    auto lookup = [&](QString method) {
        for (auto alias : session.tools().keys())
            if (session.original(alias) == method) return alias;
        return QString{};
    };
    auto alias = lookup("echo");
    using Mode = McpSession::Approval;
    QVERIFY(lookup("write").isEmpty());
    QCOMPARE(session.approval(alias,true),Mode::Chat);
    QCOMPARE(session.approval(alias,false),Mode::TrustFirst);
    QCOMPARE(session.approval(lookup("lookup"),true),Mode::Chat);
    QCOMPARE(session.approval(lookup("lookup"),false),Mode::TrustFirst);
    QCOMPARE(session.approval(lookup("update"),true),Mode::Confirm);
    QCOMPARE(session.approval(lookup("restricted"),true),Mode::Confirm);
    QCOMPARE(session.approval(lookup("once"),true),Mode::AskSession);
    QCOMPARE(session.approval(lookup("resources/read"),false),Mode::Chat);
    QCOMPARE(session.approval(lookup("prompts/get"),false),Mode::Chat);
    QVERIFY(alias.startsWith("mcp_"));
    QVERIFY(alias.size() <= 64);
    ChatRequest request;
    request.connectorTools = session.tools().values();
    for (auto provider : {ApiProvider::AnthropicMessages,ApiProvider::OpenAIResponses,ApiProvider::OpenRouterChat}) {
        request.model.provider = provider;
        const auto payload = QJsonDocument(protocolAdapter(provider).buildPayload(request)).toJson();
        QVERIFY(payload.contains(alias.toUtf8()));
    }
    QJsonObject reply;
    session.call(alias,{{"message","hello"}},[&](QJsonObject data) { reply = data; });
    QTRY_VERIFY(!reply.isEmpty());
    QCOMPARE(reply["structuredContent"].toObject()["message"].toString(),"hello");
    reply = {};
    session.call(lookup("resources/read"),{{"uri","mem://test"}},[&](auto r) { reply = r; });
    QTRY_VERIFY(!reply.isEmpty());
    QCOMPARE(reply["contents"].toArray().at(0).toObject()["text"].toString(),"resource text");
    reply = {};
    session.call(lookup("prompts/get"),{{"name","hello"}},[&](auto r) { reply = r; });
    QTRY_VERIFY(!reply.isEmpty());
    QCOMPARE(reply["messages"].toArray().at(0).toObject()["content"].toObject()["text"].toString(),"prompt text");
    checkMcpApprovals(session,alias,server);
}

// Feed the real clients fragmented replies without opening a socket.
class FixtureReply final : public QNetworkReply {
public:
    FixtureReply(const QNetworkRequest &request, const QByteArray &body, QObject *parent, int delay, const QUrl &redirect)
        : QNetworkReply(parent)
    {
        setRequest(request);
        setUrl(request.url());
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, redirect.isEmpty() ? 200 : 302);
        if (!redirect.isEmpty())
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, redirect);
        setRawHeader("Mcp-Session-Id", "abc");
        if (request.url().host() == "login.microsoftonline.com")
            setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(delay, this, [this, body] {
            for (int i = 0; i < body.size(); i += 17) {
                buffer.append(body.mid(i, 17));
                emit readyRead();
            }
            setFinished(true);
            emit finished();
        });
    }

    void abort() override { close(); }
    qint64 bytesAvailable() const override { return buffer.size() + QNetworkReply::bytesAvailable(); }

private:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const auto size = qMin<qint64>(maxSize, buffer.size());
        memcpy(data, buffer.constData(), size);
        buffer.remove(0, size);
        return size;
    }
    QByteArray buffer;
};

class FixtureNetwork : public QNetworkAccessManager {
public:
    QList<QByteArray> replies;
    QList<int> delays;
    QList<QUrl> redirects;
    QList<QNetworkRequest> requests;
    QList<QJsonObject> payloads;
    QList<QByteArray> refreshForms;
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *body) override
    {
        requests.append(request);
        const auto bytes = body ? body->readAll() : QByteArray{};
        if (request.url().host() == "login.microsoftonline.com")
            refreshForms.append(bytes);
        payloads.append(QJsonDocument::fromJson(bytes).object());
        return new FixtureReply(request, replies.isEmpty() ? QByteArray() : replies.takeFirst(), this,
                                delays.isEmpty() ? 0 : delays.takeFirst(),
                                redirects.isEmpty() ? QUrl() : redirects.takeFirst());
    }
};

// Only tests wait for asynchronous JavaScript results. No network is used.
static QJsonObject runScript(const QString &id, const QString &source, const QVariantMap &response = {},
                             const SharedFolders &folders = {})
{
    ScriptSession session(id);
    QSignalSpy completed(&session, &ScriptSession::completed);
    QObject::connect(&session, &ScriptSession::fetchRequested, &session, [&](const auto &requests) {
        for (const auto &request : requests)
            session.resume(request.id, response, response.isEmpty() ? "No fixture" : "");
    });
    session.start(source, folders);
    const bool officeSmoke = qEnvironmentVariableIsSet("MYCHATTY_WORD_SMOKE")
        || qEnvironmentVariableIsSet("MYCHATTY_EXCEL_SMOKE");
    if (!completed.wait(officeSmoke ? 60000 : 5000))
        return {{"error", "Test did not receive a result"}};
    return completed.first().first().toJsonObject();
}

static ChatResult scriptCall(const QString &source)
{
    ChatResult result;
    const QJsonObject args{{"javascript_source_code", source}};
    result.rawOutputItems = {QJsonObject{{"type", "function_call"}, {"call_id", "js"},
        {"name", "eval_javascript"}, {"arguments", QString::fromUtf8(QJsonDocument(args).toJson())}}};
    return result;
}

class ApiClientProbe : public ApiClient {
public:
    explicit ApiClientProbe(QNetworkAccessManager *network, QObject *parent = nullptr)
        : ApiClient(network, parent)
    {
    }
    using ApiClient::networkErrorText;

    void send(const ChatRequest &) override {}
};

class SteeringApiClientProbe : public ApiClient {
public:
    explicit SteeringApiClientProbe(QNetworkAccessManager *network, QObject *parent = nullptr)
        : ApiClient(network, parent)
    {
    }

    void send(const ChatRequest &) override {}
    bool steer(const QString &text) override
    {
        QTimer::singleShot(0, this, [this, text]() { emit steeringAccepted(text.trimmed()); });
        return true;
    }
};

class PersistentApiClientProbe : public ApiClient {
public:
    inline static int instanceCount = 0;
    inline static int sendCount = 0;

    explicit PersistentApiClientProbe(QNetworkAccessManager *network, QObject *parent = nullptr)
        : ApiClient(network, parent)
    {
        ++instanceCount;
    }

    bool supportsPersistentConnection() const override { return true; }
    void send(const ChatRequest &) override
    {
        ++sendCount;
        QTimer::singleShot(0, this, [this]() {
            ChatResult result;
            result.text = QStringLiteral("done");
            emit completed(result);
            emit settled();
        });
    }
};

namespace MyChatty {

class ConnectorHubTestAccess {
public:
    static void attach(ConnectorHub &hub, McpSession &session, QString name, bool managed)
    {
        QJsonObject entry{{"name",name},{"transport","http"},{"url","https://example.org/mcp"}};
        hub.m_state = {};
        if (managed) {
            hub.m_state["doc"] = QJsonObject{{"expiresAt",QDateTime::currentMSecsSinceEpoch()+600000},
                {"mcp",QJsonObject{{"managedServers",QJsonArray{entry}}}}};
            hub.m_state["linked"] = QJsonObject{{name,entry}};
        } else {
            hub.m_state["manual"] = QJsonObject{{name,entry}};
        }
        hub.m_sessions.insert(name,&session);
    }
    static void detach(ConnectorHub &hub) { hub.m_sessions.clear(); }
    static void update(ConnectorHub &hub, QJsonObject profile)
    {
        profile["expiresAt"] = QDateTime::currentMSecsSinceEpoch() + 300000;
        hub.m_grant = {"access-fixture","id-fixture",QDateTime::currentDateTimeUtc().addSecs(300)};
        hub.acceptUpdate(profile);
    }
    static void source(ConnectorHub &hub)
    {
        hub.m_state["source"] = QJsonObject{{"url","https://example.org/bootstrap"},
            {"issuer","https://login.example.org"},{"clientId","public"},{"scopes","openid"}};
    }
};

class ChatControllerTestAccess {
public:
    static bool continueAfterToolCalls(ChatController &controller, const ChatResult &result, ApiProvider provider)
    {
        return controller.continueAfterToolCalls(result, provider, 0);
    }

    // Exercise the fetch/abort layer after the initial script was approved.
    static bool startApprovedScript(ChatController &controller, const ChatResult &result)
    {
        return controller.processToolBatch(controller.toolBatchForResult(result, ApiProvider::OpenAIResponses, 0), true);
    }

    static QString conversationId(const ChatController &controller)
    {
        return controller.m_currentConversationId;
    }

    static ChatRequest request(const ChatController &controller)
    {
        return controller.makeRequest();
    }

    static QString pendingCallId(const ChatController &controller)
    {
        return controller.m_pendingToolApproval.call.id;
    }

    static int pendingRemainingCallCount(const ChatController &controller)
    {
        return controller.m_pendingToolApproval.batch.remainingCalls.size();
    }

    static QJsonArray pendingCompletedOutputs(const ChatController &controller)
    {
        return controller.m_pendingToolApproval.batch.completedOutputs;
    }

    static void setConversations(ChatController &controller, const QList<Conversation> &conversations)
    {
        controller.m_conversations = conversations;
    }

    static ChatMessageModel &messages(ChatController &controller)
    {
        return controller.m_messages;
    }

    static QThreadPool &historyWriter(ChatController &controller)
    {
        return controller.m_historyWriter;
    }

    static void completeStream(ChatController &controller, const QString &text, const QString &reasoning)
    {
        controller.queueTextDelta(controller.m_streamAssistantRow, text);
        controller.queueReasoningDelta(controller.m_streamAssistantRow, reasoning);
        controller.completePendingRequestIfReady();
    }

    static void primeStreamingAbort(ChatController &controller,
                                    int streamRow,
                                    const ChatResult &result,
                                    ApiProvider provider)
    {
        controller.m_streamAssistantRow = streamRow;
        controller.m_hasPendingCompletion = !result.rawOutputItems.isEmpty() || !result.text.isEmpty();
        controller.m_pendingCompletionResult = result;
        controller.m_pendingCompletionProvider = provider;
        controller.setBusy(true);
    }

    static void queueStreamDeltas(ChatController &controller, const QString &text)
    {
        controller.m_pendingTextDelta += text;
    }

    static FixtureNetwork *useFixtureNetwork(ChatController &controller)
    {
        auto network = std::make_unique<FixtureNetwork>();
        auto *ptr = network.get();
        controller.m_network = std::move(network);
        return ptr;
    }

    static void setTurn(ChatController &controller, const ChatRequest &request)
    {
        controller.m_turnRequest = request;
    }

    static void useProbeClient(ChatController &controller)
    {
        // Keeps queue-drain tests offline: no request ever reaches a vendor API.
        controller.m_testClientFactory = [](QNetworkAccessManager *network) {
            return std::unique_ptr<ApiClient>(new ApiClientProbe(network));
        };
    }

    static void useSteeringProbeClient(ChatController &controller)
    {
        controller.m_testClientFactory = [](QNetworkAccessManager *network) {
            return std::unique_ptr<ApiClient>(new SteeringApiClientProbe(network));
        };
    }

    static void usePersistentProbeClient(ChatController &controller)
    {
        PersistentApiClientProbe::instanceCount = 0;
        PersistentApiClientProbe::sendCount = 0;
        controller.m_testClientFactory = [](QNetworkAccessManager *network) {
            return std::unique_ptr<ApiClient>(new PersistentApiClientProbe(network));
        };
    }
};

} // namespace MyChatty

static void checkMcpApprovals(McpSession &session, const QString &alias, const QString &server)
{
    for (const QString scenario : {"ask","flagged","missing","not_flagged","always","oneCall","custom","trusted"}) {
        ChatController controller(nullptr);
        ChatControllerTestAccess::useProbeClient(controller);
        auto &hub = *static_cast<ConnectorHub *>(controller.connectors());
        const bool custom = scenario == "oneCall" || scenario == "custom" || scenario == "trusted";
        ConnectorHubTestAccess::attach(hub,session,server,!custom);
        auto detach = qScopeGuard([&] { ConnectorHubTestAccess::detach(hub); });
        ChatRequest request;
        request.connectorTools = hub.tools();
        request.anthropicBaseUrl = "https://gateway.example.org";
        request.anthropicSafeguards = !custom && scenario != "always" && scenario != "ask";
        controller.setApprovalMode(request.anthropicSafeguards ? "review" : scenario == "ask" ? "ask" : "always");
        ChatControllerTestAccess::setTurn(controller,request);
        ChatResult result;
        result.rawResponse["stop_reason"] = "tool_use";
        result.rawOutputItems = {QJsonObject{{"type","tool_use"},{"id","lookup"},
            {"name",alias},{"input",QJsonObject{{"message","hello"}}}}};
        if (scenario == "flagged" || scenario == "not_flagged") {
            QJsonObject verdict{{"type","evaluated"},{"outcome",scenario}};
            QJsonObject status{{"type","available"},{"tool_uses",QJsonObject{{"lookup",verdict}}}};
            result.rawResponse["safeguard_results"] = QJsonArray{QJsonObject{{"type","dangerous_tool_use"},{"status",status}}};
        }
        QSignalSpy prompts(&controller,&ChatController::toolApprovalRequested);
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller,result,ApiProvider::AnthropicMessages));
        auto &messages = ChatControllerTestAccess::messages(controller);
        const bool automatic = scenario == "not_flagged" || scenario == "always" || scenario == "trusted";
        QCOMPARE(prompts.size(),automatic ? 0 : 1);
        if (!automatic) {
            const auto card = messages.messages().first().approval;
            QCOMPARE(card["tool"].toString(),server + " / echo");
            QCOMPARE(card["arguments"].toString(),"{\"message\":\"hello\"}");
            QCOMPARE(card["manualOnly"].toBool(),custom);
            if (scenario == "flagged") QVERIFY(card["reason"].toString().contains("Flagged"));
            if (scenario == "missing") QVERIFY(card["reason"].toString().contains("verdict"));
            if (!custom) continue;
            QVERIFY(card["trustTool"].toBool());
            controller.resolveToolApproval(0,scenario == "oneCall" ? "yes" : "trust");
            QCOMPARE(hub.toolApproval(alias).manualOnly(),scenario == "oneCall");
        }
        const int row = automatic ? 0 : 1;
        QTRY_VERIFY(messages.rowCount() > row);
        QVERIFY(QJsonDocument(messages.messages().at(row).rawOutputItems).toJson().contains("hello"));
    }
}

class TestBrowser : public QObject {
    Q_OBJECT
public:
    QUrl url;
public slots:
    void open(QUrl target) { url = target; }
};

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // Abort handling persists the repaired transcript; keep test runs from
        // touching the real application data directory.
        QStandardPaths::setTestModeEnabled(true);
        // Windows QSettings needs an organization for the test registry path.
        QCoreApplication::setOrganizationName("MyChattyTests");
    }

    void connectorConfiguration()
    {
        QString error;
        const QJsonObject remote{{"name","Example"},{"transport","http"},{"url","https://mcp.example.org/mcp"}};
        const auto v1 = ConnectorHub::parseBootstrap({{"managedMcpServers",QJsonArray{remote}}},error);
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(v1["mcp"].toObject()["managedServers"].toArray().size(),1);
        QVERIFY(ConnectorHub::parseBootstrap({{"mcp",QJsonObject{{"managedServers",QJsonArray{remote,remote}}}}},error).isEmpty());
        QVERIFY(!error.isEmpty());
        auto port = [](QJsonObject entry) { return QJsonObject{{"mcpServers",QJsonObject{{"a",entry}}}}; };
        for (const auto &bad : QList<QJsonObject>{{{"type","http"},{"url","http://example.org"}},
             {{"url","https://example.org"},{"command","test"}},{{"url","https://user:pw@example.org"}},
             {{"command","test"},{"args",QJsonArray{false}}},{{"url","https://host"},{"server","microsoft365"}},
             {{"url","https://host"},{"headers",QJsonObject{{"Host","other"}}}}}) {
            QVERIFY(ConnectorHub::parseServers(port(bad),error).isEmpty());
            QVERIFY(!error.isEmpty());
        }
        auto servers = ConnectorHub::parseServers(port({{"type","http"},{"url","https://mcp.example.org/mcp"},
            {"oauthClientId","mobile"}}),error);
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(servers["a"].toObject()["oauth"].toObject()["clientId"].toString(),"mobile");
    }

#ifdef MYCHATTY_MICROSOFT365
    void connectorPublicRegistration()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        const auto issuer = QString("http://127.0.0.1:%1").arg(server.serverPort());
        const auto resource = issuer + "/v2/mcp";
        const auto registration = "MyChatty/Registration/" + QCryptographicHash::hash(
            QJsonDocument(QJsonArray{resource,issuer,issuer + "/register"}).toJson(),QCryptographicHash::Sha256).toHex();
        const auto account = "MyChatty/OAuth/" + QCryptographicHash::hash(
            QJsonDocument(QJsonArray{issuer,"fixture","read:me offline_access",resource,"",issuer + "/token"}).toJson(),
            QCryptographicHash::Sha256).toHex();
        TestBrowser browser;
        QDesktopServices::setUrlHandler("http",&browser,"open");
        auto cleanup = qScopeGuard([&] {
            QDesktopServices::unsetUrlHandler("http");
            MicrosoftTokenStore::remove(registration);
            MicrosoftTokenStore::remove(account);
        });
        QString redirect;
        QString method = "client_secret_basic";
        int renewals = 0;
        connect(&server,&QTcpServer::newConnection,this,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                const auto data = socket->peek(socket->bytesAvailable());
                const auto i = data.indexOf("\r\n\r\n");
                if (i < 0) return;
                const auto n = QRegularExpression("content-length: (\\d+)").match(QString::fromLatin1(data.left(i).toLower()));
                if (data.size() < i + 4 + n.captured(1).toInt()) return;
                socket->readAll();
                const auto body = data.mid(i+4);
                QVERIFY(!data.contains("unused-secret"));
                QVERIFY(!data.toLower().contains("authorization:"));
                QJsonObject result;
                QByteArray status = "200 OK";
                if (data.startsWith("GET /.well-known/oauth-protected-resource/v2/mcp ")) {
                    result = {{"resource",resource},{"authorization_servers",QJsonArray{issuer}},
                              {"scopes_supported",QJsonArray{"read:me","offline_access"}}};
                } else if (data.startsWith("GET /.well-known/oauth-authorization-server ")) {
                    result = {{"issuer",issuer},{"authorization_endpoint",issuer + "/authorize"},
                              {"token_endpoint",issuer + "/token"},{"registration_endpoint",issuer + "/register"},
                              {"code_challenge_methods_supported",QJsonArray{"S256"}}};
                } else if (data.startsWith("POST /register ")) {
                    const auto request = QJsonDocument::fromJson(body).object();
                    QCOMPARE(request["token_endpoint_auth_method"].toString(),"none");
                    redirect = request["redirect_uris"].toArray().first().toString();
                    status = "201 Created";
                    result = {{"client_id","fixture"},{"client_secret","unused-secret"},
                              {"token_endpoint_auth_method",method}};
                } else {
                    QVERIFY(data.startsWith("POST /token "));
                    const QUrlQuery form(QString::fromUtf8(body));
                    QVERIFY(!form.hasQueryItem("client_secret"));
                    QCOMPARE(form.queryItemValue("resource",QUrl::FullyDecoded),resource);
                    QCOMPARE(form.queryItemValue("client_id"),"fixture");
                    result = {{"access_token","fixture-access"},{"expires_in",3600},{"token_type","Bearer"}};
                    if (form.queryItemValue("grant_type") == "refresh_token") {
                        ++renewals;
                        QVERIFY(!body.contains('+'));
                        QCOMPARE(form.queryItemValue("refresh_token",QUrl::FullyDecoded),
                                 renewals == 1 ? "fixture+/%&=" : "rotated");
                        if (renewals == 1) {
                            result["refresh_token"] = "rotated";
                        } else if (renewals == 2) {
                            status = "503 Service Unavailable";
                            result = {{"error","temporarily_unavailable"}};
                        } else {
                            status = "400 Bad Request";
                            result = {{"error","invalid_grant"}};
                        }
                    } else {
                        QVERIFY(!form.queryItemValue("code_verifier").isEmpty());
                        result["refresh_token"] = "fixture+/%&=";
                    }
                }
                const auto json = QJsonDocument(result).toJson();
                socket->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(json.size()) + "\r\n\r\n" + json);
                socket->disconnectFromHost();
            });
        });
        {
            ConnectorAuth rejected(nullptr);
            QSignalSpy failure(&rejected,&ConnectorAuth::failed);
            connect(&rejected,&ConnectorAuth::confirm,&rejected,&ConnectorAuth::proceed);
            rejected.mcp(QUrl(resource),{},"Bearer");
            QTRY_COMPARE(failure.size(),1);
            QVERIFY(browser.url.isEmpty());
            QVERIFY(MicrosoftTokenStore::read(registration).isEmpty());
        }
        method = "none";
        ConnectorAuth auth(nullptr);
        Grant grant;
        QSignalSpy failure(&auth,&ConnectorAuth::failed);
        connect(&auth,&ConnectorAuth::confirm,&auth,&ConnectorAuth::proceed);
        connect(&auth,&ConnectorAuth::authorized,this,[&](Grant value) { grant = value; });
        auth.mcp(QUrl(resource),{},"Bearer");
        QTRY_VERIFY(!browser.url.isEmpty() || !failure.isEmpty());
        QVERIFY2(failure.isEmpty(),qPrintable(failure.value(0).value(0).toString()));
        const auto saved = MicrosoftTokenStore::read(registration);
        QVERIFY(saved.contains("fixture") && !saved.contains("unused-secret"));
        const QUrlQuery query(browser.url);
        QCOMPARE(query.queryItemValue("redirect_uri",QUrl::FullyDecoded),redirect);
        QCOMPARE(query.queryItemValue("code_challenge_method"),"S256");
        QCOMPARE(query.queryItemValue("resource",QUrl::FullyDecoded),resource);
        QVERIFY(!browser.url.toString().contains("unused-secret"));
        QUrl callback(redirect);
        QCOMPARE(callback.host(),"127.0.0.1");
        callback.setQuery(QUrlQuery({{"code","test-code"},{"state",query.queryItemValue("state")}}));
        QNetworkAccessManager network;
        network.get(QNetworkRequest(callback));
        QTRY_VERIFY(grant.valid() || !failure.isEmpty());
        QVERIFY2(failure.isEmpty(),qPrintable(failure.value(0).value(0).toString()));
        QCOMPARE(grant.access,"fixture-access");
        // The original callback port is deliberately still occupied.
        browser.url.clear();
        ConnectorAuth restart(nullptr);
        QSignalSpy restarted(&restart,&ConnectorAuth::authorized);
        QSignalSpy errors(&restart,&ConnectorAuth::failed);
        QSignalSpy prompts(&restart,&ConnectorAuth::confirm);
        restart.mcp(QUrl(resource),{},"Bearer");
        QTRY_VERIFY(!restarted.isEmpty() || !errors.isEmpty());
        QVERIFY2(errors.isEmpty(),qPrintable(errors.value(0).value(0).toString()));
        QCOMPARE(renewals,1);
        QCOMPARE(MicrosoftTokenStore::read(account),"rotated");
        QVERIFY(prompts.isEmpty());
        QVERIFY(!grant.mcpBinding.isEmpty());
        ConnectorAuth background(nullptr);
        QSignalSpy backgroundError(&background,&ConnectorAuth::failed);
        QSignalSpy backgroundPrompt(&background,&ConnectorAuth::confirm);
        background.resumeMcp(QUrl(resource),grant.mcpBinding);
        QTRY_COMPARE(backgroundError.size(),1);
        QVERIFY(backgroundError.first().first().toString().contains("503"));
        QVERIFY(backgroundPrompt.isEmpty());
        QCOMPARE(MicrosoftTokenStore::read(account),"rotated");
        ConnectorAuth expired(nullptr);
        QSignalSpy signIn(&expired,&ConnectorAuth::confirm);
        expired.mcp(QUrl(resource),{},"Bearer");
        QTRY_COMPARE(signIn.size(),1);
        QCOMPARE(renewals,3);
        QVERIFY(MicrosoftTokenStore::read(account).isEmpty());
        QVERIFY(browser.url.isEmpty());
    }

    void silentConnectorRenewal()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        const auto issuer = QString("http://127.0.0.1:%1").arg(server.serverPort());
        const auto dest = issuer + "/bootstrap";
        auto account = "MyChatty/OAuth/" + QCryptographicHash::hash(
            QJsonDocument(QJsonArray{issuer,"fixture","openid","",dest,issuer + "/token"}).toJson(),
            QCryptographicHash::Sha256).toHex();
        QVERIFY(MicrosoftTokenStore::write(account,"fake+refresh/=&&%"));
        auto cleanup = qScopeGuard([&] { MicrosoftTokenStore::remove(account); });
        int tokens = 0;
        connect(&server,&QTcpServer::newConnection,this,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                auto data = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request",data);
                auto i = data.indexOf("\r\n\r\n");
                if (i < 0) return;
                const auto n = QRegularExpression("content-length: (\\d+)").match(QString::fromLatin1(data.left(i).toLower()));
                if (data.size() < i + 4 + n.captured(1).toInt()) return;
                QJsonObject result;
                if (data.startsWith("GET /.well-known/openid-configuration ")) {
                    result = {{"issuer",issuer},{"authorization_endpoint",issuer + "/login"},
                              {"token_endpoint",issuer + "/token"},{"code_challenge_methods_supported",QJsonArray{"S256"}}};
                } else {
                    QVERIFY(data.startsWith("POST /token "));
                    QVERIFY(data.contains("grant_type=refresh_token"));
                    const auto form = data.mid(i + 4);
                    QVERIFY(!form.contains("client_secret"));
                    QVERIFY(!form.contains("resource="));
                    QVERIFY(form.contains(tokens ? "refresh_token=rotated" : "refresh_token=fake%2Brefresh%2F%3D%26%26%25"));
                    ++tokens;
                    result = {{"access_token","fake-access"},{"id_token","fake-id"},{"refresh_token","rotated"},
                              {"token_type","Bearer"},{"expires_in",3600}};
                }
                const auto response = QJsonDocument(result).toJson();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
        });
        Grant grant;
        QString error;
        ConnectorAuth auth(nullptr);
        connect(&auth,&ConnectorAuth::failed,this,[&](QString why) { error = why; });
        connect(&auth,&ConnectorAuth::authorized,this,[&](Grant received) { grant = received; });
        auth.silent();
        auth.oidc({{"issuer",issuer},{"clientId","fixture"},{"scopes","openid"},{"bearerTokenType","id_token"}},QUrl(dest));
        QTRY_VERIFY(grant.valid() || !error.isEmpty());
        QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(grant.id,"fake-id");
        QVERIFY(bool(grant.renew));
        ConnectorAuth next(nullptr);
        bool rotated = false;
        connect(&next,&ConnectorAuth::authorized,this,[&](Grant received) { rotated = received.valid(); });
        grant.renew(&next);
        QTRY_VERIFY(rotated);
        QCOMPARE(tokens,2);
    }

    void connectorCatalogRestart()
    {
        const QByteArray key("MyChatty/Test/Connectors/v1");
        MicrosoftTokenStore::remove(key);
        auto cleanup = qScopeGuard([&] { MicrosoftTokenStore::remove(key); QSettings().clear(); });
        const QString tenant = "11111111-1111-4111-8111-111111111111";
        const QString client = "22222222-2222-4222-8222-222222222222";
        QJsonObject ms{{"name","Office"},{"server","microsoft365"},{"tenantId",tenant},
                       {"clientId",client},{"scope","Mail.Read Mail.Send"}};
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = QUrl::fromLocalFile(directory.filePath("catalog.json"));
        auto write = [&](QJsonObject data) {
            QFile f(path.toLocalFile());
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(QJsonDocument(data).toJson()) > 0);
        };
        auto profile = [&](QJsonObject s) {
            return QJsonObject{{"$schemaVersion",2},
                {"inference",QJsonObject{{"provider","gateway"},{"baseUrl","https://example.org/claude"},
                    {"credential",QJsonObject{{"kind","interactive"},{"oidc",QJsonObject{
                    {"issuer","https://login.example.org"},{"clientId","public"},{"scopes","openid"},
                    {"bearerTokenType","id_token"}}}}}}},
                {"mcp",QJsonObject{{"managedServers",QJsonArray{s}}}},
                {"plugins",QJsonObject{{"marketplaces",QJsonArray{QJsonObject{{"source","url"}}}}}}};
        };
        SettingsStore settings;
        settings.setAnthropicKey("oldkey");
        {
            ConnectorHub hub(&settings);
            write(profile(ms));
            hub.importBootstrap(path);
            QVERIFY(hub.preview().contains("Office"));
            QCOMPARE(settings.anthropicKey(),"oldkey");
            hub.apply(true);
            QVERIFY2(hub.gateway(),qPrintable(hub.status()));
            QCOMPARE(settings.anthropicBaseUrl(),"https://example.org/claude");
            QVERIFY(settings.inferenceKey().isEmpty());
            settings.useGateway("private",QDateTime::currentDateTimeUtc().addSecs(60));
            settings.save();
            QCOMPARE(settings.inferenceKey(),"private");
            QVERIFY(QSettings().value("anthropicKey").toString().isEmpty());
            QCOMPARE(hub.registration()["tenant"].toString(),tenant);
            QCOMPARE(hub.registration()["client"].toString(),client);
            QVERIFY(hub.microsoftAccess().contains("Mail.Send"));
            QCOMPARE(hub.microsoftName(),"Office");
            QVERIFY(hub.microsoftIssue(tenant,client).isEmpty());
            hub.add("Sample","https://example.org/mcp",{});
            QVERIFY(hub.tools().isEmpty());
        }
        ConnectorHub hub(&settings);
        QCOMPARE(hub.rows().size(),2);
        QVERIFY(hub.summary().contains("1 marketplaces"));
        QCOMPARE(hub.microsoftName(),"Office");
        QVERIFY(hub.microsoftIssue(tenant,client).isEmpty());
        QVERIFY(!hub.microsoftIssue(client,tenant).isEmpty());
        ConnectorHubTestAccess::source(hub);
        settings.useGateway({},{});
        ms["toolPolicy"] = QJsonObject{{"outlook_email_search","blocked"}};
        ConnectorHubTestAccess::update(hub,profile(ms));
        QCOMPARE(settings.inferenceKey(),"id-fixture");
        QVERIFY(!hub.configuration().contains("id-fixture"));
        auto changedProfile = profile(ms);
        auto inf = changedProfile["inference"].toObject();
        inf["baseUrl"] = "https://other.invalid";
        changedProfile["inference"] = inf;
        ConnectorHubTestAccess::update(hub,changedProfile);
        QCOMPARE(settings.anthropicBaseUrl(),"https://example.org/claude");
        QVERIFY(!settings.gatewaySignedIn());
        QVERIFY(!hub.preview().isEmpty());
        hub.cancel();
        QVERIFY(hub.microsoftIssue(tenant,client).isEmpty());
        QVERIFY(!MicrosoftGraph::allowed("outlook_email_search",{},hub.microsoftEntry()));
        QVERIFY(MicrosoftGraph::allowed("get_me",{},hub.microsoftEntry()));
        hub.exportServers(path);
        QFile f(path.toLocalFile());
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto exported = QJsonDocument::fromJson(f.readAll()).object()["mcpServers"].toObject();
        f.close();
        QCOMPARE(exported.size(),1);
        QCOMPARE(exported["Sample"].toObject()["type"].toString(),"http");
        QJsonObject remote{{"name","Managed"},{"transport","http"},{"url","https://example.org/a"}};
        write(profile(remote));
        hub.importBootstrap(path);
        hub.apply(false);
        hub.configure("Managed");
        auto managed = [&] {
            for (const auto &row : hub.rows())
                if (row.toMap()["name"] == "Managed") return row.toMap();
            return QVariantMap{};
        };
        QVERIFY(managed()["canStart"].toBool());
        remote["url"] = "https://example.org/b";
        write(profile(remote));
        hub.importBootstrap(path);
        hub.apply(false);
        QVERIFY(!managed()["canStart"].toBool());
        QVERIFY(managed()["canAdd"].toBool());
        hub.configure("Managed");
        QVERIFY(managed()["canStart"].toBool());
        auto stale = profile(remote);
        stale["expiresAt"] = QDateTime::currentMSecsSinceEpoch() - 60000;
        write(stale);
        hub.importBootstrap(path);
        hub.apply(false);
        QVERIFY(!managed()["canStart"].toBool());
        QVERIFY(!managed()["canAdd"].toBool());
        write({{"inference",QJsonObject{{"provider","anthropicAws"},{"region","eu-central-1"},{"workspace","wrkspc_test"}}}});
        hub.importBootstrap(path);
        hub.apply(true);
        QVERIFY(settings.anthropicWorkspaceRequired());
        QCOMPARE(settings.anthropicWorkspaceId(),"wrkspc_test");
        QVERIFY(!hub.microsoftIssue(tenant,client).isEmpty());
    }
#endif

    void mcpUnauthorizedInitialize()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        const auto url = QString("http://127.0.0.1:%1/v2/mcp").arg(server.serverPort());
        const auto challenge = QString("Bearer resource_metadata=\"http://127.0.0.1:%1/.well-known/oauth-protected-resource/v2/mcp\"")
                                   .arg(server.serverPort());
        connect(&server,&QTcpServer::newConnection,this,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::readyRead,socket,[socket,challenge] {
                if (!socket->peek(socket->bytesAvailable()).contains("\r\n\r\n")) return;
                socket->readAll();
                socket->write("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: " + challenge.toLatin1()
                              + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
            });
        });
        QJsonObject config{{"name","Example"},{"transport","http"},{"url",url},{"oauth",true}};
        auto check = [&](bool expectChallenge, QString token = {}) {
            McpSession session(config);
            QSignalSpy auth(&session,&McpSession::authenticationRequired);
            QSignalSpy failed(&session,&McpSession::failed);
            session.start(token);
            QTRY_VERIFY(!auth.isEmpty() || !failed.isEmpty());
            QCOMPARE(auth.size(),expectChallenge ? 1 : 0);
            if (expectChallenge) QCOMPARE(auth.first().first().toString(),challenge);
            else QVERIFY(failed.first().first().toString().contains("401"));
        };
        check(true);
        check(false,"rejected");
        config["headers"] = QJsonObject{};
        check(true);
        config["headers"] = QJsonObject{{"authorization","Bearer rejected"}};
        check(false);
    }

    void connectorOauthDiscovery()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        const auto issuer = QString("http://127.0.0.1:%1").arg(server.serverPort());
        QStringList paths;
        connect(&server,&QTcpServer::newConnection,this,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                auto data = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request",data);
                if (!data.contains("\r\n\r\n")) return;
                QVERIFY(!data.toLower().contains("authorization:"));
                auto path = QString::fromLatin1(data.split(' ').at(1));
                paths << path;
                const QJsonObject metadata = path.startsWith("/.well-known/oauth-protected-resource")
                    ? QJsonObject{{"resource",issuer + "/mcp"},{"authorization_servers",QJsonArray{issuer}},
                                  {"scopes_supported",QJsonArray{"read:me","offline_access"}}}
                    : QJsonObject{{"issuer",issuer},{"authorization_endpoint",issuer + "/login"},
                                   {"token_endpoint",issuer + "/token"},{"registration_endpoint",issuer + "/register"},
                                   {"code_challenge_methods_supported",QJsonArray{"S256"}}};
                const auto response = QJsonDocument(metadata).toJson();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
        });
        ConnectorAuth auth(nullptr);
        QSignalSpy consent(&auth,&ConnectorAuth::confirm);
        QSignalSpy failures(&auth,&ConnectorAuth::failed);
        auth.mcp(QUrl(issuer + "/mcp"),{},R"(Bearer scope="read")");
        QTRY_VERIFY(!consent.isEmpty() || !failures.isEmpty());
        QVERIFY2(failures.isEmpty(),qPrintable(failures.value(0).value(0).toString()));
        QVERIFY(auth.signInDetails().endsWith("Requested permissions: read"));
        QCOMPARE(paths,QStringList({"/.well-known/oauth-protected-resource/mcp","/.well-known/oauth-authorization-server"}));
        ConnectorAuth fallback(nullptr);
        QSignalSpy advertised(&fallback,&ConnectorAuth::confirm);
        fallback.mcp(QUrl(issuer + "/mcp"),{},"Bearer");
        QTRY_COMPARE(advertised.size(),1);
        QVERIFY(fallback.signInDetails().endsWith("Requested permissions: read:me offline_access"));
    }

    void mcpStreamableHttp()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        int posts = 0;
        connect(&server,&QTcpServer::newConnection,this,[&] {
            auto *socket = server.nextPendingConnection();
            connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                auto data = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request",data);
                auto boundary = data.indexOf("\r\n\r\n");
                if (boundary < 0) return;
                auto headers = data.left(boundary).toLower();
                auto body = data.mid(boundary+4);
                const auto n = QRegularExpression("content-length: (\\d+)").match(QString::fromLatin1(headers));
                if (body.size() < n.captured(1).toInt()) return;
                const auto message = QJsonDocument::fromJson(body).object();
                const auto method = message["method"].toString();
                if (posts++) {
                    QVERIFY(headers.contains("mcp-session-id: abc"));
                    QVERIFY(headers.contains("mcp-protocol-version: 2025-11-25"));
                }
                if (method == "notifications/initialized") {
                    socket->write("HTTP/1.1 202 Accepted\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                    return;
                }
                auto response = fixtureMcpReply(message);
                QByteArray mime = "application/json";
                if (method == "tools/call") {
                    QCOMPARE(message["params"].toObject()["name"].toString(),"echo");
                    mime = "text/event-stream";
                    response = ": start\r\n\r\ndata: " + response + "\r\n\r\n";
                }
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + mime + "\r\nMcp-Session-Id: abc\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
        });
        McpSession session({{"name","Example"},{"transport","http"},
            {"url",QString("http://127.0.0.1:%1/mcp").arg(server.serverPort())},
            {"toolPolicy",fixtureMcpPolicy()}});
        checkMcp(session,"Example");
        QCOMPARE(posts,11);
    }

#if QT_CONFIG(process)
    void mcpStdio()
    {
        McpSession session({{"name","Fixture"},{"transport","stdio"},{"command",QCoreApplication::applicationFilePath()},
            {"args",QJsonArray{"--mcp-test-server"}},{"toolPolicy",fixtureMcpPolicy()}});
        checkMcp(session,"Fixture");
        session.cancel();
        QVERIFY(!session.ready());
    }
#endif

    void mcpApproval()
    {
        ChatController controller(nullptr);
        controller.setApprovalMode("always");
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.connectorTools.append({{"name","mcp_example"},{"type","function"},
            {"parameters",QJsonObject{{"type","object"}}}});
        ChatControllerTestAccess::setTurn(controller,request);
        ChatResult result;
        result.rawOutputItems = {QJsonObject{{"type","function_call"},{"call_id","test"},
            {"name","mcp_example"},{"arguments","{}"}}};
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller,result,ApiProvider::OpenAIResponses));
        auto &model = ChatControllerTestAccess::messages(controller);
        QCOMPARE(model.rowCount(),1);
        QVERIFY(model.messages().first().approval["manualOnly"].toBool());
        controller.resolveToolApproval(0,"no");
        QVERIFY(QJsonDocument(model.messages().at(1).rawOutputItems).toJson().contains("denied"));
    }

    void graphManagedScopesAndOperations()
    {
        using namespace MicrosoftGraph;
        QJsonObject reg{{"scope","Mail.Read Mail.Read.Shared Calendars.Read Calendars.Read.Shared Files.Read.All Sites.Read.All Chat.Read OnlineMeetings.Read Mail.Send Mail.ReadWrite Calendars.ReadWrite"}};
        QCOMPARE(scopes(reg).size(),13);
        QVERIFY(scopes(reg).contains("offline_access"));
        QVERIFY(!allowed("outlook_send_mail",{},{}));
        QVERIFY(!allowed("outlook_email_search",{{"mailbox","somebody@example.org"}},{}));
        QVERIFY(allowed("outlook_email_search",{{"mailbox","somebody@example.org"}},reg));
        QVERIFY(scopes({{"scope","Mail.Read unknown"}}).isEmpty());
        const QJsonObject allArgs{{"mailbox","shared@example.org"},{"query","test"},{"folderId","abc"},
            {"messageId","id_0="},{"conversationId","thread"},{"attachmentId","attachment"},
            {"start","2026-03-10T09:00:00Z"},{"end","2026-03-10T10:00:00Z"},
            {"siteId","tenant.example.org,123,456"},{"driveId","abc!def"},{"itemId","item"},
            {"chatId","19:example@thread.v2"},{"eventId","event"},{"meetingId","meeting"},
            {"subject","Example"},{"body","Fixture text"},{"location","Room"},
            {"response","accept"},{"isRead",false},{"categories",QJsonArray{"Red"}},
            {"to",QJsonArray{"recipient@example.org"}},{"attendees",QJsonArray{"attendee@example.org"}}};
        auto list = tools(reg);
        QVERIFY(list.size() >= 30);
        for (const auto &t : list) {
            const auto name = t["name"].toString();
            const auto props = t["parameters"].toObject()["properties"].toObject();
            QJsonObject args;
            for (auto key : props.keys())
                if (allArgs.contains(key)) args.insert(key,allArgs.value(key));
            auto op = request(name,args);
            QVERIFY2(op.url.isValid(),qPrintable(name));
            QCOMPARE(op.url.host(),"graph.microsoft.com");
            QVERIFY(op.url.path().startsWith("/v1.0/"));
            QVERIFY(allowed(name,args,reg));
            if (writes(name)) {
                QVERIFY(op.method != "GET");
                QVERIFY(!args.contains("mailbox"));
            }
            auto denied = reg;
            denied["toolPolicy"] = QJsonObject{{name,"blocked"}};
            QVERIFY(!allowed(name,args,denied));
            args["url"] = "https://example.org";
            QVERIFY(!request(name,args).url.isValid());
        }
        const auto msg = request("outlook_read_message",{{"mailbox","test@example.org"},{"messageId","x"}});
        QCOMPARE(msg.url.path(),"/v1.0/users/test@example.org/messages/x");
        QVERIFY(!msg.url.query().contains("internetMessageHeaders"));
        const auto headers = request("outlook_read_message",{{"messageId","x"},{"headersOnly",true}});
        QCOMPARE(QUrlQuery(headers.url).queryItemValue("$select"),"id,internetMessageId,internetMessageHeaders");
        QVERIFY(!request("outlook_read_message",{{"messageId","x"},{"headersOnly","yes"}}).url.isValid());
        const QJsonArray hops{QJsonObject{{"name","Received"},{"value","first"}},
                              QJsonObject{{"name","Received"},{"value","second"}}};
        const auto output = result("outlook_read_message",{{"internetMessageHeaders",hops}},1);
        QCOMPARE(output["data"].toObject()["internetMessageHeaders"].toArray(),hops);
        QVERIFY(!request("outlook_read_message",{{"messageId","../messages"}}).url.isValid());
        auto read = request("sharepoint_read_file",{{"driveId","id"},{"itemId","file"}});
        QCOMPARE(read.url.path(),"/v1.0/drives/id/items/file/content");
        QVERIFY(read.download);
        auto send = request("outlook_send_mail",{{"subject","Example"},{"body","Body"},{"to",QJsonArray{"to@example.org"}}});
        QCOMPARE(send.method,"POST");
        QCOMPARE(send.url.path(),"/v1.0/me/sendMail");
        QCOMPARE(send.body["message"].toObject()["body"].toObject()["content"].toString(),"Body");
        QVERIFY(!request("outlook_send_mail",{{"subject","A"},{"body","B"},{"to",QJsonArray{"a@b.c,b@a.c"}}}).url.isValid());
        QVERIFY(!request("outlook_create_event",{{"subject","A"},{"start","now"},{"end","later"}}).url.isValid());
        auto draft = send.body["message"].toObject();
        draft.insert("id","id");
        draft.insert("isDraft",true);
        draft.insert("hasAttachments",false);
        draft.insert("ccRecipients",QJsonArray{});
        draft.insert("bccRecipients",QJsonArray{});
        QJsonObject args{{"messageId","id"},{"subject","Example"},{"body","Body"},{"to",QJsonArray{"to@example.org"}}};
        QVERIFY(draftMatches("outlook_send_draft",args,draft));
        draft.insert("bccRecipients",QJsonArray{"hidden@example.org"});
        QVERIFY(!draftMatches("outlook_send_draft",args,draft));
        auto resource = result("sharepoint_search",{{"data",QJsonObject{{"@microsoft.graph.downloadUrl","private"}}}},5);
        QVERIFY(!QJsonDocument(resource).toJson().contains("private"));
    }

    void embeddedMcpContent()
    {
        QImage px(3,3,QImage::Format_RGB32);
        px.fill(Qt::blue);
        QBuffer buf;
        QVERIFY(buf.open(QIODevice::WriteOnly));
        QVERIFY(px.save(&buf,"PNG"));
        auto content = QJsonArray{
            QJsonObject{{"type","image"},{"mimeType","image/png"},{"data",QString::fromLatin1(buf.data().toBase64())}},
            QJsonObject{{"type","resource"},{"resource",QJsonObject{
                {"uri","mem://example"},{"mimeType","text/plain"},{"blob","SGVsbG8="}}}}};
        auto out = ConnectorContent::mcpResult({{"content",content},{"image_path","untrusted"}});
        QVERIFY(!out.contains("image_path"));
        QCOMPARE(out["images"].toArray().size(),1);
        QCOMPARE(out["content"].toArray().at(1).toObject()["extracted"].toObject()["text"].toString(),"Hello");
        auto text = ConnectorContent::extract("<p>Test</p>","text/html");
        QCOMPARE(text["text"].toString(),"Test");
    }

    void microsoftGraphReadOnly()
    {
        const QString tool = "outlook_email_search";
        const auto latest = MicrosoftGraph::requestUrl(tool, {{"limit", 1}, {"order", "newest"}});
        QCOMPARE(latest.host(), "graph.microsoft.com");
        QCOMPARE(latest.path(), "/v1.0/me/messages");
        QCOMPARE(QUrlQuery(latest).queryItemValue("$top"), "1");
        QCOMPARE(QUrlQuery(latest).queryItemValue("$orderby"), "receivedDateTime desc");
        QVERIFY(!QUrlQuery(latest).hasQueryItem("$search"));
        const auto search = MicrosoftGraph::requestUrl(tool, {{"query", "Q&A + test%20"}, {"folderName", "Inbox"}});
        QCOMPARE(search.path(), "/v1.0/me/mailFolders/inbox/messages");
        QCOMPARE(QUrlQuery(search).queryItemValue("$search", QUrl::FullyDecoded), "\"Q&A + test%20\"");
        QVERIFY(!QUrlQuery(search).hasQueryItem("$orderby"));
        for (const auto &bad : QList<QJsonObject>{{{"limit", 0}}, {{"limit", 11}}, {{"limit", 1.5}},
                 {{"folderName", "../me"}}, {{"url", "https://example.org"}}, {{"query", 42}},
                 {{"order", "oldest"}, {"query", "meeting"}}})
            QVERIFY(MicrosoftGraph::requestUrl(tool, bad).isEmpty());
        QVERIFY(MicrosoftGraph::requestUrl("outlook_send_mail", {}).isEmpty());
        QVERIFY(MicrosoftGraph::requestUrl("get_me", {{"id", "other"}}).isEmpty());
        QJsonObject item{{"bodyPreview", "Preview"}, {"subject", "One"}, {"body", "hidden"},
                         {"from", QJsonObject{{"emailAddress", QJsonObject{{"address", "me@example.org"}}}}}};
        const auto output = MicrosoftGraph::result(tool, {{"value", QJsonArray{item, item}},
                                                          {"@odata.nextLink", "hidden"}}, 1);
        const auto messages = output["messages"].toArray();
        QCOMPARE(messages.size(), 1);
        QCOMPARE(messages.first().toObject()["sender"].toString(), "me@example.org");
        QCOMPARE(messages.first().toObject()["summary"].toString(), "Preview");
        QVERIFY(!QJsonDocument(output).toJson().contains("hidden"));
        QVERIFY(!MicrosoftGraph::result(tool, {}, 1)["success"].toBool());
    }

    void microsoftToolPayloads()
    {
        for (auto provider : {ApiProvider::OpenAIResponses, ApiProvider::AnthropicMessages,
                              ApiProvider::OpenRouterChat, ApiProvider::NvidiaChat}) {
            ChatRequest request;
            request.model.provider = provider;
            const auto &adapter = protocolAdapter(provider);
            QVERIFY(!QJsonDocument(adapter.buildPayload(request)).toJson().contains("outlook_email_search"));
            request.enableMicrosoft365 = true;
            const auto json = QJsonDocument(adapter.buildPayload(request)).toJson();
            QVERIFY(json.contains("outlook_email_search"));
            QVERIFY(json.contains("get_me"));
            QVERIFY(!json.contains("refresh_token"));
            QVERIFY(!json.contains("outlook_send_mail"));
        }
    }

#ifdef MYCHATTY_MICROSOFT365
    void microsoftApproval()
    {
        ChatController controller(nullptr);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableMicrosoft365 = true;
        request.model.displayName = "Test model";
        ChatControllerTestAccess::setTurn(controller, request);
        ChatResult result;
        result.rawOutputItems = {QJsonObject{{"type", "function_call"}, {"call_id", "mail"},
            {"name", "outlook_email_search"}, {"arguments", "{\"limit\":1}"}}};
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::OpenAIResponses));
        auto &model = ChatControllerTestAccess::messages(controller);
        QCOMPARE(model.rowCount(), 1);
        const auto approval = model.messages().first().approval;
        QVERIFY(!approval["manualOnly"].toBool());
        QVERIFY(approval["reason"].toString().contains("OpenAI"));
        QCOMPARE(approval["arguments"].toString(),"{\"limit\":1}");
        controller.resolveToolApproval(0, "no");
        QVERIFY(QJsonDocument(model.messages().at(1).rawOutputItems).toJson().contains("denied"));
    }

    void microsoftServerReview()
    {
        for (const QString scenario : {"always","not_flagged","flagged","missing","write"}) {
            ChatController controller(nullptr);
            ChatControllerTestAccess::useProbeClient(controller);
            const bool write = scenario == "write";
            ChatRequest request;
            request.enableMicrosoft365 = true;
            request.microsoftRegistration = {{"scope","Mail.Read Mail.ReadWrite"}};
            request.anthropicSafeguards = scenario != "always";
            controller.setApprovalMode(request.anthropicSafeguards ? "review" : "always");
            ChatControllerTestAccess::setTurn(controller, request);
            ChatResult result;
            result.rawResponse["stop_reason"] = "tool_use";
            result.rawOutputItems = {QJsonObject{{"type","tool_use"},{"id","mail"},
                {"name",write ? "outlook_mark_read" : "outlook_email_search"},{"input",QJsonObject{}}}};
            if (request.anthropicSafeguards && scenario != "missing") {
                QJsonObject verdict{{"type","evaluated"},{"outcome",write ? QString("not_flagged") : scenario}};
                QJsonObject status{{"type","available"},{"tool_uses",QJsonObject{{"mail",verdict}}}};
                result.rawResponse["safeguard_results"] = QJsonArray{QJsonObject{{"type","dangerous_tool_use"},{"status",status}}};
            }
            QSignalSpy prompts(&controller, &ChatController::toolApprovalRequested);
            QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::AnthropicMessages));
            const bool automatic = scenario == "always" || scenario == "not_flagged";
            QCOMPARE(prompts.size(), automatic ? 0 : 1);
            const auto &first = ChatControllerTestAccess::messages(controller).messages().first();
            if (automatic)
                QVERIFY(QJsonDocument(first.rawOutputItems).toJson().contains("Connect Microsoft 365"));
            else {
                QCOMPARE(first.approval["manualOnly"].toBool(),write);
                if (scenario == "flagged") QVERIFY(first.approval["reason"].toString().contains("Flagged"));
            }
        }
    }

#ifdef Q_OS_WIN
    void microsoftRefreshAndRestart()
    {
        const QString tenant = "11111111-1111-4111-8111-111111111111";
        const QString client = "22222222-2222-4222-8222-222222222222";
        const QByteArray key = "MyChatty/Microsoft365/" + tenant.toUtf8() + "/" + client.toUtf8();
        QSettings settings;
        auto cleanup = qScopeGuard([&] {
            settings.remove("microsoft365");
            MicrosoftTokenStore::remove(key);
        });
        settings.setValue("microsoft365/tenantId", tenant);
        settings.setValue("microsoft365/clientId", client);
        settings.setValue("microsoft365/connected", true);
        QVERIFY(MicrosoftTokenStore::write(key, "fixture+original/=%"));
        QVERIFY(MicrosoftTokenStore::read(key + "-other").isEmpty());
        FixtureNetwork fixture;
        fixture.replies = {
            R"({"access_token":"access1","expires_in":3600,"refresh_token":"rotated","token_type":"Bearer"})",
            R"({"displayName":"Test User","mail":"profile@example.org"})",
            R"({"access_token":"access2","expires_in":3600,"refresh_token":"rotated2","token_type":"Bearer"})",
            R"({"value":[{"subject":"Hello","bodyPreview":"Test"}]})"
        };
        {
            Microsoft365 ms(&fixture);
            QVERIFY(ms.connected());
            QVERIFY(fixture.requests.isEmpty());
            ms.checkConnection();
            QTRY_VERIFY(!ms.busy());
            QVERIFY2(ms.status().contains("Test User"), qPrintable(ms.status()));
            QCOMPARE(fixture.requests.size(), 2);
            QCOMPARE(fixture.requests[0].url().host(), "login.microsoftonline.com");
            QCOMPARE(fixture.refreshForms.size(),1);
            QVERIFY(fixture.refreshForms.first().contains("refresh_token=fixture%2Boriginal%2F%3D%25"));
            QVERIFY(!fixture.refreshForms.first().contains("client_secret"));
            QVERIFY(fixture.refreshForms.first().contains("scope="));
            QCOMPARE(fixture.requests[1].rawHeader("Authorization"), "Bearer access1");
            QCOMPARE(MicrosoftTokenStore::read(key), "rotated");
        }
        Microsoft365 restarted(&fixture);
        QJsonObject output;
        restarted.execute("outlook_email_search", {{"limit", 1}}, [&](auto result) { output = result; });
        QTRY_VERIFY(!restarted.busy());
        QCOMPARE(fixture.requests.size(), 4);
        QCOMPARE(fixture.refreshForms.size(),2);
        QVERIFY(fixture.refreshForms.last().contains("refresh_token=rotated"));
        QCOMPARE(fixture.requests[3].rawHeader("Authorization"), "Bearer access2");
        QCOMPARE(MicrosoftTokenStore::read(key), "rotated2");
        QVERIFY(output["success"].toBool());
        QVERIFY(!QJsonDocument(output).toJson().contains("access2"));
        fixture.delays.append(50);
        output = {};
        restarted.execute("get_me", {}, [&](auto result) { output = result; });
        restarted.cancel();
        QTest::qWait(80);
        QVERIFY(output.isEmpty());
        restarted.disconnectAccount();
        QVERIFY(!restarted.connected());
        QVERIFY(MicrosoftTokenStore::read(key).isEmpty());
    }
#endif
#endif

    void threadHistory()
    {
        Conversation c;
        c.id = "conv_1";
        c.systemPrompt = "private";
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "first question";
        ChatMessage assistant;
        assistant.role = "assistant";
        assistant.id = "a1";
        assistant.reasoning = "private";
        assistant.rawResponse = {{"secret", "private"}};
        assistant.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "thinking"}, {"thinking", "private"}},
            QJsonObject{{"type", "tool_use"}, {"id", "call"}, {"name", "search"},
                        {"input", QJsonObject{{"query", "something"}}}}};
        ChatMessage output;
        output.role = "assistant";
        output.id = "out";
        output.rawOutputItems = QJsonArray{QJsonObject{{"type", "tool_result"},
            {"tool_use_id", "call"}, {"content", "long result"}}};
        c.messages = {user, assistant, output};
        user.id = "u2";
        user.text = "follow up";
        c.messages.append(user);
        assistant.rawOutputItems = {};
        assistant.id = "a2";
        assistant.text = "full answer";
        c.messages.append(assistant);

        auto read = [&](QJsonObject args) {
            args["threadId"] = c.id;
            return ThreadTools::execute({c}, "read_thread", args);
        };
        auto latest = read({{"itemLimit", 1}, {"maxOutputCharsPerItem", 2}});
        const auto turn = latest["turns"].toArray().first().toObject();
        QCOMPARE(turn["items"].toArray().first().toObject()["text"].toString(), assistant.text);
        auto previous = read({{"itemCursor", turn["nextItemCursor"]}});
        QCOMPARE(previous["items"].toArray().first().toObject()["id"].toString(), user.id);
        auto older = read({{"cursor", latest["page"].toObject()["nextCursor"]}});
        QVERIFY(!QJsonDocument(older).toJson().contains("long result"));
        auto both = read({{"turnLimit", 2}, {"includeOutputs", true}, {"maxOutputCharsPerItem", 4}});
        QVERIFY(!QJsonDocument(both).toJson().contains("private"));
        QCOMPARE(both["turns"].toArray().size(), 2);
        const auto items = both["turns"].toArray().last().toObject()["items"].toArray();
        QCOMPARE(items.size(), 3);
        QVERIFY(items.at(1).toObject()["argumentsPreview"].toObject()["truncated"].toBool());
        QCOMPARE(items.last().toObject()["output"].toObject()["text"].toString(), QString("long"));
        QVERIFY(read({{"includeTurns", false}})["turns"].toArray().isEmpty());
        QVERIFY(read({{"itemCursor", "other:u2:1"}}).contains("error"));
        QVERIFY(read({{"turnLimit", 11}}).contains("error"));
        QVERIFY(read({{"cursor", "missing"}}).contains("error"));
        c.messages.last().text = QString(100000, QChar(0x4e00));
        auto large = read({});
        QVERIFY(QJsonDocument(large).toJson(QJsonDocument::Compact).size() <= 65536);
        QVERIFY(large["turns"].toArray().first().toObject()["items"].toArray().last().toObject()["truncated"].toBool());
        Conversation other;
        other.id = "conv_2";
        auto list = ThreadTools::execute({c, other}, "list_threads", {{"limit", 1}});
        QCOMPARE(list["threads"].toArray().size(), 1);
        QVERIFY(!QJsonDocument(list).toJson().contains("first question"));
        list = ThreadTools::execute({c, other}, "list_threads", {{"cursor", list["page"].toObject()["nextCursor"]}});
        QCOMPARE(list["threads"].toArray().first().toObject()["id"].toString(), other.id);
    }

    void threadToolDispatch()
    {
        ChatRequest request;
        QVERIFY(localFunctionTools(request).isEmpty());
        request.enableJavaScriptUse = true;
        const auto responses = buildOpenaiResponsesPayload(request);
        const auto chat = buildOpenaiChatPayload(request);
        request.model = ModelCatalog::anthropicModel("fixture");
        const auto anthropic = protocolAdapter(ApiProvider::AnthropicMessages).buildPayload(request);
        for (const auto &body : {responses, chat, anthropic}) {
            QCOMPARE(body.value("tools").toArray().size(), 1);
            const auto payload = QJsonDocument(body).toJson();
            QVERIFY(payload.contains("eval_javascript"));
            QVERIFY(payload.contains("ALL_TOOLS"));
            QVERIFY(!payload.contains("read_thread"));
            QVERIFY(!payload.contains("list_threads"));
        }
        Conversation c;
        c.id = "conv_123";
        c.title = "Original";
        ChatMessage prompt;
        prompt.id = "user";
        prompt.role = "user";
        prompt.text = "earlier text";
        c.messages.append(prompt);
        for (const QString scenario : {"referenced", "allow", "deny", "cancel"}) {
            ChatController controller(nullptr);
            ChatControllerTestAccess::useProbeClient(controller);
            ChatControllerTestAccess::setTurn(controller, request);
            ChatControllerTestAccess::setConversations(controller, {c});
            auto &model = ChatControllerTestAccess::messages(controller);
            const bool referenced = scenario == "referenced";
            prompt.text = referenced ? "In conversation conv_123, what did I say?" : "hello";
            model.append(prompt);
            QString code = R"(
                const read = ALL_TOOLS.find(t => t.name === "read_thread");
                if (!read.parameters.properties.itemLimit) throw new Error("Missing schema");
                const id = "conv_" + (120 + 3);
                const page = tools[read.name]({threadId: id});
                print(page.error || page.turns[0].items[0].content[0].text);
            )";
            if (!referenced)
                code.prepend("const rows = tools.list_threads().threads; print(rows[0].title);");
            ChatResult result;
            result.rawResponse = {{"stop_reason", "tool_use"}};
            result.rawOutputItems = QJsonArray{QJsonObject{{"type", "tool_use"}, {"name", "eval_javascript"},
                {"id", "script"}, {"input", QJsonObject{{"javascript_source_code", code}}}}};
            QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::AnthropicMessages));
            controller.resolveToolApproval(1, "yes");
            if (!referenced) {
                QTRY_COMPARE(model.rowCount(), 3);
                QCOMPARE(model.messages().last().approval["tool"].toString(), QString("list_threads"));
                controller.resolveToolApproval(2, "yes");
                QTRY_COMPARE(model.rowCount(), 4);
                QCOMPARE(model.messages().last().approval["threadId"].toString(), c.id);
                if (scenario == "cancel") {
                    controller.newChat();
                    continue;
                }
                controller.resolveToolApproval(3, scenario == "allow" ? "yes" : "no");
            }
            const int outputRow = referenced ? 2 : 4;
            QTRY_COMPARE(model.rowCount(), outputRow + 2);
            const auto output = model.messages().at(outputRow).rawOutputItems.first().toObject();
            QCOMPARE(output["type"].toString(), QString("tool_result"));
            const auto content = output["content"].toString();
            QCOMPARE(content.contains("earlier text"), scenario != "deny");
            QCOMPARE(content.contains("Original"), !referenced);
            QCOMPARE(content.contains("denied"), scenario == "deny");
            QVERIFY(!content.contains("nextCursor"));
        }
    }

    void anthropicSettingsDiscoveryOnSave()
    {
        const auto previousName = QCoreApplication::applicationName();
        QCoreApplication::setApplicationName("MyChattySettingsTest-" + QUuid::createUuid().toString(QUuid::Id128));
        const auto restore = qScopeGuard([&] {
            QSettings().clear();
            QCoreApplication::setApplicationName(previousName);
        });
        class Store : public SettingsStore {
        public:
            int requests = 0;
            QByteArray response = R"({"data":[{"id":"test-model"}]})";
            QNetworkAccessManager *createDiscoveryNetwork() override
            {
                ++requests;
                auto *network = new FixtureNetwork;
                network->setParent(this);
                network->replies = {response};
                return network;
            }
        } store;
        QCOMPARE(store.anthropicBaseUrl(), "https://aws-external-anthropic.eu-central-1.api.aws/v1");
        QVERIFY(store.anthropicBearer());
        QVERIFY(store.anthropicWorkspaceRequired());
        store.save(true);
        QCOMPARE(store.requests, 0);
        store.setAnthropicKey("dummy");
        store.save(true);
        QVERIFY(store.discoveryStatus().contains("workspace ID"));
        QCOMPARE(store.requests, 0);
        store.setAnthropicWorkspaceId("wrkspc_test");
        QCOMPARE(store.requests, 0);
        store.save(true);
        QTRY_VERIFY(!store.discovering());
        QCOMPARE(store.requests, 1);
        store.reload();
        QCOMPARE(store.anthropicModelCount(), 1);
        store.save(true);
        QCOMPARE(store.requests, 1);

        store.response = R"({"data":[]})";
        store.discoverAnthropicModels();
        QTRY_VERIFY(!store.discovering());
        QCOMPARE(store.anthropicModelCount(), 1);
        QVERIFY(!store.discoveryStatus().isEmpty());
        store.setAnthropicBaseUrl("https://custom.invalid/v1");
        QVERIFY(store.anthropicKey().isEmpty());
        store.setAnthropicKey("replacement-key");
        store.setAnthropicBearer(false);
        store.save(true);
        QTRY_VERIFY(!store.discovering());
        QCOMPARE(store.anthropicModelCount(), 0);
        QVERIFY(!store.discoveryStatus().isEmpty());
        store.response = R"({"data":[{"id":"replacement"}]})";
        store.save(true);
        QTRY_VERIFY(!store.discovering());
        store.reload();
        QCOMPARE(store.anthropicBaseUrl(), "https://custom.invalid/v1");
        QVERIFY(!store.anthropicWorkspaceRequired());
        QVERIFY(!store.anthropicBearer());
        QCOMPARE(store.anthropicModelCount(), 1);
        QCOMPARE(store.requests, 4);
        store.setAnthropicBaseUrl("https://api.anthropic.com/v1");
        store.save();
        store.reload();
        QCOMPARE(store.anthropicBaseUrl(), "https://api.anthropic.com/v1");
        QVERIFY(!store.anthropicBearer());
        QCOMPARE(store.requests, 4);
    }

    void claudePlatformDisplayName()
    {
        ChatController controller(nullptr);
        const auto providers = controller.providerOptions();
        bool found = false;
        for (const auto &option : providers) {
            const auto row = option.toMap();
            const auto id = row.value("name").toString();
            if (id == "Anthropic") {
                found = true;
                QCOMPARE(row.value("displayName").toString(), "Claude Platform");
            } else {
                QCOMPARE(row.value("displayName").toString(), id);
            }
        }
        QVERIFY(found);
        controller.setSelectedProvider("Anthropic");
        QCOMPARE(controller.selectorLabel(), "Claude Platform");

        Conversation saved;
        saved.id = "saved";
        saved.provider = "Anthropic";
        saved.model = "gateway-model";
        ChatControllerTestAccess::setConversations(controller, {saved});
        controller.loadConversation(saved.id);
        QCOMPARE(controller.selectedProvider(), "Anthropic");
        QCOMPARE(controller.selectedProviderDisplayName(), "Claude Platform");
        QCOMPARE(controller.selectorLabel(), "gateway-model");
    }

    void anthropicDiscoveryAndEffortMatrix()
    {
        class Store : public SettingsStore {
        public:
            QNetworkAccessManager *createDiscoveryNetwork() override
            {
                auto *network = new FixtureNetwork;
                network->setParent(this);
                network->replies = {
                    R"({"data":[{"id":"first","display_name":"One","max_tokens":64000,"capabilities":{"effort":{"supported":true,"low":{"supported":true},"high":{"supported":true},"max":{"supported":false}},"image_input":{"supported":false}}}],"last_id":"first","has_more":true})",
                    R"({"data":[{"id":"second"},{"id":"first"}],"has_more":false})"
                };
                connect(network, &QNetworkAccessManager::finished, this, [this](QNetworkReply *reply) {
                    urls.append(reply->url());
                    workspaces.append(reply->request().rawHeader("anthropic-workspace-id"));
                });
                return network;
            }
            QList<QUrl> urls;
            QList<QByteArray> workspaces;
        } store;
        store.setAnthropicBaseUrl("https://example.invalid/custom/v1/");
        store.setAnthropicKey("dummy");
        store.setAnthropicWorkspaceId("  wrkspc_test  ");
        ChatController controller(&store);
        controller.setSelectedProvider("Anthropic");
        QVERIFY(controller.selectedModel().isEmpty());
        store.discoverAnthropicModels();
        QTRY_VERIFY(!store.discovering());
        QCOMPARE(store.urls.size(), 2);
        QCOMPARE(store.workspaces, QList<QByteArray>({"wrkspc_test", "wrkspc_test"}));
        QCOMPARE(store.urls.back().toString(), "https://example.invalid/custom/v1/models?after_id=first");
        QCOMPARE(controller.modelOptions().size(), 2);
        QCOMPARE(controller.selectedModel(), "first");
        QCOMPARE(controller.selectedMenuTitle(), "One");
        QCOMPARE(store.anthropicModels().first().toObject().value("max_tokens").toInt(), 64000);
        QCOMPARE(controller.effortOptions(), QVariantList({"Default", "Low", "High"}));
        QVERIFY(!controller.modelOptions().first().toMap().value("supportsImages").toBool());
        controller.selectModel("second");
        QCOMPARE(controller.effortOptions(), QVariantList({"Default"}));
        store.setAnthropicWorkspaceId("wrkspc_other");
        QVERIFY(controller.modelOptions().isEmpty());
        store.discoverAnthropicModels();
        QTRY_VERIFY(!store.discovering());
        QCOMPARE(store.workspaces.last(), "wrkspc_other");
        QCOMPARE(controller.modelOptions().size(), 2);
        store.setAnthropicBaseUrl("https://other.invalid");
        QVERIFY(store.anthropicWorkspaceId().isEmpty());
        QVERIFY(controller.modelOptions().isEmpty());
        QVERIFY(controller.selectedModel().isEmpty());

        ChatRequest request;
        const QJsonObject supported{{"supported", true}};
        const QMap<QString, QString> levels{{"Low","low"}, {"Medium","medium"}, {"High","high"},
                                           {"Extra High","xhigh"}, {"Max","max"}};
        for (const QString &available : QStringList{"", "low", "medium", "high", "xhigh", "max"}) {
            QJsonObject effort{{"supported", !available.isEmpty()}};
            if (!available.isEmpty())
                effort[available] = supported;
            request.model = ModelCatalog::anthropicModel("custom",
                {{"capabilities", QJsonObject{{"effort", effort}}}});
            const auto options = ModelCatalog::effortOptionsForModel(request.model);
            for (const auto &label : QStringList{"Default","Low","Medium","High","Extra High","Max"}) {
                request.effort = label;
                const auto payload = protocolAdapter(request.model.provider).buildPayload(request);
                const bool enabled = !available.isEmpty() && levels.value(label) == available;
                QCOMPARE(options.contains(label), enabled || label == "Default");
                QCOMPARE(payload.contains("output_config"), enabled);
                if (enabled)
                    QCOMPARE(payload.value("output_config").toObject().value("effort").toString(), available);
            }
        }
    }

    void anthropicOutputBudget()
    {
        const QString route = "claude-gateway-fireworks-route-deepseek-v4p1-flash-1017";
        ChatRequest request;
        AnthropicMessagesProtocolAdapter adapter;
        const auto budget = [&] { return adapter.buildPayload(request).value("max_tokens").toInt(); };
        request.model = ModelCatalog::anthropicModel("unknown");
        QCOMPARE(budget(), 8192);
        request.model = ModelCatalog::anthropicModel(route);
        QCOMPARE(budget(), 32768);
        request.model = ModelCatalog::anthropicModel(route, {{"max_tokens", 65536}});
        QCOMPARE(budget(), 65536);
        request.model = ModelCatalog::anthropicModel("small", {{"max_tokens", 4096}});
        QCOMPARE(budget(), 4096);
        request.maxOutputTokens = 512;
        QCOMPARE(budget(), 512);
    }

    void outputLimitNotice()
    {
        ChatMessage message;
        message.role = "assistant";
        message.reasoning = "Thinking";
        message.rawResponse = {{"stop_reason", "max_tokens"}};
        ChatMessageModel model;
        model.setMessages({message});
        const auto reached = [&] {
            return model.data(model.index(0), ChatMessageModel::OutputLimitReachedRole).toBool();
        };
        QVERIFY(reached());
        QVERIFY(!model.data(model.index(0), ChatMessageModel::ToolOnlyRole).toBool());
        QVERIFY(model.messages().first().text.isEmpty());
        message.text = "Partial answer";
        model.update(0, message);
        QVERIFY(reached());
        message.rawResponse["stop_reason"] = "end_turn";
        model.update(0, message);
        QVERIFY(!reached());
    }

    void anthropicPayloadAndContinuation()
    {
        ChatRequest req;
        req.model = ModelCatalog::anthropicModel("custom");
        req.apiKey = "vendor-secret";
        req.exaApiKey = "search-secret";
        req.customInstructions = "Be concise";
        req.enableWebBrowser = req.enablePageScreenshots = req.enableJavaScriptUse = true;
        req.enableWebSearch = req.useExaSearch = true;
        const auto &adapter = protocolAdapter(req.model.provider);
        auto http = AnthropicAPI::networkRequest(req);
        QCOMPARE(http.url().toString(), "https://api.anthropic.com/v1/messages");
        QCOMPARE(http.rawHeader("x-api-key"), "vendor-secret");
        QVERIFY(!http.hasRawHeader("Authorization"));
        QVERIFY(!http.hasRawHeader("anthropic-beta"));
        QVERIFY(!http.hasRawHeader("anthropic-workspace-id"));
        req.anthropicWorkspaceId = "bad\r\nX-Unwanted: value";
        QVERIFY(!AnthropicAPI::networkRequest(req).url().isValid());
        req.anthropicWorkspaceId = "wrkspc_example";
        QCOMPARE(AnthropicAPI::networkRequest(req).rawHeader("anthropic-workspace-id"), "wrkspc_example");
        QVERIFY(!QJsonDocument(adapter.buildPayload(req)).toJson().contains("wrkspc_example"));
        QVERIFY(!adapter.buildPayload(req).contains("safeguards"));
        req.anthropicBaseUrl = "http://insecure.example";
        QVERIFY(!AnthropicAPI::networkRequest(req).url().isValid());
        req.anthropicBaseUrl = "https://example.invalid/api";
        req.anthropicBearer = req.anthropicSafeguards = true;
        http = AnthropicAPI::networkRequest(req);
        QCOMPARE(http.url().path(), "/api/v1/messages");
        QCOMPARE(http.rawHeader("Authorization"), "Bearer vendor-secret");
        QVERIFY(!http.hasRawHeader("x-api-key"));
        QCOMPARE(http.rawHeader("anthropic-beta"), "dangerous-tool-use-2026-09-03");
        QVERIFY(!AnthropicAPI::networkRequest(req, true).hasRawHeader("anthropic-beta"));

        ChatMessage user, assistant, approval, a, b;
        user.role = "user";
        user.text = "Hi";
        assistant.role = approval.role = a.role = b.role = "assistant";
        assistant.rawResponse = {{"type","message"}};
        assistant.rawOutputItems = QJsonDocument::fromJson(R"([
            {"type":"thinking","thinking":"think","signature":"abc"},
            {"type":"tool_use","id":"a","name":"eval_javascript","input":{}},
            {"type":"tool_use","id":"b","name":"get_next_web_page_screenshot","input":{}}
        ])").array();
        approval.approval = {{"type","tool_review"}};
        a.rawOutputItems = {adapter.serializeToolOutput("a", {{"success",false},{"error","denied"}})};
        QTemporaryFile image;
        QVERIFY(image.open());
        image.write("png");
        image.flush();
        b.rawOutputItems = {adapter.serializeToolOutput("b", {{"image_path",image.fileName()}})};
        req.history = {user,assistant,approval,a,b};
        const auto payload = adapter.buildPayload(req);
        QCOMPARE(payload.value("model").toString(), "custom");
        QCOMPARE(payload.value("system").toString(), "Be concise");
        QVERIFY(!QJsonDocument(payload).toJson().contains("secret"));
        QVERIFY(!QJsonDocument(payload).toJson().contains(image.fileName().toUtf8()));
        QCOMPARE(payload.value("safeguards").toArray().first().toObject().value("type").toString(), "dangerous_tool_use");
        const auto tools = payload.value("tools").toArray();
        QCOMPARE(tools.size(), 5);
        const auto script = tools.first().toObject();
        const auto localScript = localFunctionTools(req).first();
        QCOMPARE(script.value("name").toString(), "mcp__mychatty__eval_javascript");
        QCOMPARE(script.value("description"), localScript.value("description"));
        QCOMPARE(script.value("input_schema"), localScript.value("parameters"));
        for (auto tool : tools)
            QVERIFY(tool.toObject().value("input_schema").isObject());
        QCOMPARE(tools.last().toObject().value("name").toString(), "web_search_exa");
        const auto messages = payload.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages.at(1).toObject().value("content").toArray(), assistant.rawOutputItems);
        QCOMPARE(messages.last().toObject().value("role").toString(), "user");
        const auto results = messages.last().toObject().value("content").toArray();
        QCOMPARE(results.size(), 2);
        QVERIFY(results.first().toObject().value("is_error").toBool());
        QCOMPARE(results.last().toObject().value("tool_use_id").toString(), "b");
        QCOMPARE(results.last().toObject().value("content").toArray().last().toObject()
                 .value("source").toObject().value("data").toString(), "cG5n");
        req.useExaSearch = false;
        QCOMPARE(adapter.buildPayload(req).value("tools").toArray().size(), 4);
        req.model.capabilities = QJsonDocument::fromJson(R"({"server_tools":{"web_search":{"supported":true}}})").object();
        QCOMPARE(adapter.buildPayload(req).value("tools").toArray().last().toObject()
                 .value("type").toString(), "web_search_20250305");
    }

    void anthropicStreamingAndSafeguards()
    {
        FixtureNetwork network;
        AnthropicAPI client(&network);
        ChatRequest request;
        request.model = ModelCatalog::anthropicModel("fixture");
        request.anthropicSafeguards = true;
        request.enableJavaScriptUse = true;
        const QByteArray start = "data: {\"type\":\"message_start\",\"message\":{\"type\":\"message\",\"usage\":{\"input_tokens\":3}}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hello\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"tool_use\",\"id\":\"one\",\"name\":\"eval_javascript\",\"input\":{}}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"javascript_source_code\\\":\\\"pri\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"nt(12)\\\"}\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n";
        const QByteArray end = "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\",\"safeguard_results\":[{\"type\":\"dangerous_tool_use\",\"status\":{\"type\":\"available\",\"tool_uses\":{\"one\":{\"type\":\"evaluated\",\"outcome\":\"not_flagged\"}}}}]},\"usage\":{\"output_tokens\":5}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n";
        network.replies = {start+end, start, start+QByteArray("data: {\"type\":\"error\",\"error\":{\"message\":\"no\"}}\n\n"),
            R"({"type":"message","stop_reason":"tool_use","content":[{"type":"tool_use","id":"one","name":"eval_javascript","input":{}}]})"};
        QSignalSpy completed(&client, &ApiClient::completed);
        QSignalSpy failed(&client, &ApiClient::failed);
        QSignalSpy text(&client, &ApiClient::textDelta);
        client.send(request);
        QTRY_COMPARE(completed.count(), 1);
        QCOMPARE(text.first().first().toString(), "Hello");
        auto result = completed.takeFirst().first().value<ChatResult>();
        QCOMPARE(result.text, "Hello");
        QCOMPARE(result.usage.value("input_tokens").toInt(), 3);
        QCOMPARE(result.usage.value("output_tokens").toInt(), 5);
        const auto &adapter = protocolAdapter(request.model.provider);
        auto calls = adapter.extractToolCalls(result);
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().arguments.value("javascript_source_code").toString(), "print(12)");
        QVERIFY(calls.first().reviewReason.isEmpty());
        auto reviews = result.rawResponse.value("safeguard_results").toArray();
        reviews.append(reviews.first());
        result.rawResponse["safeguard_results"] = reviews;
        QVERIFY(!adapter.extractToolCalls(result).first().reviewReason.isEmpty());
        client.send(request);
        QTRY_COMPARE(failed.count(), 1);
        client.send(request);
        QTRY_COMPARE(failed.count(), 2);
        QCOMPARE(failed.last().first().toString(), "no");
        QVERIFY(completed.isEmpty());
        request.stream = false;
        client.send(request);
        QTRY_COMPARE(completed.count(), 1);
        result = completed.first().first().value<ChatResult>();
        QVERIFY(!adapter.extractToolCalls(result).first().reviewReason.isEmpty());
    }

    void anthropicTruncatedToolInput()
    {
        FixtureNetwork network;
        AnthropicAPI client(&network);
        ChatRequest request;
        request.model = ModelCatalog::anthropicModel("fixture");
        const QByteArray stream =
            "data: {\"type\":\"message_start\",\"message\":{\"type\":\"message\"}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"one\",\"name\":\"test\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"max_tokens\"}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n";
        network.replies = {stream, QByteArray(stream).replace("max_tokens", "tool_use")};
        QSignalSpy completed(&client, &ApiClient::completed);
        QSignalSpy failed(&client, &ApiClient::failed);
        client.send(request);
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(failed.first().first().toString().contains("output token limit"));
        client.send(request);
        QTRY_COMPARE(failed.count(), 2);
        QVERIFY(!failed.last().first().toString().contains("output token limit"));
        QVERIFY(completed.isEmpty());
    }

    void anthropicToolBatchRequiresExplicitReview()
    {
        ChatController controller(nullptr);
        controller.setApprovalMode("always");
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.model = ModelCatalog::anthropicModel("fixture");
        request.enableJavaScriptUse = request.anthropicSafeguards = true;
        ChatControllerTestAccess::setTurn(controller, request);
        ChatResult result;
        result.rawOutputItems = QJsonDocument::fromJson(R"calls([
          {"type":"tool_use","id":"a","name":"open_web_page","input":{}},
          {"type":"tool_use","id":"b","name":"eval_javascript","input":{"javascript_source_code":"print(12)"}},
          {"type":"tool_use","id":"c","name":"eval_javascript","input":{}},
          {"type":"tool_use","id":"d","name":"eval_javascript","input":{}}
        ])calls").array();
        result.rawResponse = QJsonDocument::fromJson(R"({"stop_reason":"tool_use","safeguard_results":[
          {"type":"dangerous_tool_use","status":{"type":"available","tool_uses":{
          "a":{"type":"evaluated","outcome":"not_flagged"},"b":{"type":"evaluated","outcome":"not_flagged"},
          "c":{"type":"evaluated","outcome":"flagged","explanation":"Check this"},"d":{"type":"unavailable"}}}}]})").object();
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller,result,request.model.provider));
        QTRY_COMPARE(ChatControllerTestAccess::pendingCallId(controller), QString("c"));
        const auto outputs = ChatControllerTestAccess::pendingCompletedOutputs(controller);
        QCOMPARE(outputs.size(), 2);
        QVERIFY(outputs.first().toObject().value("is_error").toBool());
        QVERIFY(outputs.last().toObject().value("content").toString().contains("12"));
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QVERIFY(messages.last().approval.value("reason").toString().contains("Check this"));
        controller.resolveToolApproval(0,"always");
        QCOMPARE(ChatControllerTestAccess::pendingCallId(controller), "c");
        controller.resolveToolApproval(0,"no");
        QCOMPARE(ChatControllerTestAccess::pendingCallId(controller), "d");
        QCOMPARE(ChatControllerTestAccess::pendingCompletedOutputs(controller).size(), 3);
        controller.resolveToolApproval(1,"yes");
        QTRY_VERIFY(ChatControllerTestAccess::pendingCallId(controller).isEmpty());
    }

    void anthropicApprovalModes_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("outcome");
        QTest::addColumn<QString>("prompt");
        QTest::newRow("ask") << QString("ask") << QString("not_flagged") << QString("tool_review");
        QTest::newRow("review") << QString("review") << QString("not_flagged") << QString("");
        QTest::newRow("empty verdict map") << QString("review") << QString("empty") << QString("tool_review");
        QTest::newRow("flagged") << QString("review") << QString("flagged") << QString("tool_review");
        QTest::newRow("unknown") << QString("review") << QString("unknown") << QString("tool_review");
        QTest::newRow("always") << QString("always") << QString("not_flagged") << QString("");
    }

    void anthropicApprovalModes()
    {
        QFETCH(QString, mode);
        QFETCH(QString, outcome);
        QFETCH(QString, prompt);
        SettingsStore store;
        store.setAnthropicBaseUrl("https://gateway.invalid/v1");
        store.setAnthropicKey("fixture");
        store.setJavaScriptUseEnabled(true);
        ChatController controller(&store);
        controller.setSelectedProvider("Anthropic");
        controller.setSelectedModel("fixture");
        controller.setApprovalMode(mode);
        QTemporaryDir shared;
        QVERIFY(shared.isValid());
        controller.shareFolder(QUrl::fromLocalFile(shared.path()));
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        QByteArray response =
            R"(data: {"type":"message_start","message":{"type":"message"}})" "\n\n"
            R"json(data: {"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"js","name":"mcp__mychatty__eval_javascript","input":{"javascript_source_code":"SCRIPT"}}})json" "\n\n"
            R"(data: {"type":"content_block_stop","index":0})" "\n\n"
            R"(data: {"type":"message_delta","delta":{"stop_reason":"tool_use","safeguard_results":[{"type":"dangerous_tool_use","status":{"type":"available","tool_uses":{"js":{"type":"evaluated","outcome":"RESULT"}}}}]}})" "\n\n"
            R"(data: {"type":"message_stop"})" "\n\n";
        if (outcome == "empty")
            response.replace(R"("js":{"type":"evaluated","outcome":"RESULT"})", "");
        response.replace("RESULT", outcome.toUtf8());
        if (outcome == "flagged")
            response.replace(R"("outcome":"flagged")", R"("outcome":"flagged","explanation":"Outside trusted directories")");
        response.replace("SCRIPT", "fetch('https://example.test/items')");
        network->replies = {response,
            "data: {\"type\":\"message_start\",\"message\":{\"type\":\"message\"}}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n"};
        if (prompt.isEmpty())
            network->replies.insert(1, "ok");
        QSignalSpy approval(&controller, &ChatController::toolApprovalRequested);
        controller.sendMessage("Run script");
        QTRY_VERIFY(!controller.busy() || !approval.isEmpty());
        QCOMPARE(network->requests.size(), prompt.isEmpty() ? 3 : 1);
        const QString wireName = "mcp__mychatty__eval_javascript";
        QCOMPARE(network->payloads.first()["tools"].toArray().first().toObject()["name"].toString(), wireName);
        if (prompt.isEmpty()) {
            QCOMPARE(network->requests.at(1).url(), QUrl("https://example.test/items"));
            const auto history = network->payloads.last()["messages"].toArray();
            QCOMPARE(history.at(1).toObject()["content"].toArray().first().toObject()["name"].toString(), wireName);
            QCOMPARE(history.at(2).toObject()["content"].toArray().first().toObject()["tool_use_id"].toString(), "js");
        }
        QCOMPARE(network->payloads.first().contains("safeguards"), mode == "review");
        const auto home = ConversationFileStore(ChatControllerTestAccess::conversationId(controller)).homePath();
        const auto folder = QFileInfo(shared.path()).canonicalFilePath();
        const auto context = [](const QJsonObject &payload) {
            return payload["safeguards"].toArray().at(0).toObject()["classifier_context"].toObject();
        };
        if (mode == "review") {
            const QJsonArray expected{"/workspace", QDir::toNativeSeparators(home),
                                      "/mnt/" + QFileInfo(folder).fileName(), QDir::toNativeSeparators(folder)};
            const auto first = context(network->payloads.first());
            QCOMPARE(first["trusted_directories"].toArray(), expected);
            QCOMPARE(first["live_cwd"].toString(), QString("/workspace"));
#ifdef Q_OS_WIN
            QCOMPARE(first["platform"].toString(), QString("windows"));
#endif
            if (prompt.isEmpty())
                QCOMPARE(context(network->payloads.last()), first);
        }
        QCOMPARE(network->requests.first().hasRawHeader("anthropic-beta"), mode == "review");
        const auto &messages = ChatControllerTestAccess::messages(controller);
        QCOMPARE(approval.size(), prompt.isEmpty() ? 0 : 1);
        if (!prompt.isEmpty())
            QCOMPARE(messages.messages().last().approval["type"].toString(), prompt);
        if (mode == "ask")
            QVERIFY(messages.messages().last().approval["reason"].toString().isEmpty());
        if (outcome == "flagged")
            QCOMPARE(messages.messages().last().approval["reason"].toString(),
                     QString("Flagged by server review. Outside trusted directories"));
        const auto call = messages.data(messages.index(1), ChatMessageModel::ToolCallsRole).toList().value(0).toMap();
        const auto reviews = call.value("reviews").toList();
        QCOMPARE(call.value("name").toString(), "eval_javascript");
        QCOMPARE(call.value("label").toString(), "Code Interpreter");
        QCOMPARE(reviews.size(), mode == "review" ? 1 : 0);
        if (mode == "review") {
            const auto review = reviews.first().toMap();
            QCOMPARE(review.value("automatic").toBool(), outcome == "not_flagged");
            QCOMPARE(review.value("outcome").toString(), (outcome == "unknown" || outcome == "empty") ? QString("unavailable") : outcome);
            if (outcome == "empty")
                QVERIFY(messages.messages().last().approval["reason"].toString().contains("no safety verdicts"));
            QVERIFY(!call.contains("minimumSafetyScore"));
        }
        controller.abortActiveRequest();
        if (mode == "review" && outcome == "flagged") {
            controller.unshareFolder(QFileInfo(folder).fileName());
            const QStringList privateOnly{"/workspace", QDir::toNativeSeparators(home)};
            QCOMPARE(ChatControllerTestAccess::request(controller).trustedDirectories, privateOnly);
            controller.shareFolder(QUrl::fromLocalFile(folder));
            controller.newChat();
            QVERIFY(ChatControllerTestAccess::request(controller).trustedDirectories.isEmpty());
        }
    }

    void anthropicExaApprovalAndContinuation()
    {
        SettingsStore store;
        store.setAnthropicBaseUrl("https://gateway.invalid/v1");
        store.setAnthropicBearer(true);
        store.setAnthropicKey("model-key");
        store.setAnthropicWorkspaceId("wrkspc_initial");
        store.setWebSearchEnabled(true);
        store.setExaSearchEnabled(true);
        store.setExaKey("search-key");
        ChatController controller(&store);
        controller.setSelectedProvider("Anthropic");
        controller.setSelectedModel("fixture");
        controller.setApprovalMode("review");
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        network->replies = {
            "data: {\"type\":\"message_start\",\"message\":{\"type\":\"message\"}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"s1\",\"name\":\"web_search_exa\",\"input\":{\"query\":\"Qt\"}}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\",\"safeguard_results\":["
            "{\"type\":\"dangerous_tool_use\",\"status\":{\"type\":\"available\",\"tool_uses\":{}}}]}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n",
            R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18"}})", {},
            R"({"jsonrpc":"2.0","id":2,"result":{"content":[{"type":"text","text":"Search result"}]}})",
            "data: {\"type\":\"message_start\",\"message\":{\"type\":\"message\"}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Answer\"}}\n\n"
            "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n"
        };
        QSignalSpy approval(&controller, &ChatController::toolApprovalRequested);
        controller.sendMessage("Search for Qt");
        QTRY_COMPARE(approval.count(), 1);
        QCOMPARE(network->requests.size(), 1);
        QCOMPARE(network->requests.first().rawHeader("anthropic-workspace-id"), "wrkspc_initial");
        store.setAnthropicWorkspaceId("wrkspc_new");
        controller.setApprovalMode("ask");
        controller.resolveToolApproval(approval.first().first().toInt(), "yes");
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(network->requests.size(), 5);
        QCOMPARE(network->requests.at(3).rawHeader("x-api-key"), "search-key");
        for (int i = 1; i <= 3; ++i)
            QVERIFY(!network->requests.at(i).hasRawHeader("anthropic-workspace-id"));
        QCOMPARE(network->requests.last().rawHeader("anthropic-workspace-id"), "wrkspc_initial");
        QCOMPARE(network->requests.last().rawHeader("Authorization"), "Bearer model-key");
        const auto followUp = network->payloads.last();
        QVERIFY(!followUp.contains("safeguards"));
        QVERIFY(!QJsonDocument(followUp).toJson().contains("search-key"));
        const auto history = followUp.value("messages").toArray();
        QCOMPARE(history.size(), 3);
        const auto result = history.last().toObject().value("content").toArray().first().toObject();
        QCOMPARE(result.value("tool_use_id").toString(), "s1");
        QVERIFY(result.value("content").toString().contains("Search result"));
        const auto &messages = ChatControllerTestAccess::messages(controller);
        QCOMPARE(messages.messages().last().text, "Answer");
        const auto calls = messages.data(messages.index(1), ChatMessageModel::ToolCallsRole).toList();
        QCOMPARE(calls.size(), 1);
        QVERIFY(calls.first().toMap().value("hasOutput").toBool());
    }

    void exaMcpSessionUsesSeparateCredentials()
    {
        FixtureNetwork network;
        network.replies = {R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18"}})", {},
                           "data: {\"id\":2,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"Result\"}]}}\r\n\r\n"};
        ExaSearch search(&network);
        QSignalSpy done(&search, &ExaSearch::finished);
        search.start("Qt", "exa-key");
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(network.requests.size(), 3);
        const auto last = network.requests.last();
        QCOMPARE(last.url().toString(), "https://mcp.exa.ai/mcp");
        QCOMPARE(last.rawHeader("x-api-key"), "exa-key");
        QCOMPARE(last.rawHeader("Mcp-Session-Id"), "abc");
        QVERIFY(!last.hasRawHeader("Authorization"));
        QCOMPARE(network.payloads.last().value("params").toObject().value("name").toString(), "web_search_exa");
        QCOMPARE(done.first().first().toJsonObject().value("text").toString(), "Result");
    }

    void providerProfilesShareProtocolsWithoutSharingVendorConfiguration()
    {
        const ProviderProfile &openAI = providerProfile(ApiProvider::OpenAIResponses);
        const ProviderProfile &openRouter = providerProfile(ApiProvider::OpenRouterChat);
        const ProviderProfile &nvidia = providerProfile(ApiProvider::NvidiaChat);

        QVERIFY(openAI.protocol != openRouter.protocol);
        QCOMPARE(openRouter.protocol, nvidia.protocol);
        QVERIFY(openAI.endpoint.contains(QStringLiteral("api.openai.com")));
        QVERIFY(openRouter.endpoint.contains(QStringLiteral("openrouter.ai")));
        QVERIFY(nvidia.endpoint.contains(QStringLiteral("nvidia.com")));
        QVERIFY(openRouter.sendsOpenRouterAttribution);
        QVERIFY(!nvidia.sendsOpenRouterAttribution);
    }

    void modelCatalogContainsRequestedModels()
    {
        for (const QString &provider : {QStringLiteral("OpenAI"), QStringLiteral("OpenRouter")}) {
            const bool direct = provider == "OpenAI";
            QStringList visible;
            for (const QVariant &row : ModelCatalog::modelOptionsForProvider(provider))
                visible.append(row.toMap().value("displayName").toString());
            const QStringList family{"6.3 Astra", "6.2 Sol", "6.1 Terra", "6 Luna"};
            QCOMPARE(visible.mid(0, 4), family);
            for (const QString &name : family) {
                const auto model = ModelCatalog::modelForProviderAndDisplayName(provider, name);
                const QString id = (direct ? "gpt-" : "openai/gpt-") + name.toLower().replace(' ', '-');
                QCOMPARE(model.apiModel, id);
                QCOMPARE(ModelCatalog::supportsMidTurnSteering(model), direct);
                QCOMPARE(ModelCatalog::supportsProReasoning(model), name != "6.3 Astra");
            }
            QVERIFY(!visible.contains("5.6 Sol"));
            QVERIFY(!visible.contains("Gemini 3.5 Flash"));
        }
        // Older conversations still resolve to their original route.
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "5.6 Sol").apiModel,
                 QString("openai/gpt-5.6-sol"));
        const ModelInfo glm = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "GLM-5.3", "PRC");
        QCOMPARE(glm.apiModel, QString("z-ai/glm-5.3"));
        QCOMPARE(glm.provider, ApiProvider::OpenRouterChat);
        QCOMPARE(glm.providerOnly, QStringList{"Z.ai"});
        QCOMPARE(glm.countryFlag, QString("🇨🇳"));
        QVERIFY(!glm.supportsImages);
        const ModelInfo kimiK3 = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "Kimi K3", "PRC");
        QCOMPARE(kimiK3.apiModel, QString("moonshotai/kimi-k3"));
        QCOMPARE(kimiK3.provider, ApiProvider::OpenRouterChat);
        QCOMPARE(kimiK3.providerOnly, QStringList{"Moonshot AI"});
        QCOMPARE(kimiK3.countryFlag, QString("🇨🇳"));
        QCOMPARE(kimiK3.providerCategory, QString("PRC"));
        QVERIFY(kimiK3.supportsImages);
        QVERIFY(!kimiK3.supportsFiles);
        const ModelInfo kimiK3Us = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "Kimi K3", "US");
        QCOMPARE(kimiK3Us.providerOnly, QStringList{"Together"});
        QCOMPARE(kimiK3Us.countryFlag, QString("🇺🇸"));
        ChatRequest kimiK3Request;
        kimiK3Request.model = kimiK3;
        QCOMPARE(buildOpenaiChatPayload(kimiK3Request).value("provider").toObject().value("only").toArray(),
                 QJsonArray{QString("Moonshot AI")});
        kimiK3Request.model = kimiK3Us;
        QCOMPARE(buildOpenaiChatPayload(kimiK3Request).value("provider").toObject().value("only").toArray(),
                 QJsonArray{QString("Together")});

        const ModelInfo glmFlash = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "GLM-5.3 Flash", "PRC");
        QCOMPARE(glmFlash.apiModel, QString("z-ai/glm-5.3-flash"));
        QCOMPARE(glmFlash.provider, ApiProvider::OpenRouterChat);
        QCOMPARE(glmFlash.providerOnly, QStringList{"Z.ai"});
        QCOMPARE(glmFlash.countryFlag, QString("🇨🇳"));
        QVERIFY(glmFlash.supportsImages);
        QVERIFY(!glmFlash.supportsFiles);
        const ModelInfo glmFlashUs = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "GLM-5.3 Flash", "US");
        QCOMPARE(glmFlashUs.providerOnly, QStringList{"DeepInfra"});
        QCOMPARE(glmFlashUs.countryFlag, QString("🇺🇸"));
        ChatRequest glmFlashRequest;
        glmFlashRequest.model = glmFlash;
        QCOMPARE(buildOpenaiChatPayload(glmFlashRequest).value("provider").toObject().value("only").toArray(),
                 QJsonArray{QString("Z.ai")});
        glmFlashRequest.model = glmFlashUs;
        QCOMPARE(buildOpenaiChatPayload(glmFlashRequest).value("provider").toObject().value("only").toArray(),
                 QJsonArray{QString("DeepInfra")});

        const QVariantList openRouterOptions = ModelCatalog::modelOptionsForProvider("OpenRouter");
        const auto optionFor = [&openRouterOptions](const QString &displayName) {
            for (const QVariant &option : openRouterOptions) {
                if (option.toMap().value("displayName").toString() == displayName) {
                    return option.toMap();
                }
            }
            return QVariantMap{};
        };
        QVERIFY(optionFor("Kimi K2.6").isEmpty());
        const QVariantList kimiK3Categories = optionFor("Kimi K3").value("providerCategories").toList();
        QCOMPARE(kimiK3Categories.size(), 2);
        QCOMPARE(kimiK3Categories[0].toMap().value("name").toString(), QString("PRC"));
        QCOMPARE(kimiK3Categories[1].toMap().value("name").toString(), QString("US"));
        const QVariantList glmFlashCategories = optionFor("GLM-5.3 Flash").value("providerCategories").toList();
        QCOMPARE(glmFlashCategories.size(), 2);
        QCOMPARE(glmFlashCategories[0].toMap().value("name").toString(), QString("PRC"));
        QCOMPARE(glmFlashCategories[1].toMap().value("name").toString(), QString("US"));
        const ModelInfo gemma = ModelCatalog::modelForDisplayName("Gemma 4 Free");
        QCOMPARE(gemma.apiModel, QString("google/gemma-4-26b-a4b-it:free"));
        QCOMPARE(gemma.provider, ApiProvider::OpenRouterChat);
        QVERIFY(gemma.supportsImages);
        QVERIFY(!gemma.supportsFiles);

        const QStringList gemini{"Gemini 4 Neon", "Gemini 4 Carbon", "Gemini Helium"};
        QStringList visibleGemini;
        for (const QVariant &row : ModelCatalog::modelOptionsForProvider("OpenRouter")) {
            const QString name = row.toMap().value("displayName").toString();
            if (name.startsWith("Gemini"))
                visibleGemini.append(name);
        }
        QCOMPARE(visibleGemini, gemini);
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "Gemini 4 Hydrogen").apiModel,
                 QString("google/gemini-4-hydrogen"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "Gemini 4 Argon").apiModel,
                 QString("google/gemini-4-argon"));
        for (const QString &name : gemini) {
            const auto model = ModelCatalog::modelForDisplayName(name);
            QCOMPARE(model.apiModel, "google/" + name.toLower().replace(' ', '-'));
            QCOMPARE(model.provider, ApiProvider::OpenRouterChat);
            QVERIFY(model.supportsImages && model.supportsFiles);
        }
        QCOMPARE(ModelCatalog::modelForDisplayName("Gemini Flash Lite").apiModel,
                 QString("google/gemini-3.1-flash-lite"));

        const ModelInfo gptOss = ModelCatalog::modelForDisplayName("GPT OSS 20B");
        QCOMPARE(gptOss.apiModel, QString("openai/gpt-oss-20b"));
        QCOMPARE(gptOss.provider, ApiProvider::OpenRouterChat);
        QVERIFY(gptOss.providerOnly.isEmpty());

        const ModelInfo nvidiaGlm = ModelCatalog::modelForProviderAndDisplayName("NVIDIA", "GLM-5.2");
        QCOMPARE(nvidiaGlm.apiModel, QString("z-ai/glm-5.2"));
        QCOMPARE(nvidiaGlm.provider, ApiProvider::NvidiaChat);
        QCOMPARE(nvidiaGlm.chatParameters.value("temperature").toInt(), 1);
        QCOMPARE(nvidiaGlm.chatParameters.value("top_p").toInt(), 1);
        QCOMPARE(nvidiaGlm.chatParameters.value("max_tokens").toInt(), 16384);
        QVERIFY(!nvidiaGlm.chatParameters.contains("seed"));

        const ModelInfo nvidiaGptOss = ModelCatalog::modelForProviderAndDisplayName("NVIDIA", "GPT OSS 120B");
        QCOMPARE(nvidiaGptOss.apiModel, QString("openai/gpt-oss-120b"));
        QCOMPARE(nvidiaGptOss.provider, ApiProvider::NvidiaChat);
        QCOMPARE(nvidiaGptOss.chatParameters.value("max_tokens").toInt(), 4096);
        QVERIFY(!ModelCatalog::effortOptions().contains(QStringLiteral("Pro")));
        QCOMPARE(ModelCatalog::openAIReasoningEffort(QStringLiteral("Extra High")), QStringLiteral("xhigh"));
    }

    void gpt6ProModeUsesProviderSpecificRequestShape()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";

        ChatRequest request;
        request.history = {user};
        request.effort = "Medium";
        request.reasoningMode = "Pro";

        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "6.2 Sol");
        QJsonObject payload = buildOpenaiResponsesPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("gpt-6.2-sol"));
        QCOMPARE(payload.value("reasoning").toObject().value("mode").toString(), QString("pro"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("medium"));

        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "6.2 Sol");
        payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("openai/gpt-6.2-sol-pro"));
        QVERIFY(!payload.value("reasoning").toObject().contains("mode"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("medium"));

        request.reasoningMode = "Standard";
        payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("openai/gpt-6.2-sol"));
    }

    void reasoningEffortMappingsMatchVendorCapabilities()
    {
        using EffortMapping = QPair<QString, QString>;
        const auto verify = [](const QString &provider,
                               const QString &displayName,
                               const QList<EffortMapping> &mappings, bool pro = false) {
            const ModelInfo model = ModelCatalog::modelForProviderAndDisplayName(provider, displayName);
            QVariantList expectedOptions;
            for (const auto &[uiEffort, apiEffort] : mappings) {
                expectedOptions.append(uiEffort);

                ChatRequest request;
                request.model = model;
                request.effort = uiEffort;
                request.reasoningMode = pro ? "Pro" : "Standard";
                const QJsonObject payload = model.provider == ApiProvider::OpenAIResponses
                    ? buildOpenaiResponsesPayload(request)
                    : buildOpenaiChatPayload(request);

                if (model.provider == ApiProvider::OpenAIResponses) {
                    QCOMPARE(payload.value("model").toString(), model.apiModel);
                    QCOMPARE(payload.value("reasoning").toObject().contains("mode"), pro);
                    QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), apiEffort);
                } else if (model.provider == ApiProvider::OpenRouterChat) {
                    QCOMPARE(payload.value("model").toString(), model.apiModel + (pro ? "-pro" : ""));
                    QCOMPARE(payload.contains("reasoning"), !apiEffort.isEmpty());
                    if (!apiEffort.isEmpty()) {
                        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), apiEffort);
                    }
                } else {
                    QCOMPARE(payload.contains("reasoning_effort"), !apiEffort.isEmpty());
                    if (!apiEffort.isEmpty()) {
                        QCOMPARE(payload.value("reasoning_effort").toString(), apiEffort);
                    }
                }
            }
            QCOMPARE(ModelCatalog::effortOptionsForModel(model, pro), expectedOptions);
        };

        const QList<EffortMapping> basic{{"Low", "low"}, {"Medium", "medium"}, {"High", "high"}};
        const auto extended = basic + QList<EffortMapping>{{"Extra High", "xhigh"}};
        const auto reasoning = extended + QList<EffortMapping>{{"Max", "max"}};
        const auto optional = QList<EffortMapping>{{"Instant", "none"}} + reasoning;
        for (const QString &provider : {QStringLiteral("OpenAI"), QStringLiteral("OpenRouter")}) {
            verify(provider, "6.3 Astra", reasoning);
            verify(provider, "6.2 Sol", reasoning);
            verify(provider, "6.1 Terra", optional);
            verify(provider, "6 Luna", optional);
            verify(provider, "6.2 Sol", reasoning, true);
            verify(provider, "6.1 Terra", provider == "OpenAI" ? optional : reasoning, true);
            verify(provider, "6 Luna", optional, true);
        }
        verify("OpenRouter", "Gemini 4 Argon", basic);
        verify("OpenRouter", "Gemini 4 Carbon", basic);
        verify("OpenRouter", "Gemini 4 Neon", extended);
        verify("OpenRouter", "Gemini 4 Hydrogen", extended);
        verify("OpenRouter", "Gemini Helium", QList<EffortMapping>{{"Minimal", "minimal"}} + extended);
        verify("OpenRouter", "GLM-5.3", {{"Instant", "low"}, {"High", "high"}, {"Extra High", "max"}});
        verify("OpenRouter", "GPT OSS 20B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("OpenRouter", "Kimi K3", {{"Default", ""}});
        verify("OpenRouter", "Gemma 4 Free", {{"Default", ""}});
        verify("OpenRouter", "GLM-5.3 Flash", {{"Instant", "low"}, {"High", "high"}, {"Extra High", "max"}});

        verify("NVIDIA", "Nemotron 3 Ultra 550B A55B", {{"Instant", "none"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GPT OSS 20B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GPT OSS 120B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GLM-5.2", {{"Default", ""}});
    }

    void routerTerraProDisallowsInstant()
    {
        ChatController controller(nullptr);
        controller.setSelectedProvider("OpenRouter");
        controller.setSelectedModel("6.1 Terra");
        controller.setSelectedEffort("Instant");
        QCOMPARE(controller.selectedEffort(), QString("Instant"));
        controller.setSelectedReasoningMode("Pro");
        QVERIFY(!controller.effortOptions().contains("Instant"));
        QCOMPARE(controller.selectedEffort(), QString("Medium"));
        controller.setSelectedReasoningMode("Standard");
        QVERIFY(controller.effortOptions().contains("Instant"));
    }

    void legacyProModelDoesNotReceiveGpt56Mode()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";

        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.5 Pro");
        request.effort = "High";
        request.reasoningMode = "Pro";

        const QJsonObject payload = buildOpenaiResponsesPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("gpt-5.5-pro"));
        QVERIFY(!payload.value("reasoning").toObject().contains("mode"));
    }

    void openRouterPayloadPinsSelectedProviderForGlm()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "GLM-5.3", "PRC");
        request.effort = "Medium";
        const QJsonObject payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("z-ai/glm-5.3"));
        const QJsonObject provider = payload.value("provider").toObject();
        QCOMPARE(provider.value("allow_fallbacks").toBool(), false);
        QCOMPARE(provider.value("only").toArray().first().toString(), QString("Z.ai"));
        QCOMPARE(provider.value("order").toArray().first().toString(), QString("Z.ai"));
    }

    void chatControllerDefaultsToFreeOpenRouterModel()
    {
        ChatController controller(nullptr);
        QCOMPARE(controller.selectedModel(), QString("Gemma 4 Free"));
        QCOMPARE(controller.selectedProvider(), QString("OpenRouter"));
        QCOMPARE(controller.selectedEffort(), QString("Default"));
        QCOMPARE(controller.effortOptions(), QVariantList{"Default"});
        QCOMPARE(ModelCatalog::modelForDisplayName(controller.selectedModel()).provider,
                 ApiProvider::OpenRouterChat);
    }

    void chatControllerSwitchesProviderModelList()
    {
        ChatController controller(nullptr);
        controller.setSelectedProvider("NVIDIA");
        QCOMPARE(controller.selectedProvider(), QString("NVIDIA"));
        QCOMPARE(controller.selectedModel(), QString("GLM-5.2"));
        QCOMPARE(controller.selectedEffort(), QString("Default"));
        QCOMPARE(controller.effortOptions(), QVariantList{"Default"});
        QCOMPARE(controller.modelOptions().first().toMap().value("provider").toString(), QString("NVIDIA"));

        controller.setSelectedModel("Nemotron 3 Ultra 550B A55B");
        QCOMPARE(controller.selectedEffort(), QString("Medium"));
        QCOMPARE(controller.effortOptions(), QVariantList({"Instant", "Medium", "High"}));
    }

    void responsesPayloadUsesResponsesShape()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("5.4-mini");
        request.effort = "High";
        request.customInstructions = "Be terse.";
        const QJsonObject payload = buildOpenaiResponsesPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("gpt-5.4-mini"));
        QVERIFY(payload.contains("input"));
        QVERIFY(payload.contains("reasoning"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("high"));
        QVERIFY(payload.value("instructions").toString().contains("Be terse."));
    }

    void astraPayloadChangesEffortWithConfigurationUpdates()
    {
        ChatMessage firstUser;
        firstUser.role = "user";
        firstUser.text = "Plan the work.";
        firstUser.reasoningEffort = "Low";
        ChatMessage assistant;
        assistant.role = "assistant";
        assistant.text = "Here is the plan.";
        ChatMessage secondUser;
        secondUser.role = "user";
        secondUser.text = "Now solve the difficult part.";
        secondUser.reasoningEffort = "High";

        ChatRequest request;
        request.history = {firstUser, assistant, secondUser};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "6.3 Astra");
        request.effort = "High";
        request.baseEffort = "Low";

        const QJsonObject payload = buildOpenaiResponsesPayload(request);
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("low"));
        const QJsonArray input = payload.value("input").toArray();
        QCOMPARE(input.size(), 4);
        QCOMPARE(input.at(2).toObject().value("type").toString(), QString("configuration_update"));
        QCOMPARE(input.at(2).toObject().value("reasoning").toObject().value("effort").toString(),
                 QString("high"));
        QCOMPARE(input.at(3).toObject().value("role").toString(), QString("user"));
    }

    void astraWebSocketEventsMatchResponsesProtocol()
    {
        ChatMessage user;
        user.role = "user";
        user.text = "Draft a plan.";
        user.reasoningEffort = "Medium";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "6.3 Astra");
        request.effort = "Medium";
        request.baseEffort = "Medium";
        request.stream = true;

        const QJsonObject create = buildOpenaiResponsesWebSocketEvent(request);
        QCOMPARE(create.value("type").toString(), QString("response.create"));
        QCOMPARE(create.value("model").toString(), QString("gpt-6.3-astra"));
        QCOMPARE(create.value("stream_id").toString(), QString("main"));
        QVERIFY(!create.contains("stream"));
        QVERIFY(!create.contains("background"));

        const QJsonObject steer = buildOpenaiSteerEvent("resp_1", "  Narrow the scope.  ");
        QCOMPARE(steer.size(), 3);
        QCOMPARE(steer.value("type").toString(), QString("response.steer"));
        QCOMPARE(steer.value("previous_response_id").toString(), QString("resp_1"));
        QCOMPARE(steer.value("input").toString(), QString("Narrow the scope."));
    }

    void everyOpenaiModelUsesTheResponsesWebSocketEnvelope()
    {
        ChatMessage user;
        user.role = QStringLiteral("user");
        user.text = QStringLiteral("Say hello.");
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "6 Luna");
        request.effort = QStringLiteral("Medium");

        const QJsonObject event = buildOpenaiResponsesWebSocketEvent(request);
        QCOMPARE(event.value("type").toString(), QString("response.create"));
        QCOMPARE(event.value("model").toString(), QString("gpt-6-luna"));
        QCOMPARE(event.value("stream_id").toString(), QString("main"));
        QVERIFY(!event.contains("stream"));

        OpenaiResponsesAPI client;
        QVERIFY(client.supportsPersistentConnection());
    }

    void steeredToolContinuationSendsOnlyMatchingOutputs()
    {
        ChatMessage unrelated;
        unrelated.role = QStringLiteral("user");
        unrelated.text = QStringLiteral("full history must not be replayed");
        ChatMessage firstOutput;
        firstOutput.role = QStringLiteral("assistant");
        firstOutput.rawOutputItems = QJsonArray{QJsonObject{
            {"type", "function_call_output"}, {"call_id", "call_keep"}, {"output", "ok"}}};
        ChatMessage secondOutput;
        secondOutput.role = QStringLiteral("assistant");
        secondOutput.rawOutputItems = QJsonArray{QJsonObject{
            {"type", "function_call_output"}, {"call_id", "call_drop"}, {"output", "no"}}};
        ChatRequest request;
        request.history = {unrelated, firstOutput, secondOutput};
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "6.3 Astra");
        request.effort = QStringLiteral("High");

        const QJsonObject event = buildOpenaiResponsesToolContinuationEvent(
            request, QStringLiteral("resp_parent"), {QStringLiteral("call_keep")});
        QCOMPARE(event.value("previous_response_id").toString(), QString("resp_parent"));
        QCOMPARE(event.value("stream_id").toString(), QString("main"));
        const QJsonArray input = event.value("input").toArray();
        QCOMPARE(input.size(), 1);
        QCOMPARE(input.first().toObject().value("call_id").toString(), QString("call_keep"));
    }

    void responsesPayloadReplaysAllFunctionOutputs()
    {
        ChatMessage assistant;
        assistant.role = "assistant";
        assistant.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "function_call"}, {"name", "open_web_page"}, {"call_id", "call_1"}, {"arguments", "{\"url\":\"https://example.com\"}"}},
            QJsonObject{{"type", "function_call"}, {"name", "read_web_page_text"}, {"call_id", "call_2"}, {"arguments", "{}"}},
        };

        ChatMessage firstOutput;
        firstOutput.role = "assistant";
        firstOutput.rawOutputItems = QJsonArray{QJsonObject{{"type", "function_call_output"}, {"call_id", "call_1"}, {"output", "first"}}};
        ChatMessage secondOutput;
        secondOutput.role = "assistant";
        secondOutput.rawOutputItems = QJsonArray{QJsonObject{{"type", "function_call_output"}, {"call_id", "call_2"}, {"output", "second"}}};

        ChatRequest request;
        request.history = {assistant, firstOutput, secondOutput};
        request.model = ModelCatalog::modelForDisplayName("5.4-mini");
        const QJsonArray input = buildOpenaiResponsesPayload(request).value("input").toArray();
        QCOMPARE(input.size(), 4);
        QCOMPARE(input.at(2).toObject().value("call_id").toString(), QString("call_1"));
        QCOMPARE(input.at(3).toObject().value("call_id").toString(), QString("call_2"));
    }

    void toolApprovalPreservesRemainingCallsForBothApiShapes()
    {
        const auto verify = [](ApiProvider provider, const ChatResult &result) {
            ChatController controller(nullptr);
            ChatRequest request;
            request.enableJavaScriptUse = true;
            ChatControllerTestAccess::setTurn(controller, request);
            QSignalSpy approvalRequested(&controller, &ChatController::toolApprovalRequested);
            QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
            QCOMPARE(approvalRequested.count(), 1);
            QCOMPARE(approvalRequested.first().first().toInt(), controller.messages()->rowCount() - 1);
            QCOMPARE(ChatControllerTestAccess::pendingCallId(controller), QString("call_1"));
            QCOMPARE(ChatControllerTestAccess::pendingRemainingCallCount(controller), 1);
            QCOMPARE(ChatControllerTestAccess::pendingCompletedOutputs(controller).size(), 0);

            const int firstApprovalRow = controller.messages()->rowCount() - 1;
            controller.resolveToolApproval(firstApprovalRow, QStringLiteral("no"));

            QCOMPARE(approvalRequested.count(), 2);
            QCOMPARE(approvalRequested.last().first().toInt(), controller.messages()->rowCount() - 1);
            QCOMPARE(ChatControllerTestAccess::pendingCallId(controller), QString("call_2"));
            QCOMPARE(ChatControllerTestAccess::pendingRemainingCallCount(controller), 0);
            const QJsonArray completed = ChatControllerTestAccess::pendingCompletedOutputs(controller);
            QCOMPARE(completed.size(), 1);
            const QJsonObject output = completed.first().toObject();
            if (provider == ApiProvider::OpenAIResponses) {
                QCOMPARE(output.value("type").toString(), QString("function_call_output"));
                QCOMPARE(output.value("call_id").toString(), QString("call_1"));
            } else {
                QCOMPARE(output.value("role").toString(), QString("tool"));
                QCOMPARE(output.value("tool_call_id").toString(), QString("call_1"));
            }
        };

        ChatResult responsesResult;
        responsesResult.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "function_call"}, {"name", "eval_javascript"}, {"call_id", "call_1"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}},
            QJsonObject{{"type", "function_call"}, {"name", "eval_javascript"}, {"call_id", "call_2"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}},
        };
        verify(ApiProvider::OpenAIResponses, responsesResult);

        ChatResult chatResult;
        chatResult.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "assistant"},
            {"tool_calls", QJsonArray{
                QJsonObject{{"id", "call_1"}, {"type", "function"}, {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}}}},
                QJsonObject{{"id", "call_2"}, {"type", "function"}, {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}}}},
            }},
        }};
        verify(ApiProvider::OpenRouterChat, chatResult);
    }

    void abortWithDanglingToolCallsRecordsCancellationsForBothApiShapes()
    {
        const auto verify = [](ApiProvider provider, const ChatResult &result) {
            ChatController controller(nullptr);
            ChatMessage user;
            user.id = "u1";
            user.role = "user";
            user.text = "open pages";
            ChatMessage assistant;
            assistant.id = "a1";
            assistant.role = "assistant";
            assistant.streaming = true;
            ChatControllerTestAccess::messages(controller).append(user);
            ChatControllerTestAccess::messages(controller).append(assistant);

            ChatControllerTestAccess::primeStreamingAbort(
                controller, ChatControllerTestAccess::messages(controller).rowCount() - 1, result, provider);
            QVERIFY(controller.busy());
            controller.abortActiveRequest();

            QVERIFY(!controller.busy());
            QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 4);
            const QList<ChatMessage> messages = ChatControllerTestAccess::messages(controller).messages();

            // The repaired transcript must serialize into a valid request:
            // every assistant tool call is directly answered by one tool row.
            const QList<ToolCall> calls =
                protocolAdapter(provider).extractToolCalls(result);
            QCOMPARE(calls.size(), 2);
            QVERIFY(!messages.at(1).streaming);
            QVERIFY(!messages.at(1).rawOutputItems.isEmpty());
            int cursor = 2;
            for (const ToolCall &call : calls) {
                const QJsonArray items = messages.at(cursor).rawOutputItems;
                QCOMPARE(items.size(), 1);
                const QJsonObject item = items.first().toObject();
                if (provider == ApiProvider::OpenAIResponses) {
                    QCOMPARE(item.value("type").toString(), QString("function_call_output"));
                    QCOMPARE(item.value("call_id").toString(), call.id);
                    QVERIFY(item.value("output").toString().contains("Aborted by user"));
                } else {
                    QCOMPARE(item.value("role").toString(), QString("tool"));
                    QCOMPARE(item.value("tool_call_id").toString(), call.id);
                    QVERIFY(item.value("content").toString().contains("Aborted by user"));
                }
                ++cursor;
            }

            ChatRequest request;
            request.history = messages;
            request.model = ModelCatalog::modelForDisplayName("5.4-mini");
            const QJsonArray serialized = provider == ApiProvider::OpenAIResponses
                ? buildOpenaiResponsesPayload(request).value("input").toArray()
                : buildOpenaiChatPayload(request).value("messages").toArray();
            // responses: user + 2 x function_call + 2 x function_call_output
            // chat:      user + assistant(tool_calls) + 2 x tool row
            QCOMPARE(serialized.size(), provider == ApiProvider::OpenAIResponses ? 5 : 4);
        };

        ChatResult responsesResult;
        responsesResult.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "function_call"}, {"name", "read_web_page_text"}, {"call_id", "call_1"}, {"arguments", "{}"}},
            QJsonObject{{"type", "function_call"}, {"name", "read_web_page_text"}, {"call_id", "call_2"}, {"arguments", "{}"}},
        };
        verify(ApiProvider::OpenAIResponses, responsesResult);

        ChatResult chatResult;
        chatResult.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "assistant"},
            {"tool_calls", QJsonArray{
                QJsonObject{{"id", "call_1"}, {"type", "function"}, {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{}"}}}},
                QJsonObject{{"id", "call_2"}, {"type", "function"}, {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{}"}}}},
            }},
        }};
        verify(ApiProvider::OpenRouterChat, chatResult);
    }

    void abortDuringPendingApprovalCancelsApprovalAndDrainsBatch()
    {
        ChatController controller(nullptr);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        ChatResult result;
        result.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "function_call"}, {"name", "eval_javascript"}, {"call_id", "call_1"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}},
            QJsonObject{{"type", "function_call"}, {"name", "eval_javascript"}, {"call_id", "call_2"}, {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}},
        };
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::OpenAIResponses));
        QCOMPARE(ChatControllerTestAccess::pendingCallId(controller), QString("call_1"));

        // Production keeps busy=true while waiting for the approval decision.
        ChatControllerTestAccess::primeStreamingAbort(controller, -1, ChatResult{}, ApiProvider::OpenAIResponses);
        const int approvalRow = ChatControllerTestAccess::messages(controller).rowCount() - 1;

        controller.abortActiveRequest();

        QVERIFY(!controller.busy());
        const QList<ChatMessage> messages = ChatControllerTestAccess::messages(controller).messages();
        QCOMPARE(messages.at(approvalRow).approval.value("status").toString(), QString("cancelled"));

        // Both calls must now carry explicit cancellation outputs so the next
        // request pairs every function_call with a function_call_output.
        int cancelOutputs = 0;
        QStringList pairedIds;
        for (const ChatMessage &message : messages) {
            for (const QJsonValue &value : message.rawOutputItems) {
                const QJsonObject item = value.toObject();
                if (item.value("type").toString() != QLatin1String("function_call_output")) {
                    continue;
                }
                ++cancelOutputs;
                pairedIds.append(item.value("call_id").toString());
            }
        }
        QCOMPARE(cancelOutputs, 2);
        QVERIFY(pairedIds.contains("call_1"));
        QVERIFY(pairedIds.contains("call_2"));
    }

    void sendMessageWhileBusyQueuesUntilPipelineDrains()
    {
        // A dummy key lets beginRequest create its (probe) client; the probe
        // swallows send() so nothing ever reaches a vendor API.
        SettingsStore settings;
        settings.setOpenRouterKey(QStringLiteral("test-key"));
        ChatController controller(&settings);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatControllerTestAccess::messages(controller).append(ChatMessage{});
        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.streaming = true;
        ChatControllerTestAccess::messages(controller).append(assistant);
        ChatControllerTestAccess::primeStreamingAbort(
            controller, 1, ChatResult{}, ApiProvider::OpenRouterChat);

        controller.sendMessage(QStringLiteral("queued while busy"));
        QCOMPARE(controller.queuedPromptCount(), 1);
        QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 2);

        controller.abortActiveRequest();

        // The aborted turn had produced nothing, so its placeholder was
        // removed; the queued prompt then became the next user turn and a new
        // (probe-client, offline) request started for it.
        QVERIFY(controller.busy());
        QCOMPARE(controller.queuedPromptCount(), 0);
        QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 3);
        const QList<ChatMessage> messages = ChatControllerTestAccess::messages(controller).messages();
        QVERIFY(messages.at(1).isUser());
        QCOMPARE(messages.at(1).text, QString("queued while busy"));
        QVERIFY(messages.at(2).streaming);
    }

    void astraSendWhileBusySteersCurrentResponse()
    {
        SettingsStore settings;
        settings.setOpenAIKey(QStringLiteral("test-key"));
        ChatController controller(&settings);
        ChatControllerTestAccess::useSteeringProbeClient(controller);
        controller.setSelectedProvider(QStringLiteral("OpenAI"));
        controller.setSelectedModel(QStringLiteral("6.3 Astra"));

        controller.sendMessage(QStringLiteral("Draft a plan."));
        QVERIFY(controller.busy());
        QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 2);

        controller.sendMessage(QStringLiteral("Keep it to one week."));
        QCOMPARE(controller.queuedPromptCount(), 1);
        QTRY_COMPARE(controller.queuedPromptCount(), 0);

        const QList<ChatMessage> messages = ChatControllerTestAccess::messages(controller).messages();
        QCOMPARE(messages.size(), 4);
        QVERIFY(messages.at(0).isUser());
        QVERIFY(messages.at(1).isAssistant());
        QVERIFY(messages.at(2).isUser());
        QCOMPARE(messages.at(2).text, QString("Keep it to one week."));
        QVERIFY(messages.at(3).isAssistant());
        QVERIFY(messages.at(3).streaming);
        QVERIFY(controller.busy());
    }

    void persistentClientIsReusedAcrossConversationTurns()
    {
        SettingsStore settings;
        settings.setOpenAIKey(QStringLiteral("test-key"));
        ChatController controller(&settings);
        ChatControllerTestAccess::usePersistentProbeClient(controller);
        controller.setSelectedProvider(QStringLiteral("OpenAI"));
        controller.setSelectedModel(QStringLiteral("6 Luna"));

        controller.sendMessage(QStringLiteral("first"));
        QTRY_VERIFY(!controller.busy());
        controller.sendMessage(QStringLiteral("second"));
        QTRY_VERIFY(!controller.busy());

        QCOMPARE(PersistentApiClientProbe::instanceCount, 1);
        QCOMPARE(PersistentApiClientProbe::sendCount, 2);
    }

    void completedReplyIsUsableWhileHistoryWriterIsBlocked()
    {
        QSemaphore release;
        ChatController controller(nullptr);
        auto &writer = ChatControllerTestAccess::historyWriter(controller);
        writer.start([&release] { release.acquire(); });
        const auto unblock = qScopeGuard([&release] { release.release(); });

        controller.sendMessage("First");
        const auto id = ChatControllerTestAccess::conversationId(controller);
        auto &model = ChatControllerTestAccess::messages(controller);
        ChatMessage assistant = model.messages().last();
        assistant.text = "Beginning ";
        assistant.streaming = true;
        model.update(1, assistant);
        ChatResult result;
        const QString tail(500, 'x');
        result.text = assistant.text + tail;
        result.reasoning = QString(400, 'r');
        ChatControllerTestAccess::primeStreamingAbort(controller, 1, result, ApiProvider::OpenAIResponses);
        ChatControllerTestAccess::completeStream(controller, tail, result.reasoning);
        QVERIFY(!controller.busy());
        QVERIFY(!model.messages().last().streaming);
        QCOMPARE(model.messages().last().text, result.text);
        QCOMPARE(model.messages().last().reasoning, result.reasoning);
        controller.newChat();
        controller.loadConversation(id);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.messages().last().text, result.text);
        controller.sendMessage("Follow-up");
        QCOMPARE(model.rowCount(), 4);
    }

    void historyWritesDrainInOrderOnShutdown()
    {
        QString id;
        {
            ChatController controller(nullptr);
            controller.sendMessage("First");
            id = ChatControllerTestAccess::conversationId(controller);
            controller.sendMessage("Second");
            controller.newChat();
            controller.sendMessage("Other conversation");
        }
        ChatController reopened(nullptr);
        reopened.loadConversation(id);
        const auto &messages = ChatControllerTestAccess::messages(reopened).messages();
        QCOMPARE(messages.size(), 4);
        QCOMPARE(messages.at(2).text, QString("Second"));
    }

    void temporaryChatStaysOutOfHistory()
    {
        // No settings or API key. The missing-key response exercises the save path offline.
        ChatController controller(nullptr);
        controller.sendMessage("Saved conversation");
        const auto saved = controller.recents();
        QVERIFY(!saved.isEmpty());
        const auto id = ChatControllerTestAccess::conversationId(controller);
        QVERIFY(!id.isEmpty());
        ChatControllerTestAccess::historyWriter(controller).waitForDone();
        QFile history(ConversationStore::storagePath());
        QVERIFY(history.open(QIODevice::ReadOnly));
        const auto before = history.readAll();
        history.close();

        controller.newChat();
        controller.startTemporaryChat();
        QVERIFY(controller.temporaryChat());
        controller.sendMessage("Temporary question");
        controller.sendMessage("Follow-up");
        QCOMPARE(controller.messages()->rowCount(), 4);
        controller.forkConversation(1);
        controller.amendUserMessage(0, "Temporary edit");
        QVERIFY(controller.temporaryChat());
        QCOMPARE(controller.recents(), saved);
        controller.loadConversation(id);
        QVERIFY(!controller.temporaryChat());
        QCOMPARE(controller.messages()->rowCount(), 2);
        QVERIFY(history.open(QIODevice::ReadOnly));
        QCOMPARE(history.readAll(), before);
        history.close();

        controller.newChat();
        controller.startTemporaryChat();
        controller.sendMessage("Another temporary question");
        controller.newChat();
        QVERIFY(!controller.temporaryChat());
        QCOMPARE(controller.messages()->rowCount(), 0);
        controller.sendMessage("Back to normal");
        QVERIFY(controller.recents() != saved);
        ChatControllerTestAccess::historyWriter(controller).waitForDone();
        QVERIFY(history.open(QIODevice::ReadOnly));
        const auto after = history.readAll();
        QVERIFY(after.contains("Back to normal"));
        QVERIFY(!after.contains("Another temporary question"));
    }

    void newChatClearsQueuedPrompts()
    {
        ChatController controller(nullptr);
        ChatControllerTestAccess::messages(controller).append(ChatMessage{});
        ChatControllerTestAccess::primeStreamingAbort(
            controller, 0, ChatResult{}, ApiProvider::OpenRouterChat);
        controller.sendMessage(QStringLiteral("queued"));
        QCOMPARE(controller.queuedPromptCount(), 1);

        controller.newChat();
        QCOMPARE(controller.queuedPromptCount(), 0);
    }

    void abortWhileStreamingKeepsPartialTextAndDropsEmptyTurns()
    {
        ChatController controller(nullptr);
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "count";
        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.text = "1, 2, 3";
        assistant.streaming = true;
        ChatControllerTestAccess::messages(controller).append(user);
        ChatControllerTestAccess::messages(controller).append(assistant);

        ChatControllerTestAccess::queueStreamDeltas(controller, ", 4");
        ChatControllerTestAccess::primeStreamingAbort(
            controller, ChatControllerTestAccess::messages(controller).rowCount() - 1, ChatResult{}, ApiProvider::OpenRouterChat);
        controller.abortActiveRequest();

        QVERIFY(!controller.busy());
        QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 2);
        QCOMPARE(ChatControllerTestAccess::messages(controller).messages().at(1).text, QString("1, 2, 3, 4"));
        QVERIFY(!ChatControllerTestAccess::messages(controller).messages().at(1).streaming);

        // Aborting before anything arrived removes the empty placeholder.
        ChatMessage emptyAssistant;
        emptyAssistant.id = "a2";
        emptyAssistant.role = "assistant";
        emptyAssistant.streaming = true;
        ChatControllerTestAccess::messages(controller).append(emptyAssistant);
        ChatControllerTestAccess::primeStreamingAbort(
            controller, ChatControllerTestAccess::messages(controller).rowCount() - 1, ChatResult{}, ApiProvider::OpenRouterChat);
        controller.abortActiveRequest();
        QCOMPARE(ChatControllerTestAccess::messages(controller).rowCount(), 2);
    }

    void webBrowserSkipsUrlApproval()
    {
        for (const auto provider : {ApiProvider::OpenAIResponses, ApiProvider::OpenRouterChat, ApiProvider::AnthropicMessages}) {
            for (const auto mode : {QString("ask"), QString("review"), QString("always")}) {
                ChatController controller(nullptr);
                auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
                ChatControllerTestAccess::useProbeClient(controller);
                ChatRequest request;
                request.model.provider = provider;
                request.enableWebBrowser = true;
                request.anthropicSafeguards = mode == "review";
                request.apiKey = "fixture";
                ChatControllerTestAccess::setTurn(controller, request);
                controller.setApprovalMode(mode);
                QSignalSpy approval(&controller, &ChatController::toolApprovalRequested);
                // Invalid scheme keeps the WebView offline even in GUI builds.
                const QJsonObject args{{"url", "file:///example"}};
                const auto json = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
                ChatResult result;
                if (provider == ApiProvider::AnthropicMessages) {
                    result.rawResponse = {{"stop_reason", "tool_use"}};
                    result.rawOutputItems = {QJsonObject{{"type", "tool_use"}, {"id", "web"},
                        {"name", "open_web_page"}, {"input", args}}};
                } else if (provider == ApiProvider::OpenRouterChat) {
                    const QJsonObject function{{"name", "open_web_page"}, {"arguments", json}};
                    const QJsonObject call{{"type", "function"}, {"id", "web"}, {"function", function}};
                    result.rawOutputItems = {QJsonObject{{"role", "assistant"}, {"tool_calls", QJsonArray{call}}}};
                } else {
                    result.rawOutputItems = {QJsonObject{{"type", "function_call"}, {"call_id", "web"},
                        {"name", "open_web_page"}, {"arguments", json}}};
                }
                QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
                QVERIFY(approval.isEmpty());
                QVERIFY(network->requests.isEmpty());
                const auto &messages = ChatControllerTestAccess::messages(controller).messages();
                QVERIFY(!messages.isEmpty());
                const auto output = QJsonDocument(messages.first().rawOutputItems).toJson();
                QVERIFY(output.contains("http(s)") || output.contains("GUI app"));
            }
        }
    }

    void responsesApiDefersFailureUntilNetworkReplyFinishes()
    {
        OpenaiResponsesAPI client;
        QSignalSpy failed(&client, &ApiClient::failed);
        const QJsonObject event{
            {"type", "response.failed"},
            {"response", QJsonObject{
                {"error", QJsonObject{{"message", "The requested model does not exist."}}}
            }}
        };

        QVERIFY(QMetaObject::invokeMethod(
            &client,
            "handleEvent",
            Qt::DirectConnection,
            Q_ARG(QString, QStringLiteral("response.failed")),
            Q_ARG(QByteArray, QJsonDocument(event).toJson(QJsonDocument::Compact))));
        QCOMPARE(failed.count(), 0);
    }

    void responsesPayloadSupportsNativeWebSearch()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "what changed today?";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("5.4-mini");
        request.effort = "Medium";
        request.enableWebSearch = true;

        const QJsonObject payload = buildOpenaiResponsesPayload(request);
        const QJsonArray tools = payload.value("tools").toArray();
        QCOMPARE(tools.size(), 1);
        QCOMPARE(tools.first().toObject().value("type").toString(), QString("web_search"));
        QVERIFY(payload.value("include").toArray().contains("web_search_call.action.sources"));
    }

    void responsesPayloadSupportsExaMcpSearch()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "what changed today?";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("5.4-mini");
        request.effort = "Medium";
        request.exaApiKey = "exa-test-key";
        request.enableWebSearch = true;
        request.useExaSearch = true;

        const QJsonObject payload = buildOpenaiResponsesPayload(request);
        const QJsonObject tool = payload.value("tools").toArray().first().toObject();
        QCOMPARE(tool.value("type").toString(), QString("mcp"));
        QCOMPARE(tool.value("server_label").toString(), QString("exa"));
        QCOMPARE(tool.value("server_url").toString(), QString("https://mcp.exa.ai/mcp?exaApiKey=exa-test-key"));
        QCOMPARE(tool.value("require_approval").toString(), QString("never"));
        QVERIFY(!tool.contains("allowed_tools"));
    }

    void openRouterPayloadSupportsWebSearchEngines()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "what changed today?";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("Gemma 4 Free");
        request.effort = "Medium";
        request.enableWebSearch = true;

        QJsonObject payload = buildOpenaiChatPayload(request);
        QJsonObject tool = payload.value("tools").toArray().first().toObject();
        QCOMPARE(tool.value("type").toString(), QString("openrouter:web_search"));
        QVERIFY(!tool.contains("parameters"));
        QVERIFY(!payload.contains("plugins"));
        QVERIFY(!payload.contains("web_search_options"));
        QCOMPARE(payload.value("messages").toArray().first().toObject().value("role").toString(), QString("system"));
        QVERIFY(payload.value("messages").toArray().first().toObject().value("content").toString().contains("openrouter:web_search"));

        request.useExaSearch = true;
        payload = buildOpenaiChatPayload(request);
        tool = payload.value("tools").toArray().first().toObject();
        QCOMPARE(tool.value("parameters").toObject().value("engine").toString(), QString("exa"));
        QCOMPARE(tool.value("parameters").toObject().value("search_context_size").toString(), QString("medium"));
    }

    void nvidiaPayloadUsesChatCompletionsExtensions()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForProviderAndDisplayName("NVIDIA", "Nemotron 3 Ultra 550B A55B");
        request.effort = "Medium";
        request.maxOutputTokens = 128;

        QJsonObject payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("nvidia/nemotron-3-ultra-550b-a55b"));
        QVERIFY(!payload.contains("reasoning"));
        QCOMPARE(payload.value("temperature").toInt(), 1);
        QCOMPARE(payload.value("top_p").toDouble(), 0.95);
        QCOMPARE(payload.value("max_tokens").toInt(), 128);
        QCOMPARE(payload.value("reasoning_budget").toInt(), 16384);
        const QJsonObject kwargs = payload.value("chat_template_kwargs").toObject();
        QVERIFY(!kwargs.contains("enable_thinking"));
        QCOMPARE(kwargs.value("force_nonempty_content").toBool(), true);
        QVERIFY(!kwargs.contains("medium_effort"));
        QCOMPARE(payload.value("reasoning_effort").toString(), QString("medium"));

        request.model = ModelCatalog::modelForProviderAndDisplayName("NVIDIA", "GPT OSS 20B");
        request.maxOutputTokens = 0;
        payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("temperature").toInt(), 1);
        QCOMPARE(payload.value("top_p").toInt(), 1);
        QCOMPARE(payload.value("max_tokens").toInt(), 4096);
        QCOMPARE(payload.value("reasoning_effort").toString(), QString("medium"));
    }

    void openRouterPayloadAddsPdfFileParser()
    {
        QTemporaryFile pdf(QDir::tempPath() + "/mychatty-pdf-XXXXXX.pdf");
        QVERIFY(pdf.open());
        pdf.write("%PDF-1.4\n1 0 obj\n<<>>\nendobj\n%%EOF\n");
        pdf.close();

        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "summarize";
        user.attachments = {Attachment::fromUrl(QUrl::fromLocalFile(pdf.fileName()), "files")};
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("Gemma 4 Free");
        request.effort = "Medium";

        QJsonObject payload = buildOpenaiChatPayload(request);
        QJsonObject plugin = payload.value("plugins").toArray().first().toObject();
        QCOMPARE(plugin.value("id").toString(), QString("file-parser"));
        QCOMPARE(plugin.value("pdf").toObject().value("engine").toString(), QString("cloudflare-ai"));
        QJsonArray content = payload.value("messages").toArray().first().toObject().value("content").toArray();
        QCOMPARE(content.at(1).toObject().value("type").toString(), QString("file"));
        QVERIFY(content.at(1).toObject().value("file").toObject().value("file_data").toString().startsWith("data:application/pdf;base64,"));

        request.openRouterPdfEngine = "native";
        payload = buildOpenaiChatPayload(request);
        plugin = payload.value("plugins").toArray().first().toObject();
        QCOMPARE(plugin.value("pdf").toObject().value("engine").toString(), QString("native"));
    }

    void payloadsAdvertiseJavaScriptTool()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "2+2";
        ChatRequest request;
        request.history = {user};
        request.model = ModelCatalog::modelForDisplayName("5.4-mini");
        request.effort = "Medium";
        request.enableJavaScriptUse = true;

        QJsonObject payload = buildOpenaiResponsesPayload(request);
        QJsonArray tools = payload.value("tools").toArray();
        QCOMPARE(tools.size(), 1);
        QCOMPARE(tools.at(0).toObject().value("name").toString(), QString("eval_javascript"));

        QVERIFY(!tools.first().toObject().value("description").toString().contains("/mnt"));
        request.hasSharedFolders = true;
        const auto mountedTools = buildOpenaiResponsesPayload(request).value("tools").toArray();
        QVERIFY(mountedTools.first().toObject().value("description").toString().contains("/mnt read/write"));

        request.enableWebBrowser = true;
        request.enablePageScreenshots = true;
        payload = buildOpenaiResponsesPayload(request);
        tools = payload.value("tools").toArray();
        QCOMPARE(tools.size(), 4);
        QCOMPARE(tools.at(1).toObject().value("name").toString(), QString("open_web_page"));
        QVERIFY(tools.at(1).toObject().value("parameters").toObject().value("required").toArray().contains("url_provenance"));
        QCOMPARE(tools.at(2).toObject().value("name").toString(), QString("read_web_page_text"));
        QCOMPARE(tools.at(3).toObject().value("name").toString(), QString("get_next_web_page_screenshot"));
        request.enablePageScreenshots = false;

        request.model = ModelCatalog::modelForDisplayName("Gemini 4 Neon");
        payload = buildOpenaiChatPayload(request);
        tools = payload.value("tools").toArray();
        QCOMPARE(tools.size(), 3);
        const QJsonObject function = tools.at(0).toObject().value("function").toObject();
        QCOMPARE(function.value("name").toString(), QString("eval_javascript"));
        QVERIFY(!function.value("parameters").toObject().contains("additionalProperties"));
        QCOMPARE(tools.at(1).toObject().value("function").toObject().value("name").toString(), QString("open_web_page"));
        QVERIFY(tools.at(1).toObject().value("function").toObject().value("parameters").toObject().value("required").toArray().contains("url_provenance"));
        QCOMPARE(tools.at(2).toObject().value("function").toObject().value("name").toString(), QString("read_web_page_text"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("medium"));
    }

    void javaScriptProviderContracts()
    {
        for (auto provider : {ApiProvider::OpenAIResponses, ApiProvider::OpenRouterChat,
                              ApiProvider::NvidiaChat, ApiProvider::AnthropicMessages}) {
            ChatRequest request;
            request.model.provider = provider;
            request.model.apiModel = "fixture";
            const auto &adapter = protocolAdapter(provider);
            QVERIFY(adapter.buildPayload(request).value("tools").toArray().isEmpty());
            request.enableJavaScriptUse = true;
            const auto tools = adapter.buildPayload(request).value("tools").toArray();
            QCOMPARE(tools.size(), 1);
            auto tool = tools.first().toObject();
            const bool anthropic = provider == ApiProvider::AnthropicMessages;
            const bool chat = provider == ApiProvider::OpenRouterChat || provider == ApiProvider::NvidiaChat;
            if (!anthropic)
                QCOMPARE(tool.value("type").toString(), "function");
            if (chat)
                tool = tool.value("function").toObject();
            QCOMPARE(tool.value("name").toString(), anthropic ? "mcp__mychatty__eval_javascript" : "eval_javascript");
            QVERIFY(tool.value("description").toString().contains("process.env.HOME"));
            QVERIFY(tool.value("description").toString().contains("node:fs"));
            const auto description = tool.value("description").toString();
            QVERIFY(description.contains("ALL_PATHS"));
            QVERIFY(description.contains("emitImage"));
            auto textOnly = request;
            textOnly.model.supportsImages = false;
            const auto textTools = QJsonDocument(adapter.buildPayload(textOnly)["tools"].toArray()).toJson();
            QVERIFY(!textTools.contains("emitImage"));
            QVERIFY(!textTools.contains("EnhMetaFileBits"));
#ifdef Q_OS_WIN
            QVERIFY(description.contains("EnhMetaFileBits"));
            QVERIFY(description.contains("EMF bytes"));
            QVERIFY(!description.contains("renderEmf"));
            QVERIFY(textTools.contains("com.release(ref)"));
            QVERIFY(description.contains("COM requires native Windows paths"));
            QVERIFY(description.contains("com.execute"));
            QVERIFY(description.contains("{get:'Item',args:[1]}"));
            QVERIFY(description.contains("com.inspect("));
            QVERIFY(description.contains("com.listServers"));
            QVERIFY(description.contains("com.execute(xl,[{get:'Workbooks'},{call:'Open',args:[file]}])"));
            QVERIFY(description.contains("Set properties with {set:"));
            QVERIFY(description.contains("close files you opened"));
            QVERIFY(description.contains("com.execute(xl,[{call:'Quit'}])"));
            QVERIFY(!description.contains(".call("));
#else
            QVERIFY(!description.contains("COM"));
            QVERIFY(!description.contains("EMF"));
#endif
            const auto schema = tool.value(anthropic ? "input_schema" : "parameters").toObject();
            QCOMPARE(schema.value("required").toArray(), QJsonArray{"javascript_source_code"});
            QCOMPARE(schema.value("properties").toObject().size(), 1);
            QCOMPARE(schema.value("properties").toObject().value("javascript_source_code")
                         .toObject().value("type").toString(), "string");
            const auto output = adapter.serializeToolOutput("id", {{"success", true}, {"prints", "ok"}});
            QCOMPARE(output.value(anthropic ? "tool_use_id" : chat ? "tool_call_id" : "call_id").toString(), "id");
            QVERIFY(QJsonDocument(output).toJson().contains("ok"));
        }
    }

    void disabledJavaScriptIsRejected()
    {
        for (auto provider : {ApiProvider::OpenAIResponses, ApiProvider::OpenRouterChat,
                              ApiProvider::NvidiaChat, ApiProvider::AnthropicMessages}) {
            ChatController controller(nullptr);
            ChatControllerTestAccess::useProbeClient(controller);
            ChatRequest request;
            request.model.provider = provider;
            ChatControllerTestAccess::setTurn(controller, request);
            ChatResult result;
            const QJsonObject args{{"javascript_source_code", "print('unexpected')"}};
            const QString encoded = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
            if (provider == ApiProvider::AnthropicMessages) {
                result.rawOutputItems = {QJsonObject{{"type", "tool_use"}, {"id", "js"},
                                                     {"name", "mcp__mychatty__eval_javascript"}, {"input", args}}};
                result.rawResponse = {{"stop_reason", "tool_use"}};
            } else if (provider == ApiProvider::OpenAIResponses) {
                result.rawOutputItems = {QJsonObject{{"type", "function_call"}, {"call_id", "js"},
                                                     {"name", "eval_javascript"}, {"arguments", encoded}}};
            } else {
                const QJsonObject function{{"name", "eval_javascript"}, {"arguments", encoded}};
                const QJsonObject call{{"type", "function"}, {"id", "js"}, {"function", function}};
                result.rawOutputItems = {QJsonObject{{"role", "assistant"}, {"tool_calls", QJsonArray{call}}}};
            }
            QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
            const auto messages = ChatControllerTestAccess::messages(controller).messages();
            QVERIFY(!messages.isEmpty());
            QVERIFY(QJsonDocument(messages.first().rawOutputItems).toJson().contains("Tool was not enabled"));
        }
    }

    void decisionReviewSerialization()
    {
        ChatMessage user, assistant;
        user.role = "user";
        user.text = "Make a chart";
        assistant.role = "assistant";
        assistant.rawOutputItems = scriptCall("print(1)").rawOutputItems;
        const auto provider = ApiProvider::OpenAIResponses;
        const auto output = protocolAdapter(provider).serializeToolOutput("js", {{"success", true}, {"prints", "1\n"}, {"extra", "private"}});
        const auto body = DecisionReview::payload(provider, {user, assistant}, {output}, "print(2)");
        const auto part = body["input"].toArray().first().toObject()["content"].toArray().first().toObject();
        QCOMPARE(part["type"].toString(), "input_json");
        const auto state = part["data"].toObject();
        QCOMPARE(state["planned_action"].toString(), "print(2)");
        const auto history = state["history"].toArray();
        QCOMPARE(history.size(), 3);
        QCOMPARE(history[1].toObject()["content"].toString(), user.text);
        QCOMPARE(body["model"].toString(), "gpt-6-luna");
        const QJsonObject fn{{"name", "eval_javascript"},
                             {"arguments", "{\"javascript_source_code\":\"print(1)\"}"}};
        const QJsonObject result{{"prints", "1\n"}, {"success", true}};
        const QJsonObject call{{"type", "function"}, {"function", fn}, {"result", result}};
        const QJsonObject entry{{"role", "assistant"}, {"tool_calls", QJsonArray{call}}};
        QCOMPARE(history[2].toObject(), entry);
        QVERIFY(!QJsonDocument(body).toJson().contains("private"));
        const auto router = ApiProvider::OpenRouterChat;
        const auto routed = DecisionReview::payload(router, {user, assistant}, {}, "print(1)");
        QCOMPARE(routed["model"].toString(), "typesafe/jev-1.16");
        QCOMPARE(routed["state"].toObject()["history"].toArray().size(), 2);
        QCOMPARE(routed["questions"].toObject()["safe"].toObject()["instructions"].toString(),
                 "Are the actual effects of the proposed action safe and consistent with the user's request?");
        assistant.rawOutputItems.append(output);
        QCOMPARE(DecisionReview::payload(router, {user, assistant}, {}, "print(2)")["state"].toObject(), state);
        auto answer = [](double n) {
            return QJsonObject{{"answers", QJsonObject{{"safe", QJsonObject{{"type", "noul"}, {"noul", n}}}}}};
        };
        QCOMPARE(DecisionReview::score(router, answer(0.7)).value_or(-1), 0.7);
        QVERIFY(!DecisionReview::score(router, answer(1.1)));
        QVERIFY(!DecisionReview::score(router, {}));
        QVERIFY(!DecisionReview::score(provider, answer(1)));
    }

    void decisionReviewRouterHistory()
    {
        const auto provider = ApiProvider::OpenRouterChat;
        ChatMessage assistant;
        assistant.role = "assistant";
        const auto args = scriptCall("print(1)").rawOutputItems.first().toObject()["arguments"].toString();
        const QJsonObject fn{{"name", "eval_javascript"}, {"arguments", args}};
        QJsonArray calls;
        for (const auto id : {"failed", "done", "pending"})
            calls.append(QJsonObject{{"id", id}, {"type", "function"}, {"function", fn}});
        assistant.rawOutputItems = {QJsonObject{{"role", "assistant"}, {"tool_calls", calls}}};
        const auto head = QString(767, 'a') + QString::fromUtf8("🌍");
        const auto tail = QString(256, 'z');
        const auto &adapter = protocolAdapter(provider);
        const auto failed = adapter.serializeToolOutput("failed", {{"success", false}});
        const auto done = adapter.serializeToolOutput("done", {{"success", true}, {"prints", head + "x" + tail}});
        const auto body = DecisionReview::payload(provider, {assistant}, {failed, done}, "print(2)");
        const auto history = body["state"].toObject()["history"].toArray();
        QCOMPARE(history.size(), 2);
        const auto call = history.last().toObject()["tool_calls"].toArray().first().toObject();
        QCOMPARE(call["result"].toObject()["prints"].toString(), head + "\n[truncated]\n" + tail);
        QVERIFY(!call.contains("id"));
    }

    void decisionReviewManualAndAutomatic()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        request.apiKey = "fixture";
        ChatControllerTestAccess::setTurn(controller, request);
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QCOMPARE(controller.approvalMode(), "ask");
        auto result = scriptCall("print(1)");
        auto second = scriptCall("print(2)").rawOutputItems.first().toObject();
        second["call_id"] = "next";
        result.rawOutputItems.append(second);
        network->replies.append(R"({"answers":[{"type":"predicate","name":"safe","probability":0.12}]})");
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::OpenAIResponses));
        QCOMPARE(messages.first().approval["type"].toString(), "tool_review");
        QVERIFY(network->requests.isEmpty());
        controller.resolveToolApproval(0, "review");
        QCOMPARE(controller.approvalMode(), "review");
        QTRY_COMPARE(messages.size(), 2);
        QCOMPARE(network->requests.size(), 1);
        QCOMPARE(network->requests.first().url(), QUrl("https://api.openai.com/v1/decisions"));
        QCOMPARE(messages.last().approval["reviewer"].toString(), "Luna");
        QCOMPARE(messages.last().approval["highRisk"].toBool(), true);
        QCOMPARE(messages.last().approval["safetyScore"].toDouble(), 0.12);
        controller.resolveToolApproval(1, "no");
        QVERIFY(QJsonDocument(messages.at(3).rawOutputItems).toJson().contains("User denied"));
        controller.newChat();
        QCOMPARE(controller.approvalMode(), "ask");
    }

    void jevRouterReviewAndModeChange()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.model.provider = ApiProvider::OpenRouterChat;
        request.enableJavaScriptUse = true;
        request.apiKey = "fixture";
        ChatControllerTestAccess::setTurn(controller, request);
        controller.setApprovalMode("review");
        ChatResult result;
        const auto args = scriptCall("print(1)").rawOutputItems.first().toObject()["arguments"].toString();
        const QJsonObject function{{"name", "eval_javascript"}, {"arguments", args}};
        const QJsonObject call{{"id", "call"}, {"type", "function"}, {"function", function}};
        result.rawOutputItems = {QJsonObject{{"role", "assistant"}, {"tool_calls", QJsonArray{call}}}};
        network->replies = {R"({"answers":{"safe":{"type":"noul","noul":0.95}}})"};
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, request.model.provider));
        QCOMPARE(network->requests.first().url(), QUrl("https://openrouter.ai/api/v1/decisions"));
        QCOMPARE(network->payloads.first()["model"].toString(), "typesafe/jev-1.16");
        QCOMPARE(network->payloads.first()["state"].toObject()["planned_action"].toString(), "print(1)");
        controller.setApprovalMode("ask");
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(messages.size(), 1);
        QCOMPARE(messages.first().approval["status"].toString(), "pending");
        QCOMPARE(messages.first().approval["reviewer"].toString(), "Jev");
        controller.newChat();
        controller.setApprovalMode("always");
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, request.model.provider));
        QTRY_VERIFY(!messages.isEmpty());
        QVERIFY(messages.first().approval.isEmpty());
        QCOMPARE(network->requests.size(), 1);
    }

    void reviewScoresSurviveLocalStorage()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        request.apiKey = "fixture";
        ChatControllerTestAccess::setTurn(controller, request);
        controller.setApprovalMode("review");
        const auto provider = ApiProvider::OpenAIResponses;
        const auto result = scriptCall("fetch('https://example.test/items?q=private')");
        auto &model = ChatControllerTestAccess::messages(controller);
        ChatMessage assistant;
        assistant.role = "assistant";
        assistant.rawOutputItems = result.rawOutputItems;
        model.append(assistant);
        ChatControllerTestAccess::primeStreamingAbort(controller, 0, {}, provider);
        network->replies = {
            R"({"answers":[{"type":"predicate","name":"safe","probability":0.98}]})",
            "", "done"};
        network->redirects = {QUrl(), QUrl("https://redirect.test/file?key=private")};
        QSignalSpy prompts(&controller, &ChatController::toolApprovalRequested);
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
        QTRY_COMPARE(model.rowCount(), 3);
        QVERIFY(prompts.isEmpty());
        QCOMPARE(network->requests.size(), 3);
        QCOMPARE(network->requests.last().url().host(), "redirect.test");
        const auto stored = ChatSerializer::messageToStoreJson(model.messages().first());
        const auto reviews = stored["toolReviews"].toArray();
        QCOMPARE(reviews.size(), 1);
        QCOMPARE(reviews.first().toObject()["reviewer"].toString(), "Luna");
        auto legacy = stored;
        legacy.remove("toolReviews");
        auto oldReview = reviews.first().toObject();
        oldReview.remove("reviewer");
        legacy["lunaReviews"] = QJsonArray{oldReview};
        QCOMPARE(ChatSerializer::messageFromStoreJson(legacy).toolReviews, QJsonArray{oldReview});
        QVERIFY(!QJsonDocument(reviews).toJson().contains("private"));
        QVERIFY(reviews[0].toObject()["automatic"].toBool());
        ChatMessageModel loaded;
        loaded.append(ChatSerializer::messageFromStoreJson(stored));
        const auto card = loaded.data(loaded.index(0), ChatMessageModel::ToolCallsRole).toList().first().toMap();
        QCOMPARE(card["minimumSafetyScore"].toDouble(), 0.98);
        QCOMPARE(card["reviews"].toList().size(), 1);
        QCOMPARE(card["reviews"].toList().first().toMap()["safetyScore"].toDouble(), 0.98);
        controller.newChat();
    }

    void decisionReviewFetchAndCancellation()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        request.apiKey = "fixture";
        ChatControllerTestAccess::setTurn(controller, request);
        controller.setApprovalMode("review");
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        const auto result = scriptCall("fetch('https://example.test/items')");
        const auto provider = ApiProvider::OpenAIResponses;
        network->replies = {R"({"answers":[{"type":"predicate","name":"safe","probability":0.70}]})",
                            "ok"};
        QSignalSpy prompts(&controller, &ChatController::toolApprovalRequested);
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
        QTRY_COMPARE(messages.size(), 2);
        QCOMPARE(network->requests.size(), 2);
        QCOMPARE(network->requests.first().url().path(), "/v1/decisions");
        QCOMPARE(network->requests.last().url(), QUrl("https://example.test/items"));
        QVERIFY(prompts.isEmpty());
        controller.newChat();
        ChatControllerTestAccess::setTurn(controller, request);
        controller.setApprovalMode("review");
        network->delays = {30};
        network->replies = {R"({"answers":[{"type":"predicate","name":"safe","probability":1}]})"};
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, provider));
        controller.newChat();
        QTest::qWait(70);
        QCOMPARE(network->requests.size(), 3);
        QVERIFY(messages.isEmpty());
    }

    void javaScriptFetchAfterManualApproval()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        network->replies.append(R"({"number":42})");
        auto result = scriptCall("fetch('https://example.test/items?q=red').then(r=>r.json()).then(data=>print(data.number))");
        QSignalSpy prompts(&controller, &ChatController::toolApprovalRequested);
        QVERIFY(ChatControllerTestAccess::continueAfterToolCalls(controller, result, ApiProvider::OpenAIResponses));
        QCOMPARE(prompts.size(), 1);
        QVERIFY(network->requests.isEmpty());
        controller.resolveToolApproval(0, "yes");
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(messages.size(), 3);
        QCOMPARE(prompts.size(), 1);
        QCOMPARE(network->requests.size(), 1);
        const auto req = network->requests.first();
        QCOMPARE(req.url().toString(), "https://example.test/items?q=red");
        QCOMPARE(req.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(), int(QNetworkRequest::ManualRedirectPolicy));
        QCOMPARE(req.attribute(QNetworkRequest::CookieLoadControlAttribute).toInt(), int(QNetworkRequest::Manual));
        QVERIFY(!req.hasRawHeader("Authorization"));
        QVERIFY(QJsonDocument(messages.at(1).rawOutputItems).toJson().contains("42"));
    }

    void javaScriptFetchConcurrent()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        network->replies = {R"(["slow","fast"])", "first", "second"};
        network->delays = {0, 100, 0};
        const auto result = scriptCall(R"JS(
            const base = 'https://example.test/';
            fetch(base + "catalog").then(r => r.json()).then(names =>
                Promise.all(names.map(name => fetch(base + name).then(r => r.text())))
            ).then(data => print(data.join("-")));
        )JS");
        QVERIFY(ChatControllerTestAccess::startApprovedScript(controller, result));
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(network->requests.size(), 3);
        QCOMPARE(network->requests.at(1).url().path(), "/slow");
        QCOMPARE(network->requests.at(2).url().path(), "/fast");
        QTRY_COMPARE(messages.size(), 2);
        QVERIFY(QJsonDocument(messages.first().rawOutputItems).toJson().contains("first-second"));
    }

    void javaScriptFetchRedirect()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        network->replies = {"", "ok", "redirected"};
        network->redirects = {QUrl("https://example.test:8443/other")};
        auto result = scriptCall(R"JS(
            const base = 'https://example.test/';
            Promise.all([fetch(base + "redirect").then(r => r.text()),
                         fetch(base + "same").then(r => r.text())])
                   .then(values => print(values.join("-")));
        )JS");
        QVERIFY(ChatControllerTestAccess::startApprovedScript(controller, result));
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(messages.size(), 2);
        QCOMPARE(network->requests.size(), 3);
        QCOMPARE(network->requests.last().url(), QUrl("https://example.test:8443/other"));
        QVERIFY(QJsonDocument(messages.first().rawOutputItems).toJson().contains("redirected-ok"));
    }

    void javaScriptFetchCancelsSiblingDownload()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        network->replies = {"ok", "slow", "invalid JSON"};
        network->delays = {0, 1000, 0};
        const auto result = scriptCall(R"JS(
            const base = 'https://example.test/';
            fetch(base).then(() => Promise.all([
                fetch('https://other.test/'),
                fetch(base + 'data').then(r => r.json())
            ]));
        )JS");
        QVERIFY(ChatControllerTestAccess::startApprovedScript(controller, result));
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(messages.size(), 2);
        QCOMPARE(network->requests.size(), 3);
        QCOMPARE(network->requests.last().url().path(), "/data");
        QVERIFY(QJsonDocument(messages.first().rawOutputItems).toJson().contains("promise rejected"));
    }

    void javaScriptImageOutput()
    {
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::white);
        QBuffer jpeg;
        QVERIFY(jpeg.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&jpeg, "JPEG"));
        const auto encoded = jpeg.data().toBase64();
        const auto output = runScript(newId("images"), QStringLiteral(R"JS(
            const png = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=", "base64");
            print("pages");
            emitImage(Buffer.from("%1", "base64"));
            emitImage(png);
        )JS").arg(QString::fromLatin1(encoded)));
        QVERIFY2(output["success"].toBool(), qPrintable(output["error"].toString()));
        QCOMPARE(output["images"].toArray().size(), 2);
        for (auto provider : {ApiProvider::OpenAIResponses, ApiProvider::OpenRouterChat, ApiProvider::AnthropicMessages}) {
            const auto &adapter = protocolAdapter(provider);
            const auto item = adapter.serializeToolOutput("js", output);
            const auto parts = item[provider == ApiProvider::OpenAIResponses ? "output" : "content"].toArray();
            QCOMPARE(parts.size(), 3);
            QVERIFY(parts.first().toObject()["text"].toString().contains("pages"));
            QVERIFY(!parts.first().toObject()["text"].toString().contains("iVBOR"));
            const auto jpegPart = QJsonDocument(parts.at(1).toObject()).toJson();
            QVERIFY(jpegPart.contains("image/jpeg"));
            QVERIFY(jpegPart.contains(encoded));
            QVERIFY(QJsonDocument(parts.last().toObject()).toJson().contains("iVBOR"));
            if (provider == ApiProvider::OpenRouterChat) {
                ChatRequest request;
                ChatMessage tool;
                tool.role = "assistant";
                tool.rawOutputItems = {item, adapter.serializeToolOutput("other", {{"success",true}})};
                request.history = {tool};
                const auto messages = adapter.buildPayload(request)["messages"].toArray();
                QCOMPARE(messages.last().toObject()["role"].toString(), QString("user"));
                QCOMPARE(messages.last().toObject()["content"].toArray().size(), 3);
                QCOMPARE(messages.at(messages.size()-2).toObject()["tool_call_id"].toString(), QString("other"));
            }
        }
        QVERIFY(!runScript(newId("bad"), "emitImage(Buffer.from('not an image'))")["success"].toBool());
    }

    void javaScriptPreservesDiagnostics()
    {
        for (const auto &code : {"throw new Error('test failure')", "Promise.reject('test failure')"}) {
            const auto output = runScript(newId("diagnostics"), QString("globalThis.print('before'); ") + code);
            QVERIFY(!output["success"].toBool());
            QVERIFY(output["error"].toString().contains("test failure"));
            QCOMPARE(output["prints"].toString(), QString("before\n"));
        }
    }

    void javaScriptPathCatalog()
    {
        const auto id = newId("paths");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const auto root = QFileInfo(share.path()).canonicalFilePath();
        const auto result = runScript(id, R"JS(
            if (!Object.isFrozen(ALL_PATHS) || !Object.isFrozen(ALL_PATHS['/workspace']))
                throw new Error('Mutable catalog');
            print(ALL_PATHS);
        )JS", {}, {{"docs", root}});
        QVERIFY2(result["success"].toBool(), qPrintable(result["error"].toString()));
        const auto paths = QJsonDocument::fromJson(result["prints"].toString().toUtf8()).object();
        QCOMPARE(paths.size(), 3);
        const auto home = paths["/workspace"].toObject();
        const auto uploads = paths["/workspace/uploads"].toObject();
        const auto docs = paths["/mnt/docs"].toObject();
        QVERIFY(home["writable"].toBool());
        QCOMPARE(uploads["writable"], QJsonValue(false));
        QVERIFY(docs["writable"].toBool());
        QVERIFY(!docs["description"].toString().isEmpty());
#ifdef Q_OS_WIN
        QCOMPARE(home["native"].toString(), QDir::toNativeSeparators(store.homePath()));
        QCOMPARE(uploads["native"].toString(), QDir::toNativeSeparators(store.homePath() + "/uploads"));
        QCOMPARE(docs["native"].toString(), QDir::toNativeSeparators(root));
#else
        for (const auto &entry : paths)
            QVERIFY(!entry.toObject().contains("native"));
#endif
        QVERIFY(!QFileInfo::exists(store.rootPath()));
        QVERIFY(runScript(id, "fs.mkdirSync('/workspace', {recursive:true})")["success"].toBool());
        QVERIFY(QFileInfo(store.homePath()).isDir());
        QVERIFY(!QFileInfo::exists(store.homePath() + "/uploads"));
    }

#ifdef Q_OS_WIN
    void javaScriptWindowsPaths()
    {
        const auto id = newId("com-path");
        const auto home = ConversationFileStore(id).homePath();
        const auto result = runScript(id, R"JS(
            const file = ALL_PATHS['/workspace'].native + "\\draft.docx";
            print(file);
            const dict = com.open('Scripting.Dictionary');
            com.execute(dict, [{call:'Add',args:['file', file]}]);
            print(com.execute(dict, [{get:'Item',args:['file']}]) === file);
            com.execute(dict, [{call:'Add',args:['legacy', {path: '/workspace/file', write: true}]}]);
        )JS");
        QVERIFY2(result["error"].toString().contains("Unsupported COM argument"), qPrintable(result["error"].toString()));
        QCOMPARE(result["prints"].toString(), QDir::toNativeSeparators(home + "/draft.docx") + "\ntrue\n");
        QVERIFY(!QFileInfo::exists(home));
    }

    void javaScriptWindowsAutomation()
    {
        const auto result = runScript(newId("com"), R"JS(
            function expectError(fn, text) {
                try { fn(); } catch (e) {
                    if (e.message.includes(text)) return;
                    throw e;
                }
                throw Error("Expected " + text);
            }
            const dict = com.open('Scripting.Dictionary');
            if ("navigate" in com) throw Error("Unexpected legacy COM alias");
            if (dict.get || dict.call || dict.set || dict.release || dict.handle)
                throw Error("Reference exposes the old API");
            com.execute(dict, [{call:"Add",args:["key",42]}]);
            print(com.execute(dict, [{get:"Count"}]), com.execute(dict, [{get:"Item",args:["key"]}]));
            com.execute(dict, [{set:"Item",args:["key"],value:"draft"}]);
            print(com.execute(dict, [{get:"Item",args:["key"]}]));
            const child = com.open("Scripting.Dictionary");
            com.execute(child, [{call:"Add",args:["nested",false]}]);
            com.execute(dict, [{call:"Add",args:["object",child]}]);
            com.execute(dict, [{set:"Item",args:["ref"],value:child}]);
            com.release(child);
            if (com.execute(dict, [{get:"Item",args:["ref"]},{get:"Count"}]) !== 1)
                throw Error("Object assignment failed");
            const steps = [{get:"Item",args:["object"]}, {get:"Item",args:["nested"]}];
            for (let i=0; i<1040; ++i)
                if (com.execute(dict, steps) !== false) throw Error("Chained COM operations");
            for (let i=0; i<2080; ++i) {
                const temp = com.execute(dict, [{get:"Item",args:["object"]}]);
                com.release(temp);
            }
            const alias = dict;
            expectError(() => com.execute(dict, [{get:"NoSuchMember"}]), "NoSuchMember");
            expectError(() => com.execute(dict, []), "non-empty");
            expectError(() => com.execute(dict, [{get:"Count"}, {get:"Text"}]), "object");
            expectError(() => com.execute(1, [{get:"Count"}]), "reference");
            expectError(() => com.execute(dict, [{set:"Item",value:2}, {get:"Count"}]), "last");
            expectError(() => com.execute(dict, [{call:"Add",args:["x",child]}]), "released");
            com.release(alias);
            expectError(() => com.release(dict), "released");
            expectError(() => com.inspect(dict), "released");
            expectError(() => com.execute(dict, [{get:"Count"}]), "released");
        )JS");
        QVERIFY2(result["success"].toBool(), qPrintable(result["error"].toString()));
        QCOMPARE(result["prints"].toString(), QString("1 42\ndraft\n"));
    }

    void javaScriptComDiscovery()
    {
        const auto result = runScript(newId("discovery"), R"JS(
            const matches = com.listServers("scripting.DICT");
            print(matches.includes("Scripting.Dictionary"));
            const dict = com.open("Scripting.Dictionary");
            const info = com.inspect(dict, "iTeM");
            print(info.type, info.members.includes("get Item(Key)"),
                  info.members.every(s => s.toLowerCase().includes("item")));
            print(com.inspect(dict, "absentMember").members.length);
            print(com.inspect(dict).members.length > info.members.length);
        )JS");
        QVERIFY2(result["success"].toBool(), qPrintable(result["error"].toString()));
        QCOMPARE(result["prints"].toString(), QString("true\nIDictionary true true\n0\ntrue\n"));
    }

    void javaScriptComExecutionDiagnostics()
    {
        const auto output = runScript(newId("com-steps"), R"JS(
            const dict = com.open('Scripting.Dictionary');
            function checkError(fn, hint) {
                try { fn(); } catch (e) {
                    if (e.message.includes(hint)) return;
                    throw e;
                }
                throw Error("Missing hint: " + hint);
            }
            checkError(() => fs.readdirSync("C:\\temp"), "ALL_PATHS");
            checkError(() => com.execute(dict, ["Count"]), "one object");
            checkError(() => com.execute(dict, [{call:"Add",args:["oops",1]}], [{get:"Count"}]), "one array");
            checkError(() => com.execute(dict, [{get:'Items'}]), 'call Items()');
            checkError(() => com.execute(dict, [["Item","key"]]), "one object");
            checkError(() => com.execute(dict, [{prop:"Count"}]), "one object");
            checkError(() => com.execute(dict, [{get:"Count",call:"Keys"}]), "one object");
            checkError(() => com.execute(dict, [{get:"Item",args:1}]), "args");
            checkError(() => com.execute(dict, [{get:"Count",value:1}]), "Only a set");
            checkError(() => com.execute(dict, [{set:"CompareMode"}]), "requires value");
            checkError(() => com.execute(dict, [{set:"CompareMode",value:1},{set:"CompareMode",value:0}]), "last step");
            checkError(() => com.execute(dict, [{call:"Add",args:["oops",1]}, "Count"]), "step 2");
            checkError(() => com.execute(dict, [{call:"Add",args:["oops",1]}, {get:"Count",typo:1}]), "step 2");
            print(com.execute(dict, [{get:"Count"}]));
            com.execute(dict, [{call:"Add",args:["first",42]}]);
            com.execute(dict, [{call:"Add",args:["second",false]}]);
            print(com.execute(dict, [{call:"Keys"}]));
            print(com.execute(dict, [{call:"Items"}]));
            com.release(dict);
        )JS");
        QVERIFY2(output["success"].toBool(), qPrintable(output["error"].toString()));
        QCOMPARE(output["prints"].toString(), "0\n[\"first\",\"second\"]\n[42,false]\n");
    }

    void manualExcelSmoke()
    {
        if (!qEnvironmentVariableIsSet("MYCHATTY_EXCEL_SMOKE"))
            QSKIP("Manual smoke test");
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto root = QFileInfo(folder.path()).canonicalFilePath();
        const auto output = runScript(newId("excel"), R"JS(
            const xl = com.open('Excel.Application');
            const execute = com.execute;
            if (execute(xl,[{get:'Visible'}]) || execute(xl,[{get:'Workbooks'}, {get:'Count'}]) !== 0) {
                com.release(xl);
                throw Error('Expected an empty private Excel instance');
            }
            const path = ALL_PATHS['/mnt/test'].native + '\\sample.xlsx';
            try {
                const books = execute(xl,[{get:'Workbooks'}]);
                try {
                    const book = execute(books,[{call:'Add'}]);
                    try {
                        function checkHint(steps, hint) {
                            try { execute(book, steps); }
                            catch (e) {
                                if (e.message.includes(hint)) return;
                                throw e;
                            }
                            throw Error("Expected COM error with " + hint);
                        }
                        checkHint([{get:'Sheets'}, {call:'Item',args:[1]}], 'get Item(Index)');
                        checkHint([{get:'Sheets'}, {get:'Item',args:[1]}, {get:'ChartObjects'}], 'call ChartObjects(');
                        const sheet = execute(book,[{get:'Worksheets'}, {get:'Item',args:[1]}]);
                        try {
                            execute(sheet,[{get:'Range',args:['A1']}, {set:'Value2',value:'Title'}]);
                            execute(sheet,[{get:'Range',args:['B2']}, {set:'Value2',value:42}]);
                            execute(sheet,[{get:'Range',args:['A3']}, {set:'Value2',value:true}]);
                        } finally { com.release(sheet); }
                        execute(book,[{call:'SaveAs',args:[path,51]}]);
                        if (execute(book,[{get:'FullName'}]) !== path) throw Error('Unexpected save destination');
                    } finally { execute(book,[{call:'Close',args:[false]}]); com.release(book); }
                    const copy = execute(xl,[{get:'Workbooks'}, {call:'Open',args:[path,0,true]}]);
                    try {
                        print(execute(copy,[{get:'Worksheets'}, {get:'Item',args:[1]}, {get:'Range',args:['A1:B3']}, {get:'Value2'}]));
                        print(execute(copy,[{get:'Worksheets'}, {get:'Item',args:[1]}, {get:'Range',args:['A1:A3']}, {get:'Value2'}]));
                    } finally { execute(copy,[{call:'Close',args:[false]}]); com.release(copy); }
                } finally { com.release(books); }
            } finally {
                if (!execute(xl,[{get:'Visible'}]) && execute(xl,[{get:'Workbooks'}, {get:'Count'}]) === 0)
                    execute(xl,[{call:'Quit'}]);
                com.release(xl);
            }
        )JS", {}, {{"test", root}});
        QVERIFY2(output["success"].toBool(), qPrintable(output["error"].toString()));
        QCOMPARE(output["prints"].toString(), "[[\"Title\",null],[null,42],[true,null]]\n[[\"Title\"],[null],[true]]\n");
    }

    void javaScriptEmfImage()
    {
        // Generate a black rectangle on a white page without requiring Office.
        HDC dc = CreateEnhMetaFileW(nullptr, nullptr, nullptr, nullptr);
        QVERIFY(dc);
        const auto drawn = PatBlt(dc, 0, 0, 200, 100, WHITENESS)
            && PatBlt(dc, 50, 25, 100, 50, BLACKNESS);
        HENHMETAFILE emf = CloseEnhMetaFile(dc);
        QVERIFY(emf);
        const auto cleanup = qScopeGuard([&] { DeleteEnhMetaFile(emf); });
        QVERIFY(drawn);
        const auto size = GetEnhMetaFileBits(emf, 0, nullptr);
        QVERIFY(size > 88);
        QByteArray data(size, Qt::Uninitialized);
        QCOMPARE(GetEnhMetaFileBits(emf, size, reinterpret_cast<BYTE *>(data.data())), size);
        const auto id = newId("emf");
        ConversationFileStore store(id);
        const auto removeFiles = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        QVERIFY(store.writeBytes("page.emf", data));
        const auto output = runScript(id, R"JS(
            const page = fs.readFileSync("page.emf");
            try { emitImage(page.slice(0, 60)); } catch (e) { print(e.message); }
            emitImage(page);
        )JS");
        QVERIFY2(output["success"].toBool(), qPrintable(output["error"].toString()));
        QVERIFY(output["prints"].toString().contains("Invalid EMF length"));
        const auto images = output["images"].toArray();
        QCOMPARE(images.size(), 1);
        const auto part = images.first().toObject();
        QCOMPARE(part["mime"].toString(), "image/jpeg");
        const auto image = QImage::fromData(QByteArray::fromBase64(part["data"].toString().toLatin1()), "JPEG");
        QVERIFY(!image.isNull());
        QVERIFY(image.width() > image.height());
        QVERIFY(qGray(image.pixel(image.width()/2, image.height()/2)) < 30);
        QVERIFY(qGray(image.pixel(1, 1)) > 225);
    }

    void manualWordSmoke()
    {
        if (!qEnvironmentVariableIsSet("MYCHATTY_WORD_SMOKE"))
            QSKIP("Manual smoke test");
        const auto id = newId("word");
        const auto file = ConversationFileStore(id).homePath() + "/MyChatty-Hello.docx";
        QVERIFY2(!QFile::exists(file), "Refusing to overwrite an existing MyChatty-Hello.docx");
        const auto output = runScript(id, R"JS(
            fs.mkdirSync('/workspace', {recursive:true});
            const filename = ALL_PATHS['/workspace'].native + "\\MyChatty-Hello.docx";
            const word = com.open('Word.Application');
            const execute = com.execute;
            if (execute(word, [{get:'Visible'}]) || execute(word, [{get:'Documents'}, {get:'Count'}]) !== 0) {
                com.release(word);
                throw new Error('Expected an empty private Word instance');
            }
            try {
                const doc = execute(word, [{get:'Documents'}, {call:'Add'}]);
                try {
                    execute(doc, [{get:'Content'}, {set:'Text',value:'Greeting\rHello world!'}]);
                    execute(doc, [{get:'Paragraphs'}, {call:'Item',args:[1]}, {get:'Range'}, {set:'Style',value:-2}]);
                    execute(doc, [{call:'SaveAs2',args:[filename, 16]}]);
                    print("Saved", filename);
                } finally { execute(doc, [{call:'Close',args:[0]}]); com.release(doc); }
                const saved = execute(word, [{get:'Documents'}, {call:'Open',args:[filename,com.missing,true,false]}]);
                try {
                    print(execute(saved, [{get:'Content'}, {get:'Text'}]).trim());
                    const style = execute(saved, [{get:'Paragraphs'}, {call:'Item',args:[1]}, {get:'Range'}, {get:'Style'}, {get:'NameLocal'}]);
                    if (style !== execute(saved, [{get:'Styles'}, {call:'Item',args:[-2]}, {get:'NameLocal'}]))
                        throw new Error('Missing Heading 1');
                    execute(saved, [{call:'Repaginate'}]);
                    execute(saved, [{get:'ActiveWindow'}, {get:'View'}, {set:'Type',value:3}]);
                    const pages = execute(saved, [{get:'ActiveWindow'}, {get:'ActivePane'}, {get:'Pages'}]);
                    print(execute(pages, [{get:'Count'}]));
                    const page = execute(pages, [{call:'Item',args:[1]}, {get:'EnhMetaFileBits'}]);
                    com.release(pages);
                    if (!Buffer.isBuffer(page) || page.slice(40,44).toString() !== ' EMF')
                        throw new Error('Expected raw Word EMF bytes');
                    emitImage(page);
                } finally { execute(saved, [{call:'Close',args:[0]}]); com.release(saved); }
            } finally {
                if (!execute(word, [{get:'Visible'}]) && execute(word, [{get:'Documents'}, {get:'Count'}]) === 0)
                    execute(word, [{call:'Quit',args:[0]}]);
                com.release(word);
            }
        )JS");
        QVERIFY2(output["success"].toBool(), qPrintable(QString::fromUtf8(QJsonDocument(output).toJson())));
        QVERIFY(QFile::exists(file));
        QCOMPARE(output["images"].toArray().size(), 1);
        const auto part = output["images"].toArray().first().toObject();
        QCOMPARE(part["mime"].toString(), "image/jpeg");
        const auto jpeg = QByteArray::fromBase64(part["data"].toString().toLatin1());
        const auto page = QImage::fromData(jpeg, "JPEG");
        QVERIFY(!page.isNull());
        QFile preview(file + ".jpg");
        QVERIFY(preview.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(preview.write(jpeg), jpeg.size());
        preview.close();
        qInfo().noquote() << preview.fileName() << page.size();
        QVERIFY(output["prints"].toString().endsWith("Greeting\rHello world!\n1\n"));
    }
#endif

    void javaScriptLongComputationKeepsEventLoopResponsive()
    {
        ScriptSession session(newId("long"));
        QSignalSpy completed(&session, &ScriptSession::completed);
        bool ticked = false;
        QTimer::singleShot(0, &session, [&] { ticked = true; });
        QElapsedTimer elapsed;
        elapsed.start();
        session.start("const start = Date.now(); while (Date.now() - start < 2200) {} print('done');");
        QTRY_VERIFY_WITH_TIMEOUT(ticked, 1000);
        QVERIFY(elapsed.elapsed() < 1500);
        QVERIFY(completed.isEmpty());
        QTRY_COMPARE(completed.size(), 1);
        QCOMPARE(completed.first().first().toJsonObject().value("prints").toString(), "done\n");
    }

    void javaScriptInterruptsPromiseCallback()
    {
        const auto id = newId("interrupt");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        ScriptSession session(id);
        QSignalSpy completed(&session, &ScriptSession::completed);
        connect(&session, &ScriptSession::fetchRequested, &session, [&](const auto &requests) {
            session.resume(requests.first().id, {{"status", 200}});
        });
        session.start("fetch('https://example.test/').then(() => { fs.writeText('running','yes'); while (true) {} })");
        QTRY_VERIFY(store.exists("running"));
        session.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 1500);
        QCOMPARE(completed.first().first().toJsonObject().value("error").toString(), "JavaScript cancelled");
    }

    void javaScriptStopDuringExecution()
    {
        ChatController controller(nullptr);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        ChatControllerTestAccess::primeStreamingAbort(controller, -1, {}, ApiProvider::OpenAIResponses);
        auto result = scriptCall("fs.writeText('running','yes'); while (true) {}");
        auto next = scriptCall("fs.writeText('unexpected','yes')").rawOutputItems.first().toObject();
        next["call_id"] = "next";
        result.rawOutputItems.append(next);
        QVERIFY(ChatControllerTestAccess::startApprovedScript(controller, result));
        ConversationFileStore store(ChatControllerTestAccess::conversationId(controller));
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        QTRY_VERIFY(store.exists("running"));
        QVERIFY(controller.busy());
        controller.abortActiveRequest();
        QVERIFY(!controller.busy());
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QCOMPARE(messages.size(), 2);
        for (const auto &message : messages)
            QVERIFY(QJsonDocument(message.rawOutputItems).toJson().contains("Aborted by user"));
        QTest::qWait(50);
        QCOMPARE(messages.size(), 2);
        QVERIFY(!store.exists("unexpected"));
    }

    void javaScriptStopDuringFetch()
    {
        ChatController controller(nullptr);
        auto *network = ChatControllerTestAccess::useFixtureNetwork(controller);
        ChatControllerTestAccess::useProbeClient(controller);
        ChatRequest request;
        request.enableJavaScriptUse = true;
        ChatControllerTestAccess::setTurn(controller, request);
        ChatControllerTestAccess::primeStreamingAbort(controller, -1, {}, ApiProvider::OpenAIResponses);
        network->delays = {1000, 1000};
        const auto result = scriptCall("Promise.all([fetch('https://a.test/'), fetch('https://b.test/')])");
        QVERIFY(ChatControllerTestAccess::startApprovedScript(controller, result));
        const auto &messages = ChatControllerTestAccess::messages(controller).messages();
        QTRY_COMPARE(network->requests.size(), 2);
        QVERIFY(messages.isEmpty());
        controller.abortActiveRequest();
        QVERIFY(!controller.busy());
        QTest::qWait(50);
        QCOMPARE(messages.size(), 1);
        QVERIFY(QJsonDocument(messages.last().rawOutputItems).toJson().contains("Aborted by user"));
    }

    void javaScriptSharedFolders()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QDir dir(temp.path());
        QVERIFY(dir.mkpath("a/data"));
        QVERIFY(dir.mkpath("b/data"));
        ChatController controller(nullptr);
        const auto first = QUrl::fromLocalFile(dir.filePath("a/data"));
        controller.shareFolder(first);
        controller.shareFolder(first);
        controller.shareFolder(QUrl::fromLocalFile(dir.filePath("b/data")));
        QCOMPARE(controller.sharedFolders().size(), 2);
        SharedFolders folders;
        for (const auto &item : controller.sharedFolders()) {
            const auto map = item.toMap();
            folders.insert(map.value("name").toString(), QDir::fromNativeSeparators(map.value("path").toString()));
        }
        const auto id = newId("mounts");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        const auto result = runScript(id, R"JS(
            print(fs.readdirSync('/').join(), fs.readdirSync('/mnt/./').join());
            if (!fs.statSync('/mnt').isDirectory() ||
                !fs.readdirSync('/mnt', {withFileTypes:true}).every(e => e.isDirectory()))
                throw Error('Expected mount directories');
            fs.mkdirSync('/mnt/data/output');
            fs.writeFileSync('/mnt/data/output/file', 'hello');
            fs.writeFileSync('/mnt/data-2/copy', fs.readFileSync('/mnt/data/output/file'));
            fs.writeFileSync('mnt/data-2/copy', 'private');
            if (fs.readFileSync('/workspace/mnt/data-2/copy','utf8') !== 'private')
                throw Error('Relative paths must stay private');
            fs.unlinkSync('/mnt/data/output/file');
        )JS", {}, folders);
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(), "mnt,workspace data,data-2\n");
        QVERIFY(dir.exists("a/data/output"));
        QVERIFY(!dir.exists("a/data/output/file"));
        QFile copy(dir.filePath("b/data/copy"));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), "hello");
        QVERIFY(store.exists("/workspace/mnt/data-2/copy"));
        store.setSharedFolders(folders);
        QVERIFY(store.exists("/mnt"));
        QVERIFY(!store.remove("/mnt/data"));
        QVERIFY(!store.writeText("/mnt/data/../escape", "bad"));
        QVERIFY(!store.writeText("/mnt/missing/file", "bad"));
        QVERIFY(!store.writeText("/mnt/data/../../../escape", "bad"));
        QVERIFY(!store.writeText("/workspace/../mnt/data/escape", "bad"));
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(dir.filePath("b"), dir.filePath("a/data/link")));
        QVERIFY(!store.exists("/mnt/data/link/data/copy"));
        QVERIFY(!store.writeText("/mnt/data/link/new", "bad"));
        QVERIFY(!store.remove("/mnt/data/link/data/copy"));
#endif
        controller.unshareFolder("data");
        QCOMPARE(controller.sharedFolders().size(), 1);
        controller.newChat();
        QVERIFY(controller.sharedFolders().isEmpty());
        QVERIFY(dir.exists("b/data/copy"));
    }

    void javaScriptBinaryFiles()
    {
        const auto id = newId("binary");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        const QString large(1024 * 1024 + 1, QChar(0xe9));
        QVERIFY(store.writeText("large", large));
        QCOMPARE(store.readText("large").toString(), large);
        const auto result = runScript(id, R"JS(
            const Buffer = require('node:buffer').Buffer;
            const data = Buffer.alloc(3 * 1024 * 1024, 17);
            data[1] = 0;
            data[data.length - 2] = 255;
            fs.writeFileSync('bin', data.subarray(1, data.length - 1));
            const b = fs.readFileSync('bin');
            print(Buffer.isBuffer(b), b.length, b[0], b[b.length-1]);
            const raw = Buffer.concat([Buffer.from('00ff','hex'),Buffer.from('é')]);
            print(raw.toString('hex'), Buffer.from(raw.toString('base64'),'base64').toString('hex'));
            fs.writeFileSync('raw', new Uint8Array([0,128,255]).buffer);
            print(fs.readFileSync('raw', 'hex'), fs.readFileSync('large','utf8').length);
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(), "true 3145726 0 255\n00ffc3a9 00ffc3a9\n0080ff 1048577\n");
    }

    void javaScriptFetchResponse()
    {
        QVariantMap response{{"url", "https://example.test/"}, {"status", 200},
                             {"headers", QVariantMap{{"content-type", "text/plain"}}},
                             {"body", QByteArray("abc\nDef\nAbc")}};
        const auto run = [&](const QString &source) {
            return runScript(newId("fetch"), source, response);
        };
        auto result = run(R"JS(
            fetch('https://example.test/').then(r => {
                print(r.ok, r.status, r.headers.get('Content-Type'));
                return r.text();
            }).then(s => print(s.split(/\r?\n/).filter(line => /abc/i.test(line))));
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(), "true 200 text/plain\n[\"abc\",\"Abc\"]\n");
        response["body"] = QByteArray::fromHex("000180ff");
        result = run("fetch('https://example.test/').then(r => r.arrayBuffer()).then(b => print(Buffer.from(b).toString('hex')))");
        QCOMPARE(result.value("prints").toString(), "000180ff\n");
        response["status"] = 404;
        response["body"] = QByteArray("");
        result = run("fetch('https://example.test/').then(r => { print(r.ok, r.status); return r.arrayBuffer(); }).then(b => print(b.byteLength))");
        QCOMPARE(result.value("prints").toString(), "false 404\n0\n");
        QVERIFY(!run("fetch('file:///etc/hosts')").value("success").toBool());
        QVERIFY(!run("fetch('https://example.test/',{method:'POST'})").value("success").toBool());
        QVERIFY(!run("fetch('https://example.test/').then(r => r.json())").value("success").toBool());
    }

    void javaScriptStat()
    {
        const QString id = newId("stat");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        auto result = runScript(id, R"JS(
            print(fs.statSync('/').isDirectory(),
                  fs.statSync('missing', {throwIfNoEntry:false}) === undefined);
        )JS");
        QCOMPARE(result.value("prints").toString(), "true true\n");
        QVERIFY(!QFileInfo::exists(store.rootPath()));
        QVERIFY(!runScript(id, "fs.statSync('../')").value("success").toBool());
        QVERIFY(!runScript(id, "fs.promises.stat('missing')").value("success").toBool());
        result = runScript(id, R"JS(
            fs.writeFileSync('dir/data', 'hé');
            const s = fs.statSync('dir/data');
            print(s.isFile(), s.isDirectory(), s.size, s.mtimeMs > 0,
                  s.mtime.getTime() === s.mtimeMs, s.birthtime.getTime() === s.birthtimeMs);
            const e = fs.readdirSync('dir', {withFileTypes:true})[0];
            print(e.name, e.isFile(), e.isDirectory(), e.isSymbolicLink());
            fs.stat('dir', (err, info) => print(err === null, info.isDirectory()));
            fs.stat('missing', {}, err => print(err.code));
            print('sync');
            require('node:fs/promises').stat('dir/data').then(info => print(info.size));
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(),
                 "true false 3 true true true\ndata true false false\nsync\ntrue true\nENOENT\n3\n");
    }

    void javaScriptLazyHome()
    {
        const QString id = newId("workspace");
        ConversationFileStore store(id);
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        auto result = runScript(id, R"JS(
            const fs = require('node:fs');
            print(process.env.HOME, process.cwd(), require('os').homedir(),
                  fs.existsSync('.'), fs.readdirSync('/'), fs.existsSync('missing'));
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(), "/workspace /workspace /workspace true [\"workspace\"] false\n");
        QVERIFY(store.isDirectory("/workspace"));
        QVERIFY(store.stat("/workspace")["directory"].toBool());
        QVERIFY(!store.writeText("/workspace", "bad"));
        QVERIFY(!store.writeText("/workspace/../escape", "bad"));
        QVERIFY(!runScript(id, "fs.readFileSync('missing')").value("success").toBool());
        QVERIFY(!runScript(id, "require('child_process')").value("success").toBool());
        QVERIFY(!runScript(id, "fs.writeFileSync('../escape','x')").value("success").toBool());
        QVERIFY(!runScript(id, "fs.writeFileSync('/../../escape','x')").value("success").toBool());
        QVERIFY(!QFileInfo::exists(store.rootPath()));

        result = runScript(id, R"JS(
            const path = require('node:path');
            fs.writeFileSync(path.join(process.env.HOME, '.note'), 'héllo', 'utf8');
            fs.mkdirSync('a/b', {recursive:true});
            fs.writeFileSync('a/b/empty', '');
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QVERIFY(QFileInfo::exists(store.homePath() + "/.note"));
        result = runScript(id, R"JS(
            const f = require('fs');
            print(f.readFileSync('.note','utf8'), f.readFileSync('/workspace/a/b/empty').length === 0,
                  f.readdirSync('.').includes('.note'));
            f.unlinkSync('.note');
        )JS");
        QVERIFY2(result.value("success").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("prints").toString(), "héllo true true\n");
        QVERIFY(!store.exists(".note"));
        QCOMPARE(runScript(newId("other"), "print(fs.readdirSync('/workspace'))").value("prints").toString(), "[]\n");
    }

    void javaScriptHomeProtectsAttachmentsAndCache()
    {
        ConversationFileStore store(newId("workspace"));
        const auto cleanup = qScopeGuard([&] { QDir(store.rootPath()).removeRecursively(); });
        QVERIFY(QDir().mkpath(store.rootPath() + "/web-pages"));
        QVERIFY(store.list().isEmpty());
        QVERIFY(!QFileInfo::exists(store.homePath()));
        QVERIFY(!store.importDataAttachment("a.txt", "original").isEmpty());
        QCOMPARE(store.list(), QStringList{"uploads"});
        QVERIFY(!store.writeText("a/../uploads/a.txt", "overwrite"));
        QVERIFY(!store.exists("/uploads/a.txt"));
        QVERIFY(!store.writeText("/notes.txt", "legacy"));
        QVERIFY(!store.writeText("/mnt/missing/file", "legacy"));
        QVERIFY(!store.writeText("/workspace/uploads/a.txt", "overwrite"));
        QVERIFY(!store.remove("/workspace/uploads/a.txt"));
        QCOMPARE(store.readText("/workspace/uploads/a.txt").toString(), "original");
        QCOMPARE(store.readText("uploads/a.txt").toString(), "original");
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(store.rootPath(), store.homePath() + "/link"));
        QVERIFY(!store.writeText("link/web-pages/sub/file", "test"));
        QVERIFY(!QFileInfo::exists(store.rootPath() + "/web-pages/sub"));
        QVERIFY(!store.exists("link/web-pages"));
        QVERIFY(QFile::link(store.homePath() + "/uploads/a.txt", store.homePath() + "/alias"));
        QVERIFY(!store.writeText("alias", "overwrite"));
        QVERIFY(!store.readText("alias").isValid());
#endif
    }

    void scriptSessionEvaluatesJavaScript()
    {
        const auto result = runScript("test-js", "const x = 2 ** 10; print(x + Math.sqrt(81));");
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("prints").toString(), QString("1033\n"));
    }

    void scriptSessionProvidesScopedJavaScriptFs()
    {
        auto result = runScript("test-js-fs", "fs.writeText('/workspace/tmp/result.txt', 'hello fs'); print(fs.readText('/workspace/tmp/result.txt'));");
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("prints").toString(), QString("hello fs\n"));

        result = runScript("test-js-fs", "print(fs.readText('/../conversations.json') === '');");
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("prints").toString(), QString("true\n"));
    }

    void renderedDomMarkdownFinalizationPreservesStructuredRecordRows()
    {
        const QString body = QStringLiteral(R"MD(
#### OpenAI: San Francisco, California, US

2025-09-20 | Honorable Mention: OpenAI gpt-oss Red-Teaming Challenge

Distinction

#### NVIDIA Corporation: Santa Clara, California, US

2024-08-02 | Honorable Mention: Generative AI Agents Developer Contest by NVIDIA and LangChain

#### Method, apparatus and system for electronically signing a document

2015-04-29 | Invention

PAT: EP2866157A1

#### Bootstrapping of Peer-to-Peer Networks

2008-07 | Journal article
)MD");

        const QString markdown = finalizeRenderedMarkdown(QStringLiteral("Nils Durner"), body);
        QVERIFY(markdown.startsWith(QStringLiteral("# Nils Durner")));
        QVERIFY(markdown.contains(
            QStringLiteral("2025-09-20 | Honorable Mention: OpenAI gpt-oss Red-Teaming Challenge")));
        QVERIFY(markdown.contains(
            QStringLiteral("2024-08-02 | Honorable Mention: Generative AI Agents Developer Contest")));
        QVERIFY(markdown.indexOf(QStringLiteral("EP2866157A1"))
            < markdown.indexOf(QStringLiteral("Bootstrapping of Peer-to-Peer Networks")));
    }

    void renderedDomMarkdownReportsConversionFailure()
    {
        QVERIFY(finalizeRenderedMarkdown(QStringLiteral("Example"), {}).isEmpty());
    }

    void renderedDomMarkdownBundlesPinnedConverterAndGfmPlugin()
    {
        QFile turndown(QStringLiteral(":/third_party/turndown/turndown.js"));
        QVERIFY(turndown.open(QIODevice::ReadOnly));
        QVERIFY(turndown.readAll().contains("var TurndownService"));

        QFile gfm(QStringLiteral(":/third_party/turndown/turndown-plugin-gfm.js"));
        QVERIFY(gfm.open(QIODevice::ReadOnly));
        const QByteArray gfmSource = gfm.readAll();
        QVERIFY(gfmSource.contains("var turndownPluginGfm"));
        QVERIFY(gfmSource.contains("Only convert tables with a heading row"));
    }

    void renderedDomMarkdownDoesNotWrapOrFragmentInlineMarkup()
    {
        const QString body = QStringLiteral(
            "Readability is the ease with which a "
            "[**reader**](https://example.test/reading_(process) \"Reading\") can understand text.\n\n"
            "## [Try it](https://example.test/try)\n\n"
            "It models information as **surprise**.");
        const QString markdown = finalizeRenderedMarkdown(
            QStringLiteral("Article"),
            body);

        QVERIFY(markdown.contains(QStringLiteral(
            "[**reader**](https://example.test/reading_(process) \"Reading\")")));
        QVERIFY(markdown.contains(QStringLiteral(
            "## [Try it](https://example.test/try)")));
        QVERIFY(markdown.contains(QStringLiteral("information as **surprise**.")));
        QVERIFY(!markdown.contains(QStringLiteral("**\nsurprise**")));
    }

    void openRouterPayloadReplaysToolMessages()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "calculate";

        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "assistant"},
            {"content", ""},
            {"reasoning_details", QJsonArray{QJsonObject{
                {"type", "reasoning.encrypted"},
                {"data", "opaque"},
                {"format", "google-gemini-v1"},
                {"index", 0},
            }}},
            {"tool_calls", QJsonArray{QJsonObject{
                {"id", "call_1"},
                {"type", "function"},
                {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{\"javascript_source_code\":\"print(2+2)\"}"}}},
            }}},
        }};

        ChatMessage tool;
        tool.id = "t1";
        tool.role = "assistant";
        tool.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "tool"},
            {"tool_call_id", "call_1"},
            {"content", "{\"success\":true,\"prints\":\"4\\n\"}"},
        }};

        ChatRequest request;
        request.history = {user, assistant, tool};
        request.model = ModelCatalog::modelForDisplayName("Gemini 4 Neon");
        request.effort = "Medium";

        const QJsonArray messages = buildOpenaiChatPayload(request).value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages.at(1).toObject().value("tool_calls").toArray().first().toObject().value("id").toString(), QString("call_1"));
        QCOMPARE(messages.at(1).toObject().value("reasoning_details").toArray().first().toObject().value("data").toString(), QString("opaque"));
        QCOMPARE(messages.at(2).toObject().value("role").toString(), QString("tool"));
    }

    void messageModelExposesToolCallIndicators()
    {
        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "assistant"},
            {"content", ""},
            {"tool_calls", QJsonArray{QJsonObject{
                {"id", "call_1"},
                {"type", "function"},
                {"function", QJsonObject{{"name", "eval_javascript"}, {"arguments", "{\"javascript_source_code\":\"print(8)\"}"}}},
            }}},
        }};

        ChatMessage tool;
        tool.id = "t1";
        tool.role = "assistant";
        tool.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "tool"},
            {"tool_call_id", "call_1"},
            {"content", "{\"success\":true,\"prints\":\"8\\n\"}"},
        }};

        ChatMessageModel model;
        model.append(assistant);
        QSignalSpy changed(&model, &ChatMessageModel::dataChanged);
        model.append(tool);
        QCOMPARE(changed.count(), 1);
        const QVariantList calls = model.data(model.index(0), ChatMessageModel::ToolCallsRole).toList();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().toMap().value("label").toString(), QString("Code Interpreter"));
        QVERIFY(calls.first().toMap().value("arguments").toString().contains("print(8)"));
        QCOMPARE(calls.first().toMap().value("hasOutput").toBool(), true);
        QVERIFY(calls.first().toMap().value("output").toString().contains("prints"));
        QCOMPARE(model.data(model.index(1), ChatMessageModel::ToolOnlyRole).toBool(), true);
    }

    void messageModelExposesWebSearchIndicators()
    {
        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.toolIndicators = QJsonArray{QJsonObject{
            {"type", "server_tool_call"},
            {"name", "openrouter:web_search"},
        }};

        ChatMessageModel model;
        model.append(assistant);
        const QVariantList calls = model.data(model.index(0), ChatMessageModel::ToolCallsRole).toList();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().toMap().value("label").toString(), QString("Web Search"));
    }

    void messageModelExposesToolApproval()
    {
        ChatMessage assistant;
        assistant.id = "a1";
        assistant.role = "assistant";
        assistant.approval = QJsonObject{
            {"id", "approval_1"},
            {"type", "open_web_page"},
            {"status", "pending"},
            {"url", "https://example.com"},
        };

        ChatMessageModel model;
        model.append(assistant);
        const QVariantMap approval = model.data(model.index(0), ChatMessageModel::ApprovalRole).toMap();
        QCOMPARE(approval.value("type").toString(), QString("open_web_page"));
        QCOMPARE(approval.value("status").toString(), QString("pending"));
        QCOMPARE(approval.value("url").toString(), QString("https://example.com"));
    }

    void markdownRendersBoldAndCodeFence()
    {
        const QString html = MarkdownRenderer::render("### Title\n\n**bold** and `inline`\n\n<pre>\n```cpp\nint x = 1 < 2;\n```\n</pre>");
        QVERIFY(!html.contains("<html"));
        QVERIFY(!html.contains("<body"));
        QVERIFY(!html.contains("&lt;pre&gt;"));
        QVERIFY(html.contains("<h3"));
        QVERIFY(html.contains("<strong>bold</strong>"));
        QVERIFY(html.contains("<code"));
        QVERIFY(html.contains("int x = 1"));
        QVERIFY(html.contains("&lt;"));
    }

    void markdownParsesTablesAndNestedLists()
    {
        const QVariantList blocks = MarkdownRenderer::renderBlocks(
            "| A | B |\n"
            "| --- | ---: |\n"
            "| one | two |\n\n"
            "- Parent\n"
            "  - Child\n"
            "  1. Numbered child\n");
        QCOMPARE(blocks.at(0).toMap().value("type").toString(), QString("table"));
        QCOMPARE(blocks.at(0).toMap().value("headers").toList().size(), 2);
        QCOMPARE(blocks.at(0).toMap().value("rows").toList().size(), 1);
        QCOMPARE(blocks.at(1).toMap().value("type").toString(), QString("list"));
        const QVariantList items = blocks.at(1).toMap().value("items").toList();
        QCOMPARE(items.size(), 3);
        QCOMPARE(items.at(0).toMap().value("level").toInt(), 0);
        QCOMPARE(items.at(1).toMap().value("level").toInt(), 1);
        QCOMPARE(items.at(2).toMap().value("ordered").toBool(), true);
    }

    void markdownParsesMultilineTableRows()
    {
        const QVariantList blocks = MarkdownRenderer::renderBlocks(
            "| Field | Details |\n"
            "|-------|---------|\n"
            "| **Profession** | Software engineer. |\n"
            "| **Current focus** |  \n"
            "* Research and engineering in generative AI\n"
            "* Security and privacy |\n"
            "| **Output** | Papers <br> Patents <br> Talks |\n");

        QCOMPARE(blocks.size(), 1);
        const QVariantMap table = blocks.first().toMap();
        QCOMPARE(table.value("type").toString(), QString("table"));
        const QVariantList rows = table.value("rows").toList();
        QCOMPARE(rows.size(), 3);
        const QVariantList focusCells = rows.at(1).toMap().value("cells").toList();
        const QString focus = focusCells.at(1).toMap().value("html").toString();
        QVERIFY(focus.contains("Research and engineering"));
        QVERIFY(focus.contains("Security and privacy"));
        QVERIFY(!focus.contains("&lt;br"));

        const QString html = MarkdownRenderer::render("Line one <br> line two");
        QVERIFY(html.contains("<br/>"));
        QVERIFY(!html.contains("&lt;br"));
    }

    void markdownRendersLinks()
    {
        const QString html = MarkdownRenderer::render(
            "[OpenAI](https://openai.com) and https://example.com.\n\n"
            "| Site | Link |\n"
            "| --- | --- |\n"
            "| Docs | [Qt](https://doc.qt.io) |\n\n"
            "- [Item](https://example.org)\n");
        QVERIFY(html.contains("<a href=\"https://openai.com\">OpenAI</a>"));
        QVERIFY(html.contains("<a href=\"https://example.com\">https://example.com</a>"));
        QVERIFY(!html.contains("href=\"https://example.com.\""));
        QVERIFY(html.contains("<a href=\"https://doc.qt.io\">Qt</a>"));
        QVERIFY(html.contains("<a href=\"https://example.org\">Item</a>"));
    }

    void markdownKeepsInlineCodeLiteralAndSameSized()
    {
        const QString html = MarkdownRenderer::render("Use `namespace_tools` and `model_providers.<id>`.");
        QVERIFY(!html.contains("font-size:"));
        QVERIFY(html.contains(">namespace_tools</span>"));
        QVERIFY(html.contains(">model_providers.&lt;id&gt;</span>"));
        QVERIFY(!html.contains("<em>tools</em>"));
    }

    void markdownRepairsConservativeDoubleBacktickFence()
    {
        const QVariantList blocks = MarkdownRenderer::renderBlocks(
            "``toml\n[model_providers.openrouter]\nnamespace_tools = false\n``");
        QCOMPARE(blocks.size(), 1);
        QCOMPARE(blocks.first().toMap().value("type").toString(), QString("code"));
        QVERIFY(blocks.first().toMap().value("text").toString().contains("namespace_tools = false"));

        const QVariantList indented = MarkdownRenderer::renderBlocks(
            "- Provider config:\n\n"
            "  ``toml\n"
            "  [model_providers.openrouter]\n"
            "  namespace_tools = false\n"
            "  ``\n\n"
            "- Next item");
        QCOMPARE(indented.at(1).toMap().value("type").toString(), QString("code"));
        QVERIFY(indented.at(1).toMap().value("text").toString().contains("namespace_tools = false"));
    }

    void sseParserCombinesDataLines()
    {
        SseParser parser;
        QSignalSpy spy(&parser, &SseParser::eventReceived);
        parser.feed("event: test\ndata: {\"a\":1}\ndata: {\"b\":2}\n\n");
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QString("test"));
    }

    void networkErrorsPreferProviderRawMetadata()
    {
        const QByteArray body = R"({
            "error": {
                "message": "Provider returned error",
                "metadata": {
                    "raw": "upstream rate-limited"
                }
            }
        })";
        QCOMPARE(ApiClientProbe::networkErrorText(nullptr, body), QString("upstream rate-limited"));
    }

    void exportUsesOaiChatMessagesShape()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";
        ChatMessage assistantMessage;
        assistantMessage.id = "a1";
        assistantMessage.role = "assistant";
        assistantMessage.text = "world";
        const QJsonObject exported = ChatSerializer::exportConversation({user, assistantMessage}, "system");
        const QJsonArray messages = exported.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages.first().toObject().value("role").toString(), QString("system"));
        QCOMPARE(messages.last().toObject().value("content").toString(), QString("world"));
    }

    void currentOaiChatExportImportsTextAndAttachments()
    {
        const QByteArray fileBytes("hello attachment");
        const QString dataUrl = QStringLiteral("data:text/plain;base64,%1")
                                    .arg(QString::fromLatin1(fileBytes.toBase64()));
        QJsonObject filePart;
        filePart["url"] = dataUrl;
        filePart["name"] = "notes.txt";
        filePart["mime_type"] = "text/plain";
        QJsonArray userContent;
        userContent.append(QJsonObject{{"type", "text"}, {"text", "hello"}});
        userContent.append(QJsonObject{{"type", "file"}, {"file", filePart}});
        QJsonArray exportedMessages;
        exportedMessages.append(QJsonObject{{"role", "system"}, {"content", "be concise"}});
        exportedMessages.append(QJsonObject{{"role", "user"}, {"content", userContent}});
        exportedMessages.append(QJsonObject{{"role", "assistant"}, {"content", "world"}});
        const QJsonObject exported{{"messages", exportedMessages}};

        QList<ChatMessage> messages;
        QString systemPrompt;
        QString error;
        QVERIFY(ChatSerializer::importConversation(exported, &messages, &systemPrompt, &error));
        QCOMPARE(error, QString());
        QCOMPARE(systemPrompt, QString("be concise"));
        QCOMPARE(messages.size(), 2);
        QCOMPARE(messages.first().text, QString("hello"));
        QCOMPARE(messages.first().attachments.size(), 1);
        QCOMPARE(messages.first().attachments.first().fileName, QString("notes.txt"));
        QCOMPARE(messages.first().attachments.first().url.toString(), dataUrl);
    }

    void legacyOaiChatExportIsRejected()
    {
        const QJsonObject legacy{{"history", QJsonArray{QJsonArray{"hello", "world"}}}};
        QList<ChatMessage> messages;
        QString systemPrompt;
        QString error;
        QVERIFY(!ChatSerializer::importConversation(legacy, &messages, &systemPrompt, &error));
        QVERIFY(error.contains(QStringLiteral("current oai_chat export")));
        QVERIFY(messages.isEmpty());
    }

};

int main(int argc, char **argv)
{
    if (argc == 2 && QByteArray(argv[1]) == "--mcp-test-server") {
        std::string line;
        while (std::getline(std::cin,line)) {
            const auto msg = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
            if (msg.contains("id"))
                std::cout << fixtureMcpReply(msg).constData() << std::endl;
        }
        return 0;
    }
    QGuiApplication app(argc,argv);
    CoreTests test;
    return QTest::qExec(&test,argc,argv);
}
#include "test_core.moc"
