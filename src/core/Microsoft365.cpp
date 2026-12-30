#include "Microsoft365.h"
#include "MicrosoftGraph.h"
#include "ConnectorAuth.h"
#include "ConnectorContent.h"
#include "MicrosoftTokenStore.h"

#include <QDesktopServices>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QOAuth2AuthorizationCodeFlow>
#include <QOAuthHttpServerReplyHandler>
#include <QSettings>
#include <QUuid>

namespace MyChatty {
namespace {
QString normalizedId(const QString &input)
{
    const QUuid id(input.trimmed());
    return id.isNull() ? QString() : id.toString(QUuid::WithoutBraces);
}

void restrictRequest(QNetworkRequest &request)
{
    request.setTransferTimeout(30000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
}
}

Microsoft365::Microsoft365(QNetworkAccessManager *network)
    : m_network(network ? network : new QNetworkAccessManager(this))
{
    QSettings settings;
    m_tenant = normalizedId(settings.value("microsoft365/tenantId").toString());
    m_client = normalizedId(settings.value("microsoft365/clientId").toString());
    m_connected = !m_tenant.isEmpty() && !m_client.isEmpty()
        && settings.value("microsoft365/connected", false).toBool();
    m_consent = settings.value("microsoft365/scopes",MicrosoftGraph::scopes({})).toStringList();
    m_status = m_connected ? "Saved connection. Access is checked on first use." : "Not connected.";
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] { fail("Microsoft request timed out. Try again."); });
}

QByteArray Microsoft365::account() const
{
    return "MyChatty/Microsoft365/" + m_tenant.toUtf8() + "/" + m_client.toUtf8();
}

void Microsoft365::signIn(const QString &tenant, const QString &client)
{
    if (busy() || connected())
        return;
    if (normalizedId(tenant).isEmpty() || normalizedId(client).isEmpty()) {
        m_status = "Enter the directory and application IDs as GUIDs.";
        emit changed();
        return;
    }
    if (accessIssue && !(m_status = accessIssue(tenant, client)).isEmpty()) {
        emit changed();
        return;
    }
    m_tenant = normalizedId(tenant);
    m_client = normalizedId(client);
    if (!MicrosoftGraph::allowed("get_me",{},registration ? registration() : QJsonObject{})) {
        m_status = "Microsoft profile access is unavailable under this policy.";
        emit changed();
        return;
    }
    m_tool = "get_me";
    authorize(true);
}

void Microsoft365::checkConnection()
{
    if (!busy() && connected())
        execute("get_me", {}, {});
}

void Microsoft365::disconnectAccount()
{
    if (busy())
        return;
    if (!MicrosoftTokenStore::remove(account())) {
        m_status = "Could not remove the saved Microsoft sign-in. Please retry.";
    } else {
        m_token.clear();
        m_connected = false;
        QSettings().remove("microsoft365/connected");
        QSettings().remove("microsoft365/scopes");
        m_status = "Disconnected.";
    }
    emit changed();
}

void Microsoft365::execute(const QString &tool, const QJsonObject &args, Completion done)
{
    QString error;
    if (busy())
        error = "Another Microsoft request is in progress.";
    else if (!connected())
        error = "Connect Microsoft 365 in Settings first.";
    else if (MicrosoftGraph::requestUrl(tool, args).isEmpty())
        error = "Invalid Microsoft tool arguments.";
    else if (!MicrosoftGraph::allowed(tool,args,registration ? registration() : QJsonObject{}))
        error = "This action is outside the approved Microsoft permissions.";
    else
        error = restriction();
    if (!error.isEmpty()) {
        if (done)
            done({{"success", false}, {"error", error}});
        else {
            m_status = error;
            emit changed();
        }
        return;
    }
    m_tool = tool;
    m_args = args;
    m_done = std::move(done);
    if (m_token.isEmpty() || !m_expiration.isValid() || m_expiration <= QDateTime::currentDateTimeUtc().addSecs(90))
        authorize(false);
    else
        fetch();
}

