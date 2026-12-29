#include "ComTools.h"

#include <QScopeGuard>
#include <qt_windows.h>
#include <oleauto.h>
#include <wrl/client.h>
#include <cmath>
#include <memory>
#include <vector>

namespace MyChatty {
using Microsoft::WRL::ComPtr;

// Copies of the same script value share its release state. A new com.execute
// result owns an independent reference, even if COM returns the same object.
struct ComReference {
    std::shared_ptr<ComPtr<IDispatch>> object;
};
struct MissingArgument {};
} // namespace MyChatty

Q_DECLARE_METATYPE(MyChatty::ComReference)
Q_DECLARE_METATYPE(MyChatty::MissingArgument)

namespace MyChatty {
namespace {
struct AutomationError { QString message; };

[[noreturn]] void fail(QString message, HRESULT hr = S_OK)
{
    if (FAILED(hr))
        message += QString(" (0x%1)").arg(quint32(hr), 8, 16, QChar('0'));
    throw AutomationError{message};
}

QVariant wrap(ComPtr<IDispatch> object)
{
    if (!object)
        return QVariant::fromValue(nullptr);
    return QVariant::fromValue(ComReference{std::make_shared<ComPtr<IDispatch>>(std::move(object))});
}

ComPtr<IDispatch> &require(const QVariant &value)
{
    const auto *ref = get_if<ComReference>(&value);
    if (!ref || !ref->object)
        fail("Expected an opaque COM reference");
    if (!*ref->object)
        fail("COM object was released. Keep the reference until its last use.");
    return *ref->object;
}

QString string(BSTR value)
{
    return QString::fromWCharArray(value, SysStringLen(value));
}

QByteArray binaryResult(SAFEARRAY *array)
{
    if (!array || SafeArrayGetDim(array) != 1 || SafeArrayGetElemsize(array) != 1
        || array->rgsabound[0].cElements > 32 * 1024 * 1024)
        fail("Expected a byte array up to 32 MiB");
    void *data = nullptr;
    if (FAILED(SafeArrayAccessData(array, &data)))
        fail("Cannot read byte array");
    auto unlock = qScopeGuard([&] { SafeArrayUnaccessData(array); });
    return QByteArray(static_cast<const char *>(data), array->rgsabound[0].cElements);
}

void argument(const QVariant &value, VARIANT &out)
{
    if (value.metaType() == QMetaType::fromType<MissingArgument>()) {
        out.vt = VT_ERROR;
        out.scode = DISP_E_PARAMNOTFOUND;
    } else if (value.metaType() == QMetaType::fromType<ComReference>()) {
        out.vt = VT_DISPATCH;
        require(value).CopyTo(&out.pdispVal);
    } else if (value.typeId() == QMetaType::QString) {
        const auto text = value.toString();
        out.vt = VT_BSTR;
        out.bstrVal = SysAllocStringLen(reinterpret_cast<const wchar_t *>(text.utf16()), UINT(text.size()));
        if (!out.bstrVal)
            fail("Cannot allocate COM string");
    } else if (value.typeId() == QMetaType::Bool) {
        out.vt = VT_BOOL;
        out.boolVal = value.toBool() ? VARIANT_TRUE : VARIANT_FALSE;
    } else if (value.typeId() == QMetaType::Int || value.typeId() == QMetaType::Double ||
               value.typeId() == QMetaType::UInt) {
        const double n = value.toDouble();
        if (!std::isfinite(n))
            fail("Expected finite COM number");
        if (n >= LONG_MIN && n <= LONG_MAX && std::trunc(n) == n) {
            out.vt = VT_I4;
            out.lVal = LONG(n);
        } else {
            out.vt = VT_R8;
            out.dblVal = n;
        }
    } else if (value.typeId() == QMetaType::Nullptr) {
        out.vt = VT_NULL;
    } else {
        fail("Unsupported COM argument. Use a scalar, COM reference or com.missing");
    }
}

ComPtr<IDispatch> dispatchResult(const VARIANT &v)
{
    ComPtr<IDispatch> obj;
    if (v.vt == VT_DISPATCH)
        obj = v.pdispVal;
    else if (v.vt == VT_UNKNOWN && v.punkVal) {
        if (FAILED(v.punkVal->QueryInterface(IID_PPV_ARGS(&obj))))
            fail("Object does not support IDispatch");
    } else {
        fail("Expected a COM object for the next COM step");
    }
    return obj;
}

QVariant scalarResult(VARIANT &v)
{
    switch (v.vt) {
    case VT_EMPTY: case VT_NULL: return QVariant::fromValue(nullptr);
    case VT_BOOL: return v.boolVal != VARIANT_FALSE;
    case VT_BSTR: return string(v.bstrVal);
    case VT_I4: return int(v.lVal);
    default:
        if (v.vt == VT_ERROR || FAILED(VariantChangeType(&v, &v, VARIANT_NOVALUEPROP, VT_R8)))
            fail(QString("Unsupported COM result type %1").arg(v.vt));
        return v.dblVal;
    }
}

// Dictionary.Keys/Items return a vector. Excel Range.Value2 returns a matrix
// with one-based indices. Preserve the row shape even for a single column.
QVariantList arrayResult(SAFEARRAY *array)
{
    const UINT dimensions = array ? SafeArrayGetDim(array) : 0;
    if ((dimensions != 1 && dimensions != 2) || SafeArrayGetElemsize(array) != sizeof(VARIANT))
        fail("Expected a one- or two-dimensional COM variant array");
    LONG lower[2]{};
    qint64 count[2]{1, 1};
    for (UINT i = 0; i < dimensions; ++i) {
        LONG upper;
        if (FAILED(SafeArrayGetLBound(array, i + 1, &lower[i])) ||
            FAILED(SafeArrayGetUBound(array, i + 1, &upper)))
            fail("Cannot read COM array bounds");
        count[i] = qint64(upper) - lower[i] + 1;
        if (count[i] <= 0)
            return {};
        if (count[i] > 100000 || count[0] * count[1] > 100000)
            fail("COM array exceeds 100000 elements. Read a smaller range");
    }
    QVariantList result;
    result.reserve(count[0]);
    for (qint64 row = 0; row < count[0]; ++row) {
        QVariantList cells;
        if (dimensions == 2)
            cells.reserve(count[1]);
        for (qint64 column = 0; column < count[1]; ++column) {
            LONG indices[]{LONG(lower[0] + row), LONG(lower[1] + column)};
            VARIANT cell{};
            auto clear = qScopeGuard([&] { VariantClear(&cell); });
            const auto hr = SafeArrayGetElement(array, indices, &cell);
            if (FAILED(hr))
                fail("Cannot read COM array element", hr);
            auto &target = dimensions == 2 ? cells : result;
            if (cell.vt == VT_ERROR)
                target.append(QVariantMap{{"error", int(cell.scode)}});
            else
                target.append(scalarResult(cell));
        }
        if (dimensions == 2)
            result.append(QVariant(cells));
    }
    return result;
}

QVariant finalResult(VARIANT &v)
{
    if (v.vt == (VT_ARRAY | VT_UI1))
        return binaryResult(v.parray);
    if (v.vt == (VT_ARRAY | VT_VARIANT))
        return arrayResult(v.parray);
    if (v.vt == VT_DISPATCH || v.vt == VT_UNKNOWN)
        return wrap(dispatchResult(v));
    return scalarResult(v);
}

// Prepare every step before the first Invoke. A malformed later step must
// not cause an earlier method to run, even if it would otherwise succeed.
struct ExecutionStep {
    QString member;
    WORD flags = 0;
    std::vector<VARIANT> params;

