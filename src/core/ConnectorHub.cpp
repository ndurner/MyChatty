#include "ConnectorHub.h"
#include "SettingsStore.h"
#include "MicrosoftGraph.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#ifdef MYCHATTY_CONNECTOR_STORE
#include "MicrosoftTokenStore.h"
#endif
#include <QFile>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>
#include <QUrlQuery>

namespace MyChatty {
namespace {
QByteArray storeKey()
{
    return QStandardPaths::isTestModeEnabled() ? "MyChatty/Test/Connectors/v1" : "MyChatty/Connectors/v1";
}
const int MaxBytes = 4 * 1024 * 1024;

QJsonObject readJson(QUrl file)
{
    QFile f(file.toLocalFile());
    if (!file.isLocalFile() || !f.open(QIODevice::ReadOnly) || f.size() > MaxBytes)
        return {};
    return QJsonDocument::fromJson(f.read(MaxBytes)).object();
}

QString baseOf(QJsonObject doc)
{
    const auto inf = doc["inference"].toObject();
    if (inf["provider"] == "anthropicAws") {
        const auto region = inf["region"].toString();
        if (region.contains(QRegularExpression("^[a-z]{2,}(-[a-z]+)+-[0-9]+$"))
            && inf["workspace"].toString().startsWith("wrkspc_"))
            return "https://aws-external-anthropic." + region + ".api.aws/v1";
    }
    if (inf["provider"] == "gateway") {
        QUrl url(inf["baseUrl"].toString(),QUrl::StrictMode);
        if (McpSession::validEndpoint(url) && !url.hasQuery())
            return url.toString();
    }
    return {};
}

qint64 expiry(QJsonObject doc)
{
    auto t = doc["expiresAt"].toInteger();
    return t < 100000000000LL ? t * 1000 : t;
}

QJsonObject catalog(QJsonObject doc)
{
    QJsonObject out;
    for (auto v : doc["mcp"].toObject()["managedServers"].toArray()) {
        auto s = v.toObject();
        out.insert(s["name"].toString(),s);
    }
    return out;
}

QString summaryOf(QJsonObject doc)
{
    return QString("%1 connectors · %2 marketplaces")
        .arg(catalog(doc).size()).arg(doc["plugins"].toObject()["marketplaces"].toArray().size());
}

QJsonObject identity(QJsonObject s)
{
    s.remove("toolPolicy");
    return s;
}

QString serverFingerprint(const QJsonObject &server)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(server).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
}

QString msIssue(QJsonObject s, QJsonObject doc)
{
    if (QUuid(s["tenantId"].toString()).isNull() || QUuid(s["clientId"].toString()).isNull())
        return "Microsoft connection requires tenant and client GUIDs.";
    if (doc["authentication"].toObject()["microsoftAuthBroker"] == "required"
        || s["azureCloud"].toString("global") != "global" || s.contains("sensitivityLabels")
        || s.contains("siteLimits") || s.contains("scopes") || s.contains("transport")
        || s.contains("command") || s.contains("url"))
        return "Unsupported Microsoft access restrictions or cloud.";
    if ((s.contains("scope") && !s.value("scope").isString()) || MicrosoftGraph::scopes(s).isEmpty())
        return "Invalid or unsupported Microsoft Graph scope.";
    if (!MicrosoftGraph::allowed("get_me",{},s))
        return "Managed policy restricts profile access.";
    return {};
}
}

QJsonObject ConnectorHub::parseBootstrap(QJsonObject doc, QString &error)
{
    error.clear();
    auto invalid = [&](QString why) { error = why; return QJsonObject{}; };
    if (doc.contains("$schemaVersion") && doc.value("$schemaVersion") != 1 && doc.value("$schemaVersion") != 2)
        return invalid("Unsupported bootstrap schema version.");
    if (doc.contains("managedMcpServers") || doc.contains("inferenceProvider")) {
        if (doc.contains("inference") || doc.contains("mcp") || doc["$schemaVersion"].toInt(1) != 1)
            return invalid("Ambiguous bootstrap format.");
        QJsonObject credential{{"kind",doc["inferenceCredentialKind"]},{"oidc",doc["inferenceGatewayOidc"]}};
        doc["inference"] = QJsonObject{{"provider",doc["inferenceProvider"]},{"baseUrl",doc["inferenceGatewayBaseUrl"]},
            {"credential",credential},{"region",doc["inferenceAnthropicAwsRegion"]},
            {"workspace",doc["inferenceAnthropicAwsWorkspaceId"]}};
        doc["mcp"] = QJsonObject{{"managedServers",doc.value("managedMcpServers").toArray()}};
        doc["plugins"] = QJsonObject{{"marketplaces",doc["pluginMarketplaces"]}};
        doc["authentication"] = QJsonObject{{"microsoftAuthBroker",doc["microsoftAuthBroker"]}};
        doc.remove("managedMcpServers");
        doc.remove("inferenceProvider");
        doc["$schemaVersion"] = 2;
    }
    const QJsonValue list = doc.value("mcp").toObject().value("managedServers");
    if (doc.value("$schemaVersion").toInt(2) != 2 || (!list.isUndefined() && !list.isArray())
        || (list.isUndefined() && !doc["inference"].isObject()) || list.toArray().size() > 512)
        return invalid("Expected a V1 or V2 bootstrap configuration.");
    QSet<QString> seen;
    for (auto v : list.toArray()) {
        auto s = v.toObject();
        const auto name = s["name"].toString();
        if (name.trimmed().isEmpty() || name.size() > 128 || seen.contains(name)
            || (s.contains("toolPolicy") && !s["toolPolicy"].isObject()))
            return invalid("Invalid or duplicate managed connector.");
        seen.insert(name);
    }
    if (!doc.contains("expiresAt"))
        doc["expiresAt"] = QDateTime::currentMSecsSinceEpoch() + 3600000;
    if (expiry(doc) <= 0)
        return invalid("Invalid bootstrap expiration.");
    return doc;
}

