#include "ComTools.h"
#include "ConversationFileStore.h"

#include <QBuffer>
#include <QJsonArray>
#include <QDir>
#include <QImage>
#include <QScopeGuard>
#include <qt_windows.h>
#include <oleauto.h>
#include <vector>

namespace MyChatty {
namespace {
QJsonObject error(QString message, HRESULT hr = S_OK)
{
    if (FAILED(hr))
        message += QString(" (0x%1)").arg(quint32(hr), 8, 16, QChar('0'));
    return {{"success", false}, {"error", message}};
}

QString string(BSTR value)
{
    return QString::fromWCharArray(value, SysStringLen(value));
}

QByteArray renderEmf(const QByteArray &bits)
{
    auto emf = SetEnhMetaFileBits(UINT(bits.size()), reinterpret_cast<const BYTE *>(bits.constData()));
    if (!emf)
        return {};
    auto release = qScopeGuard([&] { DeleteEnhMetaFile(emf); });
    ENHMETAHEADER header{};
    if (!GetEnhMetaFileHeader(emf, sizeof(header), &header))
        return {};
    // The EMF frame is measured in hundredths of a millimeter.
    const auto frame = header.rclFrame;
    const double w = double(frame.right) - frame.left, h = double(frame.bottom) - frame.top;
    if (w <= 0 || h <= 0)
        return {};
    const double scale = qMin(144.0 / 2540, 2400.0 / qMax(w, h));
    const int width = qMax(1, qRound(w * scale)), height = qMax(1, qRound(h * scale));
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    auto dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return {};
    auto deleteDc = qScopeGuard([&] { DeleteDC(dc); });
    void *pixels = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap)
        return {};
    auto previous = SelectObject(dc, bitmap);
    auto cleanup = qScopeGuard([&] { SelectObject(dc, previous); DeleteObject(bitmap); });
    RECT rect{0, 0, width, height};
    if (!previous || !PatBlt(dc, 0, 0, width, height, WHITENESS) || !PlayEnhMetaFile(dc, emf, &rect))
        return {};
    GdiFlush();
    QImage image(static_cast<uchar *>(pixels), width, height, QImage::Format_RGB32);
    QBuffer jpeg;
    jpeg.open(QIODevice::WriteOnly);
    if (!image.save(&jpeg, "JPEG", 92))
        return {};
    return jpeg.data();
}

QJsonObject binaryResult(SAFEARRAY *array, bool render)
{
    if (!array || SafeArrayGetDim(array) != 1 || SafeArrayGetElemsize(array) != 1
        || array->rgsabound[0].cElements > 32 * 1024 * 1024)
        return error("Expected a byte array up to 32 MiB");
    void *data = nullptr;
    if (FAILED(SafeArrayAccessData(array, &data)))
        return error("Cannot read byte array");
    auto unlock = qScopeGuard([&] { SafeArrayUnaccessData(array); });
    auto bytes = QByteArray::fromRawData(static_cast<const char *>(data), array->rgsabound[0].cElements);
    if (render) {
        bytes = renderEmf(bytes);
        if (bytes.isEmpty())
            return error("Cannot render enhanced metafile");
    }
    return {{"success", true}, {"base64", QString::fromLatin1(bytes.toBase64())}};
}
}

struct ComTools::State {
    ConversationFileStore &files;
    HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    QHash<int, IDispatch *> objects;
    int next = 1;

    ~State()
    {
        for (auto object : std::as_const(objects))
            object->Release();
        if (SUCCEEDED(initialized))
            CoUninitialize();
    }

    QJsonObject remember(IDispatch *object)
    {
        if (!object)
            return {{"success", true}, {"value", QJsonValue::Null}};
        const int id = next++;
        objects.insert(id, object);
        return {{"success", true}, {"handle", id}};
    }

    bool argument(QJsonValue value, VARIANT &out)
    {
        if (value.isObject()) {
            const auto arg = value.toObject();
            if (arg.contains("path")) {
                const bool write = arg.value("write").toBool();
                const auto path = files.resolvePath(arg.value("path").toString(),
                    write ? ConversationFileStore::Access::Write : ConversationFileStore::Access::Read, write);
                if (path.isEmpty())
                    return false;
                value = QDir::toNativeSeparators(path);
            } else if (arg.value("missing").toBool()) {
                out.vt = VT_ERROR;
                out.scode = DISP_E_PARAMNOTFOUND;
                return true;
            } else if (auto obj = objects.value(arg.value("handle").toInt())) {
                out.vt = VT_DISPATCH;
                out.pdispVal = obj;
                obj->AddRef();
                return true;
            }
        }
        if (value.isString()) {
            const auto text = value.toString();
            out.vt = VT_BSTR;
            out.bstrVal = SysAllocStringLen(reinterpret_cast<const wchar_t *>(text.utf16()), UINT(text.size()));
            return out.bstrVal != nullptr;
        }
        if (value.isBool()) {
            out.vt = VT_BOOL;
            out.boolVal = value.toBool() ? VARIANT_TRUE : VARIANT_FALSE;
        } else if (value.isDouble() && value.toDouble() == value.toInt()) {
            out.vt = VT_I4;
            out.lVal = value.toInt();
        } else if (value.isDouble()) {
            out.vt = VT_R8;
            out.dblVal = value.toDouble();
        } else if (value.isNull()) {
            out.vt = VT_NULL;
        } else {
            return false;
        }
        return true;
    }

