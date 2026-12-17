// Mac window shell: a Cocoa window that shows the shared interface and keeps the automatic sync going.
#import <Cocoa/Cocoa.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/ps/IOPSKeys.h>

#include "gssui/app.hpp"
#include "../common/zlibcodec.hpp"
#include "../desktop/platform.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace gssui;

static std::unique_ptr<App> g_app;
static bool g_asleep = false;

static bool process_running(const std::string &name)
{
    for (char c : name) { if (!isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-' && c != ' ') { return false; } }
    const std::string cmd = "/usr/bin/pgrep -qx '" + name + "'";
    return std::system(cmd.c_str()) == 0;
}

static PowerState read_power()
{
    PowerState p;
    p.asleep = g_asleep;
    p.low_power = [[NSProcessInfo processInfo] isLowPowerModeEnabled];
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    if (info)
    {
        CFStringRef type = IOPSGetProvidingPowerSourceType(info);
        p.on_battery = type && CFStringCompare(type, CFSTR(kIOPSBatteryPowerValue), 0) == kCFCompareEqualTo;
        CFRelease(info);
    }
    return p;
}

static void notify(const std::string &title, const std::string &body)
{
    NSString *script = [NSString stringWithFormat:@"display notification %@ with title %@",
        [NSString stringWithFormat:@"\"%@\"", [[NSString stringWithUTF8String:body.c_str()] stringByReplacingOccurrencesOfString:@"\"" withString:@"'"]],
        [NSString stringWithFormat:@"\"%@\"", [[NSString stringWithUTF8String:title.c_str()] stringByReplacingOccurrencesOfString:@"\"" withString:@"'"]]];
    NSAppleScript *s = [[NSAppleScript alloc] initWithSource:script];
    [s executeAndReturnError:nil];
}

static void send(const Event &e)
{
    g_app->handle(e);
    [NSApp.delegate performSelector:@selector(wake)];
}

@interface GssView : NSView
@end

@implementation GssView
{
    std::unique_ptr<Canvas> canvas;
    CGFloat scale;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }

- (void)resizeCanvas
{
    scale = self.window ? self.window.backingScaleFactor : 2.0;
    // The interface is designed at 720 pixels high; draw at 1x the point size so text stays sharp but sizes stay sane.
    int w = std::max(320, static_cast<int>(self.bounds.size.width));
    int h = std::max(240, static_cast<int>(self.bounds.size.height));
    canvas = std::make_unique<Canvas>(w, h);
}

- (void)setFrameSize:(NSSize)s { [super setFrameSize:s]; [self resizeCanvas]; [self setNeedsDisplay:YES]; }
- (void)viewDidMoveToWindow { [self resizeCanvas]; }

- (void)drawRect:(NSRect)dirty
{
    if (!canvas) { [self resizeCanvas]; }
    g_app->draw(*canvas);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef bmp = CGBitmapContextCreate(canvas->pixels(), canvas->width(), canvas->height(), 8, canvas->width() * 4, cs,
                                             kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef img = CGBitmapContextCreateImage(bmp);
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0, self.bounds.size.height);
    CGContextScaleCTM(ctx, 1, -1);
    CGContextDrawImage(ctx, CGRectMake(0, 0, canvas->width(), canvas->height()), img);
    CGContextRestoreGState(ctx);
    CGImageRelease(img);
    CGContextRelease(bmp);
    CGColorSpaceRelease(cs);
}

- (NSPoint)pt:(NSEvent *)e { return [self convertPoint:e.locationInWindow fromView:nil]; }
- (void)mouseDown:(NSEvent *)e { NSPoint p = [self pt:e]; send(Event::pointer_down((int)p.x, (int)p.y)); }
- (void)mouseUp:(NSEvent *)e { NSPoint p = [self pt:e]; send(Event::pointer_up((int)p.x, (int)p.y)); }
- (void)mouseMoved:(NSEvent *)e { NSPoint p = [self pt:e]; send(Event::pointer_move((int)p.x, (int)p.y)); }
- (void)mouseDragged:(NSEvent *)e { [self mouseMoved:e]; }
- (void)rightMouseDown:(NSEvent *)e { send(Event::press(Key::Back)); }
- (void)scrollWheel:(NSEvent *)e
{
    const double d = e.hasPreciseScrollingDeltas ? -e.scrollingDeltaY / 20.0 : -e.scrollingDeltaY;
    int step = static_cast<int>(d >= 0 ? ceil(d) : floor(d));
    if (step != 0) { send(Event::scroll(step)); }
}
- (void)keyDown:(NSEvent *)e
{
    Key k = Key::None;
    switch (e.keyCode)
    {
        case 126: k = Key::Up; break;
        case 125: k = Key::Down; break;
        case 123: k = Key::Left; break;
        case 124: k = Key::Right; break;
        case 36: case 76: k = Key::Accept; break;
        case 53: k = Key::Back; break;
        case 48: k = Key::Menu; break;
        case 116: k = Key::PageUp; break;
        case 121: k = Key::PageDown; break;
        case 51: k = Key::Backspace; break;
        default: break;
    }
    if (k != Key::None) { send(Event::press(k)); return; }
    NSString *s = e.characters;
    if (e.modifierFlags & NSEventModifierFlagCommand) { return; }
    if ([s isEqualToString:@" "]) { send(Event::press(Key::Accept)); }
    if ([s isEqualToString:@"x"] || [s isEqualToString:@"X"]) { send(Event::press(Key::Alt1)); }
    if ([s isEqualToString:@"y"] || [s isEqualToString:@"Y"]) { send(Event::press(Key::Alt2)); }
    for (NSUInteger i = 0; i < s.length; ++i)
    {
        unichar c = [s characterAtIndex:i];
        if (c >= 32 && c < 0xF700) { send(Event::text(c)); }
    }
}
@end

static bool g_background = false;

// ---- the login item: a user-level launch agent (one plist in ~/Library/LaunchAgents) that starts the app in the menu bar at login ----
static NSString *mac_agent_path() { return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/LaunchAgents/app.gamesavesync.mac.plist"]; }
static bool mac_agent_present() { return [[NSFileManager defaultManager] fileExistsAtPath:mac_agent_path()]; }
static bool mac_agent_set(bool on)
{
    NSFileManager *fm = [NSFileManager defaultManager];
    if (!on) { if (mac_agent_present()) { [fm removeItemAtPath:mac_agent_path() error:nil]; } return !mac_agent_present(); }
    NSMutableDictionary *env = [NSMutableDictionary dictionary];
    for (NSString *name in @[@"GSS_CLIENT_FILE", @"GSS_HOME", @"GSS_CLOUD_FOLDER"])
    {
        const char *value = getenv([name UTF8String]);
        if (value) { env[name] = [NSString stringWithUTF8String:value]; }
    }
    NSDictionary *plist = @{
        @"Label": @"app.gamesavesync.mac",
        @"ProgramArguments": @[[[NSBundle mainBundle] executablePath], @"--background"],
        @"RunAtLoad": @YES,
        @"EnvironmentVariables": env,
    };
    [fm createDirectoryAtPath:[mac_agent_path() stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:nil];
    return [plist writeToFile:mac_agent_path() atomically:YES];
}


@interface Delegate : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate>
@property(strong) NSStatusItem *statusItem;
@property(strong) NSMenuItem *stateItem;
@property(strong) NSMenuItem *pauseItem;
@property(strong) NSMenuItem *loginItem;
@property(copy) NSString *lastSummary;
@property(strong) NSWindow *window;
@property(strong) GssView *view;
@property(strong) NSTimer *timer;
@property(assign) NSTimeInterval last;
@end

@implementation Delegate
- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    NSRect frame = NSMakeRect(0, 0, 1100, 700);
    self.window = [[NSWindow alloc] initWithContentRect:frame
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    self.window.title = @"GameSaveSync";
    self.window.minSize = NSMakeSize(640, 420);
    self.window.delegate = self;
    self.window.acceptsMouseMovedEvents = YES;
    self.view = [[GssView alloc] initWithFrame:frame];
    self.view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.window.contentView = self.view;
    [self.window center];
    [self.window makeFirstResponder:self.view];
    [self buildMenus];
    if (g_background) { [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory]; }
    else { [self showWindow]; }

    NSNotificationCenter *wc = [[NSWorkspace sharedWorkspace] notificationCenter];
    [wc addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:nil usingBlock:^(NSNotification *) { g_asleep = true; }];
    [wc addObserverForName:NSWorkspaceDidWakeNotification object:nil queue:nil usingBlock:^(NSNotification *) { g_asleep = false; }];
    [wc addObserverForName:NSWorkspaceScreensDidSleepNotification object:nil queue:nil usingBlock:^(NSNotification *) { g_asleep = true; }];
    [wc addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil queue:nil usingBlock:^(NSNotification *) { g_asleep = false; }];

    self.last = [NSDate timeIntervalSinceReferenceDate];
    [self schedule:0.05];
}

- (NSString *)agentPath { return mac_agent_path(); }

- (void)buildMenus
{
    // A minimal main menu so Cmd+Q and Cmd+W work.
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    [bar addItem:appItem];
    NSMenu *appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [appMenu addItemWithTitle:@"Quit GameSaveSync" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = appMenu;
    [NSApp setMainMenu:bar];

    // The menu-bar item: shows the state at a glance and keeps the app reachable with its window closed.
    self.statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    NSMenu *menu = [[NSMenu alloc] init];
    menu.delegate = self;
    self.stateItem = [menu addItemWithTitle:@"GameSaveSync" action:nil keyEquivalent:@""];
    self.stateItem.enabled = NO;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Open GameSaveSync" action:@selector(showWindow) keyEquivalent:@""].target = self;
    self.pauseItem = [menu addItemWithTitle:@"Pause automatic syncing" action:@selector(togglePause) keyEquivalent:@""];
    self.pauseItem.target = self;
    self.loginItem = [menu addItemWithTitle:@"Open at login" action:@selector(toggleLogin) keyEquivalent:@""];
    self.loginItem.target = self;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Quit GameSaveSync" action:@selector(terminate:) keyEquivalent:@""];
    self.statusItem.menu = menu;
    [self refreshStatusIcon:YES];
}

- (void)refreshStatusIcon:(BOOL)force
{
    const App::Summary s = g_app->summary();
    NSString *text = [NSString stringWithUTF8String:s.text.c_str()];
    const NSString *key = [NSString stringWithFormat:@"%@|%d|%d", text, s.needs_attention, s.syncing];
    if (!force && [key isEqualToString:self.lastSummary]) { return; }
    self.lastSummary = (NSString *)key;
    NSString *symbol = s.needs_attention ? @"exclamationmark.arrow.triangle.2.circlepath" : (g_app->auto_enabled() ? @"arrow.triangle.2.circlepath" : @"pause.circle");
    NSImage *image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:@"GameSaveSync"];
    [image setTemplate:YES];
    self.statusItem.button.image = image;
    self.statusItem.button.toolTip = text;
    self.stateItem.title = text;
}

- (void)menuWillOpen:(NSMenu *)menu
{
    [self refreshStatusIcon:YES];
    self.pauseItem.title = g_app->auto_enabled() ? @"Pause automatic syncing" : @"Resume automatic syncing";
    self.loginItem.state = [[NSFileManager defaultManager] fileExistsAtPath:[self agentPath]] ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)showWindow
{
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [self wake];
}

- (BOOL)windowShouldClose:(NSWindow *)sender
{
    // Closing the window leaves the app syncing from the menu bar.
    [sender orderOut:nil];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    return NO;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)flag
{
    if (!flag) { [self showWindow]; }
    return YES;
}

- (void)togglePause
{
    g_app->set_auto_enabled(!g_app->auto_enabled());
    [self refreshStatusIcon:YES];
    [self wake];
}

// "Open at login" is a user-level launch agent (a plist in ~/Library/LaunchAgents); toggling it here adds or removes only that file.
- (void)toggleLogin { mac_agent_set(!mac_agent_present()); }

- (void)schedule:(NSTimeInterval)delay
{
    [self.timer invalidate];
    self.timer = [NSTimer timerWithTimeInterval:delay target:self selector:@selector(tick) userInfo:nil repeats:NO];
    self.timer.tolerance = delay * 0.25;   // lets macOS coalesce wake-ups to save battery
    [[NSRunLoop currentRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
}

- (void)tick
{
    const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    g_app->update(static_cast<float>(now - self.last));
    self.last = now;
    if (g_app->wants_quit()) { [NSApp terminate:nil]; return; }
    if (g_app->needs_redraw()) { [self.view setNeedsDisplay:YES]; }
    [self refreshStatusIcon:NO];
    // Animate at about 30 frames a second only while something is moving; otherwise sleep until the next due job.
    NSTimeInterval next = (g_app->busy() || g_app->needs_redraw()) ? 0.033 : std::min(30.0, std::max(0.05, g_app->next_wake_seconds()));
    if (self.window.occlusionState & NSWindowOcclusionStateVisible) {} else { next = std::max(next, 1.0); }
    [self schedule:next];
}

// Input should wake the loop at once.
- (void)wake { [self schedule:0.001]; }
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return NO; }
@end

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) { if (std::strcmp(argv[i], "--background") == 0) { g_background = true; } }
    @autoreleasepool
    {
        static gssdesktop::PosixFiles files;
        static gssdesktop::CurlHttp http;
        static gssdesktop::SystemClock clock;
        static gss::ZlibCodec codec;

        NSString *home = NSHomeDirectory();
        const std::string data = std::string([home UTF8String]) + "/.gss";
        files.make_dirs(data);
        static gssdesktop::FileSecrets secrets(data + "/secrets.json");

        NSString *res = [[NSBundle mainBundle] resourcePath];
        const std::string bundle = res ? std::string([res UTF8String]) : std::string(".");
        const std::string ca = bundle + "/cacert.pem";
        if (files.exists(ca)) { http.set_ca_bundle(ca); }

        std::vector<std::string> clients = {data + "/google_client.json", bundle + "/google_client.json"};
        if (const char *extra = getenv("GSS_CLIENT_FILE")) { clients.insert(clients.begin(), extra); }
        static gssui::DriveService drive(http, secrets, clock, files, clients);
        static gssui::FolderService folder(files, data + "/cloud-folder");

        Platform p;
        p.id = "mac";
        p.default_device = std::string([[[NSHost currentHost] localizedName] UTF8String] ?: "Mac");
        p.data_dir = data;
        p.recipe_dirs = {data + "/recipes", bundle + "/recipes"};
        p.browse_root = std::string([home UTF8String]);
        p.browse_shortcuts = {std::string([home UTF8String]) + "/Library/Application Support", std::string([home UTF8String]) + "/.config", "/Applications", std::string([home UTF8String]) + "/Games", std::string([home UTF8String]) + "/Documents"};
        p.controller_style = false;
        p.power = read_power;
        p.any_running = [](const std::vector<std::string> &names) { for (const auto &n : names) { if (process_running(n)) { return true; } } return false; };
        p.notify = notify;
        if (const char *poll = getenv("GSS_POLL_SECONDS")) { p.poll_seconds_ac = p.poll_seconds_battery = atoi(poll); }
        p.on_log = [data](const std::string &line) { gssdesktop::append_log(data + "/log.txt", "mac", line); };
        {
            // The app replaces its own files from a signed update, then starts the new copy and quits.
            NSString *bundlePathNS = [[NSBundle mainBundle] bundlePath];
            const std::string appBundle = bundlePathNS ? std::string([bundlePathNS UTF8String]) : std::string();
            p.update_key = "mac";
            p.install_update = [appBundle](const std::string &, const std::vector<gss::PackFile> &packFiles, std::string &message, bool &restart)
            {
                if (appBundle.empty()) { message = "cannot find this app's own folder"; return false; }
                restart = true;
                return gssdesktop::install_files(appBundle, packFiles, "Contents/MacOS/GameSaveSync", message);
            };
            p.restart_app = [bundlePathNS]()
            {
                dispatch_async(dispatch_get_main_queue(), ^{
                    NSWorkspaceOpenConfiguration *configuration = [NSWorkspaceOpenConfiguration configuration];
                    configuration.createsNewApplicationInstance = YES;
                    [[NSWorkspace sharedWorkspace] openApplicationAtURL:[NSURL fileURLWithPath:bundlePathNS] configuration:configuration completionHandler:^(NSRunningApplication *, NSError *) {
                        dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
                    }];
                });
            };
        }
        if (const char *delay = getenv("GSS_UPDATE_DELAY")) { p.update_first_check_seconds = atoi(delay); }
        p.update_auto = true;
        p.background_enabled = []() { return mac_agent_present(); };
        p.background_line = []() -> std::string
        {
            // The Mac app is the sync program itself (it lives in the menu bar), so "running" means this very process; the login item decides whether it starts by itself.
            return mac_agent_present() ? "Background sync is on: this app keeps syncing from the menu bar, even with its window closed" : "";
        };
        p.background_set = [](bool on, std::string &message)
        {
            const bool ok = mac_agent_set(on);
            message = !ok ? "Could not change the login item (~/Library/LaunchAgents)."
                          : on ? "GameSaveSync will start by itself when you log in, in the menu bar. Closing its window keeps syncing; use the menu bar icon to open it again."
                               : "GameSaveSync will no longer start at login. It keeps syncing for as long as it is running.";
            return ok;
        };
        p.background_help = "GameSaveSync starts when you log in and lives in the menu bar, so your newest saves are on this Mac without opening anything. Closing the window keeps it syncing. Turn it off any time.";
        p.files = &files;
        p.clock = &clock;
        p.codec = &codec;
        p.cloud = getenv("GSS_CLOUD_FOLDER") ? static_cast<CloudService *>(&folder) : static_cast<CloudService *>(&drive);
        g_app = std::make_unique<App>(p);

        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        Delegate *d = [[Delegate alloc] init];
        app.delegate = d;
        [app run];
    }
    return 0;
}
