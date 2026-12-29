#pragma once

#include <QJSEngine>
#include <QVariant>

namespace MyChatty {

// The worker's lazy STA must outlive the engine and all its opaque values.
class ComApartment final {
public:
    ComApartment() = default;
    Q_DISABLE_COPY_MOVE(ComApartment)
    ~ComApartment();
    void ensureInitialized();
private:
    bool initialized = false;
};

class ComTools final : public QObject {
    Q_OBJECT
public:
    ComTools(QJSEngine &js, ComApartment &sta) : engine(js), apartment(sta) {}

    Q_INVOKABLE QVariant missing() const;
    Q_INVOKABLE QVariant listServers(const QString &filter);
    Q_INVOKABLE QVariant open(const QString &progId, bool active);
    Q_INVOKABLE QVariant inspect(const QVariant &ref, const QString &filter);
    Q_INVOKABLE QVariant execute(const QVariant &ref, const QVariantList &steps);
    Q_INVOKABLE QVariant release(const QVariant &ref);

private:
    template<typename Operation> QVariant run(Operation operation);
    QJSEngine &engine;
    ComApartment &apartment;
};
} // namespace MyChatty