    QJsonObject result(VARIANT &v, bool render)
    {
        if (v.vt == (VT_ARRAY | VT_UI1))
            return binaryResult(v.parray, render);
        QJsonValue value;
        switch (v.vt) {
        case VT_EMPTY: case VT_NULL: break;
        case VT_BOOL: value = v.boolVal != VARIANT_FALSE; break;
        case VT_BSTR: value = string(v.bstrVal); break;
        case VT_I4: value = int(v.lVal); break;
        case VT_DISPATCH:
            if (v.pdispVal)
                v.pdispVal->AddRef();
            return remember(v.pdispVal);
        case VT_UNKNOWN: {
            IDispatch *obj = nullptr;
            if (!v.punkVal || FAILED(v.punkVal->QueryInterface(IID_PPV_ARGS(&obj))))
                return error("Object does not support IDispatch");
            return remember(obj);
        }
        default:
            if (v.vt == VT_ERROR || FAILED(VariantChangeType(&v, &v, 0, VT_R8)))
                return error(QString("Unsupported COM result type %1").arg(v.vt));
            value = v.dblVal;
        }
        return {{"success", true}, {"value", value}};
    }
};

ComTools::ComTools(ConversationFileStore &files) : state(new State{files}) {}
ComTools::~ComTools() = default;

QJsonObject ComTools::execute(const QString &name, const QJsonObject &args)
{
    if (FAILED(state->initialized))
        return error("Cannot initialize COM", state->initialized);
    if (name == "open") {
        const auto progid = args.value("progid").toString().trimmed();
        if (progid.isEmpty() || progid.contains(QChar::Null))
            return error("Expected a ProgID");
        CLSID clsid{};
        HRESULT hr = CLSIDFromProgID(reinterpret_cast<const wchar_t *>(progid.utf16()), &clsid);
        if (FAILED(hr))
            return error("Unknown ProgID " + progid, hr);
        IDispatch *object = nullptr;
        if (args.value("active").toBool()) {
            IUnknown *active = nullptr;
            hr = GetActiveObject(clsid, nullptr, &active);
            if (SUCCEEDED(hr)) {
                hr = active->QueryInterface(IID_PPV_ARGS(&object));
                active->Release();
            }
        } else {
            hr = CoCreateInstance(clsid, nullptr, CLSCTX_SERVER & ~CLSCTX_REMOTE_SERVER, IID_PPV_ARGS(&object));
        }
        return FAILED(hr) ? error("Cannot open " + progid, hr) : state->remember(object);
    }
    const int id = args.value("handle").toInt();
    auto object = state->objects.value(id);
    if (!object)
        return error("COM object is no longer available");
    if (name == "release") {
        state->objects.remove(id);
        object->Release();
        return {{"success", true}};
    }
    if (name != "invoke")
        return error("Unknown COM action");
    auto member = args.value("member").toString();
    const auto op = args.value("op").toString("get");
    const auto values = args.value("args").toArray();
    if (member.isEmpty() || member.contains(QChar::Null) || values.size() > 128
        || (args.contains("args") && !args.value("args").isArray()))
        return error("Expected a member and up to 128 positional arguments");
    WORD flags = DISPATCH_PROPERTYGET;
    if (op == "call")
        flags = DISPATCH_METHOD | DISPATCH_PROPERTYGET;
    else if (op == "set" && !values.isEmpty())
        flags = DISPATCH_PROPERTYPUT;
    else if (op != "get")
        return error("Expected get, call or set with a value");
    auto key = reinterpret_cast<wchar_t *>(member.data());
    DISPID dispid;
    HRESULT hr = object->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &dispid);
    if (FAILED(hr))
        return error("Unknown member " + member, hr);

    // IDispatch takes arguments right-to-left, with a named value for property puts.
    std::vector<VARIANT> params(values.size());
    VARIANT result{};
    EXCEPINFO ex{};
    auto cleanup = qScopeGuard([&] {
        for (auto &v : params)
            VariantClear(&v);
        VariantClear(&result);
        SysFreeString(ex.bstrSource);
        SysFreeString(ex.bstrDescription);
        SysFreeString(ex.bstrHelpFile);
    });
    for (qsizetype i = 0; i < values.size(); ++i)
        if (!state->argument(values.at(i), params[values.size() - i - 1]))
            return error(QString("Invalid argument %1 for ").arg(i + 1) + member);
    DISPID put = DISPID_PROPERTYPUT;
    DISPPARAMS dispatch{params.data(), nullptr, UINT(params.size()), 0};
    if (op == "set") {
        dispatch.rgdispidNamedArgs = &put;
        dispatch.cNamedArgs = 1;
    }
    UINT index = UINT_MAX;
    hr = object->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, flags, &dispatch, &result, &ex, &index);
    if (FAILED(hr)) {
        if (ex.pfnDeferredFillIn)
            ex.pfnDeferredFillIn(&ex);
        if (index < params.size())
            member += QString(" argument %1").arg(params.size() - index);
        if (ex.bstrDescription)
            member += ": " + string(ex.bstrDescription);
        return error(member, hr);
    }
    return state->result(result, args.value("renderEmf").toBool());
}
} // namespace MyChatty