QJsonObject ConnectorHub::parseServers(QJsonObject input, QString &error)
{
    error.clear();
    QJsonObject result;
    auto servers = input["mcpServers"].toObject();
    if (servers.isEmpty() || servers.size() > 256)
        error = "Expected a non-empty mcpServers object (up to 256 entries).";
    for (auto it = servers.begin(); it != servers.end(); ++it) {
        auto s = it.value().toObject();
        s["name"] = it.key();
        s["transport"] = s.take("type").toString(s.contains("command") ? "stdio" : "http");
        if (s.contains("oauthClientId"))
            s["oauth"] = QJsonObject{{"clientId",s.take("oauthClientId")}};
        error = McpSession::validate(s);
        if (!error.isEmpty())
            break;
        result[it.key()] = s;
    }
    return error.isEmpty() ? result : QJsonObject{};
}

ConnectorHub::ConnectorHub(SettingsStore *settings, QObject *parent) : QObject(parent), m_settings(settings)
{
#ifdef MYCHATTY_CONNECTOR_STORE
    m_state = QJsonDocument::fromJson(MicrosoftTokenStore::read(storeKey())).object();
#endif
    if (m_state.value("useProvider").toBool() && !m_state.contains("selectionChecked")
        && !QCoreApplication::arguments().contains("--verify-qml-load")) {
        auto updated = m_state;
        selectMicrosoft(updated);
        save(updated);
    }
    if (settings)
        connect(settings,&SettingsStore::anthropicBaseUrlChanged,this,[this] {
            if (busy() && m_authServer.isEmpty()) cancel();
            emit changed();
        });
    m_expiry.setInterval(15000);
    connect(&m_expiry,&QTimer::timeout,this,&ConnectorHub::maintain);
    m_expiry.start();
    if (!QStandardPaths::isTestModeEnabled() && !QCoreApplication::arguments().contains("--verify-qml-load")) {
        for (const auto &name : m_state.value("remoteSessions").toObject().keys())
            m_restorePending.insert(name);
    }
    if (m_state.contains("doc") || !m_restorePending.isEmpty())
        QTimer::singleShot(0,this,&ConnectorHub::maintain);
}

bool ConnectorHub::save(QJsonObject state)
{
#ifdef MYCHATTY_CONNECTOR_STORE
    const auto bytes = QJsonDocument(state).toJson(QJsonDocument::Compact);
    if (bytes.size() > MaxBytes || !MicrosoftTokenStore::write(storeKey(),bytes)) {
        setStatus("Could not save the catalog securely. Check size and OS credential storage.");
        return false;
    }
#endif
    m_state = state;
    emit changed();
    return true;
}

QVariantMap ConnectorHub::source() const
{
    auto config = m_state["source"].toObject();
#ifdef Q_OS_WIN
    if (config.isEmpty()) {
        QSettings policy("HKEY_LOCAL_MACHINE\\Software\\Policies\\Claude",QSettings::NativeFormat);
        config = QJsonDocument::fromJson(policy.value("bootstrapOidc").toByteArray()).object();
        config["url"] = policy.value("bootstrapUrl").toString();
    }
#elif defined(Q_OS_MACOS)
    if (config.isEmpty()) {
        const auto domain = QStringLiteral("com.anthropic.claudefordesktop.plist");
        const auto user = QDir::home().dirName();
        for (const auto &path : QStringList{"/Library/Managed Preferences/" + user + "/" + domain,
                "/Library/Managed Preferences/" + domain, QDir::homePath() + "/Library/Preferences/" + domain}) {
            if (!QFile::exists(path)) continue;
            QSettings policy(path,QSettings::NativeFormat);
            const auto url = policy.value("bootstrapUrl").toString();
            if (url.isEmpty()) continue;
            const auto oidc = policy.value("bootstrapOidc");
            config = oidc.canConvert<QVariantMap>() ? QJsonObject::fromVariantMap(oidc.toMap())
                        : QJsonDocument::fromJson(oidc.toByteArray()).object();
            if (config.isEmpty()) {
                policy.beginGroup("bootstrapOidc");
                for (auto k : policy.childKeys()) config[k] = policy.value(k).toString();
            }
            config["url"] = url;
            break;
        }
    }
#endif
    QVariantMap fields;
    for (const auto &key : {"url","issuer","clientId","scopes"})
        fields.insert(key,config.value(key).toString());
    return fields;
}

bool ConnectorHub::expired() const
{
    return expiry(m_state["doc"].toObject()) <= QDateTime::currentMSecsSinceEpoch();
}

QString ConnectorHub::summary() const
{
    if (!m_state.contains("doc"))
        return {};
    return summaryOf(m_state["doc"].toObject()) + (expired() ? " · expired, refresh to use" :
        " · retrieved " + QDateTime::fromMSecsSinceEpoch(m_state["retrieved"].toInteger()).toString("yyyy-MM-dd hh:mm"));
}

void ConnectorHub::setStatus(QString message)
{
#ifndef MYCHATTY_CONNECTOR_STORE
    if (!message.isEmpty())
        message += " (Session only. Secure storage unavailable on this build.)";
#endif
    m_status = std::move(message);
    emit changed();
}

void ConnectorHub::cancel()
{
    m_background = false;
    if (m_fetch) {
        auto *reply = m_fetch.data();
        m_fetch.clear();
        reply->abort();
    }
    if (auto *auth = std::exchange(m_auth,nullptr))
        auth->deleteLater();
    m_grant = {};
    m_pending = {};
    m_preview.clear();
    m_confirmation.clear();
    if (!m_authServer.isEmpty())
        stopSession(std::exchange(m_authServer,{}));
    setStatus({});
}

