#include "SettingsStore.h"

#include "AnthropicAPI.h"

#include <QJsonDocument>
#include <QNetworkReply>
#include <QUrlQuery>
#include <QSettings>

namespace MyChatty {

static const QString defaultMessagesUrl = QStringLiteral("https://aws-external-anthropic.eu-central-1.api.aws/v1");

SettingsStore::SettingsStore(QObject *parent)
    : QObject(parent)
{
    reload();
}

QString SettingsStore::openAIKey() const
{
    return m_openAIKey;
}

QString SettingsStore::openRouterKey() const
{
    return m_openRouterKey;
}

QString SettingsStore::nvidiaKey() const
{
    return m_nvidiaKey;
}

QString SettingsStore::exaKey() const
{
    return m_exaKey;
}

QString SettingsStore::openRouterPdfEngine() const
{
    return m_openRouterPdfEngine;
}

QString SettingsStore::customInstructions() const
{
    return m_customInstructions;
}

bool SettingsStore::webSearchEnabled() const
{
    return m_webSearchEnabled;
}

bool SettingsStore::exaSearchEnabled() const
{
    return m_exaSearchEnabled;
}

bool SettingsStore::javaScriptUseEnabled() const
{
    return m_javaScriptUseEnabled;
}

bool SettingsStore::webBrowserEnabled() const
{
    return m_webBrowserEnabled;
}

bool SettingsStore::pageScreenshotsEnabled() const
{
    return m_pageScreenshotsEnabled;
}

void SettingsStore::setOpenAIKey(const QString &value)
{
    if (m_openAIKey == value) {
        return;
    }
    m_openAIKey = value;
    emit openAIKeyChanged();
}

void SettingsStore::setOpenRouterKey(const QString &value)
{
    if (m_openRouterKey == value) {
        return;
    }
    m_openRouterKey = value;
    emit openRouterKeyChanged();
}

void SettingsStore::setNvidiaKey(const QString &value)
{
    if (m_nvidiaKey == value) {
        return;
    }
    m_nvidiaKey = value;
    emit nvidiaKeyChanged();
}

void SettingsStore::setExaKey(const QString &value)
{
    if (m_exaKey == value) {
        return;
    }
    m_exaKey = value;
    emit exaKeyChanged();
}

void SettingsStore::setOpenRouterPdfEngine(const QString &value)
{
    const QString normalized = value == QStringLiteral("native") ? value : QStringLiteral("cloudflare-ai");
    if (m_openRouterPdfEngine == normalized) {
        return;
    }
    m_openRouterPdfEngine = normalized;
    emit openRouterPdfEngineChanged();
}

void SettingsStore::setCustomInstructions(const QString &value)
{
    if (m_customInstructions == value) {
        return;
    }
    m_customInstructions = value;
    emit customInstructionsChanged();
}

void SettingsStore::setWebSearchEnabled(bool value)
{
    if (m_webSearchEnabled == value) {
        return;
    }
    m_webSearchEnabled = value;
    emit webSearchEnabledChanged();
}

void SettingsStore::setExaSearchEnabled(bool value)
{
    if (m_exaSearchEnabled == value) {
        return;
    }
    m_exaSearchEnabled = value;
    emit exaSearchEnabledChanged();
}

void SettingsStore::setJavaScriptUseEnabled(bool value)
{
    if (m_javaScriptUseEnabled == value) {
        return;
    }
    m_javaScriptUseEnabled = value;
    emit javaScriptUseEnabledChanged();
}

void SettingsStore::setWebBrowserEnabled(bool value)
{
    if (m_webBrowserEnabled == value) {
        return;
    }
    m_webBrowserEnabled = value;
    emit webBrowserEnabledChanged();
}

void SettingsStore::setPageScreenshotsEnabled(bool value)
{
    if (m_pageScreenshotsEnabled == value) {
        return;
    }
    m_pageScreenshotsEnabled = value;
    emit pageScreenshotsEnabledChanged();
}

void SettingsStore::setAnthropicBaseUrl(const QString &value)
{
    if (m_anthropicBaseUrl == value)
        return;
    // A changed endpoint must never inherit the previous endpoint’s key.
    m_anthropicKey.clear();
    m_gatewayToken.clear();
    m_anthropicBaseUrl = value;
    emit anthropicKeyChanged();
    if (!m_anthropicWorkspaceId.isEmpty()) {
        m_anthropicWorkspaceId.clear();
        emit anthropicWorkspaceIdChanged();
    }
    clearAnthropicModels();
    emit anthropicBaseUrlChanged();
}

void SettingsStore::useGateway(QString token, QDateTime expiry)
{
    setAnthropicKey({});
    setAnthropicBearer(true);
    m_gatewayToken = std::move(token);
    m_gatewayExpiry = expiry;
    emit anthropicKeyChanged();
}

void SettingsStore::setAnthropicKey(const QString &value)
{
    if (m_anthropicKey == value)
        return;
    m_gatewayToken.clear();
    m_anthropicKey = value;
    clearAnthropicModels();
    emit anthropicKeyChanged();
}

void SettingsStore::setAnthropicWorkspaceId(const QString &value)
{
    if (m_anthropicWorkspaceId == value)
        return;
    m_anthropicWorkspaceId = value;
    clearAnthropicModels();
    emit anthropicWorkspaceIdChanged();
}

bool SettingsStore::anthropicWorkspaceRequired() const
{
    const auto host = QUrl(m_anthropicBaseUrl.trimmed()).host();
    return host.startsWith("aws-external-anthropic.") && host.endsWith(".api.aws");
}

void SettingsStore::setAnthropicBearer(bool value)
{
    if (m_anthropicBearer == value)
        return;
    m_gatewayToken.clear();
    m_anthropicBearer = value;
    emit anthropicKeyChanged();
    clearAnthropicModels();
    emit anthropicBearerChanged();
}

void SettingsStore::clearAnthropicModels()
{
    if (m_discovery) {
        m_discovery->deleteLater();
        m_discovery = nullptr;
    }
    m_saveDiscoveredModels = false;
    m_discoveryStatus.clear();
    m_anthropicModels = {};
    emit discoveryChanged();
    emit anthropicModelsChanged();
}

QNetworkAccessManager *SettingsStore::createDiscoveryNetwork()
{
    return new QNetworkAccessManager(this);
}

void SettingsStore::discoverAnthropicModels()
{
    if (discovering())
        return;
    if (anthropicWorkspaceRequired() && m_anthropicWorkspaceId.trimmed().isEmpty()) {
        m_discoveryStatus = "Enter the workspace ID from Claude Platform on AWS.";
        m_saveDiscoveredModels = false;
        emit discoveryChanged();
        emit discoveryFinished(false);
        return;
    }
    m_pages = {};
    m_modelIds.clear();
    m_cursors.clear();
    m_discovery = createDiscoveryNetwork();
    m_discoveryStatus = "Fetching models…";
    emit discoveryChanged();
    fetchAnthropicPage({});
}

void SettingsStore::fetchAnthropicPage(const QString &cursor)
{
    ChatRequest request;
    request.anthropicBaseUrl = m_anthropicBaseUrl;
    request.anthropicWorkspaceId = m_anthropicWorkspaceId;
    request.anthropicBearer = m_anthropicBearer;
    request.apiKey = inferenceKey();
    auto req = AnthropicAPI::networkRequest(request, true);
    if (!req.url().isValid() || request.apiKey.trimmed().isEmpty()) {
        m_discoveryStatus = "Check the base URL, API key and optional workspace ID.";
        m_discovery->deleteLater();
        m_discovery = nullptr;
        m_saveDiscoveredModels = false;
        emit discoveryChanged();
        emit discoveryFinished(false);
        return;
    }
    if (!cursor.isEmpty()) {
        QUrl url = req.url();
        QUrlQuery query;
        query.addQueryItem("after_id", cursor);
        url.setQuery(query);
        req.setUrl(url);
    }
    req.setTransferTimeout(30000);
    auto *reply = m_discovery->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->manager() != m_discovery)
            return;
        bool success = false;
        const auto page = reply->isReadable() ? QJsonDocument::fromJson(reply->readAll()).object() : QJsonObject{};
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!status && reply->error() != QNetworkReply::NoError) {
            m_discoveryStatus = QStringLiteral("Could not load models. %1").arg(reply->errorString());
        } else if (reply->error() != QNetworkReply::NoError || status != 200 || !page.value("data").isArray()) {
            m_discoveryStatus = page.value("error").toObject().value("message").toString(
                QStringLiteral("Could not load models (HTTP %1). Check the connection settings.")
                    .arg(status));
        } else {
            for (const auto &value : page.value("data").toArray()) {
                const auto row = value.toObject();
                const QString id = row.value("id").toString().trimmed();
                if (!id.isEmpty() && !m_modelIds.contains(id)) {
                    m_modelIds.insert(id);
                    m_pages.append(QJsonObject{{"id", id}, {"display_name", row.value("display_name")},
                                                {"max_tokens", row.value("max_tokens")},
                                                {"capabilities", row.value("capabilities")}});
                }
            }
            if (page.value("has_more").toBool()) {
                const QString next = page.value("last_id").toString();
                if (!next.isEmpty() && !m_cursors.contains(next) && m_cursors.size() < 100) {
                    m_cursors.insert(next);
                    fetchAnthropicPage(next);
                    return;
                }
                m_discoveryStatus = "Invalid model pagination. Previous list retained.";
            } else if (m_pages.isEmpty()) {
                m_discoveryStatus = "No models returned. Check your workspace and access.";
            } else {
                success = true;
                m_anthropicModels = m_pages;
                if (m_saveDiscoveredModels)
                    QSettings().setValue("anthropicModels", QJsonDocument(m_anthropicModels).toJson(QJsonDocument::Compact));
                m_discoveryStatus.clear();
                emit anthropicModelsChanged();
            }
        }
        m_discovery->deleteLater();
        m_discovery = nullptr;
        m_saveDiscoveredModels = false;
        emit discoveryChanged();
        emit discoveryFinished(success);
    });
}

