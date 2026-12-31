cmake_minimum_required(VERSION 3.25)

project(MyChatty VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT IOS)
    set(QT_SKIP_AUTO_PLUGIN_INCLUSION ON)
endif()

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 QuickDialogs2 Test WebSockets WebView)

qt_standard_project_setup(REQUIRES 6.8)

add_library(mychatty_core STATIC
    src/core/ApiClient.cpp
    src/core/ApiClient.h
    src/core/ApiProtocolAdapter.cpp
    src/core/ApiProtocolAdapter.h
    src/core/ChatController.cpp
    src/core/ChatController.h
    src/core/DecisionReview.cpp
    src/core/DecisionReview.h
    src/core/ChatMessageModel.cpp
    src/core/ChatMessageModel.h
    src/core/ChatSerializer.cpp
    src/core/ChatSerializer.h
    src/core/ChatTypes.cpp
    src/core/ChatTypes.h
    src/core/ConversationStore.cpp
    src/core/ConversationStore.h
    src/core/ConversationFileStore.cpp
    src/core/ConversationFileStore.h
    src/core/MarkdownRenderer.cpp
    src/core/MarkdownRenderer.h
    src/core/ModelCatalog.cpp
    src/core/ModelCatalog.h
    src/core/ConnectorContent.cpp src/core/ConnectorContent.h
    src/core/ConnectorAuth.cpp src/core/ConnectorAuth.h
    src/core/ConnectorHub.cpp src/core/ConnectorHub.h
    src/core/McpSession.cpp src/core/McpSession.h
    src/core/MicrosoftGraph.cpp
    src/core/MicrosoftGraph.h
    src/core/AnthropicAPI.cpp
    src/core/AnthropicAPI.h
    src/core/AnthropicProtocol.cpp
    src/core/ExaSearch.cpp
    src/core/ExaSearch.h
    src/core/OpenaiChatAPI.cpp
    src/core/OpenaiChatAPI.h
    src/core/OpenaiResponsesAPI.cpp
    src/core/OpenaiResponsesAPI.h
    src/core/SseParser.cpp
    src/core/SseParser.h
    src/core/SettingsStore.cpp
    src/core/SettingsStore.h
    src/core/SpeechService.cpp
    src/core/SpeechService.h
    src/core/ToolExecutor.cpp
    src/core/ToolExecutor.h
    src/core/ThreadTools.cpp
    src/core/ThreadTools.h
    src/core/ScriptSession.cpp
    src/core/ScriptSession.h
    src/core/WebPageText.cpp
    src/core/WebPageText.h
)
target_include_directories(mychatty_core PUBLIC src/core)
target_link_libraries(mychatty_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::WebSockets Qt6::WebView)
# Optional in-memory document readers. Do not require private Qt headers on
# platforms where they aren't packaged with the SDK.
if(NOT IOS AND NOT ANDROID)
    find_package(Qt6CorePrivate QUIET)
    if(TARGET Qt6::CorePrivate AND Qt6_VERSION VERSION_GREATER_EQUAL 6.10)
        target_link_libraries(mychatty_core PRIVATE Qt6::CorePrivate)
        target_compile_definitions(mychatty_core PRIVATE MYCHATTY_ZIP)
    endif()
    find_package(Qt6Pdf QUIET)
    if(TARGET Qt6::Pdf)
        target_link_libraries(mychatty_core PRIVATE Qt6::Pdf)
        target_compile_definitions(mychatty_core PRIVATE MYCHATTY_PDF)
    endif()
endif()
option(MYCHATTY_ENABLE_MICROSOFT365 "Enable Microsoft 365 when Qt Network Authorization is available" ON)
if((WIN32 OR APPLE) AND NOT IOS)
    target_sources(mychatty_core PRIVATE src/core/MicrosoftTokenStore.cpp src/core/MicrosoftTokenStore.h)
    target_compile_definitions(mychatty_core PRIVATE MYCHATTY_CONNECTOR_STORE)
    if(WIN32)
        target_link_libraries(mychatty_core PRIVATE crypt32)
    else()
        target_link_libraries(mychatty_core PRIVATE "-framework Security" "-framework CoreFoundation")
    endif()
    if(Qt6_VERSION VERSION_GREATER_EQUAL 6.9)
        find_package(Qt6 QUIET COMPONENTS NetworkAuth)
    endif()
    if(TARGET Qt6::NetworkAuth)
        target_compile_definitions(mychatty_core PRIVATE MYCHATTY_CONNECTOR_OAUTH)
        target_link_libraries(mychatty_core PRIVATE Qt6::NetworkAuth)
        if(MYCHATTY_ENABLE_MICROSOFT365)
            target_sources(mychatty_core PRIVATE src/core/Microsoft365.cpp src/core/Microsoft365.h)
            target_compile_definitions(mychatty_core PUBLIC MYCHATTY_MICROSOFT365)
        endif()
    else()
        message(STATUS "Qt Network Authorization unavailable, browser OAuth and Microsoft 365 disabled")
    endif()
