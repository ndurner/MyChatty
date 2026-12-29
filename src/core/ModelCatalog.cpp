#include "ModelCatalog.h"

namespace MyChatty {

QList<ModelInfo> ModelCatalog::models()
{
    return {
        {"6.3 Astra", "GPT-6.3 Astra", "gpt-6.3-astra", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"6.2 Sol", "GPT-6.2 Sol", "gpt-6.2-sol", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"6.1 Terra", "GPT-6.1 Terra", "gpt-6.1-terra", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"6 Luna", "GPT-6 Luna", "gpt-6-luna", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"6.3 Astra", "GPT-6.3 Astra", "openai/gpt-6.3-astra", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"6.2 Sol", "GPT-6.2 Sol", "openai/gpt-6.2-sol", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"6.1 Terra", "GPT-6.1 Terra", "openai/gpt-6.1-terra", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"6 Luna", "GPT-6 Luna", "openai/gpt-6-luna", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"GLM-5.3", "GLM-5.3", "z-ai/glm-5.3", ApiProvider::OpenRouterChat, "OpenRouter", {"Z.ai"}, false, false, {}, "🇨🇳", "PRC"},
        {"GLM-5.3", "GLM-5.3", "z-ai/glm-5.3", ApiProvider::OpenRouterChat, "OpenRouter", {"DeepInfra"}, false, false, {}, "🇺🇸", "US"},
        {"Kimi K3", "Kimi K3", "moonshotai/kimi-k3", ApiProvider::OpenRouterChat, "OpenRouter", {"Moonshot AI"}, true, false, {}, "🇨🇳", "PRC"},
        {"Kimi K3", "Kimi K3", "moonshotai/kimi-k3", ApiProvider::OpenRouterChat, "OpenRouter", {"Together"}, true, false, {}, "🇺🇸", "US"},
        // Artificial Analysis Intelligence Index v5.1, descending.
        {"Gemini 4 Neon", "Gemini 4 Neon", "google/gemini-4-neon", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini 4 Carbon", "Gemini 4 Carbon", "google/gemini-4-carbon", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini Helium", "Gemini Helium", "google/gemini-helium", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"GPT OSS 20B", "GPT OSS 20B", "openai/gpt-oss-20b", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, false},
        {"Gemma 4 Free", "Gemma 4 Free", "google/gemma-4-26b-a4b-it:free", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, false},
        {"GLM-5.3 Flash", "GLM-5.3 Flash", "z-ai/glm-5.3-flash", ApiProvider::OpenRouterChat, "OpenRouter", {"Z.ai"}, true, false, {}, "🇨🇳", "PRC"},
        {"GLM-5.3 Flash", "GLM-5.3 Flash", "z-ai/glm-5.3-flash", ApiProvider::OpenRouterChat, "OpenRouter", {"DeepInfra"}, true, false, {}, "🇺🇸", "US"},
        {"GLM-5.2", "GLM-5.2", "z-ai/glm-5.2", ApiProvider::NvidiaChat, "NVIDIA", {}, false, false,
         QJsonObject{{"temperature", 1}, {"top_p", 1}, {"max_tokens", 16384}}},
        {"Nemotron 3 Ultra 550B A55B", "Nemotron 3 Ultra", "nvidia/nemotron-3-ultra-550b-a55b", ApiProvider::NvidiaChat, "NVIDIA", {}, false, false,
         QJsonObject{{"temperature", 1}, {"top_p", 0.95}, {"max_tokens", 16384}, {"chat_template_kwargs", QJsonObject{{"force_nonempty_content", true}}}, {"reasoning_budget", 16384}}},
        {"GPT OSS 20B", "GPT OSS 20B", "openai/gpt-oss-20b", ApiProvider::NvidiaChat, "NVIDIA", {}, false, false,
         QJsonObject{{"temperature", 1}, {"top_p", 1}, {"max_tokens", 4096}}},
        {"GPT OSS 120B", "GPT OSS 120B", "openai/gpt-oss-120b", ApiProvider::NvidiaChat, "NVIDIA", {}, false, false,
         QJsonObject{{"temperature", 1}, {"top_p", 1}, {"max_tokens", 4096}}},
    };
}

ModelInfo ModelCatalog::anthropicModel(const QString &id, const QJsonObject &metadata)
{
    ModelInfo model;
    model.provider = ApiProvider::AnthropicMessages;
    model.providerLabel = providerName(model.provider);
    model.apiModel = model.displayName = id.trimmed();
    model.menuTitle = metadata.value("display_name").toString().trimmed();
    if (model.menuTitle.isEmpty())
        model.menuTitle = model.apiModel;
    model.capabilities = metadata.value("capabilities").toObject();
    model.maxOutputTokens = metadata.value("max_tokens").toInt();
    // Older caches and some gateways only supply the model ID and name.
    if (model.maxOutputTokens <= 0 && model.apiModel == "claude-gateway-fireworks-route-deepseek-v4p1-flash-1017")
        model.maxOutputTokens = 32768;
    model.supportsImages = model.capabilities.value("image_input").toObject().value("supported").toBool(true);
    model.supportsFiles = model.capabilities.value("pdf_input").toObject().value("supported").toBool(true);
    return model;
}

// Saved conversations use display names. Keep retired entries out of both menus
// while resolving existing chats and explicit CLI selections to their original IDs.
static QList<ModelInfo> lookupModels()
{
    static const QList<ModelInfo> legacy{
        {"Astra", "GPT-6 Astra", "gpt-6-astra", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.6 Sol", "GPT-5.6 Sol", "gpt-5.6-sol", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.6 Terra", "GPT-5.6 Terra", "gpt-5.6-terra", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.6 Luna", "GPT-5.6 Luna", "gpt-5.6-luna", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.5", "GPT-5.5", "gpt-5.5", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.4-mini", "GPT-5.4 mini", "gpt-5.4-mini", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.5 Pro", "GPT-5.5 Pro", "gpt-5.5-pro", ApiProvider::OpenAIResponses, "OpenAI", {}, true, true},
        {"5.6 Sol", "GPT-5.6 Sol", "openai/gpt-5.6-sol", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"5.6 Terra", "GPT-5.6 Terra", "openai/gpt-5.6-terra", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"5.6 Luna", "GPT-5.6 Luna", "openai/gpt-5.6-luna", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini 4 Hydrogen", "Gemini 4 Hydrogen", "google/gemini-4-hydrogen", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini 4 Argon", "Gemini 4 Argon", "google/gemini-4-argon", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini 3.5 Flash", "Gemini 3.5 Flash", "google/gemini-3.5-flash", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini Flash Lite", "Gemini Flash Lite", "google/gemini-3.1-flash-lite", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
        {"Gemini Pro Latest", "Gemini Pro Latest", "~google/gemini-pro-latest", ApiProvider::OpenRouterChat, "OpenRouter", {}, true, true},
    };
    return ModelCatalog::models() + legacy;
}

ModelInfo ModelCatalog::modelForDisplayName(const QString &displayName)
{
    for (const auto &model : lookupModels()) {
        if (model.displayName.compare(displayName, Qt::CaseInsensitive) == 0) {
            return model;
        }
    }
    return models().front();
}

ModelInfo ModelCatalog::modelForProviderAndDisplayName(const QString &provider, const QString &displayName,
                                                        const QString &providerCategory)
{
    if (provider.compare("Anthropic", Qt::CaseInsensitive) == 0)
        return anthropicModel(displayName);
    for (const auto &model : lookupModels()) {
        if (model.providerLabel.compare(provider, Qt::CaseInsensitive) == 0
            && model.displayName.compare(displayName, Qt::CaseInsensitive) == 0
            && (providerCategory.isEmpty()
                || model.providerCategory.compare(providerCategory, Qt::CaseInsensitive) == 0)) {
            return model;
        }
    }
    for (const auto &model : lookupModels()) {
        if (model.providerLabel.compare(provider, Qt::CaseInsensitive) == 0) {
            return model;
        }
    }
    return modelForDisplayName(displayName);
}

ModelInfo ModelCatalog::modelForApiName(const QString &apiName)
{
    for (const auto &model : lookupModels()) {
        if (model.apiModel.compare(apiName, Qt::CaseInsensitive) == 0
            || model.displayName.compare(apiName, Qt::CaseInsensitive) == 0) {
            return model;
        }
    }

    ModelInfo custom;
    custom.displayName = apiName;
    custom.menuTitle = apiName;
    custom.apiModel = apiName;
    custom.provider = apiName.contains('/') ? ApiProvider::OpenRouterChat : ApiProvider::OpenAIResponses;
    custom.providerLabel = providerName(custom.provider);
    custom.supportsFiles = custom.provider == ApiProvider::OpenAIResponses;
    return custom;
}

QString ModelCatalog::providerDisplayName(const QString &provider)
{
    // Saved conversations and protocol selection use the stable provider ID.
    return provider == "Anthropic" ? QStringLiteral("Claude Platform") : provider;
}

QVariantList ModelCatalog::providerOptions()
{
    QVariantList result;
    for (const QString &provider : {QStringLiteral("OpenAI"), QStringLiteral("OpenRouter"), QStringLiteral("NVIDIA"), QStringLiteral("Anthropic")}) {
        QVariantMap row;
        row["name"] = provider;
        row["displayName"] = providerDisplayName(provider);
        result.append(row);
    }
    return result;
}

QVariantList ModelCatalog::modelOptions()
{
    QVariantList result;
    for (const auto &model : models()) {
        QVariantMap row;
        row["displayName"] = model.displayName;
        row["menuTitle"] = model.menuTitle;
        row["apiModel"] = model.apiModel;
        row["provider"] = model.providerLabel;
        row["supportsImages"] = model.supportsImages;
        row["supportsFiles"] = model.supportsFiles;
        row["countryFlag"] = model.countryFlag;
        result.append(row);
    }
    return result;
}

QVariantList ModelCatalog::modelOptionsForProvider(const QString &provider)
{
    QVariantList result;
    for (const auto &model : models()) {
        if (model.providerLabel.compare(provider, Qt::CaseInsensitive) != 0) {
            continue;
        }
        QVariantMap row;
        for (const QVariant &existing : result) {
            if (existing.toMap().value("displayName").toString() == model.displayName) {
                row = existing.toMap();
                break;
            }
        }
        QVariantList providerCategories = row.value("providerCategories").toList();
        if (!model.providerCategory.isEmpty()) {
            providerCategories.append(QVariantMap{{"name", model.providerCategory}, {"countryFlag", model.countryFlag}});
        }
        row["displayName"] = model.displayName;
        row["menuTitle"] = model.menuTitle;
        row["apiModel"] = model.apiModel;
        row["provider"] = model.providerLabel;
        row["supportsImages"] = model.supportsImages;
        row["supportsFiles"] = model.supportsFiles;
        row["countryFlag"] = model.countryFlag;
        row["providerCategories"] = providerCategories;
        if (providerCategories.size() > 1) {
            row["countryFlag"] = QString();
        }
        bool replaced = false;
        for (int i = 0; i < result.size(); ++i) {
            if (result[i].toMap().value("displayName").toString() == model.displayName) {
                result[i] = row;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            result.append(row);
        }
    }
    return result;
}

QVariantList ModelCatalog::effortOptions()
{
    return {"Instant", "Medium", "High", "Extra High"};
}

static const QList<QPair<QString, QString>> anthropicEfforts{
    {"Low", "low"}, {"Medium", "medium"}, {"High", "high"}, {"Extra High", "xhigh"}, {"Max", "max"}
};

static QString openAIModelId(const ModelInfo &model)
{
    QString id = model.apiModel.trimmed().toLower();
    if (model.provider == ApiProvider::OpenRouterChat && id.startsWith("openai/"))
        id.remove(0, 7);
    else if (model.provider != ApiProvider::OpenAIResponses)
        return {};
    return id;
}

static bool currentGpt(const QString &id)
{
    return id == "gpt-6.3-astra" || id == "gpt-6.2-sol"
        || id == "gpt-6.1-terra" || id == "gpt-6-luna";
}

QVariantList ModelCatalog::effortOptionsForModel(const ModelInfo &model, bool pro)
{
    if (model.provider == ApiProvider::AnthropicMessages) {
        QVariantList levels{"Default"};
        const auto effort = model.capabilities.value("effort").toObject();
        if (effort.value("supported").toBool()) {
            for (const auto &[label, key] : anthropicEfforts) {
                if (effort.value(key).toObject().value("supported").toBool())
                    levels.append(label);
            }
        }
        return levels;
    }
    const QString apiModel = model.apiModel.trimmed().toLower();

    const QString id = openAIModelId(model);
    if (currentGpt(id)) {
        QVariantList levels{"Low", "Medium", "High", "Extra High", "Max"};
        if (id == "gpt-6-luna" || (id == "gpt-6.1-terra" && !(pro && model.provider == ApiProvider::OpenRouterChat)))
            levels.prepend("Instant");
        return levels;
    }
    if (apiModel == "google/gemini-4-argon" || apiModel == "google/gemini-4-carbon")
        return {"Low", "Medium", "High"};
    if (apiModel == "google/gemini-4-neon" || apiModel == "google/gemini-4-hydrogen")
        return {"Low", "Medium", "High", "Extra High"};
    if (apiModel == "google/gemini-helium")
        return {"Minimal", "Low", "Medium", "High", "Extra High"};

    if (model.provider == ApiProvider::OpenAIResponses) {
        if (apiModel == QStringLiteral("gpt-6-astra")) {
            return {"Low", "Medium", "High", "Extra High", "Max"};
        }
        if (apiModel == QStringLiteral("gpt-5.5-pro")) {
            return {"Medium", "High", "Extra High"};
        }
        return effortOptions();
    }

    if (model.provider == ApiProvider::NvidiaChat) {
        if (apiModel == QStringLiteral("nvidia/nemotron-3-ultra-550b-a55b")
            || apiModel == QStringLiteral("openai/gpt-oss-20b")
            || apiModel == QStringLiteral("openai/gpt-oss-120b")) {
            return {"Instant", "Medium", "High"};
        }
        if (apiModel == QStringLiteral("z-ai/glm-5.2")) {
            return {"Default"};
        }
        return effortOptions();
    }

    if (apiModel == QStringLiteral("z-ai/glm-5.3")) {
        return {"Instant", "High", "Extra High"};
    }
    if (apiModel == QStringLiteral("google/gemini-3.5-flash")
        || apiModel == QStringLiteral("google/gemini-3.1-flash-lite")
        || apiModel == QStringLiteral("~google/gemini-pro-latest")
        || apiModel == QStringLiteral("openai/gpt-oss-20b")) {
        return {"Instant", "Medium", "High"};
    }
    if (apiModel == QStringLiteral("moonshotai/kimi-k3")
        || apiModel == QStringLiteral("google/gemma-4-26b-a4b-it:free")) {
        return {"Default"};
    }
    if (apiModel == QStringLiteral("z-ai/glm-5.3-flash")) {
        return {"Instant", "High", "Extra High"};
    }
    return effortOptions();
}

QString ModelCatalog::providerName(ApiProvider provider)
{
    switch (provider) {
    case ApiProvider::OpenAIResponses:
        return "OpenAI";
    case ApiProvider::OpenRouterChat:
        return "OpenRouter";
    case ApiProvider::AnthropicMessages:
        return "Anthropic";
    case ApiProvider::NvidiaChat:
        return "NVIDIA";
    }
    return "OpenAI";
}

bool ModelCatalog::supportsProReasoning(const ModelInfo &model)
{
    QString apiModel = model.apiModel.trimmed().toLower();
    if (apiModel.startsWith(QStringLiteral("openai/"))) {
        apiModel.remove(0, QStringLiteral("openai/").size());
    }
    if (apiModel.endsWith(QStringLiteral("-pro"))) {
        apiModel.chop(QStringLiteral("-pro").size());
    }
    return (model.provider == ApiProvider::OpenAIResponses
            || model.provider == ApiProvider::OpenRouterChat)
        && ((currentGpt(apiModel) && apiModel != "gpt-6.3-astra")
            || apiModel == QStringLiteral("gpt-5.6")
            || apiModel.startsWith(QStringLiteral("gpt-5.6-")));
}

bool ModelCatalog::supportsMidTurnSteering(const ModelInfo &model)
{
    return model.provider == ApiProvider::OpenAIResponses
        && (currentGpt(openAIModelId(model)) || model.apiModel == "gpt-6-astra");
}

QString ModelCatalog::openAIReasoningEffort(const QString &effort)
{
    const QString normalized = effort.trimmed().toLower();
    if (normalized == "instant" || normalized == "low") {
        return "low";
    }
    if (normalized == "max") {
        return "max";
    }
    if (normalized == "extra high") {
        return "xhigh";
    }
    if (normalized == "high") {
        return "high";
    }
    return "medium";
}

QString ModelCatalog::openRouterReasoningEffort(const QString &effort)
{
    const QString normalized = effort.trimmed().toLower();
    if (normalized == "instant") {
        return "low";
    }
    if (normalized == "extra high" || normalized == "pro") {
        return "xhigh";
    }
    if (normalized == "high") {
        return "high";
    }
    return "medium";
}

QString ModelCatalog::reasoningEffort(const ModelInfo &model, const QString &effort, bool pro)
{
    if (model.provider == ApiProvider::AnthropicMessages) {
        for (const auto &[label, key] : anthropicEfforts) {
            if (effort == label && effortOptionsForModel(model).contains(label))
                return key;
        }
        return {};
    }
    const QString apiModel = model.apiModel.trimmed().toLower();
    const QString normalized = effort.trimmed().toLower();

    if (currentGpt(openAIModelId(model)) || apiModel.startsWith("google/gemini-4-")
        || apiModel == "google/gemini-helium") {
        for (const QVariant &option : effortOptionsForModel(model, pro)) {
            if (option.toString().toLower() == normalized) {
                if (normalized == "instant")
                    return "none";
                return normalized == "extra high" ? QStringLiteral("xhigh") : normalized;
            }
        }
        return "medium";
    }

    if (model.provider == ApiProvider::OpenAIResponses) {
        if (apiModel == QStringLiteral("gpt-6-astra")) {
            return openAIReasoningEffort(effort);
        }
        if (apiModel == QStringLiteral("gpt-5.5-pro")) {
            if (normalized == QStringLiteral("extra high")) {
                return QStringLiteral("xhigh");
            }
            return normalized == QStringLiteral("high")
                ? QStringLiteral("high")
                : QStringLiteral("medium");
        }
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("none");
        }
        return openAIReasoningEffort(effort);
    }

    if (model.provider == ApiProvider::NvidiaChat) {
        if (apiModel == QStringLiteral("nvidia/nemotron-3-ultra-550b-a55b")) {
            if (normalized == QStringLiteral("instant")) {
                return QStringLiteral("none");
            }
            return normalized == QStringLiteral("medium")
                ? QStringLiteral("medium")
                : QStringLiteral("high");
        }
        if (apiModel == QStringLiteral("openai/gpt-oss-20b")
            || apiModel == QStringLiteral("openai/gpt-oss-120b")) {
            if (normalized == QStringLiteral("instant")) {
                return QStringLiteral("low");
            }
            return normalized == QStringLiteral("medium")
                ? QStringLiteral("medium")
                : QStringLiteral("high");
        }
        return {};
    }

    if (apiModel == QStringLiteral("moonshotai/kimi-k2.6")
        || apiModel == QStringLiteral("moonshotai/kimi-k3")
        || apiModel == QStringLiteral("google/gemma-4-26b-a4b-it:free")) {
        return {};
    }
    if (apiModel == QStringLiteral("z-ai/glm-5.3-flash")) {
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("low");
        }
        if (normalized == QStringLiteral("extra high")) {
            return QStringLiteral("max");
        }
        return QStringLiteral("high");
    }
    if (apiModel == QStringLiteral("z-ai/glm-5.3")) {
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("low");
        }
        if (normalized == QStringLiteral("extra high")) {
            return QStringLiteral("max");
        }
        return QStringLiteral("high");
    }
    if (apiModel == QStringLiteral("google/gemini-3.5-flash")
        || apiModel == QStringLiteral("google/gemini-3.1-flash-lite")) {
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("minimal");
        }
        return normalized == QStringLiteral("high")
            ? QStringLiteral("high")
            : QStringLiteral("medium");
    }
    if (apiModel == QStringLiteral("~google/gemini-pro-latest")
        || apiModel == QStringLiteral("openai/gpt-oss-20b")) {
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("low");
        }
        return normalized == QStringLiteral("high")
            ? QStringLiteral("high")
            : QStringLiteral("medium");
    }
    if (apiModel.startsWith(QStringLiteral("openai/gpt-5.6-"))) {
        if (normalized == QStringLiteral("instant")) {
            return QStringLiteral("none");
        }
        return openRouterReasoningEffort(effort);
    }
    return openRouterReasoningEffort(effort);
}

QString ModelCatalog::textVerbosity(const QString &effort)
{
    const QString normalized = effort.trimmed().toLower();
    if (normalized == "instant" || normalized == "low") {
        return "low";
    }
    if (normalized == "high" || normalized == "extra high" || normalized == "max" || normalized == "pro") {
        return "high";
    }
    return "medium";
}

} // namespace MyChatty
