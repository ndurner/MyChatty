#include "ChatController.h"

#include "ApiProtocolAdapter.h"
#include "ChatSerializer.h"
#include "ConversationFileStore.h"
#include "ToolExecutor.h"
#include "DecisionReview.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QMimeDatabase>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QSet>
#include <utility>

namespace MyChatty {

// Temporary override for long-running tool workflows. Set this to false
// to restore the safety limit below.
static constexpr bool UnlimitedToolCallDepth = true;
static constexpr int MaxToolCallDepth = 4;

static QString trimmedTitle(QString title)
{
    title = title.simplified();
    if (title.size() > 48) {
        title = title.left(45) + "...";
    }
    return title;
}

static QString titleFromReasoning(const QString &reasoning)
{
    for (QString line : reasoning.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty() || line == "Thought" || line.startsWith("Thought for ")) {
            continue;
        }
        while (line.startsWith('#')) {
            line = line.mid(1).trimmed();
        }
        while ((line.startsWith("**") && line.endsWith("**") && line.size() > 4)
               || (line.startsWith("__") && line.endsWith("__") && line.size() > 4)) {
            line = line.mid(2, line.size() - 4).trimmed();
        }
        if (!line.isEmpty()) {
            return trimmedTitle(line);
        }
    }
    return {};
}

static QString titleForMessages(const QList<ChatMessage> &messages)
{
    for (const ChatMessage &message : messages) {
        if (message.isAssistant()) {
            const QString title = titleFromReasoning(message.reasoning);
            if (!title.isEmpty()) {
                return title;
            }
        }
    }
    for (const ChatMessage &message : messages) {
        if (message.isUser() && !message.text.trimmed().isEmpty()) {
            return trimmedTitle(message.text);
        }
    }
    return QStringLiteral("New chat");
}

static bool hasImageAttachments(const QList<ChatMessage> &messages)
{
    for (const ChatMessage &message : messages) {
        for (const Attachment &attachment : message.attachments) {
            if (attachment.isImage()) {
                return true;
            }
        }
    }
    return false;
}

static bool isOpenWebPageCall(const QString &name)
{
    return name == QStringLiteral("open_web_page");
}

static QString normalizedComparableUrl(const QString &text)
{
    QUrl url(text.trimmed());
    if (!url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
        return {};
    }
    url.setFragment({});
    return url.adjusted(QUrl::NormalizePathSegments | QUrl::StripTrailingSlash).toString(QUrl::FullyEncoded);
}

static QString strippedUrlCandidate(QString text)
{
    text = text.trimmed();
    while (!text.isEmpty() && QStringView(u".,;:!?)]}").contains(text.back())) {
        text.chop(1);
    }
    return text;
}

static void addComparableUrl(QSet<QString> &urls, const QString &text)
{
    const QString normalized = normalizedComparableUrl(strippedUrlCandidate(text));
    if (!normalized.isEmpty()) {
        urls.insert(normalized);
    }
}

static QSet<QString> userProvidedUrls(const QList<ChatMessage> &messages)
{
    QSet<QString> urls;
    const QRegularExpression urlPattern(QStringLiteral(R"(\bhttps?://[^\s<>"']+)"));
    for (const ChatMessage &message : messages) {
        if (!message.isUser()) {
            continue;
        }
        QRegularExpressionMatchIterator it = urlPattern.globalMatch(message.text);
        while (it.hasNext()) {
            addComparableUrl(urls, it.next().captured(0));
        }
    }
    return urls;
}

static bool looksLikeUrlKey(const QString &key)
{
    const QString lower = key.toLower();
    return lower == QStringLiteral("url")
        || lower == QStringLiteral("uri")
        || lower == QStringLiteral("link")
        || lower == QStringLiteral("href")
        || lower.endsWith(QStringLiteral("_url"));
}

static void collectUrlFields(const QJsonValue &value, QSet<QString> &urls)
{
    if (value.isArray()) {
        for (const QJsonValue &entry : value.toArray()) {
            collectUrlFields(entry, urls);
        }
        return;
    }
    if (!value.isObject()) {
        return;
    }
    const QJsonObject object = value.toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.value().isString() && looksLikeUrlKey(it.key())) {
            addComparableUrl(urls, it.value().toString());
        } else if (it.value().isArray() || it.value().isObject()) {
            collectUrlFields(it.value(), urls);
        }
    }
}

static bool isWebSearchLikeObject(const QJsonObject &object)
{
    const QString type = object.value(QStringLiteral("type")).toString();
    const QString name = object.value(QStringLiteral("name")).toString();
    const QString serverLabel = object.value(QStringLiteral("server_label")).toString();
    return type.contains(QStringLiteral("web_search_call"))
        || name == QStringLiteral("web_search")
        || name == QStringLiteral("openrouter:web_search")
        || name.contains(QStringLiteral("search"), Qt::CaseInsensitive)
        || serverLabel == QStringLiteral("exa");
}

static void collectWebSearchUrls(const QJsonValue &value, QSet<QString> &urls)
{
    if (value.isArray()) {
        for (const QJsonValue &entry : value.toArray()) {
            collectWebSearchUrls(entry, urls);
        }
        return;
    }
    if (!value.isObject()) {
        return;
    }
    const QJsonObject object = value.toObject();
    if (object.value("type") == "tool_use")
        return; // A proposed search is not a verified search result.
    if (object.value("type") == "web_search_tool_result" || isWebSearchLikeObject(object)) {
        collectUrlFields(object, urls);
        return;
    }
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        collectWebSearchUrls(it.value(), urls);
    }
}

static QSet<QString> webSearchResultUrls(const QList<ChatMessage> &messages)
{
    QSet<QString> urls;
    for (const ChatMessage &message : messages) {
        collectWebSearchUrls(message.rawOutputItems, urls);
        collectWebSearchUrls(message.rawResponse, urls);
        collectWebSearchUrls(message.toolIndicators, urls);
    }
    return urls;
}

static QString verifiedOpenWebPageProvenance(const QList<ChatMessage> &messages, const QJsonObject &arguments)
{
    const QString normalizedUrl = normalizedComparableUrl(arguments.value(QStringLiteral("url")).toString());
    if (normalizedUrl.isEmpty()) {
        return {};
    }
    if (userProvidedUrls(messages).contains(normalizedUrl)) {
        return QStringLiteral("user_provided");
    }
    if (webSearchResultUrls(messages).contains(normalizedUrl)) {
        return QStringLiteral("web_search_result");
    }
    return {};
}

static QString takeChunk(QString &buffer, int maxCharacters)
{
    if (buffer.size() <= maxCharacters) {
        return std::exchange(buffer, QString());
    }
    const QString chunk = buffer.left(maxCharacters);
    buffer.remove(0, maxCharacters);
    return chunk;
}

ChatController::ChatController(SettingsStore *settings, QObject *parent)
    : QObject(parent)
    , m_settings(settings)
{
    if (m_settings) {
        connect(m_settings, &SettingsStore::anthropicModelsChanged, this, &ChatController::refreshAnthropicOptions);
    }
    m_streamFlushTimer.setInterval(24);
    connect(&m_streamFlushTimer, &QTimer::timeout, this, &ChatController::flushStreamDeltas);
    refreshRecents();
    normalizeSelectedEffort();
    connect(&m_speech, &SpeechService::ready, this, [this](const QString &) {
        setToast(QStringLiteral("Audio opened."));
    });
    connect(&m_speech, &SpeechService::failed, this, [this](const QString &message) {
        setToast(message);
    });
}

QAbstractItemModel *ChatController::messages()
{
    return &m_messages;
}

QVariantList ChatController::pendingAttachments() const
{
    QVariantList rows;
    for (const Attachment &attachment : m_pendingAttachments) {
        rows.append(attachment.toVariant());
    }
    return rows;
}

QVariantList ChatController::recents() const
{
    return ConversationStore::recentsAsVariant(m_conversations);
}

QVariantList ChatController::providerOptions() const
{
    return ModelCatalog::providerOptions();
}

QVariantList ChatController::modelOptions() const
{
    if (m_selectedProvider != "Anthropic" || !m_settings)
        return ModelCatalog::modelOptionsForProvider(m_selectedProvider);
    QVariantList options;
    QSet<QString> seen;
    for (const auto &row : m_settings->anthropicModels()) {
        const auto obj = row.toObject();
        const auto model = ModelCatalog::anthropicModel(obj.value("id").toString(), obj);
        if (model.apiModel.isEmpty() || seen.contains(model.apiModel))
            continue;
        seen.insert(model.apiModel);
        options.append(QVariantMap{{"displayName", model.displayName}, {"menuTitle", model.menuTitle},
                                   {"apiModel", model.apiModel}, {"provider", model.providerLabel},
                                   {"supportsImages", model.supportsImages}, {"supportsFiles", model.supportsFiles},
                                   {"countryFlag", QString()}, {"providerCategories", QVariantList{}}});
    }
    return options;
}

