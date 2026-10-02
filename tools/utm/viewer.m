#import <Cocoa/Cocoa.h>
#import <MetalKit/MetalKit.h>
#import "CocoaSpice.h"
#import "CSMetalRenderer.h"
#include <gst/gst.h>

// The viewer uses the host's dynamic GStreamer runtime, without iOS static plugins.
void gst_ios_init(void) { gst_init(NULL, NULL); }

// macOS virtual key positions to PC set-1 codes, including the E0 prefix.
static const uint16_t keys[128] = {
    [0]=0x1e,[1]=0x1f,[2]=0x20,[3]=0x21,[4]=0x23,[5]=0x22,[6]=0x2c,[7]=0x2d,
    [8]=0x2e,[9]=0x2f,[11]=0x30,[12]=0x10,[13]=0x11,[14]=0x12,[15]=0x13,[16]=0x15,
    [17]=0x14,[18]=0x02,[19]=0x03,[20]=0x04,[21]=0x05,[22]=0x07,[23]=0x06,[24]=0x0d,
    [25]=0x0a,[26]=0x08,[27]=0x0c,[28]=0x09,[29]=0x0b,[30]=0x1b,[31]=0x18,[32]=0x16,
    [33]=0x1a,[34]=0x17,[35]=0x19,[36]=0x1c,[37]=0x26,[38]=0x24,[39]=0x28,[40]=0x25,
    [41]=0x27,[42]=0x2b,[43]=0x33,[44]=0x35,[45]=0x31,[46]=0x32,[47]=0x34,[48]=0x0f,
    [49]=0x39,[50]=0x29,[51]=0x0e,[53]=0x01,[54]=0xe05c,[55]=0xe05b,[56]=0x2a,
    [57]=0x3a,[58]=0x38,[59]=0x1d,[60]=0x36,[61]=0xe038,[62]=0xe01d,[65]=0x53,
    [67]=0x37,[69]=0x4e,[71]=0x45,[75]=0xe035,[76]=0xe01c,[78]=0x4a,[82]=0x52,
    [83]=0x4f,[84]=0x50,[85]=0x51,[86]=0x4b,[87]=0x4c,[88]=0x4d,[89]=0x47,
    [91]=0x48,[92]=0x49,[96]=0x3f,[97]=0x40,[98]=0x41,[99]=0x3d,[100]=0x42,
    [101]=0x43,[103]=0x57,[109]=0x44,[111]=0x58,[114]=0xe052,[115]=0xe047,
    [116]=0xe049,[117]=0xe053,[118]=0x3e,[119]=0xe04f,[120]=0x3c,[121]=0xe051,
    [122]=0x3b,[123]=0xe04b,[124]=0xe04d,[125]=0xe050,[126]=0xe048,
};

@interface DesktopView : MTKView
@property CSInput *input;
@property CSDisplay *display;
@property CSMetalRenderer *renderer;
@property CSInputButton buttons;
@property NSMutableSet<NSNumber *> *heldModifiers;
@property NSMutableSet<NSNumber *> *releasedModifiers;
@property BOOL pointerCaptured;
@property BOOL releaseShortcut;
@property NSPoint savedPointer;
@property CGPoint relativeRemainder;
- (void)fit;
- (void)releaseInput;
@end

