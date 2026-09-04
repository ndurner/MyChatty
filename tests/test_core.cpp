#include "ApiClient.h"
#include "ApiProtocolAdapter.h"
#include "ChatSerializer.h"
#include "ChatController.h"
#include "ChatTypes.h"
#include "MarkdownRenderer.h"
#include "ModelCatalog.h"
#include "OpenaiResponsesAPI.h"
#include "SseParser.h"
#include "ToolExecutor.h"
#include "WebPageText.h"

#include <QJsonDocument>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTemporaryFile>

using namespace MyChatty;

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

class ChatControllerTestAccess {
public:
    static bool continueAfterToolCalls(ChatController &controller, const ChatResult &result, ApiProvider provider)
    {
        return controller.continueAfterToolCalls(result, provider, 0);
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

    static bool webApprovalRequired(const ChatController &controller, const QString &url)
    {
        ToolCall call;
        call.name = QStringLiteral("open_web_page");
        call.arguments = QJsonObject{
            {QStringLiteral("url"), url},
            {QStringLiteral("url_provenance"), QStringLiteral("model_constructed")},
        };
        return controller.webApprovalRequired(call);
    }

    static void alwaysApproveWebBrowser(ChatController &controller)
    {
        controller.m_conversationWebBrowserAlwaysApproved = true;
    }

    static void setConversations(ChatController &controller, const QList<Conversation> &conversations)
    {
        controller.m_conversations = conversations;
    }

    static ChatMessageModel &messages(ChatController &controller)
    {
        return controller.m_messages;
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

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // Abort handling persists the repaired transcript; keep test runs from
        // touching the real application data directory.
        QStandardPaths::setTestModeEnabled(true);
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
        const ModelInfo astra = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "Astra");
        QCOMPARE(astra.apiModel, QString("gpt-6-astra"));
        QVERIFY(ModelCatalog::supportsMidTurnSteering(astra));
        QVERIFY(!ModelCatalog::supportsProReasoning(astra));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.6 Sol").apiModel,
                 QString("gpt-5.6-sol"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.6 Terra").apiModel,
                 QString("gpt-5.6-terra"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.6 Luna").apiModel,
                 QString("gpt-5.6-luna"));
        QCOMPARE(ModelCatalog::modelForDisplayName("5.5").apiModel, QString("gpt-5.5"));
        QCOMPARE(ModelCatalog::modelForDisplayName("5.4-mini").apiModel, QString("gpt-5.4-mini"));
        QCOMPARE(ModelCatalog::modelForDisplayName("5.5 Pro").apiModel, QString("gpt-5.5-pro"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "5.6 Sol").apiModel,
                 QString("openai/gpt-5.6-sol"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "5.6 Terra").apiModel,
                 QString("openai/gpt-5.6-terra"));
        QCOMPARE(ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "5.6 Luna").apiModel,
                 QString("openai/gpt-5.6-luna"));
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

        const ModelInfo flash = ModelCatalog::modelForDisplayName("Gemini 3.5 Flash");
        QCOMPARE(flash.apiModel, QString("google/gemini-3.5-flash"));
        QCOMPARE(flash.provider, ApiProvider::OpenRouterChat);
        QVERIFY(flash.supportsFiles);

        const ModelInfo flashLite = ModelCatalog::modelForDisplayName("Gemini Flash Lite");
        QCOMPARE(flashLite.apiModel, QString("google/gemini-3.1-flash-lite"));
        QVERIFY(flashLite.supportsFiles);

        const ModelInfo geminiPro = ModelCatalog::modelForDisplayName("Gemini Pro Latest");
        QCOMPARE(geminiPro.apiModel, QString("~google/gemini-pro-latest"));
        QVERIFY(geminiPro.supportsFiles);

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

    void gpt56ProModeUsesProviderSpecificRequestShape()
    {
        ChatMessage user;
        user.id = "u1";
        user.role = "user";
        user.text = "hello";

        ChatRequest request;
        request.history = {user};
        request.effort = "Medium";
        request.reasoningMode = "Pro";

        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.6 Sol");
        QJsonObject payload = buildOpenaiResponsesPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("gpt-5.6-sol"));
        QCOMPARE(payload.value("reasoning").toObject().value("mode").toString(), QString("pro"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("medium"));

        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenRouter", "5.6 Sol");
        payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("openai/gpt-5.6-sol-pro"));
        QVERIFY(!payload.value("reasoning").toObject().contains("mode"));
        QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), QString("medium"));

        request.reasoningMode = "Standard";
        payload = buildOpenaiChatPayload(request);
        QCOMPARE(payload.value("model").toString(), QString("openai/gpt-5.6-sol"));
    }

    void reasoningEffortMappingsMatchVendorCapabilities()
    {
        using EffortMapping = QPair<QString, QString>;
        const auto verify = [](const QString &provider,
                               const QString &displayName,
                               const QList<EffortMapping> &mappings) {
            const ModelInfo model = ModelCatalog::modelForProviderAndDisplayName(provider, displayName);
            QVariantList expectedOptions;
            for (const auto &[uiEffort, apiEffort] : mappings) {
                expectedOptions.append(uiEffort);

                ChatRequest request;
                request.model = model;
                request.effort = uiEffort;
                const QJsonObject payload = model.provider == ApiProvider::OpenAIResponses
                    ? buildOpenaiResponsesPayload(request)
                    : buildOpenaiChatPayload(request);

                if (model.provider == ApiProvider::OpenAIResponses) {
                    QCOMPARE(payload.value("reasoning").toObject().value("effort").toString(), apiEffort);
                } else if (model.provider == ApiProvider::OpenRouterChat) {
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
            QCOMPARE(ModelCatalog::effortOptionsForModel(model), expectedOptions);
        };

        const QList<EffortMapping> fullOpenAI{
            {"Instant", "none"},
            {"Medium", "medium"},
            {"High", "high"},
            {"Extra High", "xhigh"},
        };
        verify("OpenAI", "Astra", {{"Low", "low"},
                                      {"Medium", "medium"},
                                      {"High", "high"},
                                      {"Extra High", "xhigh"},
                                      {"Max", "max"}});
        for (const QString &model : {QStringLiteral("5.6 Sol"),
                                     QStringLiteral("5.6 Terra"),
                                     QStringLiteral("5.6 Luna"),
                                     QStringLiteral("5.5"),
                                     QStringLiteral("5.4-mini")}) {
            verify("OpenAI", model, fullOpenAI);
        }
        verify("OpenAI", "5.5 Pro", {{"Medium", "medium"}, {"High", "high"}, {"Extra High", "xhigh"}});

        for (const QString &model : {QStringLiteral("5.6 Sol"),
                                     QStringLiteral("5.6 Terra"),
                                     QStringLiteral("5.6 Luna")}) {
            verify("OpenRouter", model, fullOpenAI);
        }
        verify("OpenRouter", "GLM-5.3", {{"Instant", "low"}, {"High", "high"}, {"Extra High", "max"}});
        verify("OpenRouter", "Gemini 3.5 Flash", {{"Instant", "minimal"}, {"Medium", "medium"}, {"High", "high"}});
        verify("OpenRouter", "Gemini Flash Lite", {{"Instant", "minimal"}, {"Medium", "medium"}, {"High", "high"}});
        verify("OpenRouter", "Gemini Pro Latest", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("OpenRouter", "GPT OSS 20B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("OpenRouter", "Kimi K3", {{"Default", ""}});
        verify("OpenRouter", "Gemma 4 Free", {{"Default", ""}});
        verify("OpenRouter", "GLM-5.3 Flash", {{"Instant", "low"}, {"High", "high"}, {"Extra High", "max"}});

        verify("NVIDIA", "Nemotron 3 Ultra 550B A55B", {{"Instant", "none"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GPT OSS 20B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GPT OSS 120B", {{"Instant", "low"}, {"Medium", "medium"}, {"High", "high"}});
        verify("NVIDIA", "GLM-5.2", {{"Default", ""}});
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
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "Astra");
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
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "Astra");
        request.effort = "Medium";
        request.baseEffort = "Medium";
        request.stream = true;

        const QJsonObject create = buildOpenaiResponsesWebSocketEvent(request);
        QCOMPARE(create.value("type").toString(), QString("response.create"));
        QCOMPARE(create.value("model").toString(), QString("gpt-6-astra"));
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
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "5.6 Luna");
        request.effort = QStringLiteral("Medium");

        const QJsonObject event = buildOpenaiResponsesWebSocketEvent(request);
        QCOMPARE(event.value("type").toString(), QString("response.create"));
        QCOMPARE(event.value("model").toString(), QString("gpt-5.6-luna"));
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
        request.model = ModelCatalog::modelForProviderAndDisplayName("OpenAI", "Astra");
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
            QJsonObject{{"type", "function_call"}, {"name", "open_web_page"}, {"call_id", "call_1"}, {"arguments", "{\"url\":\"https://one.invalid\"}"}},
            QJsonObject{{"type", "function_call"}, {"name", "open_web_page"}, {"call_id", "call_2"}, {"arguments", "{\"url\":\"https://two.invalid\"}"}},
        };
        verify(ApiProvider::OpenAIResponses, responsesResult);

        ChatResult chatResult;
        chatResult.rawOutputItems = QJsonArray{QJsonObject{
            {"role", "assistant"},
            {"tool_calls", QJsonArray{
                QJsonObject{{"id", "call_1"}, {"type", "function"}, {"function", QJsonObject{{"name", "open_web_page"}, {"arguments", "{\"url\":\"https://one.invalid\"}"}}}},
                QJsonObject{{"id", "call_2"}, {"type", "function"}, {"function", QJsonObject{{"name", "open_web_page"}, {"arguments", "{\"url\":\"https://two.invalid\"}"}}}},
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
        ChatResult result;
        result.rawOutputItems = QJsonArray{
            QJsonObject{{"type", "function_call"}, {"name", "open_web_page"}, {"call_id", "call_1"}, {"arguments", "{\"url\":\"https://one.invalid\"}"}},
            QJsonObject{{"type", "function_call"}, {"name", "open_web_page"}, {"call_id", "call_2"}, {"arguments", "{\"url\":\"https://two.invalid\"}"}},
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
        controller.setSelectedModel(QStringLiteral("Astra"));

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
        controller.setSelectedModel(QStringLiteral("5.6 Luna"));

        controller.sendMessage(QStringLiteral("first"));
        QTRY_VERIFY(!controller.busy());
        controller.sendMessage(QStringLiteral("second"));
        QTRY_VERIFY(!controller.busy());

        QCOMPARE(PersistentApiClientProbe::instanceCount, 1);
        QCOMPARE(PersistentApiClientProbe::sendCount, 2);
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

    void alwaysApprovalAppliesOnlyToCurrentConversation()
    {
        ChatController controller(nullptr);
        QVERIFY(ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://one.invalid")));

        ChatControllerTestAccess::alwaysApproveWebBrowser(controller);

        QVERIFY(!ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://one.invalid/elsewhere")));
        QVERIFY(!ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://www.two.invalid")));

        controller.newChat();
        QVERIFY(ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://one.invalid")));

        Conversation approvedConversation;
        approvedConversation.id = QStringLiteral("approved-conversation");
        approvedConversation.webBrowserAlwaysApproved = true;
        ChatControllerTestAccess::setConversations(controller, {approvedConversation});
        controller.loadConversation(approvedConversation.id);
        QVERIFY(!ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://three.invalid")));
    }

    void globalAlwaysApprovalSettingAppliesToEveryConversation()
    {
        SettingsStore settings;
        settings.setWebBrowserAlwaysApproved(true);
        ChatController controller(&settings);
        QVERIFY(!ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://one.invalid")));

        controller.newChat();
        QVERIFY(!ChatControllerTestAccess::webApprovalRequired(controller, QStringLiteral("https://two.invalid")));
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

        request.model = ModelCatalog::modelForDisplayName("Gemini 3.5 Flash");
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

    void toolExecutorEvaluatesJavaScript()
    {
        ToolExecutor executor(nullptr, "test-js");
        const QJsonObject result = executor.execute("eval_javascript", QJsonObject{
            {"javascript_source_code", "const x = 2 ** 10; print(x + Math.sqrt(81));"},
        });
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("prints").toString(), QString("1033\n"));
    }

    void toolExecutorProvidesScopedJavaScriptFs()
    {
        ToolExecutor executor(nullptr, "test-js-fs");
        QJsonObject result = executor.execute("eval_javascript", QJsonObject{
            {"javascript_source_code", "fs.writeText('/tmp/result.txt', 'hello fs'); print(fs.readText('/tmp/result.txt'));"},
        });
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("prints").toString(), QString("hello fs\n"));

        result = executor.execute("eval_javascript", QJsonObject{
            {"javascript_source_code", "print(fs.readText('/../conversations.json') === '');"},
        });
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
        request.model = ModelCatalog::modelForDisplayName("Gemini 3.5 Flash");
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

QTEST_MAIN(CoreTests)
#include "test_core.moc"
