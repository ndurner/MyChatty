// Standalone experiment. No production bridge, model calls, Office process or workbook.
#include <QCoreApplication>
#include <QJSEngine>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QThread>
#include <QVariant>
#include <qt_windows.h>
#include <oleauto.h>
#include <wrl/client.h>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;
static void check(bool ok, const QString &what)
{
    if (!ok)
        throw std::runtime_error(what.toStdString());
}

struct Stats {
    DWORD thread = GetCurrentThreadId();
    int acquired = 0, explicitReleases = 0, automatic = 0, peak = 0;
    int live() const { return acquired - explicitReleases - automatic; }
};

struct State {
    Stats &stats;
    ComPtr<IDispatch> object;

    State(Stats &s, ComPtr<IDispatch> p) : stats(s), object(std::move(p)) {
        ++stats.acquired;
        stats.peak = qMax(stats.peak, stats.live());
    }
    void close(bool manual) {
        if (!object)
            return;
        if (GetCurrentThreadId() != stats.thread)
            qFatal("Release on wrong thread");
        object.Reset();
        ++(manual ? stats.explicitReleases : stats.automatic);
    }
    ~State() { close(false); }
};
struct Reference { std::shared_ptr<State> state; };
Q_DECLARE_METATYPE(Reference)

static QString nameOf(ITypeInfo *info, MEMBERID member = MEMBERID_NIL)
{
    BSTR name = nullptr;
    info->GetDocumentation(member, &name, nullptr, nullptr, nullptr);
    const auto text = QString::fromWCharArray(name, SysStringLen(name));
    SysFreeString(name);
    return text;
}

// Only metadata. Never enumerate property values or invoke getters.
static QVariantMap describe(ITypeInfo *info, const QString &filter)
{
    TYPEATTR *attr = nullptr;
    if (FAILED(info->GetTypeAttr(&attr)))
        return {};
    auto release = qScopeGuard([&] { info->ReleaseTypeAttr(attr); });
    QVariantList members;
    for (UINT i = 0; i < attr->cFuncs; ++i) {
        FUNCDESC *f = nullptr;
        if (FAILED(info->GetFuncDesc(i, &f)))
            continue;
        auto freeFunc = qScopeGuard([&] { info->ReleaseFuncDesc(f); });
        if (f->wFuncFlags & (FUNCFLAG_FRESTRICTED | FUNCFLAG_FHIDDEN))
            continue;
        const QString name = nameOf(info, f->memid);
        if (!name.contains(filter, Qt::CaseInsensitive))
            continue;
        const QString op = f->invkind == INVOKE_PROPERTYGET ? "get" :
                           f->invkind == INVOKE_FUNC ? "call" : "set";
        std::vector<BSTR> names(f->cParams + 1);
        UINT n = 0;
        info->GetNames(f->memid, names.data(), UINT(names.size()), &n);
        QStringList parameters;
        for (int j = 0; j < f->cParams; ++j) {
            QString arg = UINT(j + 1) < n ? QString::fromWCharArray(names[j + 1])
                : (op.startsWith("set") && j + 1 == f->cParams ? "value" : QString("arg%1").arg(j + 1));
            if (f->lprgelemdescParam[j].paramdesc.wParamFlags & PARAMFLAG_FOPT)
                arg += '?';
            parameters << arg;
        }
        for (auto s : names)
            SysFreeString(s);
        const auto signature = QString("%1 %2(%3)").arg(op, name, parameters.join(", "));
        if (!members.contains(signature))
            members.append(signature);
    }
    return {{"type", nameOf(info)}, {"members", members}};
}

