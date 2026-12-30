#include "ConnectorAuth.h"
#include "McpSession.h"
#include <QDesktopServices>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrlQuery>
#ifdef MYCHATTY_CONNECTOR_STORE
#include "MicrosoftTokenStore.h"
#endif
#ifdef MYCHATTY_CONNECTOR_OAUTH
#include <QOAuth2AuthorizationCodeFlow>
#include <QOAuthHttpServerReplyHandler>
#endif

namespace MyChatty {
namespace {
QUrl origin(QUrl url)
{
    return url.adjusted(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
}
bool isAtlassianSignIn(const QUrl &resource, const QUrl &issuer)
{
    return resource == QUrl("https://mcp.atlassian.com/v2/mcp")
        && origin(issuer) == QUrl("https://auth.atlassian.com");
}
QUrl metadataUrl(QUrl issuer, const QString &type)
{
    auto path = issuer.path();
    if (path.endsWith('/'))
        path.chop(1);
    issuer.setPath("/.well-known/" + type + path);
    issuer.setQuery(QString{});
    return issuer;
}
QString challengeValue(const QString &challenge, const QString &key)
{
    return QRegularExpression("\\b" + key + "=\"([^\"]+)\"").match(challenge).captured(1);
}
}

ConnectorAuth::ConnectorAuth(QObject *parent) : QObject(parent)
{
    m_timer.setSingleShot(true);
    connect(&m_timer,&QTimer::timeout,this,[this] { emit failed("Sign-in timed out."); });
    m_timer.start(300000);
}

QNetworkRequest ConnectorAuth::request(QUrl url)
{
    QNetworkRequest req(url);
    req.setTransferTimeout(30000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
    req.setRawHeader("Accept","application/json");
    return req;
}

void ConnectorAuth::fetch(QUrl url, Result result, QByteArray body, bool json)
{
    if (!McpSession::validEndpoint(url))
        return emit failed("Invalid authorization endpoint.");
    auto req = request(url);
    if (!body.isEmpty())
        req.setRawHeader("Content-Type", json ? "application/json" : "application/x-www-form-urlencoded");
    auto *r = body.isEmpty() ? m_network.get(req) : m_network.post(req,body);
    connect(r,&QNetworkReply::readyRead,this,[r] { if (r->bytesAvailable() > 1024*1024) r->abort(); });
    connect(r,&QNetworkReply::finished,this,[r,result=std::move(result)] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result(QJsonDocument::fromJson(r->readAll()).object(),status);
    });
}

void ConnectorAuth::oidc(QJsonObject config, QUrl destination)
{
    m_destination = destination;
    m_config = config;
    m_issuer = QUrl(config["issuer"].toString());
    m_client = config["clientId"].toString();
    if (m_client.isEmpty())
        return emit failed("The OIDC client ID is missing.");
    discover(true);
}

void ConnectorAuth::mcp(QUrl resource, QJsonObject config, QString challenge)
{
    m_isMcp = true;
    m_config = config;
    m_resource = resource;
    m_client = config["clientId"].toString();
    const auto scope = challengeValue(challenge,"scope");
    if (!config.contains("scope") && !scope.isEmpty())
        m_config.insert("scope",scope);
    m_issuer = QUrl(config["authorizationServer"].toString());
    if (!m_issuer.isEmpty())
        return discover(true);
    const QUrl hint(challengeValue(challenge,"resource_metadata"));
    if (!hint.isEmpty() && origin(hint) != origin(resource))
        return emit failed("Cross-origin resource metadata requires an explicit authorization server.");
    protectedResource(hint.isEmpty() ? metadataUrl(resource,"oauth-protected-resource") : hint,true);
}

void ConnectorAuth::protectedResource(QUrl metadata, bool fallback)
{
    fetch(metadata,[this,fallback](QJsonObject data,int status) {
        if (status == 404 && fallback && !m_resource.path().isEmpty())
            return protectedResource(metadataUrl(origin(m_resource),"oauth-protected-resource"),false);
        if (status == 200) {
            const QUrl resource(data["resource"].toString());
            if (!McpSession::validEndpoint(resource) || origin(resource) != origin(m_resource)
                || (resource.path() != m_resource.path() && !resource.isParentOf(m_resource)))
                return emit failed("MCP resource identity did not match the endpoint.");
            m_resource = resource;
            if (!m_config.contains("scope")) {
                QStringList scopes;
                for (const auto &value : data["scopes_supported"].toArray()) {
                    const auto scope = value.toString();
                    static const QRegularExpression token(R"(^[!#-\[\]-~]+\z)");
                    if (!token.match(scope).hasMatch())
                        return emit failed("Invalid OAuth scope in resource metadata.");
                    scopes.append(scope);
                }
                m_config.insert("scope",scopes.join(' '));
            }
            m_issuer = QUrl(data["authorization_servers"].toArray().at(0).toString());
        } else if (status == 404) {
            m_issuer = origin(m_resource);
        } else {
            return emit failed("Could not discover this server’s OAuth resource.");
        }
        // Only fetch public metadata automatically across these two known origins.
        // Registration and account access still require explicit confirmation.
        if (!isAtlassianSignIn(m_resource,m_issuer) && origin(m_issuer) != origin(m_resource)
            && McpSession::validEndpoint(m_issuer))
            return emit confirm("This connector uses a separate sign-in service. Check sign-in options at "
                                + m_issuer.toString() + "?");
        discover(false);
    });
}

void ConnectorAuth::discover(bool oidc)
{
    if (!McpSession::validEndpoint(m_issuer) || m_issuer.hasQuery())
        return emit failed("Enter a valid HTTPS issuer.");
    auto url = metadataUrl(m_issuer,"oauth-authorization-server");
    if (oidc) {
        url = m_issuer;
        auto path = url.path();
        if (!path.endsWith('/')) path += '/';
        url.setPath(path + ".well-known/openid-configuration");
    }
    fetch(url,[this,oidc](QJsonObject data,int status) {
        if (!oidc && status == 404)
            return discover(true);
        if (status != 200 || QUrl(data["issuer"].toString()) != m_issuer
            || !data["code_challenge_methods_supported"].toArray().contains("S256"))
            return emit failed("Issuer discovery failed or S256 PKCE is unavailable.");
        for (const auto &key : {"authorization_endpoint","token_endpoint"}) {
            const QUrl endpoint(data[key].toString());
            if (!McpSession::validEndpoint(endpoint) || origin(endpoint) != origin(m_issuer))
                return emit failed("Unsupported cross-origin OAuth endpoint.");
        }
        m_metadata = data;
#ifdef MYCHATTY_CONNECTOR_OAUTH
        if (m_isMcp && m_client.isEmpty()) {
            const auto saved = QJsonDocument::fromJson(MicrosoftTokenStore::read(registrationKey())).object();
            if (!saved["client"].toString().isEmpty() && saved["port"].toInt() > 0) {
                m_client = saved["client"].toString();
                m_config["callbackPort"] = saved["port"];
            }
        }
#endif
        refreshOrSignIn();
    });
}

QByteArray ConnectorAuth::registrationKey() const
{
    return "MyChatty/Registration/" + QCryptographicHash::hash(
        QJsonDocument(QJsonArray{m_resource.toString(),m_issuer.toString(),
                                  m_metadata.value("registration_endpoint")}).toJson(),
        QCryptographicHash::Sha256).toHex();
}

QByteArray ConnectorAuth::accountKey() const
{
    const auto scope = m_isMcp ? m_config["scope"].toString() : m_config["scopes"].toString("openid profile email");
    return "MyChatty/OAuth/" + QCryptographicHash::hash(
        QJsonDocument(QJsonArray{m_issuer.toString(),m_client,scope,m_resource.toString(),m_destination.toString(),
                                  m_metadata["token_endpoint"]}).toJson(),QCryptographicHash::Sha256).toHex();
}

void ConnectorAuth::promptSignIn()
{
    if (m_silent) return emit failed("Sign in again to reconnect.");
    if (!m_isMcp) return browser();
    if (isAtlassianSignIn(m_resource,m_issuer))
        return emit confirm("Sign in with Atlassian at auth.atlassian.com. Review access in your browser before approving. Permissions may include editing and deleting content.");
    emit confirm("Sign in at " + origin(m_issuer).toString() + " to connect to " + m_resource.toString() + "?");
}

void ConnectorAuth::resumeMcp(QUrl endpoint, const QJsonObject &binding)
{
    m_isMcp = m_silent = true;
    m_resource = QUrl(binding["resource"].toString());
    m_issuer = QUrl(binding["issuer"].toString());
    m_client = binding["client"].toString();
    m_config["scope"] = binding["scope"].toString();
    const QUrl token(binding["tokenEndpoint"].toString());
    if (!McpSession::validEndpoint(endpoint) || !McpSession::validEndpoint(m_resource)
        || origin(endpoint) != origin(m_resource)
        || (endpoint.path() != m_resource.path() && !m_resource.isParentOf(endpoint))
        || !McpSession::validEndpoint(m_issuer) || !McpSession::validEndpoint(token)
        || origin(token) != origin(m_issuer) || m_client.isEmpty())
        return emit failed("Saved sign-in settings changed. Connect again.");
    m_metadata["token_endpoint"] = binding["tokenEndpoint"];
    refreshOrSignIn();
}

void ConnectorAuth::completeRenewableGrant(Grant grant)
{
    if (!m_isMcp) {
        grant.renew = [issuer=m_issuer,dest=m_destination,config=m_config,
                       meta=m_metadata,client=m_client](ConnectorAuth *next) {
            next->m_silent = true;
            next->m_issuer = issuer;
            next->m_destination = dest;
            next->m_config = config;
            next->m_metadata = meta;
            next->m_client = client;
            next->refreshOrSignIn();
        };
        return emit authorized(grant);
    }
    const QJsonObject binding{{"resource",m_resource.toString()},{"issuer",m_issuer.toString()},
        {"client",m_client},{"scope",m_config["scope"].toString()},{"tokenEndpoint",m_metadata["token_endpoint"]}};
    grant.mcpBinding = binding;
    grant.renew = [resource=m_resource,binding](ConnectorAuth *next) { next->resumeMcp(resource,binding); };
    emit authorized(grant);
}

QByteArray ConnectorAuth::refreshBody(const QString &client, const QByteArray &refresh)
{
    // Qt's refresh serializer adds a bare client_secret for public clients
    // and leaves literal '+' characters in form values.
    return "grant_type=refresh_token&client_id=" + QUrl::toPercentEncoding(client)
        + "&refresh_token=" + refresh.toPercentEncoding();
}

void ConnectorAuth::refreshOrSignIn()
{
#ifdef MYCHATTY_CONNECTOR_OAUTH
    if (m_client.isEmpty()) return promptSignIn();
    const auto account = accountKey();
    const auto refresh = MicrosoftTokenStore::read(account);
    if (refresh.isEmpty()) return promptSignIn();
    auto body = refreshBody(m_client,refresh);
    if (m_isMcp)
        body += "&resource=" + QUrl::toPercentEncoding(m_resource.toString(QUrl::FullyEncoded));
    emit progress("Restoring sign-in…");
    fetch(QUrl(m_metadata["token_endpoint"].toString()),[this,account,refresh](QJsonObject data,int status) {
        const auto error = data.value("error").toString();
        if ((status == 400 || status == 401) && error == "invalid_grant") {
            // A concurrent renewal may already have rotated this credential.
            if (MicrosoftTokenStore::read(account) == refresh)
                MicrosoftTokenStore::remove(account);
            return promptSignIn();
        }
        // A public registration can also expire independently of the grant.
        // Replace it only after the user confirms an interactive sign-in.
        if (!m_silent && (status == 400 || status == 401)) {
            if (m_isMcp && error == "invalid_client" && m_config.value("clientId").toString().isEmpty()) {
                m_client.clear();
                m_config.remove("callbackPort");
            }
            return promptSignIn();
        }
        if (!status) return emit failed("Cannot reach the sign-in server. Try again when online.");
        if (status != 200 || !error.isEmpty()) {
            // Show only recognized error codes, never arbitrary server text or credentials.
            const auto code = QStringList{"invalid_client","invalid_request","invalid_scope","invalid_target",
                "unauthorized_client","unsupported_grant_type","temporarily_unavailable"}.contains(error)
                ? ", " + error : QString{};
            return emit failed(QString("Sign-in renewal failed (HTTP %1%2).").arg(status).arg(code));
        }
        const auto access = data["access_token"].toString();
        const auto lifetime = data["expires_in"].toInt(3600);
        if (access.isEmpty() || lifetime <= 0)
            return emit failed("The sign-in server returned an invalid access token.");
        const auto rotated = data["refresh_token"].toString().toUtf8();
        if (!rotated.isEmpty() && !MicrosoftTokenStore::write(account,rotated))
            return emit failed("Could not save renewed sign-in securely.");
        const auto id = m_isMcp ? QString{} : data.value("id_token").toString();
        if (!m_isMcp && id.isEmpty() && m_config.value("bearerTokenType") == "id_token")
            return promptSignIn();
        completeRenewableGrant({access,id,QDateTime::currentDateTimeUtc().addSecs(lifetime)});
    },body);
#else
    promptSignIn();
#endif
}

QString ConnectorAuth::signInDetails() const
{
    if (!m_isMcp || m_metadata.isEmpty()) return {};
    const auto scopes = m_config["scope"].toString();
    return "Connector: " + m_resource.toString() + "\nSign-in service: " + m_issuer.toString()
        + (m_client.isEmpty() ? "\nMyChatty will register this app if needed." : QString{})
        + "\nRequested permissions: " + (scopes.isEmpty() ? "Service defaults" : scopes);
}

void ConnectorAuth::proceed()
{
    if (m_metadata.isEmpty())
        discover(false);
    else
        browser();
}

void ConnectorAuth::browser()
{
#ifdef MYCHATTY_CONNECTOR_OAUTH
    // A public registration belongs to a resource/issuer pair. Reuse its
    // registered loopback port instead of creating a new client on every login.
    const auto registration = registrationKey();
    auto *handler = static_cast<QOAuthHttpServerReplyHandler *>(m_handler);
    if (m_silent) return emit failed("Sign in again to reconnect.");
    if (!handler) {
        int port = m_config["callbackPort"].toInt();
        const auto host = m_config["callbackHost"].toString("127.0.0.1");
        if ((host != "127.0.0.1" && host != "localhost") || port < 0 || port > 65535)
            return emit failed("Only loopback OAuth redirects are supported.");
        handler = new QOAuthHttpServerReplyHandler(QHostAddress::LocalHost,quint16(port),this);
        m_handler = handler;
        if (!handler->isListening())
            return emit failed("Cannot open the local sign-in callback.");
        handler->setCallbackHost(host);
        handler->setCallbackPath("/callback");
        handler->setCallbackText("Return to MyChatty to check your sign-in.");
        m_redirect = handler->callback();
    }
    if (m_client.isEmpty()) {
        QUrl reg(m_metadata["registration_endpoint"].toString());
        if (!McpSession::validEndpoint(reg) || origin(reg) != origin(m_issuer))
            return emit failed("This server requires a pre-registered OAuth client ID.");
        const QJsonObject payload{{"client_name","MyChatty"},{"redirect_uris",QJsonArray{m_redirect}},
            {"grant_types",QJsonArray{"authorization_code","refresh_token"}},
            {"response_types",QJsonArray{"code"}},{"token_endpoint_auth_method","none"}};
        return fetch(reg,[this,registration](QJsonObject response,int status) {
            if (!status)
                return emit failed("Could not reach the OAuth registration endpoint.");
            if (status/100 != 2)
                return emit failed(QString("OAuth client registration failed (HTTP %1).").arg(status));
            // Atlassian can include a secret even for auth method "none".
            // Never persist or send it. Reject ambiguous or confidential registrations.
            const auto method = response.value("token_endpoint_auth_method");
            if (method.isUndefined() ? !response.value("client_secret").toString().isEmpty()
                                     : method != "none")
                return emit failed("This service requires a client secret. MyChatty can only sign in without one.");
            m_client = response.value("client_id").toString();
            if (m_client.isEmpty())
                return emit failed("OAuth registration returned no client ID.");
            const QJsonObject saved{{"client",m_client},{"port",QUrl(m_redirect).port()}};
            if (!MicrosoftTokenStore::write(registration,QJsonDocument(saved).toJson()))
                return emit failed("Could not save the OAuth client registration.");
            browser();
        },QJsonDocument(payload).toJson(QJsonDocument::Compact),true);
    }
    auto *flow = new QOAuth2AuthorizationCodeFlow(m_client,QUrl(m_metadata["authorization_endpoint"].toString()),
                                                   QUrl(m_metadata["token_endpoint"].toString()),&m_network,this);
    if (handler) flow->setReplyHandler(handler);
    flow->setPkceMethod(QOAuth2AuthorizationCodeFlow::PkceMethod::S256);
    flow->setNetworkRequestModifier(this,[](QNetworkRequest &r,QAbstractOAuth::Stage) {
        r.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
        r.setTransferTimeout(30000);
    });
    if (m_isMcp) {
        flow->setModifyParametersFunction([resource=m_resource.toString(QUrl::FullyEncoded)](auto,auto *params) {
            params->insert("resource",resource);
        });
    }
    auto scope = m_isMcp ? m_config["scope"].toString() : m_config["scopes"].toString("openid profile email");
    QSet<QByteArray> scopes;
    for (const auto &s : scope.split(' ',Qt::SkipEmptyParts))
        scopes.insert(s.toUtf8());
    if (!m_isMcp)
        scopes.insert("openid");
    if (m_config["appendOfflineAccess"].toBool(false))
        scopes.insert("offline_access");
    flow->setRequestedScopeTokens(scopes);
    // Keep refresh tokens bound to one exact issuer, client, scope and resource.
    const auto account = accountKey();
    connect(flow,&QAbstractOAuth::authorizeWithBrowser,this,[this](QUrl url) {
        emit progress("Finish sign-in in your browser.");
        if (!QDesktopServices::openUrl(url))
            emit failed("Could not open your browser.");
    });
    connect(flow,&QAbstractOAuth::granted,this,[this,flow,account] {
        if (flow->token().isEmpty())
            return emit failed("The issuer returned no access token.");
        if (!flow->refreshToken().isEmpty() && !MicrosoftTokenStore::write(account,flow->refreshToken().toUtf8()))
            return emit failed("Could not save refresh credentials securely.");
        auto until = flow->expirationAt();
        if (!until.isValid()) until = QDateTime::currentDateTimeUtc().addSecs(3600);
        Grant grant{flow->token(),flow->idToken(),until};
        if (!flow->refreshToken().isEmpty()) return completeRenewableGrant(grant);
        emit authorized(grant);
    });
    connect(flow,&QAbstractOAuth::requestFailed,this,[this](auto error) {
        if (error == QAbstractOAuth::Error::NetworkError)
            return emit failed("Cannot reach the sign-in server. Try again later.");
        emit failed("Sign-in failed. Check client ID, redirect URI and scopes.");
    });
    flow->grant();
#else
    emit failed("Browser authorization requires a desktop build with Qt NetworkAuth.");
#endif
}

void ConnectorAuth::device(QUrl endpoint)
{
    m_destination = endpoint;
    m_issuer = origin(endpoint);
    fetch(metadataUrl(m_issuer,"oauth-authorization-server"),[this](QJsonObject meta,int status) {
        const QUrl device(meta["device_authorization_endpoint"].toString());
        const QUrl token(meta["token_endpoint"].toString());
        if (status != 200 || origin(device) != m_issuer || origin(token) != m_issuer)
            return emit failed("No device authorization endpoint. Enter the OIDC issuer and client ID.");
        m_metadata = meta;
        m_client = "mychatty";
#ifdef MYCHATTY_CONNECTOR_STORE
        const auto refresh = MicrosoftTokenStore::read(deviceKey());
        if (!refresh.isEmpty()) {
            return fetch(token,[this,refresh](QJsonObject data,int status) {
                if (status == 200) return deviceGrant(data);
                if ((status == 400 || status == 401) && data["error"] == "invalid_grant"
                    && MicrosoftTokenStore::read(deviceKey()) == refresh)
                    MicrosoftTokenStore::remove(deviceKey());
                emit failed("Device sign-in could not be renewed. Run bootstrap again.");
            },refreshBody(m_client,refresh));
        }
#endif
        if (m_silent) return emit failed("Run bootstrap to renew device sign-in.");
        fetch(device,[this](QJsonObject data,int code) {
            const QUrl verify(data["verification_uri"].toString());
            m_deviceCode = data["device_code"].toString();
            if (code != 200 || !McpSession::validEndpoint(verify) || origin(verify) != m_issuer || m_deviceCode.isEmpty()
                || data["user_code"].toString().isEmpty())
                return emit failed("Device authorization refused. Check the client registration.");
            emit progress("Visit " + verify.toString() + " and enter " + data["user_code"].toString());
            QDesktopServices::openUrl(verify);
            poll(qBound(1,data["interval"].toInt(5),30));
        },"client_id=" + m_client.toUtf8());
    });
}

QByteArray ConnectorAuth::deviceKey() const
{
    return "MyChatty/Device/" + QCryptographicHash::hash(
        QJsonDocument(QJsonArray{m_destination.toString(),m_metadata["token_endpoint"]}).toJson(),
        QCryptographicHash::Sha256).toHex();
}

void ConnectorAuth::deviceGrant(QJsonObject data)
{
    if (data["access_token"].toString().isEmpty()) return emit failed("Missing device access token.");
#ifdef MYCHATTY_CONNECTOR_STORE
    if (!data["refresh_token"].toString().isEmpty()
        && !MicrosoftTokenStore::write(deviceKey(),data["refresh_token"].toString().toUtf8()))
        return emit failed("Cannot save the device grant securely.");
#endif
    emit authorized({data["access_token"].toString(),{},
        QDateTime::currentDateTimeUtc().addSecs(data["expires_in"].toInt(3600))});
}

void ConnectorAuth::poll(int seconds)
{
    QTimer::singleShot(seconds*1000,this,[this,seconds] {
        fetch(QUrl(m_metadata["token_endpoint"].toString()),[this,seconds](QJsonObject data,int status) {
            if (data["error"] == "authorization_pending" || data["error"] == "slow_down")
                return poll(seconds + (data["error"] == "slow_down" ? 5 : 0));
            if (status != 200 || data["access_token"].toString().isEmpty())
                return emit failed("Device authorization failed.");
            deviceGrant(data);
        },"grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code&client_id=" + m_client.toUtf8()
             + "&device_code=" + QUrl::toPercentEncoding(m_deviceCode));
    });
}
}
