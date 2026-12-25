// The window on a Mac. AppKit works on the program's first thread alone, so the emulator is
// moved to another one (run_beside_window) and hands its pictures over from there.
#include "window.h"

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "motion_keys.h"

using Clock = std::chrono::steady_clock;

namespace {
namespace button = vitaemu::button;
// By their places on the keyboard, whatever is printed on them.
constexpr struct {
    int key;
    std::uint32_t button;
} kKeys[] = {
    {kVK_UpArrow, button::up},    {kVK_RightArrow, button::right}, {kVK_DownArrow, button::down},   {kVK_LeftArrow, button::left},
    {kVK_ANSI_X, button::cross},  {kVK_ANSI_C, button::circle},    {kVK_ANSI_V, button::triangle},  {kVK_ANSI_Z, button::square},
    {kVK_ANSI_Q, button::l},      {kVK_ANSI_E, button::r},         {kVK_Return, button::start},     {kVK_Delete, button::select},
    {kVK_ANSI_H, button::ps},     {kVK_ANSI_P, button::power},     {kVK_ANSI_Equal, button::volume_up}, {kVK_ANSI_Minus, button::volume_down},
};
constexpr struct {
    int key;
    unsigned axis;
    std::uint8_t value;
} kSticks[] = {{kVK_ANSI_A, 0, 0}, {kVK_ANSI_D, 0, 255}, {kVK_ANSI_W, 1, 0}, {kVK_ANSI_S, 1, 255},
               {kVK_ANSI_J, 2, 0}, {kVK_ANSI_L, 2, 255}, {kVK_ANSI_I, 3, 0}, {kVK_ANSI_K, 3, 255}};

std::atomic<bool> running = false;    // run_beside_window has the first thread
std::atomic<bool> told_to_quit = false;

struct Image {  // one that is released
    CGImageRef image = nullptr;
    Image() = default;
    explicit Image(CGImageRef made) : image(made) {}
    Image(Image&& other) noexcept : image(std::exchange(other.image, nullptr)) {}
    Image& operator=(Image&& other) noexcept { return std::swap(image, other.image), *this; }
    ~Image() { CGImageRelease(image); }
};

Image image_of(const vitaemu::Picture& picture) {
    const CFDataRef bytes = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(picture.pixels.data()), static_cast<CFIndex>(picture.pixels.size() * 4));
    const CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
    const CGColorSpaceRef colours = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    Image out(CGImageCreate(picture.width, picture.height, 8, 32, std::size_t{picture.width} * 4, colours,
                            static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipLast) | kCGBitmapByteOrder32Big,  // in memory: red, green, blue
                            provider, nullptr, true, kCGRenderingIntentDefault));
    CGColorSpaceRelease(colours);
    CGDataProviderRelease(provider);
    CFRelease(bytes);
    return out;
}
}  // namespace

@class VitaView;

struct Window::State {
    NSWindow* window = nil;  // this one and the view are the first thread's
    VitaView* view = nil;
    std::atomic<bool> closed = false;
    std::mutex lock;  // for what is below
    vitaemu::Controls controls;
    unsigned width = 960, height = 544;
    Image image;           // the last picture
    bool waiting = false;  // for the first thread to take it
    Clock::time_point shown{};
    std::optional<std::pair<int, int>> dragged;  // the tilting button's last place, in points of the picture
    double wheeled = 0;                          // of the wheel, what has not made a step yet