ModelInfo ChatController::selectedModelInfo() const
{
    if (m_selectedProvider == "Anthropic" && m_settings) {
        for (const auto &row : m_settings->anthropicModels()) {
            if (row.toObject().value("id") == m_selectedModel)
                return ModelCatalog::anthropicModel(m_selectedModel, row.toObject());
        }
    }
    return ModelCatalog::modelForProviderAndDisplayName(m_selectedProvider, m_selectedModel, m_selectedProviderCategory);
}

void ChatController::refreshAnthropicOptions()
{
    if (m_selectedProvider != "Anthropic")
        return;
    const auto options = modelOptions();
    const bool found = std::any_of(options.begin(), options.end(), [this](const QVariant &row) {
        return row.toMap().value("apiModel").toString() == m_selectedModel;
    });
    if (!found)
        m_selectedModel = options.value(0).toMap().value("apiModel").toString();
    normalizeSelectedEffort();
    emit selectedProviderChanged();
    emit selectedModelChanged();
    emit effortOptionsChanged();
    emit selectorLabelChanged();
}

QVariantList ChatController::effortOptions() const
{
    return ModelCatalog::effortOptionsForModel(selectedModelInfo(), m_selectedReasoningMode == "Pro");
}

QString ChatController::selectedModel() const
{
    return m_selectedModel;
}

QString ChatController::selectedProviderCategory() const
{
    return m_selectedProviderCategory;
}

QString ChatController::selectedProvider() const
{
    return m_selectedProvider;
}

QString ChatController::selectedProviderDisplayName() const
{
    return ModelCatalog::providerDisplayName(m_selectedProvider);
}

QString ChatController::selectedEffort() const
{
    return m_selectedEffort;
}

QString ChatController::selectedReasoningMode() const
{
    return m_selectedReasoningMode;
}

bool ChatController::supportsProReasoning() const
{
    return ModelCatalog::supportsProReasoning(selectedModelInfo());
}

bool ChatController::supportsMidTurnSteering() const
{
    return ModelCatalog::supportsMidTurnSteering(selectedModelInfo());
}

QString ChatController::selectorLabel() const
{
    if (m_selectedProvider == "Anthropic") {
        const auto name = selectedMenuTitle();
        if (name.isEmpty())
            return selectedProviderDisplayName();
        return m_selectedEffort == "Default" ? name : name + " " + m_selectedEffort;
    }
    const QString mode = m_selectedReasoningMode.compare(QStringLiteral("Pro"), Qt::CaseInsensitive) == 0
        ? QStringLiteral(" Pro")
        : QString();
    const QString providerCategory = m_selectedProviderCategory.isEmpty()
        ? QString()
        : QStringLiteral(" (%1)").arg(m_selectedProviderCategory);
    return QStringLiteral("%1 %2%3 %4%5").arg(m_selectedProvider, m_selectedModel, providerCategory, m_selectedEffort, mode);
}

QString ChatController::selectedMenuTitle() const
{
    const QString title = selectedModelInfo().menuTitle;
    return m_selectedProviderCategory.isEmpty()
        ? title
        : QStringLiteral("%1 (%2)").arg(title, m_selectedProviderCategory);
}

bool ChatController::busy() const
{
    return m_busy;
}

QString ChatController::toast() const
{
    return m_toast;
}

void ChatController::setSelectedModel(const QString &value)
{
    if (m_selectedModel == value) {
        return;
    }
    m_selectedModel = value;
    m_selectedProviderCategory.clear();
    if (!supportsProReasoning() && m_selectedReasoningMode != QStringLiteral("Standard")) {
        m_selectedReasoningMode = QStringLiteral("Standard");
        emit selectedReasoningModeChanged();
    }
    normalizeSelectedEffort();
    emit selectedModelChanged();
    emit effortOptionsChanged();
    emit selectorLabelChanged();
}

void ChatController::selectModel(const QString &model, const QString &providerCategory)
{
    if (m_selectedModel == model && m_selectedProviderCategory == providerCategory) {
        return;
    }
    m_selectedModel = model;
    m_selectedProviderCategory = providerCategory;
    if (!supportsProReasoning() && m_selectedReasoningMode != QStringLiteral("Standard")) {
        m_selectedReasoningMode = QStringLiteral("Standard");
        emit selectedReasoningModeChanged();
    }
    normalizeSelectedEffort();
    emit selectedModelChanged();
    emit effortOptionsChanged();
    emit selectorLabelChanged();
}

void ChatController::setSelectedProvider(const QString &value)
{
    if (m_selectedProvider == value) {
        return;
    }
    m_selectedProvider = value;
    const QVariantList options = modelOptions();
    bool hasSelectedModel = false;
    for (const QVariant &option : options) {
        const QVariantMap row = option.toMap();
        if (row.value(QStringLiteral("displayName")).toString() == m_selectedModel) {
            hasSelectedModel = true;
            break;
        }
    }
    if (!hasSelectedModel) {
        m_selectedModel = options.value(0).toMap().value(QStringLiteral("displayName")).toString();
        m_selectedProviderCategory.clear();
        emit selectedModelChanged();
    }
    if (!supportsProReasoning() && m_selectedReasoningMode != QStringLiteral("Standard")) {
        m_selectedReasoningMode = QStringLiteral("Standard");
        emit selectedReasoningModeChanged();
    }
    normalizeSelectedEffort();
    emit selectedProviderChanged();
    emit effortOptionsChanged();
    emit selectorLabelChanged();
}

void ChatController::setSelectedEffort(const QString &value)
{
    const QVariantList options = effortOptions();
    if (!options.contains(value)) {
        return;
    }
    if (m_selectedEffort == value) {
        return;
    }
    m_selectedEffort = value;
    emit selectedEffortChanged();
    emit selectorLabelChanged();
}

void ChatController::normalizeSelectedEffort()
{
    const QVariantList options = effortOptions();
    if (options.contains(m_selectedEffort)) {
        return;
    }
    const QString normalized = options.contains(QStringLiteral("Medium"))
        ? QStringLiteral("Medium")
        : options.isEmpty() ? QStringLiteral("Medium") : options.first().toString();
    if (m_selectedEffort != normalized) {
        m_selectedEffort = normalized;
        emit selectedEffortChanged();
    }
}

void ChatController::setSelectedReasoningMode(const QString &value)
{
    const QString normalized = value.compare(QStringLiteral("Pro"), Qt::CaseInsensitive) == 0
            && supportsProReasoning()
        ? QStringLiteral("Pro")
        : QStringLiteral("Standard");
    if (m_selectedReasoningMode == normalized) {
        return;
    }
    m_selectedReasoningMode = normalized;
    normalizeSelectedEffort();
    emit effortOptionsChanged();
    emit selectedReasoningModeChanged();
    emit selectorLabelChanged();
}

int ChatController::queuedPromptCount() const
{
    return m_queuedUserPrompts.size() + m_pendingSteeringPrompts.size();
}

void ChatController::sendMessage(const QString &text)
{
    if (m_busy) {
        if (!text.trimmed().isEmpty()) {
            if (supportsMidTurnSteering() && m_client && m_client->steer(text)) {
                m_pendingSteeringPrompts.append(text.trimmed());
                emit queuedPromptsChanged();
                setToast(QStringLiteral("Steering update sent."));
                return;
            }
            m_queuedUserPrompts.append(text);
            emit queuedPromptsChanged();
            setToast(QStringLiteral("Queued. Sends after the current reply."));
        }
        return;
    }
    sendUserMessage(text);
}

void ChatController::acceptSteeringPrompt(const QString &text)
{
    m_pendingSteeringPrompts.removeOne(text);
    emit queuedPromptsChanged();

    m_streamFlushTimer.stop();
    ChatMessage *currentAssistant = assistantMessageAt(m_streamAssistantRow);
    if (currentAssistant) {
        currentAssistant->text += m_pendingTextDelta;
        currentAssistant->reasoning += m_pendingReasoningDelta;
        currentAssistant->streaming = false;
        const bool empty = currentAssistant->text.trimmed().isEmpty()
            && currentAssistant->reasoning.isEmpty() && currentAssistant->rawOutputItems.isEmpty();
        m_messages.update(m_streamAssistantRow, *currentAssistant);
        if (empty) {
            m_messages.removeAfter(m_streamAssistantRow - 1);
        }
    }
    m_pendingTextDelta.clear();
    m_pendingReasoningDelta.clear();

    ChatMessage user;
    user.id = newId("msg");
    user.role = QStringLiteral("user");
    user.text = text;
    // response.steer inherits the active response settings. A selector change
    // made while that response runs applies to the next ordinary user turn.
    user.reasoningEffort.clear();
    user.createdAt = QDateTime::currentDateTimeUtc();
    m_messages.append(user);
    emit userMessageSubmitted(m_messages.rowCount() - 1);

    ChatMessage assistant;
    assistant.id = newId("msg");
    assistant.role = QStringLiteral("assistant");
    assistant.createdAt = QDateTime::currentDateTimeUtc();
    assistant.streaming = true;
    m_messages.append(assistant);
    m_streamAssistantRow = m_messages.rowCount() - 1;
    persistCurrentConversation();
    setToast(QStringLiteral("Steering accepted."));
}