void SettingsStore::save(bool loadModels)
{
    QSettings settings;
    settings.setValue("anthropicBaseUrl", m_anthropicBaseUrl);
    settings.setValue("anthropicKey", m_anthropicKey);
    settings.setValue("anthropicWorkspaceId", m_anthropicWorkspaceId.trimmed());
    settings.setValue("anthropicBearer", m_anthropicBearer);
    settings.setValue("anthropicModels", QJsonDocument(m_anthropicModels).toJson(QJsonDocument::Compact));
    settings.setValue("openAIKey", m_openAIKey);
    settings.setValue("openRouterKey", m_openRouterKey);
    settings.setValue("nvidiaKey", m_nvidiaKey);
    settings.setValue("exaKey", m_exaKey);
    settings.setValue("openRouterPdfEngine", m_openRouterPdfEngine);
    settings.setValue("customInstructions", m_customInstructions);
    settings.setValue("webSearchEnabled", m_webSearchEnabled);
    settings.setValue("exaSearchEnabled", m_exaSearchEnabled);
    settings.setValue("javaScriptUseEnabled", m_javaScriptUseEnabled);
    settings.setValue("webBrowserEnabled", m_webBrowserEnabled);
    settings.setValue("pageScreenshotsEnabled", m_pageScreenshotsEnabled);
    if (loadModels && !discovering() && m_anthropicModels.isEmpty() && !inferenceKey().trimmed().isEmpty()) {
        m_saveDiscoveredModels = true;
        discoverAnthropicModels();
    }
}