void Microsoft365::authorize(bool interactive)
{
    const auto base = "https://login.microsoftonline.com/" + m_tenant + "/oauth2/v2.0/";
    m_requested = requestedScopes();
    if (m_requested.isEmpty())
        return fail("Unsupported Microsoft permission.");
    QStringList scopes;
    for (const auto &scope : m_requested)
        scopes.append(scope == "offline_access" ? scope : "https://graph.microsoft.com/" + scope);
    if (!interactive)
        return renewAccess(QUrl(base + "token"),scopes);

    auto *flow = new QOAuth2AuthorizationCodeFlow(m_client, QUrl(base + "authorize"),
                                                 QUrl(base + "token"), m_network, this);
    m_flow = flow;
    QSet<QByteArray> tokens;
    for (const auto &scope : scopes) tokens.insert(scope.toUtf8());
    flow->setRequestedScopeTokens(tokens);
    flow->setPkceMethod(QOAuth2AuthorizationCodeFlow::PkceMethod::S256);
    flow->setNetworkRequestModifier(this, [](QNetworkRequest &request, QAbstractOAuth::Stage) {
        restrictRequest(request);
    });
    connect(flow, &QAbstractOAuth::granted, this, [this,flow] {
        finishAuthorization(flow->token(),flow->refreshToken().toUtf8(),flow->expirationAt(),flow->grantedScopeTokens());
    });
    connect(flow, &QAbstractOAuth::requestFailed, this, [this](QAbstractOAuth::Error error) {
        if (error == QAbstractOAuth::Error::NetworkError)
            fail("Microsoft sign-in failed. Check your connection and try again.");
        else
            fail("Microsoft sign-in failed. Check the Entra app, localhost redirect and consent.");
    });
    m_timeout.start(300000);
    auto *handler = new QOAuthHttpServerReplyHandler(QHostAddress::LocalHost, 0, flow);
    if (!handler->isListening())
        return fail("Could not start the localhost sign-in callback.");
    handler->setCallbackHost("localhost");
    handler->setCallbackText("Return to MyChatty to check your Microsoft 365 connection.");
    flow->setReplyHandler(handler);
    connect(flow, &QAbstractOAuth::authorizeWithBrowser, this, [this](const QUrl &url) {
        if (!QDesktopServices::openUrl(url))
            fail("Could not open the system browser.");
    });
    m_status = "Finish signing in in your browser.";
    flow->grant();
    emit changed();
}

void Microsoft365::renewAccess(const QUrl &url, const QStringList &scopes)
{
    const auto refresh = MicrosoftTokenStore::read(account());
    if (refresh.isEmpty())
        return fail("Could not read the saved sign-in. Disconnect and reconnect in Settings.");
    auto request = ConnectorAuth::request(url);
    request.setRawHeader("Content-Type","application/x-www-form-urlencoded");
    const auto body = ConnectorAuth::refreshBody(m_client,refresh)
        + "&scope=" + QUrl::toPercentEncoding(scopes.join(' '));
    auto *reply = m_network->post(request,body);
    m_reply = reply;
    m_timeout.start(45000);
    connect(reply,&QNetworkReply::readyRead,this,[this,reply] {
        if (reply->bytesAvailable() > 1024*1024)
            fail("Microsoft sign-in response was too large.");
    });
    connect(reply,&QNetworkReply::finished,this,[this,reply,refresh] {
        reply->deleteLater();
        if (m_reply != reply) return;
        m_reply.clear();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto data = QJsonDocument::fromJson(reply->readAll()).object();
        const auto error = data.value("error").toString();
        if ((status == 400 || status == 401) && (error == "invalid_grant" || error == "interaction_required"))
            return fail("Microsoft needs a new sign-in. Disconnect and reconnect in Settings.");
        if (reply->error() || status != 200 || !error.isEmpty())
            return fail(status ? QString("Microsoft renewal failed (HTTP %1). Try again later.").arg(status)
                               : "Cannot reach Microsoft. Check your connection and try again.");
        const auto access = data.value("access_token").toString();
        const int lifetime = data.value("expires_in").toInt(3600);
        if (access.isEmpty() || lifetime <= 0)
            return fail("Microsoft returned an invalid access token.");
        QSet<QByteArray> granted;
        for (const auto &scope : data.value("scope").toString().split(' ',Qt::SkipEmptyParts))
            granted.insert(scope.toUtf8());
        const auto rotated = data.value("refresh_token").toString().toUtf8();
        finishAuthorization(access,rotated.isEmpty() ? refresh : rotated,
                            QDateTime::currentDateTimeUtc().addSecs(lifetime),granted);
    });
    m_status = "Renewing access…";
    emit changed();
}