void ChatController::drainQueuedPrompt()
{
    while (!m_busy && !m_queuedUserPrompts.isEmpty()) {
        const QString text = m_queuedUserPrompts.takeFirst();
        emit queuedPromptsChanged();
        sendUserMessage(text);
        break;
    }
}

void ChatController::sendUserMessage(const QString &text)
{
    if (m_busy) {
        return;
    }
    if (text.trimmed().isEmpty() && m_pendingAttachments.isEmpty()) {
        return;
    }

    ensureCurrentConversationId();

    if (supportsMidTurnSteering() && m_conversationBaseEffort.isEmpty()) {
        m_conversationBaseEffort = m_selectedEffort;
    }

    ChatMessage user;
    user.id = newId("msg");
    user.role = "user";
    user.text = text.trimmed();
    user.reasoningEffort = m_selectedEffort;
    user.attachments = m_pendingAttachments;
    user.createdAt = QDateTime::currentDateTimeUtc();
    importAttachmentsToWorkspace(user.attachments);
    m_pendingAttachments.clear();
    emit pendingAttachmentsChanged();
    m_messages.append(user);
    emit userMessageSubmitted(m_messages.rowCount() - 1);

    appendAssistantAndBeginRequest();
}

void ChatController::abortActiveRequest()
{
    if (!m_busy) {
        return;
    }

    // Snapshot the in-flight pipeline state before tearing it down; the
    // retire/reset calls below clear all of these members.
    const int streamRow = m_streamAssistantRow;
    const bool hasCompletion = m_hasPendingCompletion;
    const ChatResult result = m_pendingCompletionResult;
    const ApiProvider provider = m_pendingCompletionProvider;
    const QString pendingText = m_pendingTextDelta;
    const QString pendingReasoning = m_pendingReasoningDelta;
    const PendingToolApproval approval = m_pendingToolApproval;

    retireClient();
    m_pendingToolApproval = {};
    resetStreamBuffer();

    if (approval.active) {
        // Cancel a pending approval, search or script, keep the tool
        // outputs that were really produced, and record every call that never
        // ran as cancelled so the transcript stays protocol-valid.
        const QList<ChatMessage> &messages = m_messages.messages();
        for (int row = 0; row < messages.size(); ++row) {
            ChatMessage message = messages.at(row);
            if (approval.approvalId.isEmpty() || message.approval.value(QStringLiteral("id")).toString() != approval.approvalId) {
                continue;
            }
            QJsonObject entry = message.approval;
            entry[QStringLiteral("status")] = QStringLiteral("cancelled");
            entry[QStringLiteral("decision")] = QStringLiteral("aborted");
            message.approval = entry;
            m_messages.update(row, message);
            break;
        }

        appendToolOutputMessages(approval.batch);
        appendSyntheticCancellation(approval.call.id, approval.batch.provider);
        for (const ToolCall &call : approval.batch.remainingCalls) {
            appendSyntheticCancellation(call.id, approval.batch.provider);
        }
        setBusy(false);
        persistCurrentConversation();
        setToast(QStringLiteral("Aborted."));
        drainQueuedPrompt();
        return;
    }

    if (hasCompletion && !result.rawOutputItems.isEmpty()) {
        // The response arrived but its tool calls were never dispatched. Keep
        // the assistant turn verbatim and close each dangling call with an
        // explicit cancellation record; otherwise the next request would send
        // an assistant turn with tool_calls but no matching tool outputs.
        ChatMessage *message = assistantMessageAt(streamRow);
        if (message) {
            if (message->text.isEmpty() && !result.text.isEmpty()) {
                message->text = result.text;
            }
            if (message->reasoning.isEmpty() && !result.reasoning.isEmpty()) {
                message->reasoning = result.reasoning;
            }
            message->rawOutputItems = result.rawOutputItems;
            message->rawResponse = result.rawResponse;
            message->streaming = false;
            m_messages.update(streamRow, *message);
        }
        const QList<ToolCall> calls = protocolAdapter(provider).extractToolCalls(result);
        for (const ToolCall &call : calls) {
            appendSyntheticCancellation(call.id, provider);
        }
        setBusy(false);
        persistCurrentConversation();
        setToast(QStringLiteral("Aborted before tools ran."));
        drainQueuedPrompt();
        return;
    }

    // Plain streaming abort: flush whatever already arrived and close the
    // turn. A truncated assistant text message is accepted by every provider
    // profile; an entirely empty placeholder is removed again.
    ChatMessage *message = assistantMessageAt(streamRow);
    if (message) {
        message->text += pendingText;
        message->reasoning += pendingReasoning;
        message->streaming = false;
        const bool emptyTurn = message->text.trimmed().isEmpty()
            && message->reasoning.isEmpty()
            && message->rawOutputItems.isEmpty();
        m_messages.update(streamRow, *message);
        if (emptyTurn) {
            m_messages.removeAfter(streamRow - 1);
        }
    }
    setBusy(false);
    persistCurrentConversation();
    setToast(streamRow >= 0 && m_messages.messages().size() > streamRow
                 ? QStringLiteral("Aborted.")
                 : QString());
    drainQueuedPrompt();
}

void ChatController::appendAssistantAndBeginRequest()
{
    ChatMessage assistant;
    assistant.id = newId("msg");
    assistant.role = "assistant";
    assistant.createdAt = QDateTime::currentDateTimeUtc();
    assistant.streaming = true;
    m_messages.append(assistant);
    const int assistantRow = m_messages.rowCount() - 1;

    const ChatRequest request = makeRequest();
    if (hasImageAttachments(request.history) && !request.model.supportsImages) {
        assistant.text = QStringLiteral("%1 does not support image input. Choose Gemma 4 Free, Kimi K3, or GLM-5.3 Flash for image analysis.")
                             .arg(request.model.displayName);
        assistant.streaming = false;
        m_messages.update(assistantRow, assistant);
        persistCurrentConversation();
        return;
    }

    if (request.apiKey.trimmed().isEmpty()) {
        assistant.text = QStringLiteral("Missing %1 API key. Add it in Settings.")
                             .arg(ModelCatalog::providerDisplayName(request.model.providerLabel));
        assistant.streaming = false;
        m_messages.update(assistantRow, assistant);
        persistCurrentConversation();
        return;
    }

    beginRequest(request, assistantRow, 0);
}

ChatRequest ChatController::makeRequest() const
{
    ChatRequest request;
    request.history = m_messages.messages();
    request.model = selectedModelInfo();
    request.effort = m_selectedEffort;
    request.baseEffort = m_conversationBaseEffort;
    request.reasoningMode = m_selectedReasoningMode;
    request.customInstructions = !m_conversationSystemPrompt.isEmpty()
        ? m_conversationSystemPrompt
        : (m_settings ? m_settings->customInstructions() : QString());
    request.apiKey = apiKeyForModel(request.model);
    if (request.model.provider == ApiProvider::AnthropicMessages && m_settings) {
        request.anthropicBaseUrl = m_settings->anthropicBaseUrl();
        request.anthropicWorkspaceId = m_settings->anthropicWorkspaceId();
        request.anthropicBearer = m_settings->anthropicBearer();
        request.anthropicSafeguards = m_approvalMode == "review";
    }
    request.exaApiKey = m_settings ? m_settings->exaKey() : QString();
    request.openRouterPdfEngine = m_settings ? m_settings->openRouterPdfEngine() : QStringLiteral("cloudflare-ai");
    request.enableWebSearch = !m_settings || m_settings->webSearchEnabled();
    request.useExaSearch = m_settings && m_settings->exaSearchEnabled();
    request.hasSharedFolders = !m_sharedFolders.isEmpty();
    request.enableJavaScriptUse = m_settings && m_settings->javaScriptUseEnabled();
    request.enableWebBrowser = m_settings && m_settings->webBrowserEnabled();
    request.enablePageScreenshots = m_settings && m_settings->pageScreenshotsEnabled();
    request.stream = true;
    return request;
}

