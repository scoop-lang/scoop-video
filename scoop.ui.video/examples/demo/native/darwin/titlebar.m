#import <AppKit/AppKit.h>
#include <stdint.h>

// Called synchronously on the window thread. Never retain a borrowed window or button.
void scoop_video_demo_buttons_hidden(void *pointer, int32_t hidden) {
  NSWindow *window = (__bridge NSWindow *)pointer;
  [window standardWindowButton:NSWindowCloseButton].hidden = hidden != 0;
  [window standardWindowButton:NSWindowMiniaturizeButton].hidden = hidden != 0;
  [window standardWindowButton:NSWindowZoomButton].hidden = hidden != 0;
}