class Bridge : public QObject {
    Q_OBJECT
    QJSEngine &js;
    Stats &stats;
    QVariant fail(const QString &message) {
        js.throwError(message);
        return {};
    }
    QVariant wrap(ComPtr<IDispatch> p) {
        return QVariant::fromValue(Reference{std::make_shared<State>(stats, std::move(p))});
    }
    std::shared_ptr<State> require(const QVariant &v) {
        auto s = v.value<Reference>().state;
        if (!s || !s->object) {
            fail(s ? "Released COM reference" : "Expected COM reference");
            return {};
        }
        return s;
    }

public:
    Bridge(QJSEngine &engine, Stats &s) : js(engine), stats(s) {}
    Q_INVOKABLE QVariant open(const QString &name) {
        if (name != "Scripting.Dictionary")
            return fail("Only Scripting.Dictionary is enabled in this test");
        CLSID clsid{};
        ComPtr<IDispatch> object;
        if (FAILED(CLSIDFromProgID(L"Scripting.Dictionary", &clsid)) ||
            FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&object))))
            return fail("Cannot open dictionary");
        return wrap(std::move(object));
    }
    Q_INVOKABLE void release(const QVariant &ref) {
        if (auto s = require(ref))
            s->close(true);
    }
    Q_INVOKABLE QVariant copy(const QVariant &ref) { return ref; } // test a second QVariant
    Q_INVOKABLE QVariant inspect(const QVariant &ref, const QString &filter) {
        auto s = require(ref);
        if (!s)
            return {};
        ComPtr<ITypeInfo> info;
        if (FAILED(s->object->GetTypeInfo(0, LOCALE_USER_DEFAULT, &info)))
            return fail("No type information");
        return describe(info.Get(), filter);
    }
    // The lifetime probe only needs get and call.
    Q_INVOKABLE QVariant execute(const QVariant &ref, const QVariantList &steps) {
        auto s = require(ref);
        if (!s)
            return {};
        ComPtr<IDispatch> current = s->object;
        for (qsizetype i = 0; i < steps.size(); ++i) {
            const auto step = steps[i].toMap();
            const bool get = step.contains("get");
            if (get == step.contains("call"))
                return fail("Expected a get or call step");
            auto args = step.value("args").toList();
            QString member = step.value(get ? "get" : "call").toString();
            auto key = reinterpret_cast<LPOLESTR>(member.data());
            DISPID id;
            if (FAILED(current->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &id)))
                return fail("Unknown member " + member);
            std::vector<VARIANT> params(args.size());
            VARIANT result{};
            auto clear = qScopeGuard([&] {
                for (auto &v : params)
                    VariantClear(&v);
                VariantClear(&result);
            });
            for (qsizetype j = 0; j < args.size(); ++j) {
                auto &v = params[args.size() - 1 - j];
                if (args[j].typeId() == QMetaType::QString) {
                    const auto text = args[j].toString();
                    v.vt = VT_BSTR;
                    v.bstrVal = SysAllocStringLen(reinterpret_cast<const wchar_t *>(text.utf16()), UINT(text.size()));
                } else {
                    auto other = require(args[j]);
                    if (!other)
                        return {};
                    v.vt = VT_DISPATCH;
                    other->object.CopyTo(&v.pdispVal);
                }
            }
            DISPPARAMS dp{params.data(), nullptr, UINT(params.size()), 0};
            const WORD flags = get ? DISPATCH_PROPERTYGET : DISPATCH_METHOD;
            if (FAILED(current->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &dp, &result, nullptr, nullptr)))
                return fail("Invoke failed " + member);
            if (result.vt == VT_DISPATCH && result.pdispVal) {
                current = result.pdispVal;
                if (i + 1 == steps.size())
                    return wrap(std::move(current));
                continue;
            }
            if (i + 1 != steps.size())
                return fail("Expected an object");
            switch (result.vt) {
            case VT_EMPTY: case VT_NULL: return {};
            case VT_I4: return int(result.lVal);
            case VT_BSTR: return QString::fromWCharArray(result.bstrVal, SysStringLen(result.bstrVal));
            default: return fail("Unsupported probe result");
            }
        }
        return fail("Empty step list");
    }
};

static void excelMetadata()
{
    GUID excel{};
    CLSIDFromString(L"{00020813-0000-0000-C000-000000000046}", &excel);
    ComPtr<ITypeLib> lib;
    if (FAILED(LoadRegTypeLib(excel, 1, 9, LOCALE_USER_DEFAULT, &lib))) {
        puts("SKIP Excel 1.9 type library unavailable");
        return;
    }
    for (UINT i = 0; i < lib->GetTypeInfoCount(); ++i) {
        ComPtr<ITypeInfo> info;
        if (FAILED(lib->GetTypeInfo(i, &info)) || nameOf(info.Get()) != "Range")
            continue;
        for (auto filter : {"Value2", "Text", "Item"}) {
            auto result = describe(info.Get(), filter);
            puts(QJsonDocument::fromVariant(result).toJson(QJsonDocument::Compact).constData());
            check(!result["members"].toList().isEmpty(), "Missing Excel member");
        }
        return;
    }
    check(false, "Excel Range missing");
}

static QJSValue run(QJSEngine &js, const QString &source)
{
    auto result = js.evaluate(source);
    if (result.isError())
        check(false, result.toString() + " line " + result.property("lineNumber").toString());
    return result;
}

