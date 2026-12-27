#pragma once

#include "ChatTypes.h"
#include <optional>

namespace MyChatty::DecisionReview {

constexpr double AutoApprove = 0.70;
constexpr double Warn = 0.30;
QJsonObject payload(ApiProvider provider, const QList<ChatMessage> &messages,
                    const QJsonArray &completed, const QString &action);
std::optional<double> score(ApiProvider provider, const QJsonObject &response);

} // namespace MyChatty::DecisionReview