void ChatController::beginRequest(const ChatRequest &request, int assistantRow, int toolDepth)
{
    resetStreamBuffer();
    setBusy(true);
    const bool canReuseClient = m_client && m_client->supportsPersistentConnection()
        && m_hasClientProvider && m_clientProvider == request.model.provider;
    if (canReuseClient) {
        m_client->disconnect(this);
    } else {
        if (m_client) {
            retireClient();
        }
        m_client = m_testClientFactory
            ? m_testClientFactory(m_network.get())
            : protocolAdapter(request.model.provider).createClient(m_network.get());
        m_clientProvider = request.model.provider;
        m_hasClientProvider = true;
    }

    connect(m_client.get(), &ApiClient::textDelta, this, [this, assistantRow](const QString &delta) {
        queueTextDelta(assistantRow, delta);
    });
    connect(m_client.get(), &ApiClient::reasoningDelta, this, [this, assistantRow](const QString &delta) {
        queueReasoningDelta(assistantRow, delta);
    });
    connect(m_client.get(), &ApiClient::toolEvent, this, [this](const QJsonObject &event) {
        const QString type = event.value("type").toString("tool event");
        setToast(QStringLiteral("Tool event: %1").arg(type));
    });
    connect(m_client.get(), &ApiClient::steeringAccepted,
            this, &ChatController::acceptSteeringPrompt);
    connect(m_client.get(), &ApiClient::steeringFailed, this,
            [this](const QString &text, const QString &message) {
        m_pendingSteeringPrompts.removeOne(text);
        if (!text.isEmpty()) {
            m_queuedUserPrompts.append(text);
        }
        emit queuedPromptsChanged();
        setToast(QStringLiteral("Steering failed; queued for the next turn: %1").arg(message));
    });
    connect(m_client.get(), &ApiClient::completed, this, [this, assistantRow, provider = request.model.provider, toolDepth](const ChatResult &result) {
        m_hasPendingCompletion = true;
        m_pendingCompletionResult = result;
        m_pendingCompletionProvider = provider;
        m_pendingCompletionToolDepth = toolDepth;
        m_streamAssistantRow = assistantRow;
        completePendingRequestIfReady();
    });
    connect(m_client.get(), &ApiClient::failed, this, [this, assistantRow](const QString &messageText) {
        resetStreamBuffer();
        ChatMessage *message = assistantMessageAt(assistantRow);
        if (message) {
            message->text = QStringLiteral("Error: %1").arg(messageText);
            message->streaming = false;
            m_messages.update(assistantRow, *message);
        }
        setBusy(false);
        persistCurrentConversation();
        QObject *finishedClient = m_client.release();
        m_hasClientProvider = false;
        if (finishedClient) {
            finishedClient->deleteLater();
        }
        drainQueuedPrompt();
    });

    // Keep the advertised tools, endpoint and review policy fixed across continuations.
    m_turnRequest = request;
    m_turnRequest.history.clear();
    m_client->send(request);
}

void ChatController::queueTextDelta(int assistantRow, const QString &delta)
{
    if (delta.isEmpty()) {
        return;
    }
    if (m_streamAssistantRow != assistantRow) {
        resetStreamBuffer();
        m_streamAssistantRow = assistantRow;
    }
    m_pendingTextDelta += delta;
    if (!m_streamFlushTimer.isActive()) {
        m_streamFlushTimer.start();
    }
}

void ChatController::queueReasoningDelta(int assistantRow, const QString &delta)
{
    if (delta.isEmpty()) {
        return;
    }
    if (m_streamAssistantRow != assistantRow) {
        resetStreamBuffer();
        m_streamAssistantRow = assistantRow;
    }
    m_pendingReasoningDelta += delta;
    if (!m_streamFlushTimer.isActive()) {
        m_streamFlushTimer.start();
    }
}

void ChatController::flushStreamDeltas()
{
    if (m_streamAssistantRow < 0) {
        m_streamFlushTimer.stop();
        return;
    }

    ChatMessage *message = assistantMessageAt(m_streamAssistantRow);
    if (!message) {
        resetStreamBuffer();
        return;
    }

    bool changed = false;
    const QString reasoning = takeChunk(m_pendingReasoningDelta, 160);
    if (!reasoning.isEmpty()) {
        message->reasoning += reasoning;
        changed = true;
    }

    const QString text = takeChunk(m_pendingTextDelta, 96);
    if (!text.isEmpty()) {
        message->text += text;
        changed = true;
    }

    if (changed) {
        m_messages.update(m_streamAssistantRow, *message);
    }

    if (m_pendingReasoningDelta.isEmpty() && m_pendingTextDelta.isEmpty()) {
        m_streamFlushTimer.stop();
        completePendingRequestIfReady();
    }
}

void ChatController::completePendingRequestIfReady()
{
    if (!m_hasPendingCompletion || !m_pendingTextDelta.isEmpty() || !m_pendingReasoningDelta.isEmpty()) {
        if (m_hasPendingCompletion && !m_streamFlushTimer.isActive()) {
            m_streamFlushTimer.start();
        }
        return;
    }

    const ChatResult result = m_pendingCompletionResult;
    const ApiProvider provider = m_pendingCompletionProvider;
    const int toolDepth = m_pendingCompletionToolDepth;
    const int assistantRow = m_streamAssistantRow;

    m_hasPendingCompletion = false;
    m_pendingCompletionResult = {};
    m_pendingCompletionToolDepth = 0;

    ChatMessage *message = assistantMessageAt(assistantRow);
    if (message) {
        if (message->text.isEmpty()) {
            message->text = result.text;
        }
        if (message->reasoning.isEmpty()) {
            message->reasoning = result.reasoning;
        }
        message->rawOutputItems = result.rawOutputItems;
        message->rawResponse = result.rawResponse;
        message->streaming = false;
        m_messages.update(assistantRow, *message);
    }

    if (m_client && !m_client->supportsPersistentConnection()) {
        QObject *finishedClient = m_client.release();
        m_hasClientProvider = false;
        finishedClient->deleteLater();
    }
    if (continueAfterToolCalls(result, provider, toolDepth)) {
        return;
    }
    m_streamAssistantRow = -1;
    setBusy(false);
    persistCurrentConversation();
    drainQueuedPrompt();
}

void ChatController::resetStreamBuffer()
{
    m_streamFlushTimer.stop();
    m_streamAssistantRow = -1;
    m_pendingTextDelta.clear();
    m_pendingReasoningDelta.clear();
    m_hasPendingCompletion = false;
    m_pendingCompletionResult = {};
}

void ChatController::retireClient()
{
    stopScript();
    m_exaSearch.reset();
    ApiClient *client = m_client.release();
    m_hasClientProvider = false;
    if (!client) {
        return;
    }
    client->disconnect(this);
    client->setParent(this);
    connect(client, &ApiClient::settled, client, &QObject::deleteLater);
    client->cancel();
}

bool ChatController::continueAfterToolCalls(const ChatResult &result, ApiProvider provider, int toolDepth)
{
    if ((!UnlimitedToolCallDepth && toolDepth >= MaxToolCallDepth) || result.rawOutputItems.isEmpty()) {
        return false;
    }

    return processToolBatch(toolBatchForResult(result, provider, toolDepth));
}

ChatController::ToolBatch ChatController::toolBatchForResult(const ChatResult &result, ApiProvider provider, int toolDepth) const
{
    ToolBatch batch;
    batch.provider = provider;
    batch.depth = toolDepth;
    batch.assistantRow = m_streamAssistantRow;
    batch.remainingCalls = protocolAdapter(provider).extractToolCalls(result);
    return batch;
}