void SettingsStore::reload()
{
    QSettings settings;
    clearAnthropicModels();
    m_gatewayToken.clear();
    m_anthropicKey = settings.value("anthropicKey", QString()).toString();
    m_anthropicWorkspaceId = settings.value("anthropicWorkspaceId").toString();
    m_anthropicBaseUrl = settings.value("anthropicBaseUrl").toString();
    // Legacy settings had no authentication-mode field. Preserve a deliberately
    // selected direct endpoint even before the user supplies its new key.
    if (m_anthropicKey.trimmed().isEmpty() && m_anthropicWorkspaceId.trimmed().isEmpty()
        && (m_anthropicBaseUrl.isEmpty() || (m_anthropicBaseUrl == "https://api.anthropic.com/v1"
                                            && !settings.contains("anthropicBearer")))) {
        m_anthropicBaseUrl = defaultMessagesUrl;
        m_anthropicBearer = true;
    } else {
        if (m_anthropicBaseUrl.isEmpty())
            m_anthropicBaseUrl = ChatRequest{}.anthropicBaseUrl;
        m_anthropicBearer = settings.value("anthropicBearer", anthropicWorkspaceRequired()).toBool();
    }
    m_anthropicModels = QJsonDocument::fromJson(settings.value("anthropicModels").toByteArray()).array();
    m_openAIKey = settings.value("openAIKey").toString();
    m_openRouterKey = settings.value("openRouterKey").toString();
    m_nvidiaKey = settings.value("nvidiaKey").toString();
    m_exaKey = settings.value("exaKey").toString();
    m_openRouterPdfEngine = settings.value("openRouterPdfEngine", QStringLiteral("cloudflare-ai")).toString();
    if (m_openRouterPdfEngine != QStringLiteral("native")) {
        m_openRouterPdfEngine = QStringLiteral("cloudflare-ai");
    }
    m_customInstructions = settings.value("customInstructions").toString();
    m_webSearchEnabled = settings.value("webSearchEnabled", true).toBool();
    m_exaSearchEnabled = settings.value("exaSearchEnabled", false).toBool();
    m_javaScriptUseEnabled = settings.value("javaScriptUseEnabled", false).toBool();
    m_webBrowserEnabled = settings.value("webBrowserEnabled", false).toBool();
    m_pageScreenshotsEnabled = settings.value("pageScreenshotsEnabled", false).toBool();
    emit anthropicBaseUrlChanged();
    emit anthropicWorkspaceIdChanged();
    emit anthropicKeyChanged();
    emit anthropicBearerChanged();
    emit anthropicModelsChanged();
    emit openAIKeyChanged();
    emit openRouterKeyChanged();
    emit nvidiaKeyChanged();
    emit exaKeyChanged();
    emit openRouterPdfEngineChanged();
    emit customInstructionsChanged();
    emit webSearchEnabledChanged();
    emit exaSearchEnabledChanged();
    emit javaScriptUseEnabledChanged();
    emit webBrowserEnabledChanged();
    emit pageScreenshotsEnabledChanged();
}

} // namespace MyChatty
