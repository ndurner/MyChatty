#pragma once

#include "ApiClient.h"
#include "ExaSearch.h"
#include "ChatMessageModel.h"
#include "ConversationStore.h"
#include "SettingsStore.h"
#include "ConnectorHub.h"
#include "SpeechService.h"
#include "ScriptSession.h"
#ifdef MYCHATTY_MICROSOFT365
#include "Microsoft365.h"
#endif
#include <QSet>

#include <QObject>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <QStringList>
#include <functional>
#include <memory>

namespace MyChatty {

class ChatControllerTestAccess;

class ChatController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *messages READ messages CONSTANT)
    Q_PROPERTY(bool temporaryChat READ temporaryChat NOTIFY temporaryChatChanged)
    Q_PROPERTY(QVariantList sharedFolders READ sharedFolders NOTIFY sharedFoldersChanged)
    Q_PROPERTY(QVariantList pendingAttachments READ pendingAttachments NOTIFY pendingAttachmentsChanged)
    Q_PROPERTY(QVariantList recents READ recents NOTIFY recentsChanged)
    Q_PROPERTY(QVariantList providerOptions READ providerOptions CONSTANT)
    Q_PROPERTY(QVariantList modelOptions READ modelOptions NOTIFY selectedProviderChanged)
    Q_PROPERTY(QVariantList effortOptions READ effortOptions NOTIFY effortOptionsChanged)
    Q_PROPERTY(QString selectedProvider READ selectedProvider WRITE setSelectedProvider NOTIFY selectedProviderChanged)
    Q_PROPERTY(QString selectedProviderDisplayName READ selectedProviderDisplayName NOTIFY selectedProviderChanged)
    Q_PROPERTY(QString selectedModel READ selectedModel WRITE setSelectedModel NOTIFY selectedModelChanged)
    Q_PROPERTY(QString selectedProviderCategory READ selectedProviderCategory NOTIFY selectedModelChanged)
    Q_PROPERTY(QString selectedEffort READ selectedEffort WRITE setSelectedEffort NOTIFY selectedEffortChanged)
    Q_PROPERTY(QString selectedReasoningMode READ selectedReasoningMode WRITE setSelectedReasoningMode NOTIFY selectedReasoningModeChanged)
    Q_PROPERTY(bool supportsProReasoning READ supportsProReasoning NOTIFY selectedModelChanged)
    Q_PROPERTY(bool supportsMidTurnSteering READ supportsMidTurnSteering NOTIFY selectedModelChanged)
    Q_PROPERTY(QString selectorLabel READ selectorLabel NOTIFY selectorLabelChanged)
    Q_PROPERTY(QString selectedMenuTitle READ selectedMenuTitle NOTIFY selectedModelChanged)
    Q_PROPERTY(QString approvalMode READ approvalMode WRITE setApprovalMode NOTIFY approvalModeChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QObject *microsoft365 READ microsoft365 CONSTANT)
    Q_PROPERTY(QObject *connectors READ connectors CONSTANT)
    Q_PROPERTY(QString toast READ toast NOTIFY toastChanged)
    Q_PROPERTY(int queuedPromptCount READ queuedPromptCount NOTIFY queuedPromptsChanged)
public:
    QObject *microsoft365();
    QObject *connectors() { return &m_connectors; }
    QString approvalMode() const { return m_approvalMode; }
    void setApprovalMode(const QString &mode);
    explicit ChatController(SettingsStore *settings, QObject *parent = nullptr);

    QAbstractItemModel *messages();
    QVariantList sharedFolders() const;
    Q_INVOKABLE void shareFolder(const QUrl &url);
    Q_INVOKABLE void unshareFolder(const QString &name);
    QVariantList pendingAttachments() const;
    QVariantList recents() const;
    QVariantList providerOptions() const;
    QVariantList modelOptions() const;
    QVariantList effortOptions() const;
    QString selectedProvider() const;
    QString selectedProviderDisplayName() const;
    QString selectedModel() const;
    QString selectedProviderCategory() const;
    QString selectedEffort() const;
    QString selectedReasoningMode() const;
    bool supportsProReasoning() const;
    bool supportsMidTurnSteering() const;
    QString selectorLabel() const;
    QString selectedMenuTitle() const;
    bool busy() const;
    QString toast() const;
    int queuedPromptCount() const;

    void setSelectedProvider(const QString &value);
    void setSelectedModel(const QString &value);
    void setSelectedEffort(const QString &value);
    void setSelectedReasoningMode(const QString &value);

    Q_INVOKABLE void sendMessage(const QString &text);
    Q_INVOKABLE void abortActiveRequest();
    Q_INVOKABLE void selectModel(const QString &model, const QString &providerCategory = {});
    Q_INVOKABLE void attachFiles(const QVariant &urls, const QString &origin);
    Q_INVOKABLE void removePendingAttachment(const QString &id);
    Q_INVOKABLE void copyMessage(int row);
    Q_INVOKABLE void copyThreadId(const QString &id);
    Q_INVOKABLE void amendUserMessage(int row, const QString &text);
    Q_INVOKABLE void forkConversation(int row);
    Q_INVOKABLE void shareMessage(int row);
    Q_INVOKABLE void readAloud(int row);
    Q_INVOKABLE void resolveToolApproval(int row, const QString &decision);
    bool temporaryChat() const { return m_temporaryChat; }
    Q_INVOKABLE void startTemporaryChat();
    Q_INVOKABLE void newChat();
    Q_INVOKABLE void loadConversation(const QString &id);
    Q_INVOKABLE void exportConversation(const QString &id);
    Q_INVOKABLE void importConversation(const QUrl &url);
    Q_INVOKABLE void notifyNotImplemented(const QString &feature);
    Q_INVOKABLE void clearToast();
    Q_INVOKABLE void loadDemoConversation();

