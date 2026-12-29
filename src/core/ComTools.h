#pragma once

#include <QJsonObject>
#include <memory>

namespace MyChatty {
class ConversationFileStore;

// Owned, used and destroyed by one script worker on its STA thread.
class ComTools {
public:
    explicit ComTools(ConversationFileStore &files);
    ~ComTools();
    QJsonObject execute(const QString &name, const QJsonObject &args);

private:
    struct State;
    std::unique_ptr<State> state;
};
}