@implementation DesktopView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
- (void)updateTrackingAreas {
  for (NSTrackingArea *area in self.trackingAreas) [self removeTrackingArea:area];
  [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:self.bounds
      options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
      owner:self userInfo:nil]];
  [super updateTrackingAreas];
}
- (void)fit {
  CGSize size = self.display.displaySize;
  if (size.width && size.height) {
    self.renderer.viewportScale = MIN(self.drawableSize.width / size.width,
                                     self.drawableSize.height / size.height);
    [self.renderer invalidateRenderSource:(id)self.display withCompletion:nil];
  }
}
- (void)keyDown:(NSEvent *)event {
  if (event.keyCode == 5 &&
      (event.modifierFlags & (NSEventModifierFlagControl | NSEventModifierFlagOption)) ==
      (NSEventModifierFlagControl | NSEventModifierFlagOption)) {
    self.releaseShortcut = YES;
    [self releaseInput];
    return;
  }
  if (event.keyCode < 128 && keys[event.keyCode])
    [self.input sendKey:kCSInputKeyPress code:keys[event.keyCode]];
}
- (void)keyUp:(NSEvent *)event {
  if (event.keyCode == 5 && self.releaseShortcut) {
    self.releaseShortcut = NO;
    return;
  }
  if (event.keyCode < 128 && keys[event.keyCode])
    [self.input sendKey:kCSInputKeyRelease code:keys[event.keyCode]];
}
- (void)flagsChanged:(NSEvent *)event {
  if (!self.heldModifiers) self.heldModifiers = [NSMutableSet set];
  if (event.keyCode >= 128 || !keys[event.keyCode]) return;
  NSNumber *key = @(event.keyCode);
  if ([self.releasedModifiers containsObject:key]) {
    [self.releasedModifiers removeObject:key];
    return;
  }
  BOOL held = [self.heldModifiers containsObject:key];
  if (held) [self.heldModifiers removeObject:key]; else [self.heldModifiers addObject:key];
  [self.input sendKey:held ? kCSInputKeyRelease : kCSInputKeyPress code:keys[event.keyCode]];
}
- (void)releaseInput {
  if (self.pointerCaptured) {
    CGAssociateMouseAndMouseCursorPosition(true);
    CGWarpMouseCursorPosition(self.savedPointer);
    [NSCursor unhide];
    self.pointerCaptured = NO;
    self.relativeRemainder = CGPointZero;
    self.window.title = @"DesktopOS";
  }
  [self.input releaseKeys];
  if (!self.releasedModifiers) self.releasedModifiers = [NSMutableSet set];
  [self.releasedModifiers unionSet:self.heldModifiers ?: [NSSet set]];
  [self.heldModifiers removeAllObjects];
  for (CSInputButton button = 1; button <= kCSInputButtonRight; button <<= 1)
    if (self.buttons & button) [self.input sendMouseButton:button mask:0 pressed:NO];
  self.buttons = 0;
}
- (void)mouseMoved:(NSEvent *)event {
  if (self.pointerCaptured && !self.input.serverModeCursor) [self releaseInput];
  if (self.input.serverModeCursor) {
    if (!self.pointerCaptured) return;
    CGPoint remainder = self.relativeRemainder;
    remainder.x += event.deltaX;
    remainder.y += event.deltaY;
    CGPoint delta = CGPointMake(trunc(remainder.x), trunc(remainder.y));
    self.relativeRemainder = CGPointMake(remainder.x - delta.x, remainder.y - delta.y);
    if (delta.x || delta.y)
      [self.input sendMouseMotion:self.buttons relativePoint:delta forMonitorID:self.display.monitorID];
    return;
  }
  CGSize size = self.display.displaySize;
  if (!size.width || !size.height) return;
  NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
  CGFloat scale = MIN(self.bounds.size.width / size.width, self.bounds.size.height / size.height);
  point.x = (point.x - (self.bounds.size.width - size.width * scale) / 2) / scale;
  point.y = (point.y - (self.bounds.size.height - size.height * scale) / 2) / scale;
  point.x = MAX(0, MIN(size.width - 1, point.x));
  point.y = MAX(0, MIN(size.height - 1, point.y));
  [self.input sendMousePosition:self.buttons absolutePoint:point forMonitorID:self.display.monitorID];
}
- (void)mouseDragged:(NSEvent *)event { [self mouseMoved:event]; }
- (void)rightMouseDragged:(NSEvent *)event { [self mouseMoved:event]; }
- (void)otherMouseDragged:(NSEvent *)event { [self mouseMoved:event]; }
- (void)button:(NSEvent *)event pressed:(BOOL)pressed {
  if (self.input.serverModeCursor && !self.pointerCaptured) {
    if (!pressed) return;
    CGEventRef pointer = CGEventCreate(NULL);
    if (!pointer) return;
    self.savedPointer = CGEventGetLocation(pointer);
    CFRelease(pointer);
    if (CGAssociateMouseAndMouseCursorPosition(false) != kCGErrorSuccess) return;
    [NSCursor hide];
    self.pointerCaptured = YES;
    self.window.title = @"DesktopOS — Control+Option+G releases mouse";
    return; // The click activates host capture; it does not press a guest button.
  }
  [self mouseMoved:event];
  CSInputButton button = event.buttonNumber == 0 ? kCSInputButtonLeft :
      event.buttonNumber == 1 ? kCSInputButtonRight : kCSInputButtonMiddle;
  if (pressed) self.buttons |= button; else self.buttons &= ~button;
  [self.input sendMouseButton:button mask:self.buttons pressed:pressed];
}
- (void)mouseDown:(NSEvent *)event { [self button:event pressed:YES]; }
- (void)mouseUp:(NSEvent *)event { [self button:event pressed:NO]; }
- (void)rightMouseDown:(NSEvent *)event { [self button:event pressed:YES]; }
- (void)rightMouseUp:(NSEvent *)event { [self button:event pressed:NO]; }
- (void)otherMouseDown:(NSEvent *)event { [self button:event pressed:YES]; }
- (void)otherMouseUp:(NSEvent *)event { [self button:event pressed:NO]; }
- (void)scrollWheel:(NSEvent *)event {
  [self.input sendMouseScroll:event.scrollingDeltaY > 0 ? kCSInputScrollUp : kCSInputScrollDown
                  buttonMask:self.buttons dy:fabs(event.scrollingDeltaY)];
}
@end