bool ChatController::processToolBatch(ToolBatch batch, bool firstApproved)
{
    if (batch.remainingCalls.isEmpty() && batch.completedOutputs.isEmpty()) {
        return false;
    }

    ToolExecutor executor(m_settings, m_currentConversationId);
    while (!batch.remainingCalls.isEmpty()) {
        ToolCall call = batch.remainingCalls.takeFirst();
        const bool approved = std::exchange(firstApproved, false);
        if (batch.provider == ApiProvider::AnthropicMessages || call.name == "eval_javascript") {
            const auto tools = localFunctionTools(m_turnRequest);
            const bool offered = std::any_of(tools.begin(), tools.end(), [&](const QJsonObject &tool) {
                return tool.value("name") == call.name;
            });
            if (!offered) {
                batch.completedOutputs.append(protocolAdapter(batch.provider).serializeToolOutput(call.id,
                    {{"success", false}, {"error", "Tool was not enabled for this request."}}));
                continue;
            }
        }
        bool serverApproved = false;
        if (!approved && batch.provider == ApiProvider::AnthropicMessages) {
            if (!m_turnRequest.anthropicSafeguards) {
                call.reviewReason.clear();
            } else if (m_approvalMode == "review" || !call.reviewReason.isEmpty()) {
                serverApproved = call.serverVerdict == ToolCall::Verdict::NotFlagged;
                const QString outcome = serverApproved ? "not_flagged"
                    : call.serverVerdict == ToolCall::Verdict::Flagged ? "flagged" : "unavailable";
                if (auto *message = assistantMessageAt(batch.assistantRow)) {
                    message->toolReviews.append(QJsonObject{
                        {"callId", call.id}, {"type", "tool_review"}, {"reviewer", "Server"},
                        {"outcome", outcome}, {"automatic", serverApproved}});
                    m_messages.update(batch.assistantRow, *message);
                }
            }
        }
        QString verifiedProvenance;
        if (!approved && !serverApproved && (!call.reviewReason.isEmpty()
                          || (m_approvalMode != "always" && (call.name == "eval_javascript"
                              || webApprovalRequired(call, &verifiedProvenance))))) {
            requestToolApproval(std::move(batch), call, verifiedProvenance);
            return true;
        }
        if (call.name == "eval_javascript") {
            ensureCurrentConversationId();
            m_script = std::make_unique<ScriptSession>(m_currentConversationId);
            m_pendingToolApproval = {true, {}, call, std::move(batch)};
            connect(m_script.get(), &ScriptSession::fetchRequested, this, [this](const auto &requests) {
                m_fetchQueue.append(requests);
                dispatchScriptFetches();
            });
            connect(m_script.get(), &ScriptSession::completed, this, &ChatController::finishScript);
            connect(m_script.get(), &ScriptSession::threadAccessRequested, this, &ChatController::requestThreadAccess);
            m_script->start(call.arguments.value("javascript_source_code").toString(), m_sharedFolders, m_conversations);
            return true;
        }
        if (batch.provider == ApiProvider::AnthropicMessages && call.name == "web_search_exa") {
            const QString query = call.arguments.value("query").toString().trimmed();
            if (query.isEmpty()) {
                batch.completedOutputs.append(protocolAdapter(batch.provider).serializeToolOutput(call.id,
                    {{"success", false}, {"error", "Exa requires a query."}}));
                continue;
            }
            m_pendingToolApproval = {true, {}, call, std::move(batch)};
            m_exaSearch = std::make_unique<ExaSearch>(m_network.get());
            connect(m_exaSearch.get(), &ExaSearch::finished, this, [this](const QJsonObject &output) {
                m_exaSearch.release()->deleteLater();
                auto pending = std::exchange(m_pendingToolApproval, {});
                pending.batch.completedOutputs.append(protocolAdapter(pending.batch.provider)
                    .serializeToolOutput(pending.call.id, output));
                processToolBatch(std::move(pending.batch));
            });
            m_exaSearch->start(query, m_turnRequest.exaApiKey);
            return true;
        }
        const QJsonObject output = executor.execute(call.name, call.arguments);
        batch.completedOutputs.append(protocolAdapter(batch.provider).serializeToolOutput(call.id, output));
    }

    appendToolOutputsAndContinue(batch);
    return true;
}

static QString fetchOrigin(const QUrl &url)
{
    QUrl origin;
    origin.setScheme(url.scheme());
    origin.setHost(url.host());
    origin.setPort(url.port(url.scheme() == "https" ? 443 : 80));
    return origin.toString(QUrl::FullyEncoded);
}

void ChatController::stopScript()
{
    if (m_reviewReply) {
        auto *reply = m_reviewReply.data();
        m_reviewReply.clear();
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (auto *session = m_script.release()) {
        session->disconnect(this);
        session->cancel();
        session->deleteLater();
    }
    m_threadAccess = {};
    m_scriptGrants.clear();
    m_fetchQueue.clear();
    for (auto *reply : std::exchange(m_fetchReplies, {})) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void ChatController::requestThreadAccess(const QString &name, const QString &id)
{
    const bool read = name == "read_thread";
    const auto &history = m_messages.messages();
    const bool referenced = read && !id.isEmpty()
        && std::any_of(history.cbegin(), history.cend(), [&](const ChatMessage &message) {
            return message.isUser() && message.text.contains(id);
        });
    // Listing grants access to metadata only. Reading each other thread needs its own grant.
    const QString grant = read ? id : QString();
    if (referenced || m_approvalMode == "always" || m_scriptGrants.contains(grant)) {
        m_script->resolveThreadAccess(true);
        return;
    }
    m_threadAccess = {{"type", "tool_review"}, {"tool", name}, {"threadId", grant},
        {"reason", read ? "Allow this script to read a saved conversation?"
                        : "Allow this script to list saved conversations?"},
        {"arguments", read ? name + " " + id : name}};
    dispatchScriptFetches();
}

void ChatController::dispatchScriptFetches()
{
    // Keep the exact request under review at the head, even if the user
    // switches modes. Previously granted origins can still run concurrently.
    const bool waiting = m_reviewReply || !m_pendingToolApproval.approvalId.isEmpty();
    if (!waiting && !m_threadAccess.isEmpty()) {
        showApproval(m_threadAccess);
        return;
    }
    if (m_fetchQueue.isEmpty())
        return;
    auto it = m_fetchQueue.begin();
    if (waiting)
        ++it;
    while (it != m_fetchQueue.end()) {
        if (m_approvalMode == "always" || m_fetchOrigins.contains(fetchOrigin(it->url))) {
            startScriptFetch(*it);
            it = m_fetchQueue.erase(it);
        } else {
            ++it;
        }
    }
    if (waiting || m_fetchQueue.isEmpty())
        return;

    const auto &fetch = m_fetchQueue.first();
    const QString url = fetch.url.toString(QUrl::FullyEncoded);
    const QString script = m_pendingToolApproval.call.arguments.value("javascript_source_code").toString();
    reviewApproval({{"type", "script_fetch"}, {"url", url}, {"origin", fetchOrigin(fetch.url)},
                    {"redirect", fetch.redirects > 0}},
                   QStringLiteral("HTTP GET %1%2 requested by this JavaScript:\n%3")
                       .arg(url, fetch.redirects ? " (redirect)" : "", script));
}

void ChatController::finishScriptFetch(int id, QVariantMap response, const QString &error)
{
    m_script->resume(id, std::move(response), error);
    dispatchScriptFetches();
}

void ChatController::finishScript(const QJsonObject &output)
{
    // Promise.all can reject while a sibling is awaiting approval or data.
    auto pending = std::exchange(m_pendingToolApproval, {});
    stopScript();
    if (!pending.approvalId.isEmpty()) {
        for (int row = m_messages.rowCount() - 1; row >= 0; --row) {
            auto message = m_messages.messages().at(row);
            if (message.approval.value("id") == pending.approvalId) {
                message.approval["status"] = "cancelled";
                m_messages.update(row, message);
                break;
            }
        }
    }
    pending.batch.completedOutputs.append(protocolAdapter(pending.batch.provider)
        .serializeToolOutput(pending.call.id, output));
    processToolBatch(std::move(pending.batch));
}

void ChatController::startScriptFetch(ScriptSession::Request fetch)
{
    QNetworkRequest request(fetch.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    auto *reply = m_network->get(request);
    m_fetchReplies.insert(reply);
    QTimer::singleShot(30000, reply, [reply] {
        if (!reply->isFinished())
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, fetch]() mutable {
        m_fetchReplies.remove(reply);
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // Qt also reports HTTP 4xx/5xx as errors. Fetch exposes their response bodies.
        if (!status || (reply->error() != QNetworkReply::NoError && status < 400)
            || reply->error() == QNetworkReply::OperationCanceledError) {
            finishScriptFetch(fetch.id, {}, reply->errorString());
            return;
        }
        const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        if (!redirect.isEmpty() && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            fetch.url = fetch.url.resolved(redirect);
            if (++fetch.redirects > 20 || !ScriptSession::validUrl(fetch.url)) {
                finishScriptFetch(fetch.id, {}, "Invalid redirect or too many redirects");
                return;
            }
            m_fetchQueue.append(fetch);
            dispatchScriptFetches();
            return;
        }
        QVariantMap headers;
        for (const auto &[name, value] : reply->rawHeaderPairs()) {
            const auto key = name.toLower();
            if (key != "set-cookie" && key != "set-cookie2")
                headers.insert(QString::fromLatin1(key), QString::fromLatin1(value));
        }
        auto body = reply->readAll();
        finishScriptFetch(fetch.id, {{"url", fetch.url.toString(QUrl::FullyEncoded)}, {"status", status},
                                     {"redirected", fetch.redirects > 0}, {"headers", headers},
                                     {"body", body.isNull() ? QByteArray("") : body}});
    });
}

bool ChatController::webApprovalRequired(const ToolCall &call, QString *verifiedProvenance) const
{
    if (!isOpenWebPageCall(call.name)) {
        return false;
    }
    const QString provenance = verifiedOpenWebPageProvenance(m_messages.messages(), call.arguments);
    if (verifiedProvenance) {
        *verifiedProvenance = provenance;
    }
    if (provenance == QStringLiteral("user_provided")
        || provenance == QStringLiteral("web_search_result")) {
        return false;
    }
    const bool globallyApproved = m_settings && m_settings->webBrowserAlwaysApproved();
    return !globallyApproved && !m_conversationWebBrowserAlwaysApproved;
}

void ChatController::requestToolApproval(ToolBatch batch, const ToolCall &call, const QString &verifiedProvenance)
{
    m_pendingToolApproval = {};
    m_pendingToolApproval.active = true;
    m_pendingToolApproval.call = call;
    m_pendingToolApproval.batch = std::move(batch);

    const bool script = call.name == "eval_javascript";
    const QString action = script ? call.arguments.value("javascript_source_code").toString()
        : call.name + " " + QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact));
    if (script || !call.reviewReason.isEmpty()) {
        reviewApproval({{"type", "tool_review"}, {"tool", call.name}, {"reason", call.reviewReason},
                        {"arguments", action}}, action, !call.reviewReason.isEmpty());
    } else {
        const QUrl url(call.arguments.value("url").toString());
        reviewApproval({{"type", "open_web_page"}, {"url", url.toString()}, {"host", url.host().toLower()},
                        {"verified_provenance", verifiedProvenance}}, action);
    }
}

void ChatController::setApprovalMode(const QString &mode)
{
    if ((mode != "ask" && mode != "review" && mode != "always") || m_approvalMode == mode)
        return;
    m_approvalMode = mode;
    m_conversationWebBrowserAlwaysApproved = false;
    m_fetchOrigins.clear();
    emit approvalModeChanged();
}

void ChatController::reviewApproval(QJsonObject approval, const QString &action, bool mandatory)
{
    if (mandatory || m_approvalMode != "review") {
        showApproval(approval);
        return;
    }
    const auto provider = m_pendingToolApproval.batch.provider;
    const bool router = provider == ApiProvider::OpenRouterChat;
    if (router || provider == ApiProvider::OpenAIResponses)
        approval["reviewer"] = router ? "Jev" : "Luna";
    // Never forward a conversation or key to a different provider.
    if ((!router && provider != ApiProvider::OpenAIResponses) || m_turnRequest.apiKey.trimmed().isEmpty()
        || action.trimmed().isEmpty()) {
        approval["reviewUnavailable"] = true;
        showApproval(approval);
        return;
    }
    const auto body = DecisionReview::payload(provider, m_messages.messages(),
                                          m_pendingToolApproval.batch.completedOutputs, action);
    QNetworkRequest request(QUrl(router ? "https://openrouter.ai/api/v1/decisions"
                                        : "https://api.openai.com/v1/decisions"));
    request.setRawHeader("Authorization", "Bearer " + m_turnRequest.apiKey.trimmed().toUtf8());
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(15000);
    auto *reply = m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reviewReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, provider, approval]() mutable {
        reply->deleteLater();
        if (m_reviewReply != reply)
            return;
        m_reviewReply.clear();
        std::optional<double> score;
        if (reply->error() == QNetworkReply::NoError
            && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
            score = DecisionReview::score(provider, QJsonDocument::fromJson(reply->readAll()).object());
        if (score) {
            const bool automatic = m_approvalMode == "review" && *score >= DecisionReview::AutoApprove;
            const bool fetch = approval.value("type") == "script_fetch";
            const int row = m_pendingToolApproval.batch.assistantRow;
            if (auto *message = assistantMessageAt(row)) {
                QJsonObject review{{"callId", m_pendingToolApproval.call.id},
                                   {"type", approval.value("type")},
                                   {"reviewer", approval.value("reviewer")},
                                   {"safetyScore", *score}, {"automatic", automatic}};
                if (fetch) {
                    // Query strings can contain sensitive data. Store only the host.
                    review["host"] = QUrl(approval.value("url").toString()).host();
                    review["redirect"] = approval.value("redirect");
                }
                message->toolReviews.append(review);
                m_messages.update(row, *message);
            }
            if (automatic) {
                approvePending(fetch);
                return;
            }
            approval["safetyScore"] = *score;
            approval["highRisk"] = *score < DecisionReview::Warn;
        } else {
            approval["reviewUnavailable"] = true;
        }
        showApproval(approval);
    });
}

