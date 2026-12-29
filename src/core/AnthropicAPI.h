#pragma once

#include "ApiClient.h"
#include "SseParser.h"

namespace MyChatty {

class AnthropicAPI final : public ApiClient {
public:
    explicit AnthropicAPI(QNetworkAccessManager *network);
    void send(const ChatRequest &request) override;
    static QNetworkRequest networkRequest(const ChatRequest &request, bool discovery = false);

private:
    void handleEvent(const QByteArray &data);
    void finish();
    SseParser m_parser;
    ChatResult m_result;
    QByteArray m_body;
    QByteArray m_input;
    QString m_error;
    bool m_stream = false;
    bool m_started = false;
    bool m_openBlock = false;
    bool m_invalidToolInput = false;
    bool m_finalDelta = false;
    bool m_stopped = false;
};

} // namespace MyChatty