@interface DesktopViewer : NSObject<NSApplicationDelegate, NSWindowDelegate, CSConnectionDelegate>
@property NSWindow *window;
@property DesktopView *view;
@property CSConnection *connection;
@property NSString *socket;
@property BOOL relativePointer;
@end

@implementation DesktopViewer
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
  (void)notification;
  self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1024, 768)
      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
      backing:NSBackingStoreBuffered defer:NO];
  self.window.title = @"DesktopOS";
  self.window.delegate = self;
  self.window.acceptsMouseMovedEvents = YES;
  self.view = [[DesktopView alloc] initWithFrame:self.window.contentView.bounds device:MTLCreateSystemDefaultDevice()];
  self.view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  self.view.renderer = [[CSMetalRenderer alloc] initWithMetalKitView:self.view];
  self.view.delegate = self.view.renderer;
  self.window.contentView = self.view;
  [self.window center];
  [self.window makeKeyAndOrderFront:nil];
  [self.window makeFirstResponder:self.view];
  [NSApp activateIgnoringOtherApps:YES];
  if (![CSMain.sharedInstance spiceStart]) { [NSApp terminate:nil]; return; }
  self.connection = [[CSConnection alloc] initWithUnixSocketFile:[NSURL fileURLWithPath:self.socket]];
  self.connection.delegate = self;
  if (![self.connection connect]) [NSApp terminate:nil];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return YES; }
- (void)applicationWillTerminate:(NSNotification *)notification {
  [self.view releaseInput];
  [self.connection disconnect];
  [CSMain.sharedInstance spiceStop];
}
- (void)windowDidResignKey:(NSNotification *)notification { [self.view releaseInput]; }
- (void)windowDidResize:(NSNotification *)notification { [self.view fit]; }
- (void)windowDidEndLiveResize:(NSNotification *)notification {
  [self.view.display requestResolution:(CGRect){CGPointZero, self.view.drawableSize}];
}
- (void)spiceConnected:(CSConnection *)connection {}
- (void)spiceDisconnected:(CSConnection *)connection {
  dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}
- (void)spiceError:(CSConnection *)connection code:(CSConnectionError)code message:(NSString *)message {
  fprintf(stderr, "SPICE error %ld: %s\n", (long)code, message.UTF8String);
  dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}
- (void)spiceInputAvailable:(CSConnection *)connection input:(CSInput *)input {
  dispatch_async(dispatch_get_main_queue(), ^{
    self.view.input = input;
    [input requestMouseMode:self.relativePointer];
  });
}
- (void)spiceInputUnavailable:(CSConnection *)connection input:(CSInput *)input {
  dispatch_async(dispatch_get_main_queue(), ^{ [self.view releaseInput]; self.view.input = nil; });
}
- (void)spiceDisplayCreated:(CSConnection *)connection display:(CSDisplay *)display {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (display.monitorID != 0 || self.view.display) return;
    self.view.display = display;
    [display addRenderer:self.view.renderer];
    [self.view fit];
  });
}
- (void)spiceDisplayUpdated:(CSConnection *)connection display:(CSDisplay *)display {
  dispatch_async(dispatch_get_main_queue(), ^{ [self.view fit]; });
}
- (void)spiceDisplayDestroyed:(CSConnection *)connection display:(CSDisplay *)display {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.view.display == display) {
      [display removeRenderer:self.view.renderer];
      self.view.display = nil;
    }
  });
}
- (void)spiceAgentConnected:(CSConnection *)connection supportingFeatures:(CSConnectionAgentFeature)features {}
- (void)spiceAgentDisconnected:(CSConnection *)connection {}
- (void)spiceForwardedPortOpened:(CSConnection *)connection port:(CSPort *)port {}
- (void)spiceForwardedPortClosed:(CSConnection *)connection port:(CSPort *)port {}
@end

int main(int argc, char **argv) {
  if (argc < 2 || argc > 3 || (argc == 3 && strcmp(argv[2], "--relative-pointer"))) {
    fprintf(stderr, "usage: DesktopViewer spice-socket [--relative-pointer]\n");
    return 2;
  }
  @autoreleasepool {
    NSApplication *application = NSApplication.sharedApplication;
    DesktopViewer *delegate = [DesktopViewer new];
    delegate.socket = [NSString stringWithUTF8String:argv[1]];
    delegate.relativePointer = argc == 3;
    application.delegate = delegate;
    [application setActivationPolicy:NSApplicationActivationPolicyRegular];
    [application run];
  }
  return 0;
}