void ChatController::approvePending(bool fetch)
{
    if (fetch) {
        startScriptFetch(m_fetchQueue.takeFirst());
        dispatchScriptFetches();
        return;
    }
    auto pending = std::exchange(m_pendingToolApproval, {});
    pending.batch.remainingCalls.prepend(pending.call);
    processToolBatch(std::move(pending.batch), true);
}

void ChatController::showApproval(QJsonObject approval)
{
    m_pendingToolApproval.approvalId = newId("approval");
    approval["id"] = m_pendingToolApproval.approvalId;
    approval["status"] = "pending";
    ChatMessage message;
    message.id = newId("msg");
    message.role = "assistant";
    message.createdAt = QDateTime::currentDateTimeUtc();
    message.approval = approval;
    m_messages.append(message);
    emit toolApprovalRequested(m_messages.rowCount() - 1);
    setToast(QStringLiteral("Tool approval needed."));
}

void ChatController::appendToolOutputMessages(const ToolBatch &batch)
{
    for (const QJsonValue &outputValue : batch.completedOutputs) {
        ChatMessage tool;
        tool.id = newId("msg");
        tool.role = "assistant";
        tool.createdAt = QDateTime::currentDateTimeUtc();
        tool.rawOutputItems = QJsonArray{outputValue};
        m_messages.append(tool);
    }
}

void ChatController::appendSyntheticCancellation(const QString &callId, ApiProvider provider)
{
    if (callId.isEmpty()) {
        return;
    }
    const QJsonObject output{
        {QStringLiteral("success"), false},
        {QStringLiteral("error"), QStringLiteral("Aborted by user before completion")},
    };
    ChatMessage tool;
    tool.id = newId("msg");
    tool.role = "assistant";
    tool.createdAt = QDateTime::currentDateTimeUtc();
    tool.rawOutputItems = QJsonArray{protocolAdapter(provider).serializeToolOutput(callId, output)};
    m_messages.append(tool);
}

void ChatController::appendToolOutputsAndContinue(const ToolBatch &batch)
{
    appendToolOutputMessages(batch);

    ChatMessage assistant;
    assistant.id = newId("msg");
    assistant.role = "assistant";
    assistant.createdAt = QDateTime::currentDateTimeUtc();
    assistant.streaming = true;
    m_messages.append(assistant);
    const int assistantRow = m_messages.rowCount() - 1;

    auto next = batch.provider == ApiProvider::AnthropicMessages ? m_turnRequest : makeRequest();
    if (batch.provider == ApiProvider::AnthropicMessages)
        next.anthropicSafeguards = m_approvalMode == "review";
    next.history = m_messages.messages();
    beginRequest(next, assistantRow, batch.depth + 1);
}

void ChatController::attachFiles(const QVariant &urls, const QString &origin)
{
    const QVariantList list = urls.toList();
    for (const QVariant &value : list) {
        const QUrl url = value.toUrl();
        if (url.isEmpty()) {
            continue;
        }
        m_pendingAttachments.append(Attachment::fromUrl(url, origin));
    }
    emit pendingAttachmentsChanged();
}

void ChatController::removePendingAttachment(const QString &id)
{
    for (int i = 0; i < m_pendingAttachments.size(); ++i) {
        if (m_pendingAttachments.at(i).id == id) {
            m_pendingAttachments.removeAt(i);
            emit pendingAttachmentsChanged();
            return;
        }
    }
}

void ChatController::copyThreadId(const QString &id)
{
    QGuiApplication::clipboard()->setText(id);
    setToast(QStringLiteral("Thread ID copied."));
}

void ChatController::copyMessage(int row)
{
    if (row < 0 || row >= m_messages.messages().size()) {
        return;
    }
    QGuiApplication::clipboard()->setText(m_messages.messages().at(row).text);
    setToast(QStringLiteral("Copied."));
}

void ChatController::amendUserMessage(int row, const QString &text)
{
    if (m_busy || row < 0 || row >= m_messages.messages().size()) {
        return;
    }

    ChatMessage message = m_messages.messages().at(row);
    if (!message.isUser()) {
        return;
    }

    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() && message.attachments.isEmpty()) {
        return;
    }

    message.text = trimmed;
    message.createdAt = QDateTime::currentDateTimeUtc();
    m_messages.update(row, message);
    m_messages.removeAfter(row);
    m_pendingAttachments.clear();
    emit pendingAttachmentsChanged();

    ensureCurrentConversationId();
    appendAssistantAndBeginRequest();
}

