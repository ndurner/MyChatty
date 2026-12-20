#pragma once

#include <QObject>
#include <QJsonArray>
#include <QPointer>
#include <QSet>

class QNetworkAccessManager;

namespace MyChatty {

class SettingsStore : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString anthropicBaseUrl READ anthropicBaseUrl WRITE setAnthropicBaseUrl NOTIFY anthropicBaseUrlChanged)
    Q_PROPERTY(QString anthropicKey READ anthropicKey WRITE setAnthropicKey NOTIFY anthropicKeyChanged)
    Q_PROPERTY(QString anthropicWorkspaceId READ anthropicWorkspaceId WRITE setAnthropicWorkspaceId NOTIFY anthropicWorkspaceIdChanged)
    Q_PROPERTY(bool anthropicBearer READ anthropicBearer WRITE setAnthropicBearer NOTIFY anthropicBearerChanged)
    Q_PROPERTY(int anthropicModelCount READ anthropicModelCount NOTIFY anthropicModelsChanged)
    Q_PROPERTY(bool anthropicWorkspaceRequired READ anthropicWorkspaceRequired NOTIFY anthropicBaseUrlChanged)
    Q_PROPERTY(QString discoveryStatus READ discoveryStatus NOTIFY discoveryChanged)
    Q_PROPERTY(bool discovering READ discovering NOTIFY discoveryChanged)
    Q_PROPERTY(QString openAIKey READ openAIKey WRITE setOpenAIKey NOTIFY openAIKeyChanged)
    Q_PROPERTY(QString openRouterKey READ openRouterKey WRITE setOpenRouterKey NOTIFY openRouterKeyChanged)
    Q_PROPERTY(QString nvidiaKey READ nvidiaKey WRITE setNvidiaKey NOTIFY nvidiaKeyChanged)
    Q_PROPERTY(QString exaKey READ exaKey WRITE setExaKey NOTIFY exaKeyChanged)
    Q_PROPERTY(QString openRouterPdfEngine READ openRouterPdfEngine WRITE setOpenRouterPdfEngine NOTIFY openRouterPdfEngineChanged)
    Q_PROPERTY(QString customInstructions READ customInstructions WRITE setCustomInstructions NOTIFY customInstructionsChanged)
    Q_PROPERTY(bool webSearchEnabled READ webSearchEnabled WRITE setWebSearchEnabled NOTIFY webSearchEnabledChanged)
    Q_PROPERTY(bool exaSearchEnabled READ exaSearchEnabled WRITE setExaSearchEnabled NOTIFY exaSearchEnabledChanged)
    Q_PROPERTY(bool javaScriptUseEnabled READ javaScriptUseEnabled WRITE setJavaScriptUseEnabled NOTIFY javaScriptUseEnabledChanged)
    Q_PROPERTY(bool webBrowserEnabled READ webBrowserEnabled WRITE setWebBrowserEnabled NOTIFY webBrowserEnabledChanged)
    Q_PROPERTY(bool webBrowserAlwaysApproved READ webBrowserAlwaysApproved WRITE setWebBrowserAlwaysApproved NOTIFY webBrowserAlwaysApprovedChanged)
    Q_PROPERTY(bool pageScreenshotsEnabled READ pageScreenshotsEnabled WRITE setPageScreenshotsEnabled NOTIFY pageScreenshotsEnabledChanged)
public:
    explicit SettingsStore(QObject *parent = nullptr);

    QString anthropicBaseUrl() const { return m_anthropicBaseUrl; }
    void setAnthropicBaseUrl(const QString &value);
    QString anthropicKey() const { return m_anthropicKey; }
    void setAnthropicKey(const QString &value);
    QString anthropicWorkspaceId() const { return m_anthropicWorkspaceId; }
    void setAnthropicWorkspaceId(const QString &value);
    bool anthropicBearer() const { return m_anthropicBearer; }
    void setAnthropicBearer(bool value);
    bool defaultAnthropicSafeguards() const { return m_defaultAnthropicSafeguards; }
    bool anthropicWorkspaceRequired() const;
    int anthropicModelCount() const { return m_anthropicModels.size(); }
    QString discoveryStatus() const { return m_discoveryStatus; }
    bool discovering() const { return !m_discovery.isNull(); }
    QJsonArray anthropicModels() const { return m_anthropicModels; }
    Q_INVOKABLE void discoverAnthropicModels();

    QString openAIKey() const;
    QString openRouterKey() const;
    QString nvidiaKey() const;
    QString exaKey() const;
    QString openRouterPdfEngine() const;
    QString customInstructions() const;
    bool webSearchEnabled() const;
    bool exaSearchEnabled() const;
    bool javaScriptUseEnabled() const;
    bool webBrowserEnabled() const;
    bool webBrowserAlwaysApproved() const;
    bool pageScreenshotsEnabled() const;

    void setOpenAIKey(const QString &value);
    void setOpenRouterKey(const QString &value);
    void setNvidiaKey(const QString &value);
    void setExaKey(const QString &value);
    void setOpenRouterPdfEngine(const QString &value);
    void setCustomInstructions(const QString &value);
    void setWebSearchEnabled(bool value);
    void setExaSearchEnabled(bool value);
    void setJavaScriptUseEnabled(bool value);
    void setWebBrowserEnabled(bool value);
    void setWebBrowserAlwaysApproved(bool value);
    void setPageScreenshotsEnabled(bool value);

    Q_INVOKABLE void save(bool loadModels = false);
    Q_INVOKABLE void reload();

signals:
    void anthropicBaseUrlChanged();
    void anthropicKeyChanged();
    void anthropicWorkspaceIdChanged();
    void anthropicBearerChanged();
    void discoveryFinished(bool success);
    void discoveryChanged();
    void anthropicModelsChanged();
    void openAIKeyChanged();
    void openRouterKeyChanged();
    void nvidiaKeyChanged();
    void exaKeyChanged();
    void openRouterPdfEngineChanged();
    void customInstructionsChanged();
    void webSearchEnabledChanged();
    void exaSearchEnabledChanged();
    void javaScriptUseEnabledChanged();
    void webBrowserEnabledChanged();
    void webBrowserAlwaysApprovedChanged();
    void pageScreenshotsEnabledChanged();

protected:
    virtual QNetworkAccessManager *createDiscoveryNetwork();

private:
    QString m_anthropicBaseUrl;
    QString m_anthropicKey = QString();
    QString m_anthropicWorkspaceId = QString();
    bool m_anthropicBearer = false;
    bool m_defaultAnthropicSafeguards = false;
    void clearAnthropicModels();
    void fetchAnthropicPage(const QString &cursor);
    QPointer<QNetworkAccessManager> m_discovery;
    bool m_saveDiscoveredModels = false;
    QString m_discoveryStatus;
    QJsonArray m_anthropicModels;
    QJsonArray m_pages;
    QSet<QString> m_cursors;
    QSet<QString> m_modelIds;

    QString m_openAIKey;
    QString m_openRouterKey;
    QString m_nvidiaKey;
    QString m_exaKey;
    QString m_openRouterPdfEngine = QStringLiteral("cloudflare-ai");
    QString m_customInstructions;
    bool m_webSearchEnabled = true;
    bool m_exaSearchEnabled = false;
    bool m_javaScriptUseEnabled = false;
    bool m_webBrowserEnabled = false;
    bool m_webBrowserAlwaysApproved = false;
    bool m_pageScreenshotsEnabled = false;
};

} // namespace MyChatty