    ExecutionStep() = default;
    Q_DISABLE_COPY_MOVE(ExecutionStep)
    ~ExecutionStep()
    {
        for (auto &v : params)
            VariantClear(&v);
    }

    void prepare(const QVariant &input, bool last)
    {
        const auto step = input.toMap();
        const bool get = step.contains("get");
        const bool call = step.contains("call");
        const bool set = step.contains("set");
        if (int(get) + int(call) + int(set) != 1)
            fail("Expected one object per step: {get:'Name'}, {call:'Open',args:[file]} or {set:'Name',value:'Sheet1'}");
        const auto name = step.value(get ? "get" : call ? "call" : "set");
        member = name.toString();
        if (name.typeId() != QMetaType::QString || member.trimmed().isEmpty() || member.contains(QChar::Null))
            fail("Expected a non-empty COM member name");
        if (set && !last)
            fail("A property assignment must be the last step. Use a separate com.execute call for each property.");
        if (set != step.contains("value"))
            fail(set ? "A set step requires value" : "Only a set step accepts value");
        const bool hasArgs = step.contains("args");
        if (step.size() != 1 + int(hasArgs) + int(set))
            fail("Unexpected step field. Use get, call or set with optional args and a value for set");
        if (hasArgs && step.value("args").typeId() != QMetaType::QVariantList)
            fail("Expected args to be an array");

        auto values = step.value("args").toList();
        if (set) {
            const auto value = step.value("value");
            flags = value.metaType() == QMetaType::fromType<ComReference>()
                ? DISPATCH_PROPERTYPUTREF : DISPATCH_PROPERTYPUT;
            values.append(value);
        } else {
            flags = get ? DISPATCH_PROPERTYGET : DISPATCH_METHOD;
        }
        if (values.size() > 128)
            fail("Expected up to 128 positional arguments");
        // IDispatch takes arguments right-to-left, with the assigned value first.
        params.resize(values.size());
        for (qsizetype i = 0; i < values.size(); ++i)
            argument(values.at(i), params[values.size() - i - 1]);
    }