    void key(int code, bool down, bool again) {
        const std::lock_guard hold(lock);
        if (code == kVK_ANSI_U && down && !again)
            controls.usb_cable = !controls.usb_cable;
        if (code == kVK_ANSI_N && down && !again)
            controls.network_adapter = !controls.network_adapter;
        if (code == kVK_ANSI_R && down)
            motion_keys::flat(controls.motion);
        if (code == kVK_ANSI_T && down && !again)
            motion_keys::upright(controls.motion);
        if (code == kVK_ANSI_G)
            controls.motion.shake = down;
        for (const auto& k : kKeys)
            if (k.key == code)
                controls.buttons = down ? controls.buttons | k.button : controls.buttons & ~k.button;
        for (const auto& s : kSticks)
            if (s.key == code)
                controls.sticks[s.axis] = down ? s.value : std::uint8_t{0x80};
    }
    // A place in the view as one of a picture of so many points; it may lie outside. The picture
    // is as large as it fits, in its own proportions.
    std::optional<std::pair<int, int>> place(NSPoint at, NSSize area, int across, int down) const {
        const double scale = std::min(area.width / width, area.height / height), pw = width * scale, ph = height * scale;
        if (!(pw >= 1 && ph >= 1))
            return std::nullopt;
        return std::pair{static_cast<int>(std::floor((at.x - (area.width - pw) / 2) * across / pw)),
                         static_cast<int>(std::floor((at.y - (area.height - ph) / 2) * down / ph))};
    }
    void finger(NSPoint at, NSSize area) {
        const std::lock_guard hold(lock);
        if (const auto to = place(at, area, 1920, 1088))
            controls.front[0] = {true, static_cast<std::uint16_t>(std::clamp(to->first, 0, 1919)), static_cast<std::uint16_t>(std::clamp(to->second, 0, 1087))};
    }
    // The button that tilts pressed (`begins`) or moved with it held.
    void tilt(NSPoint at, NSSize area, bool begins) {
        const std::lock_guard hold(lock);
        const auto to = place(at, area, 960, 544);
        if (!to || (!begins && !dragged))
            return;
        if (!begins)
            motion_keys::drag(controls.motion, dragged->first, dragged->second, to->first, to->second);
        dragged = to;
    }
    void drop() {
        const std::lock_guard hold(lock);
        dragged.reset();
    }
    void wheel(double steps) {
        const std::lock_guard hold(lock);
        wheeled += steps;
        const double whole = std::trunc(wheeled);
        motion_keys::turn(controls.motion, static_cast<int>(std::clamp(whole, -72.0, 72.0)));
        wheeled -= whole;
    }
    std::string title() {
        const std::lock_guard hold(lock);
        return motion_keys::title(controls.motion);
    }
    void let_go(bool everything) {
        const std::lock_guard hold(lock);
        if (everything) {
            const bool cable = controls.usb_cable, adapter = controls.network_adapter;  // they stay in
            auto motion = controls.motion;                                              // and it stays as it is held
            motion.shake = false;
            controls = {};
            controls.usb_cable = cable;
            controls.network_adapter = adapter;
            controls.motion = motion;
            dragged.reset();
        }
        controls.front[0].down = false;
    }
};

@interface VitaView : NSView <NSWindowDelegate> {
@public
    Window::State* state;  // null once the Window is gone
    bool tilting;          // the left button does it, as control was held
}
- (void)take;
@end

@implementation VitaView
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}

- (void)take {
    if (!state)
        return;
    Image image;
    {
        const std::lock_guard hold(state->lock);
        image = std::move(state->image);
        state->waiting = false;
    }
    if (!image.image)
        return;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];  // at once, not faded over
    self.layer.contents = (__bridge id)image.image;
    [CATransaction commit];
}

- (void)retitle {
    if (state)
        self.window.title = @(state->title().c_str());
}
- (NSPoint)placeOf:(NSEvent*)event {
    return [self convertPoint:event.locationInWindow fromView:nil];
}

- (void)keyDown:(NSEvent*)event {
    if (state && !(event.modifierFlags & NSEventModifierFlagCommand))
        state->key(event.keyCode, true, event.isARepeat);
    [self retitle];
}
- (void)keyUp:(NSEvent*)event {
    if (state)
        state->key(event.keyCode, false, false);
    [self retitle];
}
- (void)flagsChanged:(NSEvent*)event {
    // While Command is held no key is said to come up again: what is held then would stay held
    if (state && (event.modifierFlags & NSEventModifierFlagCommand))
        state->let_go(true);
}

- (void)mouseDown:(NSEvent*)event {
    tilting = event.modifierFlags & NSEventModifierFlagControl;  // which stands for the right button
    if (tilting)
        [self rightMouseDown:event];
    else if (state)
        state->finger([self placeOf:event], self.bounds.size);
}
- (void)mouseDragged:(NSEvent*)event {
    if (tilting)
        [self rightMouseDragged:event];
    else if (state)
        state->finger([self placeOf:event], self.bounds.size);
}
- (void)mouseUp:(NSEvent*)event {
    if (tilting)
        [self rightMouseUp:event];
    else if (state)
        state->let_go(false);
    tilting = false;
}
- (void)rightMouseDown:(NSEvent*)event {
    if (state)
        state->tilt([self placeOf:event], self.bounds.size, true);
}
- (void)rightMouseDragged:(NSEvent*)event {
    if (state)
        state->tilt([self placeOf:event], self.bounds.size, false);
    [self retitle];
}
- (void)rightMouseUp:(NSEvent*)event {
    if (state)
        state->drop();
}
- (void)scrollWheel:(NSEvent*)event {
    if (!state || event.momentumPhase != NSEventPhaseNone)  // the fingers are gone already
        return;
    constexpr double kPoints = 20;  // of a trackpad, for one step
    const double steps = event.hasPreciseScrollingDeltas ? event.scrollingDeltaY / kPoints : event.scrollingDeltaY;
    state->wheel(event.isDirectionInvertedFromDevice ? -steps : steps);  // away from the user is always the same way
}