void ConnectorHub::authorize(std::function<void(Grant)> done)
{
    auto *auth = new ConnectorAuth(this);
    m_auth = auth;
    connect(auth,&ConnectorAuth::progress,this,&ConnectorHub::setStatus);
    connect(auth,&ConnectorAuth::confirm,this,[this](QString text) {
        m_confirmation = text;
        emit changed();
    });
    connect(auth,&ConnectorAuth::failed,this,[this,auth](QString why) {
        if (auth != m_auth) return;
        const auto server = m_authServer;
        cancel();
        if (!server.isEmpty()) {
            m_connectionErrors.insert(server,why);
            return emit changed();
        }
        setStatus(why);
    });
    connect(auth,&ConnectorAuth::authorized,this,[this,auth,done=std::move(done)](Grant grant) {
        if (auth != m_auth) return;
        m_auth = nullptr;
        if (!m_authServer.isEmpty()) m_status.clear();
        m_authServer.clear();
        auth->deleteLater();
        done(grant);
        emit changed();
    });
    setStatus(m_authServer.isEmpty() ? "Checking authorization…" : "Preparing sign-in…");
}

void ConnectorHub::confirm()
{
    if (!m_auth || m_confirmation.isEmpty()) return;
    m_confirmation.clear();
    m_auth->proceed();
    emit changed();
}

void ConnectorHub::bootstrap(QString url, QString issuer, QString client, QString scope)
{
    cancel();
    QUrl endpoint(url.trimmed(),QUrl::StrictMode);
    if (!McpSession::validEndpoint(endpoint) || issuer.trimmed().isEmpty() != client.trimmed().isEmpty())
        return setStatus("Enter the bootstrap URL and either both OIDC fields or neither.");
    m_source = {{"url",endpoint.toString()}};
    if (!issuer.trimmed().isEmpty()) {
        m_source["issuer"] = issuer.trimmed();
        m_source["clientId"] = client.trimmed();
        m_source["scopes"] = scope.trimmed().isEmpty() ? "openid profile email" : scope.trimmed();
    }
    authorize([this](Grant grant) { fetch(grant); });
    if (m_source.contains("issuer"))
        m_auth->oidc(m_source,endpoint);
    else
        m_auth->device(endpoint);
}

void ConnectorHub::fetch(Grant grant)
{
    m_grant = grant;
    QUrl url(m_source["url"].toString());
    QUrlQuery query(url);
    query.removeAllQueryItems("format");
    query.addQueryItem("format","v2");
    url.setQuery(query);
    auto req = ConnectorAuth::request(url);
    req.setRawHeader("Authorization","Bearer " + grant.access.toUtf8());
    if (m_state["source"].toObject() == m_source
        && expiry(m_state["doc"].toObject()) > QDateTime::currentMSecsSinceEpoch() + 90000
        && !m_state["etag"].toString().isEmpty())
        req.setRawHeader("If-None-Match",m_state["etag"].toString().toLatin1());
    auto *reply = m_network.get(req);
    m_fetch = reply;
    setStatus("Fetching configuration…");
    connect(reply,&QNetworkReply::readyRead,this,[reply] { if (reply->bytesAvailable() > MaxBytes) reply->abort(); });
    connect(reply,&QNetworkReply::finished,this,[this,reply] {
        reply->deleteLater();
        if (reply != m_fetch) return;
        m_fetch.clear();
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 304 && !expired() && m_state["source"].toObject() == m_source) {
            m_etag = m_state["etag"].toString().toLatin1();
            return stage(m_state["doc"].toObject());
        }
        if (status != 200 || reply->error()) {
            m_grant = {};
            m_background = false;
            if ((status == 401 || status == 403) && m_state.value("source").toObject() == m_source) {
                auto state = m_state;
                auto doc = state["doc"].toObject();
                doc["expiresAt"] = 1;
                state["doc"] = doc;
                m_state = state;
                save(state);
                if (gateway() && m_settings->gatewaySignedIn()) m_settings->useGateway({},{});
                emit changed();
            }
            return setStatus(QString("Bootstrap failed (HTTP %1). Check access and URL.").arg(status));
        }
        m_etag = reply->rawHeader("ETag");
        stage(QJsonDocument::fromJson(reply->readAll()).object());
    });
}

void ConnectorHub::importBootstrap(QUrl file)
{
    cancel();
    m_source = {};
    m_etag.clear();
    stage(readJson(file));
}

void ConnectorHub::stage(QJsonObject doc)
{
    QString error;
    auto validated = parseBootstrap(doc,error);
    if (m_background && error.isEmpty()) return acceptUpdate(validated);
    m_background = false;
    m_pending = validated;
    if (!error.isEmpty()) {
        m_grant = {};
        return setStatus(error);
    }
    auto inf = m_pending["inference"].toObject();
    auto cred = inf["credential"].toObject();
    const auto base = baseOf(m_pending);
    m_preview = summaryOf(m_pending) + "\n" + inf["provider"].toString() + " · "
        + (base.isEmpty() ? "Catalog only" : base) + "\n" + cred["kind"].toString()
        + " " + cred["oidc"].toObject()["issuer"].toString() + inf["workspace"].toString();
    const auto oidc = cred["oidc"].toObject();
    if (!oidc.isEmpty())
        m_preview += "\nClient: " + oidc["clientId"].toString() + "\nScopes: " + oidc["scopes"].toString()
            + "\nBearer: " + oidc["bearerTokenType"].toString("id_token");
    if (expiry(m_pending) <= QDateTime::currentMSecsSinceEpoch())
        m_preview += "\nExpired snapshot. Refresh before using managed entries.";
    m_preview += "\n" + catalog(m_pending).keys().join(", ");
    setStatus("Review before applying. Applying the provider clears the previous API key.");
}

bool ConnectorHub::gateway() const
{
    const auto doc = m_state["doc"].toObject();
    const auto inf = doc["inference"].toObject();
    return m_settings && m_state["useProvider"].toBool() && inf["provider"] == "gateway"
        && inf["credential"].toObject()["kind"] == "interactive"
        && !baseOf(doc).isEmpty() && baseOf(doc) == m_settings->anthropicBaseUrl();
}