void ChatController::forkConversation(int row)
{
    if (m_client || m_exaSearch || m_script || m_reviewReply) {
        retireClient();
    }
    resetStreamBuffer();
    m_pendingToolApproval = {};
    m_queuedUserPrompts.clear();
    m_pendingSteeringPrompts.clear();
    emit queuedPromptsChanged();
    setBusy(false);

    const QList<ChatMessage> currentMessages = m_messages.messages();
    if (currentMessages.isEmpty()) {
        return;
    }

    const int lastRow = row >= 0 && row < currentMessages.size() ? row : currentMessages.size() - 1;
    QList<ChatMessage> forkedMessages;
    forkedMessages.reserve(lastRow + 1);
    for (int i = 0; i <= lastRow; ++i) {
        forkedMessages.append(currentMessages.at(i));
    }

    const QString previousConversationId = m_currentConversationId;
    m_currentConversationId = newId("conv");
    clearSharedFolders();
    setApprovalMode("ask");
    m_fetchOrigins.clear();
    m_conversationWebBrowserAlwaysApproved = false;
    m_messages.setMessages(forkedMessages);
    m_pendingAttachments.clear();
    emit pendingAttachmentsChanged();
    persistCurrentConversation();

    setToast(QStringLiteral("Forked chat."));
    if (!previousConversationId.isEmpty()) {
        refreshRecents();
    }
}

void ChatController::shareMessage(int)
{
    exportConversation(m_currentConversationId);
}

void ChatController::readAloud(int row)
{
    if (row < 0 || row >= m_messages.messages().size()) {
        return;
    }
    const ChatMessage &message = m_messages.messages().at(row);
    m_speech.speak(message.text, m_settings ? m_settings->openAIKey() : QString());
}

void ChatController::resolveToolApproval(int row, const QString &decision)
{
    if (!m_pendingToolApproval.active || m_pendingToolApproval.approvalId.isEmpty() || row < 0 || row >= m_messages.messages().size()) {
        return;
    }
    ChatMessage message = m_messages.messages().at(row);
    if (message.approval.value(QStringLiteral("id")).toString() != m_pendingToolApproval.approvalId) {
        return;
    }

    const QString normalized = decision.trimmed().toLower();
    const bool denied = normalized == QStringLiteral("no");
    const bool browser = message.approval.value("type") == "open_web_page";
    const bool fetch = message.approval.value("type") == "script_fetch";
    if (!denied && normalized != "yes" && normalized != "review" && !(browser && normalized == "always") && !(fetch && normalized == "origin"))
        return;
    QJsonObject approval = message.approval;
    approval[QStringLiteral("status")] = denied ? QStringLiteral("denied") : QStringLiteral("approved");
    approval[QStringLiteral("decision")] = normalized;
    message.approval = approval;
    m_messages.update(row, message);

    m_pendingToolApproval.approvalId.clear();
    if (normalized == "review")
        setApprovalMode("review");
    if (approval.contains("threadId") && !m_threadAccess.isEmpty()) {
        if (!denied)
            m_scriptGrants.insert(m_threadAccess.value("threadId").toString());
        m_threadAccess = {};
        m_script->resolveThreadAccess(!denied);
        dispatchScriptFetches();
        return;
    }
    if (normalized == "always") {
        m_conversationWebBrowserAlwaysApproved = true;
        persistCurrentConversation();
    }
    if (!denied) {
        if (normalized == "origin")
            m_fetchOrigins.insert(fetchOrigin(m_fetchQueue.first().url));
        approvePending(fetch);
        return;
    }
    if (fetch) {
        finishScriptFetch(m_fetchQueue.takeFirst().id, {}, "User denied fetch");
        return;
    }
    auto pending = std::exchange(m_pendingToolApproval, {});
    const QJsonObject output{{"success", false}, {"error", browser
        ? QStringLiteral("User denied Web Browser access to this URL")
        : QStringLiteral("User denied the tool call.")}};
    pending.batch.completedOutputs.append(protocolAdapter(pending.batch.provider)
        .serializeToolOutput(pending.call.id, output));
    processToolBatch(std::move(pending.batch));
}

void ChatController::ensureCurrentConversationId()
{
    if (m_currentConversationId.isEmpty()) {
        m_currentConversationId = newId("conv");
    }
}

void ChatController::importAttachmentsToWorkspace(const QList<Attachment> &attachments)
{
    if (attachments.isEmpty()) {
        return;
    }
    ensureCurrentConversationId();
    ConversationFileStore store(m_currentConversationId);
    for (const Attachment &attachment : attachments) {
        store.importAttachment(attachment);
    }
}

QVariantList ChatController::sharedFolders() const
{
    QVariantList folders;
    for (auto it = m_sharedFolders.cbegin(); it != m_sharedFolders.cend(); ++it)
        folders.append(QVariantMap{{"name", it.key()}, {"path", QDir::toNativeSeparators(it.value())}});
    return folders;
}

void ChatController::shareFolder(const QUrl &url)
{
    if (busy())
        return;
    const QFileInfo dir(url.toLocalFile());
    const QString path = dir.canonicalFilePath();
    if (!url.isLocalFile() || path.isEmpty() || !dir.isDir()) {
        setToast("Choose a local folder.");
        return;
    }
    for (auto it = m_sharedFolders.cbegin(); it != m_sharedFolders.cend(); ++it) {
        if (QFileInfo(it.value()) == QFileInfo(path)) {
            setToast("Already shared at /mnt/" + it.key());
            return;
        }
    }
    QString base = QFileInfo(path).fileName();
    base.replace('\\', '_').replace(':', '_');
    if (base.isEmpty())
        base = "shared";
    QString name = base;
    for (int suffix = 2; m_sharedFolders.contains(name); ++suffix)
        name = base + "-" + QString::number(suffix);
    m_sharedFolders.insert(name, path);
    emit sharedFoldersChanged();
    setToast("Shared at /mnt/" + name);
}

void ChatController::unshareFolder(const QString &name)
{
    if (!busy() && m_sharedFolders.remove(name))
        emit sharedFoldersChanged();
}

void ChatController::clearSharedFolders()
{
    if (m_sharedFolders.isEmpty())
        return;
    m_sharedFolders.clear();
    emit sharedFoldersChanged();
}

void ChatController::newChat()
{
    if (m_client || m_exaSearch || m_script || m_reviewReply) {
        retireClient();
    }
    resetStreamBuffer();
    m_pendingToolApproval = {};
    m_queuedUserPrompts.clear();
    m_pendingSteeringPrompts.clear();
    emit queuedPromptsChanged();
    setBusy(false);
    m_currentConversationId.clear();
    m_conversationBaseEffort.clear();
    clearSharedFolders();
    setApprovalMode("ask");
    m_fetchOrigins.clear();
    m_conversationWebBrowserAlwaysApproved = false;
    m_conversationSystemPrompt.clear();
    m_messages.clear();
    m_pendingAttachments.clear();
    emit pendingAttachmentsChanged();
}

void ChatController::loadConversation(const QString &id)
{
    for (const Conversation &conversation : m_conversations) {
        if (conversation.id == id) {
            if (m_client || m_exaSearch || m_script || m_reviewReply)
                retireClient();
            setBusy(false);
            resetStreamBuffer();
            m_pendingToolApproval = {};
            m_queuedUserPrompts.clear();
            m_pendingSteeringPrompts.clear();
            emit queuedPromptsChanged();
            m_currentConversationId = conversation.id;
            clearSharedFolders();
            setApprovalMode("ask");
            m_fetchOrigins.clear();
            m_conversationWebBrowserAlwaysApproved = conversation.webBrowserAlwaysApproved;
            m_conversationSystemPrompt = conversation.systemPrompt;
            m_selectedModel = conversation.model;
            m_selectedProviderCategory = conversation.providerCategory;
            m_selectedProvider = conversation.provider.isEmpty()
                ? ModelCatalog::modelForDisplayName(conversation.model).providerLabel
                : conversation.provider;
            m_selectedEffort = conversation.effort;
            m_conversationBaseEffort = conversation.baseEffort.isEmpty()
                ? conversation.effort : conversation.baseEffort;
            m_selectedReasoningMode = conversation.reasoningMode;
            if (!supportsProReasoning()) {
                m_selectedReasoningMode = QStringLiteral("Standard");
            }
            normalizeSelectedEffort();
            m_messages.setMessages(conversation.messages);
            emit selectedProviderChanged();
            emit selectedModelChanged();
            emit selectedEffortChanged();
            emit effortOptionsChanged();
            emit selectedReasoningModeChanged();
            emit selectorLabelChanged();
            return;
        }
    }
}