static void trial(const QString &mode)
{
    Stats stats;
    {
        QJSEngine js;
        Bridge host(js, stats);
        QJSEngine::setObjectOwnership(&host, QJSEngine::CppOwnership);
        js.globalObject().setProperty("com", js.newQObject(&host));
        run(js, R"JS(
            function dict() { return com.open("Scripting.Dictionary"); }
            function assert(ok, why) { if (!ok) throw Error(why); }
            function expectError(fn, text) {
                try { fn(); } catch(e) { if (String(e).includes(text)) return; throw e; }
                throw Error("Expected " + text);
            }
        )JS");
        if (mode == "explicit") {
            run(js, R"JS(
                var a = dict(), b = a, c = com.copy(a);
                assert(com.execute(c, [{get:"Count"}]) === 0, "round trip");
                com.release(b);
                expectError(() => com.execute(a, [{get:"Count"}]), "Released");
                expectError(() => com.release(c), "Released");
                expectError(() => com.execute({handle:1}, [{get:"Count"}]), "Expected COM");
            )JS");
            check(stats.explicitReleases == 1 && !stats.live(), "release through alias");
        } else if (mode == "gc") {
            run(js, "var keep = dict(); (function(){ var tmp = dict(); })();");
            js.collectGarbage();
            check(stats.live() == 1 && stats.automatic == 1, "GC did not release temporary");
            run(js, "assert(com.execute(keep, [{get:'Count'}]) === 0, 'root lost'); keep = null;");
            js.collectGarbage();
            check(!stats.live(), "GC after dropping root");
        } else if (mode == "execute") {
            const auto signature = run(js, R"JS(
                var outer = dict(), child = dict();
                com.execute(outer, [{call:"Add",args:["child", child]}]);
                com.release(child);
                JSON.stringify(com.inspect(outer, "Item"));
            )JS").toString();
            puts(qPrintable(signature));
            check(signature.contains("Item"), "inspect");
            run(js, R"JS(
                for (let i=0; i<1040; ++i)
                    assert(com.execute(outer, [{get:"Item",args:["child"]}, {get:"Count"}]) === 0, "chain");
                expectError(() => com.execute(outer,[{get:"Item",args:["child"]}, {get:"Bogus"}]), "Unknown member");
            )JS");
            check(stats.acquired == 2, "intermediate escaped");
            run(js, R"JS(
                for (let i=0; i<2080; ++i) {
                    const x = com.execute(outer, [{get:"Item",args:["child"]}]);
                    assert(com.execute(x, [{get:"Count"}]) === 0, "returned object");
                }
            )JS");
            printf("before forced GC: live=%d automatic=%d\n", stats.live(), stats.automatic);
            // A collection already in progress may leave recently allocated
            // wrappers for another pass. Require the same final live count.
            const auto collectTemporaries = [&] {
                for (int pass = 1; pass <= 3 && stats.live() > 1; ++pass) {
                    js.collectGarbage();
                    printf("after forced collection %d: live=%d (one rooted)\n", pass, stats.live());
                }
                check(stats.live() == 1, "temporary references survived collection");
            };
            check(stats.acquired == 2082, "wrong reference count");
            collectTemporaries();
            run(js, R"JS(
                for (let i=0; i<2080; ++i)
                    com.release(com.execute(outer, [{get:"Item",args:["child"]}]));
            )JS");
            check(stats.live() == 1 && stats.explicitReleases == 2081, "explicit loop release");
            const auto before = stats.automatic;
            run(js, R"JS(
                for (let i=0; i<25000; ++i)
                    com.execute(outer, [{get:"Item",args:["child"]}]);
            )JS");
            printf("25000 discarded returns: live=%d automatic releases during loop=%d\n",
                   stats.live(), stats.automatic - before);
            collectTemporaries();
            run(js, "assert(com.execute(outer, [{get:'Count'}]) === 1, 'lost outer')");
        } else {
            run(js, "var rooted = dict(); var cycle = {ref:rooted}; cycle.self = cycle;");
            if (mode == "throw")
                check(js.evaluate("throw Error('test')").isError(), "exception");
            if (mode == "interrupt") {
                auto *timer = QThread::create([&] { QThread::msleep(30); js.setInterrupted(true); });
                timer->start();
                js.evaluate("while(true) {}");
                timer->wait();
                delete timer;
                check(js.isInterrupted(), "interrupt");
            }
            check(stats.live() == 1, "root lost before teardown");
        }
    }
    check(stats.live() == 0, "reference survived engine destruction");
    printf("PASS %s acquired=%d explicit=%d automatic=%d peak=%d remaining=%d\n",
           qPrintable(mode), stats.acquired, stats.explicitReleases, stats.automatic, stats.peak, stats.live());
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    setvbuf(stdout, nullptr, _IONBF, 0);
    int status = 0;
    auto *worker = QThread::create([&] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            status = 2;
            return;
        }
        auto finish = qScopeGuard([] { CoUninitialize(); });
        for (auto mode : {"explicit","gc","execute","normal","throw","interrupt","excel"}) {
            try {
                if (QString(mode) == "excel")
                    excelMetadata();
                else
                    trial(mode);
            } catch (const std::exception &e) {
                printf("FAIL %s: %s\n", mode, e.what());
                status = 1;
            }
        }
    });
    worker->start();
    worker->wait();
    delete worker;
    return status;
}
#include "main.moc"