void ConnectorHub::selectMicrosoft(QJsonObject &state) const
{
    state["selectionChecked"] = true;
#ifdef MYCHATTY_MICROSOFT365
    if (state["microsoft"].toString().isEmpty()) {
        const auto available = catalog(state["doc"].toObject());
        QStringList compatible;
        for (auto it = available.begin(); it != available.end(); ++it) {
            const auto item = it.value().toObject();
            if (item["server"] == "microsoft365" && msIssue(item,state["doc"].toObject()).isEmpty())
                compatible.append(it.key());
        }
        if (compatible.size() == 1) {
            const auto name = compatible.first();
            const auto item = available[name].toObject();
            QSettings settings;
            const auto tenant = settings.value("microsoft365/tenantId").toString();
            const auto client = settings.value("microsoft365/clientId").toString();
            const bool same = QUuid(tenant) == QUuid(item["tenantId"].toString())
                && QUuid(client) == QUuid(item["clientId"].toString());
            if ((tenant.isEmpty() && client.isEmpty()) || same) {
                auto linked = state["linked"].toObject();
                linked[name] = identity(item);
                state["linked"] = linked;
                state["microsoft"] = name;
            }
        }
    }
#endif
}

void ConnectorHub::apply(bool provider)
{
    if (m_pending.isEmpty() || busy()) return;
    auto inf = m_pending["inference"].toObject();
    const auto base = baseOf(m_pending);
    if (provider && (!m_settings || base.isEmpty() || expiry(m_pending) <= QDateTime::currentMSecsSinceEpoch()))
        return setStatus("Cannot apply this provider. Import the catalog only or refresh first.");
    const auto names = catalog(m_pending).keys();
    for (const auto &name : names)
        if (m_state["manual"].toObject().contains(name))
            return setStatus("Remove or rename the custom connector first: " + name);
    auto state = m_state;
    state["doc"] = m_pending;
    state["source"] = m_source;
    state["etag"] = QString::fromLatin1(m_etag);
    state["retrieved"] = QDateTime::currentMSecsSinceEpoch();
    state["useProvider"] = provider;
    state.remove("reviewProvider");
    if (provider) selectMicrosoft(state);

    m_recheck = QDateTime::currentDateTimeUtc().addSecs(qBound(30, int(qMin(600LL,(expiry(m_pending) - QDateTime::currentMSecsSinceEpoch()) / 1000 - 60)),600));
    m_gatewayRenewal = m_recheck;
    const bool oldGateway = gateway();
    if (!save(state)) return;
    for (const auto &name : m_sessions.keys())
        if (state["linked"].toObject().contains(name))
            stopSession(name);
    m_expiry.start();
    if (oldGateway && m_settings->gatewaySignedIn())
        m_settings->useGateway({},{});
    m_pending = {};
    m_preview.clear();
    const auto grant = std::exchange(m_grant,{});
    if (!provider)
        return setStatus("Catalog saved. Choose which connectors to configure.");
    m_settings->useGateway({},{});
    m_settings->setAnthropicBaseUrl(base);
    m_settings->setAnthropicWorkspaceId(inf["workspace"].toString());
    m_settings->setAnthropicBearer(inf["credential"].toObject()["authScheme"] != "x-api-key");
    m_settings->save(false);
    emit changed();
    if (!gateway())
        return setStatus("Provider applied. Enter its API key and save to load models.");
    if (grant.valid() && sharedSignIn())
        setGateway(grant);
    else
        setStatus("Gateway applied. Sign in to load models.");
}

void ConnectorHub::signIn()
{
    if (!gateway() || busy()) return;
    if (expired()) return setStatus("Bootstrap expired. Refresh the configuration.");
    auto oidc = m_state["doc"].toObject()["inference"].toObject()["credential"].toObject()["oidc"].toObject();
    if (oidc.isEmpty())
        return setStatus("Run bootstrap again to renew device sign-in.");
    authorize([this](Grant grant) { setGateway(grant); });
    m_auth->oidc(oidc,sharedSignIn() ? QUrl(m_state["source"].toObject()["url"].toString())
                                     : QUrl(m_settings->anthropicBaseUrl()));
}

void ConnectorHub::setGateway(Grant grant)
{
    if (!gateway() || expired()) return;
    auto doc = m_state["doc"].toObject();
    auto oidc = doc["inference"].toObject()["credential"].toObject()["oidc"].toObject();
    auto token = oidc.isEmpty() || oidc["bearerTokenType"] == "access_token" ? grant.access : grant.id;
    if (token.isEmpty() || !grant.valid()) return setStatus("Required gateway token missing. Sign in again.");
    const auto until = qMin(grant.until,QDateTime::fromMSecsSinceEpoch(expiry(doc)));
    m_gatewayRenewal = until.addSecs(-60);
    m_settings->useGateway(token,until);
    QTimer::singleShot(int(qBound(1LL,QDateTime::currentDateTimeUtc().msecsTo(until)+100,2147483647LL)),
                       this,[this] { emit changed(); if (m_settings) emit m_settings->anthropicKeyChanged(); });
    setStatus("Gateway signed in. Save or refresh to discover models.");
}

QString ConnectorHub::configuration() const
{
    const auto doc = m_pending.isEmpty() ? m_state["doc"].toObject() : m_pending;
    if (doc.isEmpty()) return {};
    // Project the document onto a short allowlist. Secrets can occur inside
    // helper arguments, headers, URLs and arbitrary plugin-specific fields.
    QJsonObject view{{"schemaVersion",doc.value("$schemaVersion").toInt(2)},
        {"expiresAt",QDateTime::fromMSecsSinceEpoch(expiry(doc)).toUTC().toString(Qt::ISODate)},
        {"provider",doc["inference"].toObject()["provider"]},{"baseUrl",baseOf(doc)},
        {"authentication",doc["inference"].toObject()["credential"].toObject()["kind"]}};
    QJsonArray servers, marketplaces;
    const auto list = catalog(doc);
    for (auto v : list) {
        const auto s = v.toObject();
        QJsonObject row;
        for (auto k : {"name","server","transport","tenantId","clientId","scope","toolPolicy"})
            if (s.contains(k)) row[k] = s[k];
        if (s.contains("url")) row["host"] = QUrl(s["url"].toString()).host();
        servers.append(row);
    }
    for (auto v : doc["plugins"].toObject()["marketplaces"].toArray())
        marketplaces.append(v.toObject().value("expectedName").toString("Unnamed marketplace"));
    view["servers"] = servers;
    view["marketplaces"] = marketplaces;
    return QString::fromUtf8(QJsonDocument(view).toJson());
}