- (void)windowDidResignKey:(NSNotification*)notification {
    if (state)
        state->let_go(true);
}
- (void)windowWillClose:(NSNotification*)notification {
    if (state)
        state->closed = true;
}
@end

// Quitting closes the windows; the run then ends by itself, and with it the program.
@interface VitaApplication : NSObject <NSApplicationDelegate>
@end
@implementation VitaApplication
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)application {
    told_to_quit = true;
    for (NSWindow* window in application.windows)
        [window close];
    return NSTerminateCancel;
}
@end

Window::Window() : state_(std::make_unique<State>()) {
    if (!running || NSThread.isMainThread)
        throw std::runtime_error("no window could be opened");
    State* const s = state_.get();
    dispatch_sync(dispatch_get_main_queue(), ^{
      [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
      const NSRect area = NSMakeRect(0, 0, 960, 544);
      s->window = [[NSWindow alloc] initWithContentRect:area
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
      s->window.releasedWhenClosed = NO;
      s->window.title = @"VitaEMU";
      s->window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
      s->view = [[VitaView alloc] initWithFrame:area];
      s->view->state = s;
      CALayer* const layer = [CALayer layer];
      layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
      layer.contentsGravity = kCAGravityResizeAspect;
      layer.minificationFilter = kCAFilterTrilinear;
      s->view.layer = layer;
      s->view.wantsLayer = YES;
      s->window.contentView = s->view;
      s->window.delegate = s->view;
      [s->window makeFirstResponder:s->view];
      [s->window center];
      [s->window makeKeyAndOrderFront:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // what follows it is only in macOS 14
      [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
      if (told_to_quit)
          [s->window close];
    });
}

Window::~Window() {
    State* const s = state_.get();
    dispatch_sync(dispatch_get_main_queue(), ^{
      s->view->state = nullptr;
      s->window.delegate = nil;
      [s->window close];
      s->window = nil;
      s->view = nil;
    });
}

void Window::show(const vitaemu::Picture& picture) {
    if (state_->closed || !picture.width || !picture.height || picture.pixels.size() < std::size_t{picture.width} * picture.height)
        return;
    @autoreleasepool {
        Image image = image_of(picture);
        bool first;
        {
            const std::lock_guard hold(state_->lock);
            state_->width = picture.width;
            state_->height = picture.height;
            std::swap(state_->image, image);
            state_->shown = Clock::now();
            first = !std::exchange(state_->waiting, true);
        }
        if (first) {
            VitaView* const view = state_->view;
            dispatch_async(dispatch_get_main_queue(), ^{
              [view take];
            });
        }
    }
}

vitaemu::Controls Window::controls() const {
    const std::lock_guard hold(state_->lock);
    return state_->controls;
}
bool Window::wants_more() const { return !state_->closed && Clock::now() - state_->shown >= std::chrono::milliseconds(8); }
bool Window::closed() const { return state_->closed; }

namespace {
struct Beside {
    const std::function<int()>& work;
    int status = 1;
};

void* beside(void* given) {
    auto& all = *static_cast<Beside*>(given);
    @autoreleasepool {
        all.status = all.work();
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [NSApp stop:nil];  // which it does after the next event
      [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                          location:NSZeroPoint
                                     modifierFlags:0
                                         timestamp:0
                                      windowNumber:0
                                           context:nil
                                           subtype:0
                                             data1:0
                                             data2:0]
                atStart:YES];
    });
    return nullptr;
}
}  // namespace

int run_beside_window(const std::function<int()>& work) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        __attribute__((objc_precise_lifetime)) VitaApplication* const delegate = [VitaApplication new];  // NSApp does not keep it
        NSApp.delegate = delegate;
        NSMenu* const bar = [NSMenu new];
        NSMenu* const menu = [NSMenu new];
        [menu addItemWithTitle:@"Quit VitaEMU" action:@selector(terminate:) keyEquivalent:@"q"];
        NSMenuItem* const place = [NSMenuItem new];
        place.submenu = menu;
        [bar addItem:place];
        NSApp.mainMenu = bar;
        // Without this the system slows down a program whose window is hidden
        const id activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical reason:@"The emulated console runs"];

        Beside all{work};
        pthread_attr_t how;
        pthread_attr_init(&how);
        pthread_attr_setstacksize(&how, 8 << 20);  // as large as the first thread's; else it is 512 KiB
        pthread_attr_set_qos_class_np(&how, QOS_CLASS_USER_INTERACTIVE, 0);
        pthread_t thread;
        running = true;
        const int failed = pthread_create(&thread, &how, beside, &all);
        pthread_attr_destroy(&how);
        if (failed)
            throw std::runtime_error("no thread for the emulator");
        [NSApp run];
        pthread_join(thread, nullptr);
        running = false;
        [NSProcessInfo.processInfo endActivity:activity];
        return all.status;
    }
}