void ChatController::exportConversation(const QString &id)
{
    QList<ChatMessage> messages;
    QString systemPrompt;
    for (const Conversation &conversation : std::as_const(m_conversations)) {
        if (conversation.id == id) {
            messages = conversation.messages;
            systemPrompt = conversation.systemPrompt;
            break;
        }
    }
    if (messages.isEmpty() && (id.isEmpty() || id == m_currentConversationId)) {
        messages = m_messages.messages();
        systemPrompt = m_conversationSystemPrompt;
    }
    if (messages.isEmpty()) {
        setToast(QStringLiteral("Could not find that chat."));
        return;
    }
    if (systemPrompt.isEmpty() && m_settings) {
        systemPrompt = m_settings->customInstructions();
    }

#if defined(Q_OS_IOS) || defined(Q_OS_ANDROID)
    const QString directory = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                  .filePath(QStringLiteral("MyChattyExports"));
#else
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
#endif
    if (directory.isEmpty() || !QDir().mkpath(directory)) {
        setToast(QStringLiteral("Could not access the export folder."));
        return;
    }
    const QString fileName = QStringLiteral("mychatty-chat-%1.json")
                                 .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-hhmmsszzz")));
    const QString path = QDir(directory).filePath(fileName);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setToast(QStringLiteral("Could not write chat JSON."));
        return;
    }
    const QJsonObject exported = ChatSerializer::exportConversation(messages, systemPrompt);
    if (file.write(QJsonDocument(exported).toJson(QJsonDocument::Indented)) < 0) {
        setToast(QStringLiteral("Could not write chat JSON."));
        return;
    }
    file.close();

#if defined(Q_OS_IOS) || defined(Q_OS_ANDROID)
    emit shareFileRequested(path);
    setToast(QStringLiteral("Opening share sheet…"));
#else
    setToast(QStringLiteral("Exported to Downloads: %1").arg(fileName));
#endif
}

void ChatController::importConversation(const QUrl &url)
{
    const QString sourcePath = url.isLocalFile() ? url.toLocalFile() : url.toString();
    QFile file(sourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setToast(QStringLiteral("Could not open the selected export."));
        return;
    }
    constexpr qint64 MaxExportBytes = 100 * 1000 * 1000;
    if (file.size() > MaxExportBytes) {
        setToast(QStringLiteral("The export is larger than 100 MB."));
        return;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.read(MaxExportBytes + 1), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        setToast(QStringLiteral("The selected file is not valid chat JSON."));
        return;
    }

    QList<ChatMessage> messages;
    QString systemPrompt;
    QString error;
    if (!ChatSerializer::importConversation(document.object(), &messages, &systemPrompt, &error)) {
        setToast(error);
        return;
    }

    Conversation conversation;
    conversation.id = newId(QStringLiteral("conv"));
    ConversationFileStore attachmentStore(conversation.id);
    for (ChatMessage &message : messages) {
        for (Attachment &attachment : message.attachments) {
            const QString dataUrl = attachment.url.toString();
            const qsizetype comma = dataUrl.indexOf(',');
            const QByteArray bytes = QByteArray::fromBase64(dataUrl.mid(comma + 1).toLatin1(),
                                                            QByteArray::AbortOnBase64DecodingErrors);
            QString fileName = attachment.fileName;
            if (QFileInfo(fileName).suffix().isEmpty()) {
                const QString suffix = QMimeDatabase().mimeTypeForName(attachment.mimeType).preferredSuffix();
                if (!suffix.isEmpty()) {
                    fileName += QStringLiteral(".") + suffix;
                }
            }
            const QString path = attachmentStore.importDataAttachment(fileName, bytes);
            if (path.isEmpty()) {
                setToast(QStringLiteral("Could not save an imported attachment."));
                return;
            }
            attachment.fileName = QFileInfo(path).fileName();
            attachment.localPath = path;
            attachment.url = QUrl::fromLocalFile(path);
        }
    }

    const QDateTime now = QDateTime::currentDateTimeUtc();
    conversation.title = titleForMessages(messages);
    conversation.provider = m_selectedProvider;
    conversation.model = m_selectedModel;
    conversation.providerCategory = m_selectedProviderCategory;
    conversation.effort = m_selectedEffort;
    conversation.baseEffort = m_conversationBaseEffort;
    conversation.reasoningMode = m_selectedReasoningMode;
    conversation.systemPrompt = systemPrompt;
    conversation.createdAt = now;
    conversation.updatedAt = now;
    conversation.messages = messages;
    ConversationStore::upsert(conversation);
    refreshRecents();
    setToast(QStringLiteral("Imported “%1” into chat history.").arg(conversation.title));
}

void ChatController::notifyNotImplemented(const QString &feature)
{
    Q_UNUSED(feature);
    setToast(QStringLiteral("Not implemented"));
}

void ChatController::clearToast()
{
    setToast(QString());
}

void ChatController::loadDemoConversation()
{
    if (m_client || m_exaSearch || m_script || m_reviewReply) {
        retireClient();
    }
    resetStreamBuffer();
    m_pendingToolApproval = {};
    m_queuedUserPrompts.clear();
    m_pendingSteeringPrompts.clear();
    emit queuedPromptsChanged();
    setBusy(false);
    m_currentConversationId.clear();
    m_conversationBaseEffort.clear();
    clearSharedFolders();
    setApprovalMode("ask");
    m_fetchOrigins.clear();
    m_conversationWebBrowserAlwaysApproved = false;
    m_conversationSystemPrompt.clear();

    ChatMessage user;
    user.id = newId("msg");
    user.role = "user";
    user.text = "Show me a compact Markdown answer with bold text and a code fence.";
    user.createdAt = QDateTime::currentDateTimeUtc().addSecs(-90);

    ChatMessage assistant;
    assistant.id = newId("msg");
    assistant.role = "assistant";
    assistant.createdAt = QDateTime::currentDateTimeUtc().addSecs(-70);
    assistant.reasoning = "Thought for 4s";
    assistant.text = QStringLiteral(
        "Here is a **compact Markdown response** with a fenced code block:\n\n"
        "```cpp\n"
        "QString greeting = \"Hello from MyChatty\";\n"
        "qDebug() << greeting;\n"
        "```\n\n"
        "The action row below supports copy, read-aloud, and JSON sharing.");

    m_messages.setMessages({user, assistant});
}

void ChatController::setBusy(bool value)
{
    if (m_busy == value) {
        return;
    }
    m_busy = value;
    emit busyChanged();
}

void ChatController::setToast(const QString &message)
{
    if (m_toast == message) {
        return;
    }
    m_toast = message;
    emit toastChanged();
}

void ChatController::persistCurrentConversation()
{
    if (m_messages.messages().isEmpty()) {
        return;
    }
    Conversation conversation;
    conversation.id = m_currentConversationId.isEmpty() ? newId("conv") : m_currentConversationId;
    conversation.title = titleForConversation();
    conversation.model = m_selectedModel;
    conversation.providerCategory = m_selectedProviderCategory;
    conversation.provider = m_selectedProvider;
    conversation.effort = m_selectedEffort;
    conversation.baseEffort = m_conversationBaseEffort;
    conversation.reasoningMode = m_selectedReasoningMode;
    conversation.webBrowserAlwaysApproved = m_conversationWebBrowserAlwaysApproved;
    conversation.systemPrompt = m_conversationSystemPrompt;
    conversation.createdAt = QDateTime::currentDateTimeUtc();
    conversation.updatedAt = QDateTime::currentDateTimeUtc();
    conversation.messages = m_messages.messages();
    m_currentConversationId = conversation.id;
    ConversationStore::upsert(conversation);
    refreshRecents();
}

void ChatController::refreshRecents()
{
    m_conversations = ConversationStore::load();
    emit recentsChanged();
}

QString ChatController::apiKeyForModel(const ModelInfo &model) const
{
    if (!m_settings) {
        return {};
    }
    if (model.provider == ApiProvider::OpenRouterChat) {
        return m_settings->openRouterKey();
    }
    if (model.provider == ApiProvider::NvidiaChat) {
        return m_settings->nvidiaKey();
    }
    if (model.provider == ApiProvider::AnthropicMessages)
        return m_settings->anthropicKey();
    return m_settings->openAIKey();
}

QString ChatController::titleForConversation() const
{
    return titleForMessages(m_messages.messages());
}

ChatMessage *ChatController::assistantMessageAt(int row)
{
    QList<ChatMessage> &messages = m_messages.messages();
    if (row < 0 || row >= messages.size() || !messages[row].isAssistant()) {
        return nullptr;
    }
    return &messages[row];
}

} // namespace MyChatty
