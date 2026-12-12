// macOS: keep the real traffic lights, hide the title text and let the
// content run under a transparent title bar, so the app's top bar sits where
// the title bar was (the same arrangement VS Code and Finder use).

#include <QWidget>

#import <AppKit/AppKit.h>

namespace WindowChromeMac {

void unifyTitleBar(QWidget *window)
{
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    NSWindow *ns = view.window;
    if (!ns) return;
    ns.titlebarAppearsTransparent = YES;
    ns.titleVisibility = NSWindowTitleHidden;
    ns.styleMask |= NSWindowStyleMaskFullSizeContentView;
}

} // namespace WindowChromeMac