signals:
    void sharedFoldersChanged();
    void pendingAttachmentsChanged();
    void temporaryChatChanged();
    void recentsChanged();
    void selectedProviderChanged();
    void selectedModelChanged();
    void selectedEffortChanged();
    void effortOptionsChanged();
    void selectedReasoningModeChanged();
    void selectorLabelChanged();
    void approvalModeChanged();
    void busyChanged();
    void toastChanged();
    void queuedPromptsChanged();
    void userMessageSubmitted(int row);
    void toolApprovalRequested(int row);
    void shareFileRequested(const QString &path);

private:
    void sendUserMessage(const QString &text);
    void drainQueuedPrompt();
    void acceptSteeringPrompt(const QString &text);
    void setBusy(bool value);
    void normalizeSelectedEffort();
    void setToast(const QString &message);
    ChatRequest makeRequest() const;
    ModelInfo selectedModelInfo() const;
    void refreshAnthropicOptions();
    void appendAssistantAndBeginRequest();
    void beginRequest(const ChatRequest &request, int assistantRow, int toolDepth);
    bool continueAfterToolCalls(const ChatResult &result, ApiProvider provider, int toolDepth);
    void queueTextDelta(int assistantRow, const QString &delta);
    void queueReasoningDelta(int assistantRow, const QString &delta);
    void flushStreamDeltas();
    void completePendingRequestIfReady();
    void resetStreamBuffer();
    void retireClient();
    void ensureCurrentConversationId();
    void leaveTemporaryChat();
    void importAttachmentsToWorkspace(const QList<Attachment> &attachments);
    void persistCurrentConversation();
    void saveConversation(Conversation conversation);
    QString apiKeyForModel(const ModelInfo &model) const;
    QString titleForConversation() const;
    ChatMessage *assistantMessageAt(int row);

    struct ToolBatch {
        ApiProvider provider = ApiProvider::OpenRouterChat;
        int depth = 0;
        int assistantRow = -1;
        QList<ToolCall> remainingCalls;
        QJsonArray completedOutputs;
    };

    struct PendingToolApproval {
        bool active = false;
        QString approvalId;
        ToolCall call;
        ToolBatch batch;
        QPointer<McpSession> approvalSession;
    };

    ToolBatch toolBatchForResult(const ChatResult &result, ApiProvider provider, int toolDepth) const;
    bool processToolBatch(ToolBatch batch, bool firstApproved = false);
    void reviewApproval(QJsonObject approval, const QString &action, bool mandatory = false);
    void showApproval(QJsonObject approval);
    void approvePending();
    void requestThreadAccess(const QString &name, const QString &id);
    void startScriptFetch(ScriptSession::Request fetch);
    void finishScript(const QJsonObject &output);
    void stopScript();
    void appendToolOutputMessages(const ToolBatch &batch);
    void appendSyntheticCancellation(const QString &callId, ApiProvider provider);
    void requestToolApproval(ToolBatch batch, const ToolCall &call, const ConnectorHub::ToolApproval &policy);
    void appendToolOutputsAndContinue(const ToolBatch &batch);

    friend class ChatControllerTestAccess;

    SettingsStore *m_settings = nullptr;
    ConnectorHub m_connectors;
    ChatMessageModel m_messages;
    QList<Attachment> m_pendingAttachments;
    QList<Conversation> m_conversations;
    void clearSharedFolders();
    SharedFolders m_sharedFolders;
    QString m_currentConversationId;
    bool m_temporaryChat = false;
    QString m_selectedProvider = "OpenRouter";
    QString m_selectedModel = "Gemma 4 Free";
    QString m_selectedProviderCategory;
    QString m_selectedEffort = "Medium";
    QString m_selectedReasoningMode = "Standard";
    QString m_conversationBaseEffort;
    bool m_busy = false;
    QString m_toast;
    QStringList m_queuedUserPrompts;
    QStringList m_pendingSteeringPrompts;
    std::unique_ptr<QNetworkAccessManager> m_network = std::make_unique<QNetworkAccessManager>();
    std::unique_ptr<ApiClient> m_client;
    ApiProvider m_clientProvider = ApiProvider::OpenRouterChat;
    bool m_hasClientProvider = false;
    std::function<std::unique_ptr<ApiClient>(QNetworkAccessManager *)> m_testClientFactory;
    SpeechService m_speech;

    QTimer m_streamFlushTimer;
    int m_streamAssistantRow = -1;
    QString m_pendingTextDelta;
    QString m_pendingReasoningDelta;

    bool m_hasPendingCompletion = false;
    ChatResult m_pendingCompletionResult;
    ApiProvider m_pendingCompletionProvider = ApiProvider::OpenRouterChat;
    int m_pendingCompletionToolDepth = 0;
    PendingToolApproval m_pendingToolApproval;
    QString m_approvalMode = "ask";
    QPointer<QNetworkReply> m_reviewReply;
    ChatRequest m_turnRequest;
    std::unique_ptr<ExaSearch> m_exaSearch;
#ifdef MYCHATTY_MICROSOFT365
    Microsoft365 m_microsoft;
#endif
    bool m_connectorPending = false;
    std::unique_ptr<ScriptSession> m_script;
    QSet<QString> m_scriptGrants;
    QSet<QNetworkReply *> m_fetchReplies;
    QString m_conversationSystemPrompt;
    // A single writer preserves submission order and drains before destruction.
    QThreadPool m_historyWriter;
};

} // namespace MyChatty