endif()
if(WIN32)
    target_sources(mychatty_core PRIVATE src/core/ComTools.cpp src/core/ComTools.h)
    target_link_libraries(mychatty_core PRIVATE ole32 oleaut32 gdi32)
endif()

qt_add_resources(mychatty_core "script_environment"
    PREFIX "/"
    BASE "src/core"
    FILES src/core/ScriptEnvironment.js
)

qt_add_resources(mychatty_core "web_page_converter"
    PREFIX "/"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES
        third_party/turndown/turndown.js
        third_party/turndown/turndown-plugin-gfm.js
)

qt_add_executable(MyChatty
    MACOSX_BUNDLE
    src/app/main.cpp
    src/app/PlatformFileActions.h
)
if(IOS)
    target_sources(MyChatty PRIVATE src/app/PlatformFileActions_ios.mm)
elseif(ANDROID)
    target_sources(MyChatty PRIVATE src/app/PlatformFileActions_android.cpp)
    set_target_properties(MyChatty PROPERTIES QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")
else()
    target_sources(MyChatty PRIVATE src/app/PlatformFileActions.cpp)
endif()
set_target_properties(MyChatty PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER de.ndurner.MyChatty
    MACOSX_BUNDLE_BUNDLE_NAME MyChatty
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
target_link_libraries(MyChatty PRIVATE mychatty_core Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::QuickDialogs2)

set(icon_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/app/icons")
if(WIN32)
    target_sources(MyChatty PRIVATE src/app/icons/icon.rc)
    set_property(SOURCE src/app/icons/icon.rc PROPERTY INCLUDE_DIRECTORIES "${icon_dir}")
elseif(IOS)
    set_source_files_properties("${icon_dir}/Assets.xcassets" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(MyChatty PRIVATE "${icon_dir}/Assets.xcassets")
    set_target_properties(MyChatty PROPERTIES XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon)
elseif(APPLE)
    set_source_files_properties("${icon_dir}/MyChatty.icns" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(MyChatty PRIVATE "${icon_dir}/MyChatty.icns")
    set_target_properties(MyChatty PROPERTIES MACOSX_BUNDLE_ICON_FILE MyChatty.icns)
endif()

if(NOT APPLE AND NOT ANDROID)
    set(icon_base "${icon_dir}/Assets.xcassets/AppIcon.appiconset")
    qt_add_resources(MyChatty "app_icon" PREFIX "/" BASE "${icon_base}" FILES "${icon_base}/MyChatty.png")
endif()

qt_add_qml_module(MyChatty
    URI MyChatty
    VERSION 1.0
    QML_FILES
        src/app/qml/Main.qml
        src/app/qml/AttachmentMenu.qml
        src/app/qml/AttachmentMenuIcon.qml
        src/app/qml/AttachmentMenuRow.qml
        src/app/qml/ChatBubble.qml
        src/app/qml/ChatList.qml
        src/app/qml/Composer.qml
        src/app/qml/ConnectorPanel.qml
        src/app/qml/Chevron.qml
        src/app/qml/IconButton.qml
        src/app/qml/LabeledSecretField.qml
        src/app/qml/MicrophoneIcon.qml
        src/app/qml/ModelEffortSelector.qml
        src/app/qml/SelectableTextEdit.qml
        src/app/qml/SettingsSheet.qml
        src/app/qml/Sidebar.qml
)

qt_add_executable(mychatty-cli
    src/cli/main.cpp
)
set_target_properties(mychatty-cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_libraries(mychatty-cli PRIVATE mychatty_core)

foreach(app IN ITEMS MyChatty mychatty-cli)
    target_compile_definitions(${app} PRIVATE MYCHATTY_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        configure_file(src/app/version.rc.in "${app}.rc" @ONLY)
        target_sources(${app} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${app}.rc")
    endif()
endforeach()
if(WIN32)
    set_target_properties(MyChatty PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

enable_testing()
qt_add_executable(mychatty_core_tests
    tests/test_core.cpp
)
set_target_properties(mychatty_core_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_libraries(mychatty_core_tests PRIVATE mychatty_core Qt6::Test)
add_test(NAME mychatty_core_tests COMMAND mychatty_core_tests)
if(TARGET Qt6::qmltestrunner AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME mychatty_chat_list
        COMMAND Qt6::qmltestrunner -platform offscreen -style Basic
                -input "${CMAKE_CURRENT_SOURCE_DIR}/tests/qml/tst_ChatList.qml")
endif()

install(TARGETS MyChatty mychatty-cli
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)
