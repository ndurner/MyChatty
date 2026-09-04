#include "PlatformFileActions.h"

#include <QDesktopServices>
#include <QUrl>

namespace MyChatty {

bool shareFile(const QString &path)
{
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

} // namespace MyChatty