void Microsoft365::finishAuthorization(const QString &access, const QByteArray &refresh,
                                       const QDateTime &expiration, const QSet<QByteArray> &granted)
{
    if (m_requested != requestedScopes() || !permitted())
        return fail("Microsoft policy changed. Review permissions before reconnecting.");
    for (const auto &scope : m_requested) {
        if (!granted.isEmpty() && scope != "offline_access" && !granted.contains(scope.toUtf8())
            && !granted.contains("https://graph.microsoft.com/" + scope.toUtf8()))
            return fail("Missing Microsoft permission: " + scope + ". Review consent and reconnect.");
    }
    if (access.isEmpty() || refresh.isEmpty() || !MicrosoftTokenStore::write(account(), refresh)) {
        fail("Could not save Microsoft access securely. Check offline_access and OS credential storage.");
        return;
    }
    m_token = access;
    m_expiration = expiration;
    if (m_flow) {
        m_flow->disconnect(this);
        m_flow->deleteLater();
        m_flow = nullptr;
    }
    QSettings settings;
    settings.setValue("microsoft365/tenantId", m_tenant);
    settings.setValue("microsoft365/clientId", m_client);
    m_consent = m_requested;
    settings.setValue("microsoft365/scopes",m_consent);
    settings.setValue("microsoft365/connected", true);
    m_connected = true;
    fetch();
}

QStringList Microsoft365::requestedScopes() const
{
    return MicrosoftGraph::scopes(registration ? registration() : QJsonObject{});
}

QString Microsoft365::restriction() const
{
    const auto issue = accessIssue ? accessIssue(m_tenant,m_client) : QString();
    if (!issue.isEmpty()) return issue;
    if (connected() && requestedScopes() != m_consent)
        return "Permissions changed. Disconnect, review and reconnect Microsoft 365.";
    return {};
}

bool Microsoft365::permitted() const
{
    return restriction().isEmpty() && MicrosoftGraph::allowed(m_tool,m_args,registration ? registration() : QJsonObject{});
}

void Microsoft365::fetch()
{
    if (!permitted())
        return fail("Microsoft access changed. Review the connection and permissions.");
    const auto op = MicrosoftGraph::request(m_tool,m_args);
    if (!op.url.isValid()) return fail("Invalid Graph request.");
    const bool checkDraft = !m_checkedDraft && (m_tool == "outlook_send_draft" ||
        m_tool == "outlook_delete_draft" || m_tool == "outlook_update_draft");
    const auto url = checkDraft ? MicrosoftGraph::requestUrl("outlook_read_message",
        {{"messageId",m_args.value("messageId")}}) : op.url;
    QNetworkRequest req(url);
    restrictRequest(req);
    req.setRawHeader("Authorization","Bearer " + m_token.toUtf8());
    req.setRawHeader("Accept",op.download ? "*/*" : "application/json");
    if (m_tool.startsWith("outlook_"))
        req.setRawHeader("Prefer","outlook.body-content-type=\"text\"");
    QNetworkReply *reply;
    if (checkDraft || op.method == "GET") {
        reply = m_network->get(req);
    } else {
        const auto data = op.body.isEmpty() ? QByteArray{} : QJsonDocument(op.body).toJson(QJsonDocument::Compact);
        if (!data.isEmpty()) req.setRawHeader("Content-Type","application/json");
        reply = m_network->sendCustomRequest(req,op.method,data);
    }
    monitor(reply,checkDraft,false);
    m_status = checkDraft ? "Checking the draft…" : "Microsoft Graph · " + m_tool;
    emit changed();
}

