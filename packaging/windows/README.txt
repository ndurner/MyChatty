MyChatty for Windows 11 x64

Extract the whole ZIP to a local folder and open MyChatty.exe. Keep the
subfolders next to the executable. No Qt or Visual Studio setup is needed.
Run mychatty-cli.exe --help in a terminal for the command-line options.
Use --dry-run to inspect a request without contacting a model provider.

The app uses your Windows user profile for settings and conversations.
Moving or deleting this folder does not move or remove those data.

The web page tool uses the Evergreen WebView2 runtime included with Windows 11.
If it was removed, reinstall it from Microsoft at
https://developer.microsoft.com/microsoft-edge/webview2/

See VERSIONS.txt for component versions. Qt is dynamically linked and can
be replaced with compatible libraries. Qt is copyright The Qt Company Ltd.
and other contributors. The GNU LGPL v3 and GPL v3 texts are included.
Qt sources: https://download.qt.io/archive/qt/
Qt third-party notices: https://doc.qt.io/qt-6/licenses-used-in-qt.html
See also THIRD_PARTY_NOTICES.md.