QJsonObject ConnectorHub::microsoftEntry() const
{
    if (microsoftName().isEmpty()) return {};
    return entry(microsoftName());
}

QString ConnectorHub::microsoftAccess() const
{
    const auto problem = microsoftName().isEmpty() ? QString{} : issue(microsoftName());
    if (!problem.isEmpty()) return problem;
    const auto registration = microsoftEntry();
    if (!microsoftName().isEmpty() && identity(registration) != m_state["linked"].toObject()[microsoftName()].toObject())
        return "Registration changed. Review it under Connectors and reconnect.";
    auto scopes = MicrosoftGraph::scopes(registration);
    return "Requested permissions · " + scopes.join(", ") + "\nReads follow chat approvals. Changes always ask. "
        "Results are shared with the selected model and saved in this chat.";
}

bool ConnectorHub::sharedSignIn() const
{
    const auto source = m_state["source"].toObject();
    const auto doc = m_state["doc"].toObject();
    const auto oidc = doc["inference"].toObject()["credential"].toObject()["oidc"].toObject();
    auto origin = [](QUrl url) { return url.adjusted(QUrl::RemovePath | QUrl::RemoveQuery); };
    return origin(QUrl(baseOf(doc))) == origin(QUrl(source["url"].toString()))
        && oidc["issuer"] == source["issuer"] && oidc["clientId"] == source["clientId"]
        && oidc["scopes"] == source["scopes"];
}

// Only resume previously connected remote OAuth sessions. Startup must
// never launch a process or browser, replay a tool call or run inference.
void ConnectorHub::maintain()
{
    const auto now = QDateTime::currentDateTimeUtc();
    if (expired()) {
        for (const auto &name : m_sessions.keys())
            if (m_sessions.value(name) != m_call && m_state["linked"].toObject().contains(name))
                stopSession(name);
        if (gateway() && m_settings->gatewaySignedIn()) m_settings->useGateway({},{});
        if (m_state.contains("doc")) emit changed();
    }
    for (auto name : m_serverGrants.keys()) {
        const auto &grant = m_serverGrants.value(name);
        if (grant.until <= now.addSecs(60) && grant.renew && !m_renewing.contains(name))
            renewServer(name);
    }
    if (busy() || !m_pending.isEmpty() || m_call
        || QStandardPaths::isTestModeEnabled() || QCoreApplication::arguments().contains("--verify-qml-load"))
        return;
    restoreSessions();
    if (!m_state.contains("doc")) return;
    const bool needGateway = gateway() && m_settings->anthropicKey().isEmpty()
        && (!m_gatewayRenewal.isValid() || now >= m_gatewayRenewal);
    const auto source = m_state["source"].toObject();
    if (!source.isEmpty() && (now >= m_recheck || !m_recheck.isValid() || (needGateway && sharedSignIn()))) {
        m_recheck = now.addSecs(120);
        if (needGateway) m_gatewayRenewal = now.addSecs(120);
        refreshManaged();
    } else if (needGateway && !expired() && !sharedSignIn()) {
        const auto oidc = m_state["doc"].toObject()["inference"].toObject()["credential"].toObject()["oidc"].toObject();
        if (oidc.isEmpty()) return;
        m_gatewayRenewal = now.addSecs(120);
        m_background = true;
        authorize([this](Grant grant) {
            m_background = false;
            if (gateway() && m_settings->anthropicKey().isEmpty()) setGateway(grant);
        });
        m_auth->silent();
        m_auth->oidc(oidc,QUrl(m_settings->anthropicBaseUrl()));
    }
}

void ConnectorHub::refreshManaged()
{
    m_source = m_state["source"].toObject();
    const QUrl endpoint(m_source["url"].toString());
    if (!McpSession::validEndpoint(endpoint)) return;
    m_background = true;
    authorize([this](Grant grant) { fetch(grant); });
    m_auth->silent();
    if (m_source.contains("issuer")) m_auth->oidc(m_source,endpoint);
    else m_auth->device(endpoint);
}