void Microsoft365::monitor(QNetworkReply *reply, bool checkDraft, bool redirected)
{
    m_reply = reply;
    m_timeout.start(45000);
    connect(reply,&QNetworkReply::readyRead,this,[this,reply] {
        if (reply->bytesAvailable() > ConnectorContent::MaxBytes)
            fail("Microsoft response exceeded 8 MiB.");
    });
    connect(reply,&QNetworkReply::finished,this,[this,reply,checkDraft,redirected] {
        reply->deleteLater();
        m_reply.clear();
        if (!permitted())
            return fail("Microsoft access changed while the request was in progress.");
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto op = MicrosoftGraph::request(m_tool,m_args);
        if (status == 401 && !redirected && !m_retried && (checkDraft || !MicrosoftGraph::writes(m_tool))) {
            m_retried = true;
            m_token.clear();
            authorize(false);
            return;
        }
        // Graph returns a pre-authorized download URL. Never forward a bearer,
        // follow an arbitrary redirect, or return the temporary URL as content.
        if (op.download && m_tool == "sharepoint_read_file" && !redirected && status == 302) {
            const auto url = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            if (url.scheme() != "https" || url.port(443) != 443 || !url.userInfo().isEmpty()
                || !(url.host().endsWith(".sharepoint.com") || url.host().endsWith(".1drv.com")
                     || url.host().endsWith(".onedrive.com")))
                return fail("Unsupported Microsoft download host.");
            QNetworkRequest download(url);
            restrictRequest(download);
            monitor(m_network->get(download),false,true);
            return;
        }
        if (reply->error() || status / 100 != 2) {
            if (status == 401) {
                m_token.clear();
                fail("Microsoft sign-in expired. Check your connection before retrying.");
            } else if (status == 403)
                fail("Microsoft denied access. Check Graph permissions and tenant policy.");
            else if (status == 429)
                fail("Microsoft is rate limiting requests. Try again later.");
            else if (MicrosoftGraph::writes(m_tool) && !checkDraft)
                fail("Could not confirm the change. Check Microsoft 365 before retrying.");
            else
                fail(status ? QString("Microsoft Graph request failed (HTTP %1).").arg(status)
                            : "Could not reach Microsoft Graph.");
            return;
        }
        const auto bytes = reply->readAll();
        if (bytes.size() > ConnectorContent::MaxBytes)
            return fail("Microsoft response exceeded 8 MiB.");
        if (op.download)
            return finish(ConnectorContent::extract(bytes,QString::fromLatin1(reply->rawHeader("Content-Type"))));
        const auto result = QJsonDocument::fromJson(bytes).object();
        if (checkDraft) {
            if (!MicrosoftGraph::draftMatches(m_tool,m_args,result))
                return fail("The draft is missing, changed, or has extra recipients or attachments. Review it again.");
            m_checkedDraft = true;
            return fetch();
        }
        finish(MicrosoftGraph::result(m_tool,result,m_args.value("limit").toInt(5)));
    });
}

void Microsoft365::resetOperation()
{
    m_timeout.stop();
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply.clear();
    }
    if (m_flow) {
        m_flow->disconnect(this);
        m_flow->deleteLater();
        m_flow = nullptr;
    }
    m_tool.clear();
    m_args = {};
    m_done = {};
    m_checkedDraft = false;
    m_retried = false;
}

void Microsoft365::cancel()
{
    if (busy()) {
        resetOperation();
        m_status = "Cancelled.";
        emit changed();
    }
}

void Microsoft365::fail(const QString &error)
{
    finish({{"success", false}, {"error", error}});
}

void Microsoft365::finish(const QJsonObject &result)
{
    if (!result.value("success").toBool())
        m_status = result.value("error").toString();
    else if (m_tool == "get_me")
        m_status = "Connected as " + result.value("displayName").toString();
    else
        m_status = "Connected.";
    auto done = std::move(m_done);
    resetOperation();
    emit changed();
    if (done)
        done(result);
}

} // namespace MyChatty