    void invoke(IDispatch *object, VARIANT &result);
};

static QString memberHint(IDispatch *object, const QString &member);

void ExecutionStep::invoke(IDispatch *object, VARIANT &result)
{
    auto key = reinterpret_cast<wchar_t *>(member.data());
    DISPID dispid;
    HRESULT hr = object->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &dispid);
    if (FAILED(hr))
        fail("Unknown member " + member + ". " + memberHint(object, member), hr);

    EXCEPINFO ex{};
    auto cleanup = qScopeGuard([&] {
        SysFreeString(ex.bstrSource);
        SysFreeString(ex.bstrDescription);
        SysFreeString(ex.bstrHelpFile);
    });
    DISPID put = DISPID_PROPERTYPUT;
    DISPPARAMS dispatch{params.data(), nullptr, UINT(params.size()), 0};
    if (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
        dispatch.rgdispidNamedArgs = &put;
        dispatch.cNamedArgs = 1;
    }
    UINT index = UINT_MAX;
    hr = object->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, flags, &dispatch, &result, &ex, &index);
    if (FAILED(hr)) {
        if (ex.pfnDeferredFillIn)
            ex.pfnDeferredFillIn(&ex);
        if (hr == DISP_E_PARAMNOTOPTIONAL || hr == DISP_E_BADPARAMCOUNT ||
            hr == DISP_E_NOTACOLLECTION || hr == DISP_E_MEMBERNOTFOUND) {
            const QString op = flags == DISPATCH_PROPERTYGET ? "get" : flags == DISPATCH_METHOD ? "call" : "set";
            fail(QString("Cannot %1 '%2'. ").arg(op, member) + memberHint(object, member), hr);
        }
        if ((hr == DISP_E_TYPEMISMATCH || hr == DISP_E_PARAMNOTFOUND) && index < params.size())
            member += QString(" argument %1").arg(params.size() - index);
        if (ex.bstrDescription)
            member += ": " + string(ex.bstrDescription);
        fail(member, hr);
    }
}

static QString nameOf(ITypeInfo *info, MEMBERID member = MEMBERID_NIL)
{
    BSTR name = nullptr;
    info->GetDocumentation(member, &name, nullptr, nullptr, nullptr);
    const auto text = string(name);
    SysFreeString(name);
    return text;
}

// Only metadata. Never enumerate property values or invoke getters.
static QVariantMap describe(ITypeInfo *info, const QString &filter, bool exact = false)
{
    TYPEATTR *attr = nullptr;
    if (FAILED(info->GetTypeAttr(&attr)))
        fail("No COM type information");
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
        if (exact ? name.compare(filter, Qt::CaseInsensitive) != 0 : !name.contains(filter, Qt::CaseInsensitive))
            continue;
        const QString op = f->invkind == INVOKE_PROPERTYGET ? "get" :
                           f->invkind == INVOKE_FUNC ? "call" : "set";
        std::vector<BSTR> names(f->cParams + 1);
        UINT n = 0;
        info->GetNames(f->memid, names.data(), UINT(names.size()), &n);
        QStringList parameters;
        for (int j = 0; j < f->cParams; ++j) {
            const auto paramFlags = f->lprgelemdescParam[j].paramdesc.wParamFlags;
            if (paramFlags & (PARAMFLAG_FLCID | PARAMFLAG_FRETVAL))
                continue;
            QString arg = UINT(j + 1) < n ? QString::fromWCharArray(names[j + 1])
                : (op.startsWith("set") && j + 1 == f->cParams ? "value" : QString("arg%1").arg(j + 1));
            if (paramFlags & PARAMFLAG_FOPT)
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

// The failed step may target an intermediate object the script never retained.
// Describe that object's member without invoking it again or guessing an operation.
static QString memberHint(IDispatch *object, const QString &member)
{
    ComPtr<ITypeInfo> info;
    if (SUCCEEDED(object->GetTypeInfo(0, LOCALE_USER_DEFAULT, &info)) && info) {
        try {
            const auto description = describe(info.Get(), member, true);
            const auto type = description.value("type").toString();
            const auto signatures = description.value("members").toStringList();
            if (!signatures.isEmpty())
                return type + " supports " + signatures.join(", ") + ". Use the indicated operation with args:[...] for parameters.";
            if (!type.isEmpty())
                return "Check the members of " + type + " with com.inspect(obj).";
        } catch (const AutomationError &) {
            // Incomplete metadata must not mask the original dispatch error.
        }
    }
    return "Check the operation and arguments for this object. No COM signature available.";
}

} // namespace

void ComApartment::ensureInitialized()
{
    if (!initialized) {
        const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(hr))
            fail("Cannot initialize COM", hr);
        initialized = true;
    }
}