void ConnectorHub::acceptUpdate(QJsonObject doc)
{
    m_background = false;
    const auto previous = m_state["doc"].toObject();
    const auto grant = std::exchange(m_grant,{});
    const bool changedProvider = m_state["useProvider"].toBool() && doc["inference"] != previous["inference"];
    auto state = m_state;
    state["doc"] = doc;
    state["etag"] = QString::fromLatin1(m_etag);
    state["retrieved"] = QDateTime::currentMSecsSinceEpoch();
    const bool attention = changedProvider || state.value("reviewProvider").toBool();
    const bool previousGateway = gateway();
    if (attention) {
        state["reviewProvider"] = true;
        state["useProvider"] = false;
    }
    // Never implicitly activate new URLs, commands, OAuth clients or scopes.
    // Unchanged sessions may continue. Changed sessions require a fresh connection.
    const auto fresh = catalog(doc);
    for (const auto &name : m_sessions.keys()) {
        if (state["linked"].toObject().contains(name) && entry(name) != fresh[name].toObject()) {
            if (m_sessions.value(name) != m_call)
                stopSession(name);
        }
    }
    if (attention && previousGateway && m_settings->gatewaySignedIn()) m_settings->useGateway({},{});
    if (!save(state)) {
        // A disk error must not roll back an access restriction in this process.
        m_state = state;
        emit changed();
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    const auto remaining = expiry(doc) - now.toMSecsSinceEpoch();
    m_recheck = now.addSecs(qBound(30,int(qMin(600LL,remaining/1000 - 60)),600));
    if (!attention) restoreSessions();
    if (attention) {
        m_pending = doc;
        m_preview = "Provider or sign-in settings changed. Review the configuration before applying it.\n" + baseOf(doc);
        return setStatus("The managed provider needs review.");
    }
    if (gateway() && m_settings->anthropicKey().isEmpty() && !expired()) {
        if (sharedSignIn()) return setGateway(grant);
        if (!m_settings->gatewaySignedIn()) m_gatewayRenewal = {};
    }
    setStatus("Managed configuration refreshed.");
}

QJsonObject ConnectorHub::entry(QString name) const
{
    const auto manual = m_state["manual"].toObject();
    return manual.contains(name) ? manual[name].toObject() : catalog(m_state["doc"].toObject())[name].toObject();
}

QString ConnectorHub::issue(QString name) const
{
    const auto s = entry(name);
    if (s.isEmpty()) return "Removed from catalog. Remove this connection.";
    if (!m_state["manual"].toObject().contains(name) && expired())
        return "Refresh the expired catalog.";
    if (s["server"] == "microsoft365") {
#ifdef MYCHATTY_MICROSOFT365
        return msIssue(s,m_state["doc"].toObject());
#else
        return "Microsoft 365 is unavailable on this build.";
#endif
    }
    if (s.contains("server")) return "This built-in connector is not supported.";
    return McpSession::validate(s);
}

QString ConnectorHub::microsoftName() const
{
    return m_state["microsoft"].toString();
}

QVariantMap ConnectorHub::registration() const
{
    const auto selected = m_state["linked"].toObject()[microsoftName()].toObject();
    return {{"tenant",selected["tenantId"].toString()},{"client",selected["clientId"].toString()}};
}

QString ConnectorHub::microsoftIssue(const QString &tenant, const QString &client) const
{
    const auto name = microsoftName();
    if (name.isEmpty()) return {};
    const auto s = entry(name);
    if (s["server"] != "microsoft365" || m_state["linked"].toObject()[name].toObject() != identity(s)
        || QUuid(s["tenantId"].toString()) != QUuid(tenant) || QUuid(s["clientId"].toString()) != QUuid(client))
        return "Review the managed Microsoft registration and reconnect.";
    return issue(name);
}

QVariantList ConnectorHub::rows() const
{
    QVariantList result, available;
    const auto linked = m_state["linked"].toObject();
    const auto manual = m_state["manual"].toObject();
    QStringList names = linked.keys() + manual.keys() + catalog(m_state["doc"].toObject()).keys();
    names.removeDuplicates();
    for (const auto &name : names) {
        const auto s = entry(name);
        const auto problem = issue(name);
        const auto *session = m_sessions.value(name);
        const bool active = session || m_renewing.contains(name);
        const auto remembered = m_state.value("remoteSessions").toObject().value(name).toObject();
        const bool reconnect = !remembered.isEmpty() && remembered["server"] == serverFingerprint(s);
        const bool changed = linked.contains(name) && linked[name].toObject() != identity(s);
        const bool configured = manual.contains(name) || linked.contains(name);
        QString label = manual.contains(name) ? "Custom" : configured ? "Managed" : "Available";
        if (s["transport"] != "http")
            label += " · " + s["transport"].toString(s["server"].toString());
        if (!problem.isEmpty()) label += " · " + problem;
        else if (changed) label += " · Configuration changed";
        else if (session && name != m_authServer)
            label += session->ready() ? QString(" · Connected · %1 tools").arg(session->tools().size()) : " · Connecting…";
        else if (!session && active) label += " · Reconnecting…";
        else if (name == microsoftName()) label += " · See Microsoft 365 below";
        (configured ? result : available).append(QVariantMap{
            {"name",name},{"label",label},{"configured",configured},{"active",active},
            {"reconnect",reconnect},
            {"connectionError",m_connectionErrors.value(name)},
            {"remote",s["transport"] == "http" && !s.contains("server")},
            {"canAdd",problem.isEmpty() && (!configured || changed)},
            {"canStart",problem.isEmpty() && !changed && configured && !s.contains("server") && !active}});
    }
    return result + available;
}

QString ConnectorHub::details(QString name) const
{
    const auto s = entry(name);
    QString text = name + "\n";
    if (s["transport"] == "stdio") {
        text += "Local program runs with your user permissions. Only start trusted commands.\n"
            + s["command"].toString() + "\nArguments: "
            + QString::fromUtf8(QJsonDocument(s["args"].toArray()).toJson(QJsonDocument::Compact))
            + "\nEnvironment names: " + s["env"].toObject().keys().join(", ");
    } else if (s["server"] == "microsoft365") {
        text += "Tenant: " + s["tenantId"].toString() + "\nClient: " + s["clientId"].toString()
            + "\nPermissions: " + MicrosoftGraph::scopes(s).join(", ");
    } else {
        text += s["url"].toString();
        const auto auth = s["oauth"].toObject();
        if (!auth.isEmpty()) text += "\nOAuth: " + auth["authorizationServer"].toString() + " " + auth["scope"].toString();
        if (s.contains("headers")) text += "\nHeaders: " + s["headers"].toObject().keys().join(", ");
    }
    if (auto *session = m_sessions.value(name)) {
        for (auto alias : session->tools().keys())
            text += "\n• " + session->original(alias);
    }
    return text;
}

void ConnectorHub::configure(QString name)
{
    if (busy() || !issue(name).isEmpty() || m_state["manual"].toObject().contains(name)) return;
    const auto s = entry(name);
    auto state = m_state;
    auto linked = state["linked"].toObject();
    if (s["server"] == "microsoft365") {
        linked.remove(microsoftName());
        state["microsoft"] = name;
    } else if (name == microsoftName()) {
        state.remove("microsoft");
    }
    linked[name] = identity(s);
    state["linked"] = linked;
    if (!save(state)) return;
    if (s["server"] == "microsoft365") {
        setStatus("Registration selected. Connect in Microsoft 365 below.");
    } else {
        setStatus("Configured. Use Connect to discover tools.");
    }
}

void ConnectorHub::remove(QString name)
{
    if (busy()) return;
    stopSession(name);
    auto state = m_state;
    for (auto key : {"manual","linked","remoteSessions"}) {
        auto list = state[key].toObject();
        list.remove(name);
        state[key] = list;
    }
    if (microsoftName() == name)
        state.remove("microsoft");
    if (save(state)) setStatus("Removed from configured connectors.");
}

void ConnectorHub::merge(QJsonObject input)
{
    QString error;
    const auto incoming = parseServers(input,error);
    if (!error.isEmpty()) return setStatus(error);
    auto state = m_state;
    auto manual = state["manual"].toObject();
    for (auto i = incoming.begin(); i != incoming.end(); ++i) {
        if (!entry(i.key()).isEmpty() || state["linked"].toObject().contains(i.key()))
            return setStatus("Name already in use: " + i.key());
        manual.insert(i.key(),i.value());
    }
    state["manual"] = manual;
    if (save(state))
        setStatus(QString("Added %1 servers. Review before connecting.").arg(incoming.size()));
}

void ConnectorHub::add(QString name, QString url, QString client)
{
    QJsonObject s{{"type","http"},{"url",url.trimmed()}};
    if (!client.trimmed().isEmpty()) s["oauthClientId"] = client.trimmed();
    merge({{"mcpServers",QJsonObject{{name.trimmed(),s}}}});
}

void ConnectorHub::importServers(QUrl file)
{
    merge(readJson(file));
}

void ConnectorHub::exportServers(QUrl file)
{
    auto servers = m_state["manual"].toObject();
    int skipped = 0;
    for (const auto &name : m_state["linked"].toObject().keys()) {
        const auto s = entry(name);
        if (!issue(name).isEmpty() || s.contains("server") || s.contains("toolPolicy")
            || identity(s) != m_state["linked"].toObject()[name].toObject()) {
            ++skipped;
            continue;
        }
        servers[name] = s;
    }
    QJsonObject out;
    for (auto it = servers.begin(); it != servers.end(); ++it) {
        const auto s = it.value().toObject();
        if (s.contains("headers") || s.contains("env") || s.contains("toolPolicy")
            || QUrl(s["url"].toString()).hasQuery()) {
            ++skipped;
            continue;
        }
        QJsonObject portable{{"type",s["transport"]}};
        for (auto key : {"command","args","url"})
            if (s.contains(key)) portable[key] = s[key];
        if (s["oauth"].toObject().contains("clientId"))
            portable["oauthClientId"] = s["oauth"].toObject()["clientId"];
        out[it.key()] = portable;
    }
    if (out.isEmpty()) return setStatus("No portable servers to export. Built-ins and restricted entries are excluded.");
    QSaveFile f(file.toLocalFile());
    auto data = QJsonDocument(QJsonObject{{"mcpServers",out}}).toJson();
    if (!file.isLocalFile() || !f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit())
        return setStatus("Could not export MCP file.");
    setStatus(QString("Exported %1 servers. Skipped %2 nonportable or restricted entries.").arg(out.size()).arg(skipped));
}

void ConnectorHub::start(QString name)
{
    if (busy() || m_sessions.contains(name) || m_renewing.contains(name)) return;
    m_restorePending.remove(name);
    m_restartPending.remove(name);
    m_restarted.remove(name);
    openSession(name,false);
}

void ConnectorHub::rememberSession(const QString &name)
{
    const auto server = entry(name);
    const auto binding = m_serverGrants.value(name).mcpBinding;
    if (server["transport"] != "http" || binding.isEmpty()
        || QUrl(server["url"].toString()).scheme() != "https") return;
    auto sessions = m_state.value("remoteSessions").toObject();
    const QJsonObject record{{"server",serverFingerprint(server)},{"binding",binding}};
    if (sessions.value(name) == record) return;
    sessions[name] = record;
    auto state = m_state;
    state["remoteSessions"] = sessions;
    save(state);
}

void ConnectorHub::restoreSessions()
{
    for (const auto &name : m_restorePending.values()) {
        const bool custom = m_state.value("manual").toObject().contains(name);
        if (!custom && expired()) continue; // Wait for catalog revalidation.
        m_restorePending.remove(name);
        const auto server = entry(name);
        const auto saved = m_state.value("remoteSessions").toObject().value(name).toObject();
        const auto binding = saved["binding"].toObject();
        const QUrl endpoint(server["url"].toString());
        if (m_sessions.contains(name) || m_renewing.contains(name) || !issue(name).isEmpty()
            || server.contains("server") || server["transport"] != "http" || endpoint.scheme() != "https"
            || server["oauth"] == false || saved["server"] != serverFingerprint(server) || binding.isEmpty()
            || (!custom && m_state.value("linked").toObject().value(name) != identity(server)))
            continue;
        m_serverGrants[name].renew = [endpoint,binding](ConnectorAuth *auth) {
            auth->resumeMcp(endpoint,binding);
        };
        renewServer(name);
    }
}

void ConnectorHub::openSession(QString name, bool restart)
{
    if (m_sessions.contains(name) || !issue(name).isEmpty()) return;
    const auto s = entry(name);
    if (s.contains("server") || (!m_state["manual"].toObject().contains(name)
        && m_state["linked"].toObject()[name].toObject() != identity(s))) return;
    auto *session = new McpSession(s,this);
    m_sessions.insert(name,session);
    connect(session,&McpSession::initialized,this,[this,name] {
        rememberSession(name);
        emit changed();
    });
    connect(session,&McpSession::sessionLost,this,[this,name] { scheduleRestart(name); });
    connect(session,&McpSession::failed,this,[this,name](QString why) {
        if (m_restartPending.contains(name)) {
            auto *failed = m_sessions.take(name);
            failed->deleteLater();
            return setStatus(name + " lost its session. Reconnecting once…");
        }
        stopSession(name);
        m_connectionErrors.insert(name,why);
        emit changed();
    });
    connect(session,&McpSession::authenticationRequired,this,[this,name,restart](QString challenge) {
        if (restart) {
            stopSession(name);
            return setStatus(name + " needs a new sign-in.");
        }
        authenticateServer(name,challenge);
    });
    m_connectionErrors.remove(name);
    if (restart) emit changed();
    else setStatus({});
    session->start(m_serverGrants.value(name).access);
}

// Only restart a live session. Never replay a tools/call after an ambiguous failure.
void ConnectorHub::scheduleRestart(QString name)
{
    const auto now = QDateTime::currentDateTimeUtc();
    if (m_restarted.value(name).addSecs(60) > now || m_renewing.contains(name)) return;
    const auto previous = entry(name);
    m_restarted[name] = now;
    m_restartPending.insert(name);
    QTimer::singleShot(1500,this,[this,name,previous] {
        if (!m_restartPending.remove(name)) return;
        if (previous != entry(name) || !issue(name).isEmpty()) {
            stopSession(name);
            return;
        }
        if (m_serverGrants.contains(name)) {
            if (m_serverGrants.value(name).renew) return renewServer(name);
            if (!m_serverGrants.value(name).valid()) {
                stopSession(name);
                return setStatus(name + " needs a new sign-in.");
            }
        }
        openSession(name,true);
    });
}

void ConnectorHub::renewServer(QString name)
{
    auto renew = m_serverGrants.value(name).renew;
    if (!renew || m_renewing.contains(name)) return;
    auto *auth = new ConnectorAuth(this);
    m_renewing[name] = auth;
    const auto previous = entry(name);
    connect(auth,&ConnectorAuth::failed,this,[this,name,auth](QString why) {
        if (m_renewing.value(name) != auth) return;
        auth->deleteLater();
        m_renewing.remove(name);
        m_serverGrants.remove(name);
        if (!m_call || m_sessions.value(name) != m_call) stopSession(name);
        m_connectionErrors.insert(name,why);
        emit changed();
    });
    connect(auth,&ConnectorAuth::authorized,this,[this,name,auth,previous](Grant grant) {
        if (m_renewing.value(name) != auth) return;
        auth->deleteLater();
        m_renewing.remove(name);
        if (!grant.valid() || !issue(name).isEmpty() || entry(name) != previous)
            return stopSession(name);
        m_serverGrants[name] = grant;
        if (auto *session = m_sessions.value(name)) session->renew(grant.access);
        else openSession(name,true);
    });
    emit changed();
    if (m_renewing.value(name) == auth) renew(auth);
}

void ConnectorHub::authenticateServer(QString name, QString challenge)
{
    const auto s = entry(name);
    if (busy() || !issue(name).isEmpty() || s["oauth"] == false) {
        stopSession(name);
        return setStatus("OAuth unavailable or busy. Check the configuration and retry.");
    }
    m_authServer = name;
    authorize([this,name](Grant grant) {
        auto *session = m_sessions.value(name);
        if (session && grant.valid() && issue(name).isEmpty()) {
            m_serverGrants[name] = grant;
            session->start(grant.access);
        } else
            stopSession(name);
    });
    m_auth->mcp(QUrl(s["url"].toString()),s["oauth"].toObject(),challenge);
}

void ConnectorHub::disconnectServer(QString name)
{
    stopSession(name);
    auto sessions = m_state.value("remoteSessions").toObject();
    if (!sessions.contains(name)) return;
    sessions.remove(name);
    auto state = m_state;
    state["remoteSessions"] = sessions;
    save(state);
}

void ConnectorHub::stopSession(QString name)
{
    m_restorePending.remove(name);
    m_connectionErrors.remove(name);
    m_restartPending.remove(name);
    m_serverGrants.remove(name);
    auto auth = m_renewing.take(name);
    if (auth) auth->deleteLater();
    if (auto *session = m_sessions.take(name)) {
        session->disconnect(this);
        session->cancel();
        session->deleteLater();
        emit changed();
    } else if (auth) emit changed();
}

QList<QJsonObject> ConnectorHub::tools() const
{
    QList<QJsonObject> result;
    for (auto it = m_sessions.begin(); it != m_sessions.end(); ++it)
        if (it.value()->ready() && issue(it.key()).isEmpty())
            result.append(it.value()->tools().values());
    return result;
}

ConnectorHub::ToolApproval ConnectorHub::toolApproval(const QString &alias) const
{
    for (auto it = m_sessions.begin(); it != m_sessions.end(); ++it) {
        auto *session = it.value();
        if (!session->ready() || !session->tools().contains(alias)) continue;
        const bool managed = m_state["linked"].toObject().contains(it.key())
            && !m_state["manual"].toObject().contains(it.key());
        if (!issue(it.key()).isEmpty()) break;
        return {it.key() + " / " + session->original(alias), session->approval(alias,managed), session};
    }
    return {alias};
}

void ConnectorHub::execute(const QString &alias, const QJsonObject &args, McpSession::Completion done)
{
    for (auto it = m_sessions.begin(); it != m_sessions.end(); ++it) {
        auto *session = it.value();
        if (session->ready() && session->tools().contains(alias) && issue(it.key()).isEmpty()) {
            m_call = session;
            const auto previous = entry(it.key());
            return session->call(alias,args,[this,name=it.key(),previous,done=std::move(done)](QJsonObject result) {
                m_call.clear();
                if (entry(name) != previous) {
                    stopSession(name);
                    return done({{"success",false},{"error","Server configuration changed during this call. Verify the outcome before retrying."}});
                }
                if (!issue(name).isEmpty())
                    return done({{"success",false},{"error","Managed access expired. Refresh the catalog."}});
                done(result);
            });
        }
    }
    done({{"success",false},{"error","MCP tool no longer available."}});
}

void ConnectorHub::cancelCall()
{
    if (m_call) {
        stopSession(m_sessions.key(m_call.data()));
        m_call.clear();
    }
}
}

