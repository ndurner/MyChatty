#include "PlatformFileActions.h"

#include <QJniObject>
#include <QNativeInterface>

namespace MyChatty {

bool shareFile(const QString &path)
{
    const QJniObject nativePath = QJniObject::fromString(path);
    QJniObject::callStaticMethod<void>(
        "de/ndurner/mychatty/ShareUtils",
        "shareFile",
        "(Landroid/content/Context;Ljava/lang/String;)V",
        QNativeInterface::QAndroidApplication::context(),
        nativePath.object<jstring>());
    return true;
}

} // namespace MyChatty