ComApartment::~ComApartment()
{
    if (initialized)
        CoUninitialize();
}

template<typename Operation>
QVariant ComTools::run(Operation operation)
{
    if (engine.isInterrupted())
        return {};
    try {
        apartment.ensureInitialized();
        return operation();
    } catch (const AutomationError &error) {
        engine.throwError("COM: " + error.message);
        return {};
    }
}

QVariant ComTools::missing() const
{
    return QVariant::fromValue(MissingArgument{});
}

QVariant ComTools::listServers(const QString &filter)
{
    return run([&] {
        QStringList results;
        // Enumerate registrations only. Never activate a server to probe it.
        for (DWORD i = 0; !engine.isInterrupted(); ++i) {
            wchar_t name[256];
            DWORD size = DWORD(std::size(name));
            const auto code = RegEnumKeyExW(HKEY_CLASSES_ROOT, i, name, &size, nullptr, nullptr, nullptr, nullptr);
            if (code == ERROR_NO_MORE_ITEMS)
                break;
            if (code != ERROR_SUCCESS)
                fail("Cannot enumerate registered ProgIDs", HRESULT_FROM_WIN32(code));
            const auto candidate = QString::fromWCharArray(name, size);
            if (!candidate.contains('.') || !candidate.contains(filter, Qt::CaseInsensitive))
                continue;
            const auto path = candidate + "\\CLSID";
            DWORD bytes = 0;
            if (RegGetValueW(HKEY_CLASSES_ROOT, reinterpret_cast<LPCWSTR>(path.utf16()), nullptr,
                             RRF_RT_REG_SZ, nullptr, nullptr, &bytes) == ERROR_SUCCESS)
                results.append(candidate);
        }
        results.sort(Qt::CaseInsensitive);
        return results;
    });
}

QVariant ComTools::open(const QString &progId, bool active)
{
    return run([&] {
        const auto name = progId.trimmed();
        if (name.isEmpty() || name.contains(QChar::Null))
            fail("Expected a ProgID");
        CLSID clsid{};
        HRESULT hr = CLSIDFromProgID(reinterpret_cast<LPCOLESTR>(name.utf16()), &clsid);
        if (FAILED(hr))
            fail("Unknown ProgID " + name, hr);
        ComPtr<IDispatch> object;
        if (active) {
            ComPtr<IUnknown> running;
            hr = GetActiveObject(clsid, nullptr, &running);
            if (SUCCEEDED(hr))
                hr = running.As(&object);
        } else {
            hr = CoCreateInstance(clsid, nullptr, CLSCTX_SERVER & ~CLSCTX_REMOTE_SERVER, IID_PPV_ARGS(&object));
        }
        if (FAILED(hr))
            fail("Cannot open " + name, hr);
        return wrap(std::move(object));
    });
}

QVariant ComTools::inspect(const QVariant &ref, const QString &filter)
{
    return run([&] {
        ComPtr<ITypeInfo> info;
        const auto hr = require(ref)->GetTypeInfo(0, LOCALE_USER_DEFAULT, &info);
        if (FAILED(hr) || !info)
            fail("This object provides no COM type information", hr);
        return describe(info.Get(), filter);
    });
}

QVariant ComTools::execute(const QVariant &ref, const QVariantList &steps)
{
    return run([&]() -> QVariant {
        auto current = require(ref);
        if (steps.isEmpty())
            fail("Expected a non-empty array of COM steps");
        std::vector<ExecutionStep> plan(steps.size());
        qsizetype i = 0;
        try {
            for (; i < steps.size(); ++i) {
                if (engine.isInterrupted())
                    return {};
                plan[i].prepare(steps.at(i), i + 1 == steps.size());
            }
            for (i = 0; i < steps.size(); ++i) {
                if (engine.isInterrupted())
                    return {};
                VARIANT result{};
                auto clear = qScopeGuard([&] { VariantClear(&result); });
                plan[i].invoke(current.Get(), result);
                if (i + 1 == steps.size())
                    return finalResult(result);
                current = dispatchResult(result);
                if (!current)
                    fail("Cannot execute a step on a null COM object");
            }
        } catch (AutomationError &error) {
            error.message.prepend(QString("step %1: ").arg(i + 1));
            throw;
        }
        return {};
    });
}

QVariant ComTools::release(const QVariant &ref)
{
    return run([&] {
        require(ref).Reset();
        return QVariant{};
    });
}
} // namespace MyChatty
