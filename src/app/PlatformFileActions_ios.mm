#include "PlatformFileActions.h"

#import <UIKit/UIKit.h>

namespace MyChatty {
namespace {

UIViewController *presentingViewController()
{
    UIWindow *window = nil;
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
        if (scene.activationState != UISceneActivationStateForegroundActive
            || ![scene isKindOfClass:UIWindowScene.class]) {
            continue;
        }
        for (UIWindow *candidate in ((UIWindowScene *)scene).windows) {
            if (candidate.isKeyWindow) {
                window = candidate;
                break;
            }
        }
        if (window) {
            break;
        }
    }
    UIViewController *controller = window.rootViewController;
    while (controller.presentedViewController) {
        controller = controller.presentedViewController;
    }
    return controller;
}

} // namespace

bool shareFile(const QString &path)
{
    NSString *nativePath = [NSString stringWithUTF8String:path.toUtf8().constData()];
    NSURL *url = [NSURL fileURLWithPath:nativePath];
    UIViewController *presenter = presentingViewController();
    if (!presenter || !url) {
        return false;
    }

    UIActivityViewController *share = [[UIActivityViewController alloc]
        initWithActivityItems:@[url]
        applicationActivities:nil];
    UIPopoverPresentationController *popover = share.popoverPresentationController;
    if (popover) {
        popover.sourceView = presenter.view;
        popover.sourceRect = CGRectMake(CGRectGetMidX(presenter.view.bounds),
                                        CGRectGetMidY(presenter.view.bounds), 1, 1);
        popover.permittedArrowDirections = 0;
    }
    [presenter presentViewController:share animated:YES completion:nil];
    return true;
}

} // namespace MyChatty
