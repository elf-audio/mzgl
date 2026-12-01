//
//  AppDelegate.m
//  MZGL
//
//  Created by Marek Bereza on 15/01/2018.
//  Copyright © 2018 Marek Bereza. All rights reserved.
//

#import "MacAppDelegate.h"
#import <MetalKit/MetalKit.h>
#import "EventsView.h"
#include "mainThread.h"
#include "MacMenuBar.h"
#include "App.h"
#include "Graphics.h"
#include "EventDispatcher.h"
#include "log.h"
#include "EventsView.h"
#include "MZGLWebView.h"
#include "util.h"

#if defined(__APPLE__)
void quitApplication() {
	[NSApp terminate:nil];
}
#endif

void handleTerminateSignal(int signal) {
	Log::d() << "Got a terminate signal";
	dispatch_async(dispatch_get_main_queue(), ^{
	  Log::d() << "Terminating the app";
	  quitApplication();
	});
}

@interface MacAppDelegate () {
	id view;

	std::shared_ptr<App> app;
	std::shared_ptr<EventDispatcher> eventDispatcher;
	NSWindow *window;
	id backgroundActivity;
	// URLs that arrive (custom scheme / universal link) before the
	// eventDispatcher exists at cold launch — flushed once it's ready.
	std::vector<std::string> pendingUrls;
}
@end

@implementation MacAppDelegate

- (id)initWithApp:(std::shared_ptr<App>)_app {
	self = [super init];
	if (self != nil) {
		app = _app;
	}
	return self;
}

#ifdef UNIT_TEST
- (std::shared_ptr<App>)getApp {
	return app;
}
- (std::shared_ptr<EventDispatcher>)getEventDispatcher {
	return eventDispatcher;
}
#endif

- (void)makeWebView:(NSString *)url {
	NSRect windowRect = [self setupWindow];
	view			  = [[MZGLWebView alloc] initWithFrame:windowRect eventDispatcher:eventDispatcher andUrl:url];
	[[window contentView] addSubview:view];
	[window makeKeyAndOrderFront:nil];
	[window makeMainWindow];
	window.delegate = view;

	// no runloop because no graphics, so lets make one for runOnMainThread
	NSTimer *timer = [NSTimer timerWithTimeInterval:1.0 / 60.0
											repeats:YES
											  block:^(NSTimer *_Nonnull timer) { self->app->updateInternal(); }];

	[[NSRunLoop mainRunLoop] addTimer:timer forMode:NSDefaultRunLoopMode];
}

bool hasTransparentTitleBar = true;

- (NSScreen *)targetScreen {
	if (hasCommandLineSetting("--screen")) {
		int screenIndex = getCommandLineSetting("--screen", 0);
		NSArray<NSScreen *> *screens = [NSScreen screens];
		if (screenIndex >= 0 && screenIndex < (int) [screens count]) {
			return screens[screenIndex];
		}
		Log::e() << "Requested screen " << screenIndex << " but only " << [screens count]
				 << " screen(s) available, using main screen";
	}
	return [NSScreen mainScreen];
}

- (NSRect)setupWindow {
	NSScreen *screen = [self targetScreen];

	// g.width/g.height arrive in pixels at the default (retina) pixelScale, so
	// turn them into points with that, then switch to the real backing scale of
	// the screen the window opens on. Nothing resizes the window at launch, so
	// if this stayed at 2 on a 1x display the UI would be laid out at twice the
	// framebuffer size and every click would land at half its position.
	float w = app->g.width / app->g.pixelScale;
	float h = app->g.height / app->g.pixelScale;

	app->g.pixelScale = screen.backingScaleFactor;
	app->g.width	  = w * app->g.pixelScale;
	app->g.height	  = h * app->g.pixelScale;

	if (h > screen.visibleFrame.size.height * 0.9) {
		h			  = screen.visibleFrame.size.height * 0.9;
		app->g.height = h * app->g.pixelScale;
	}

	if (w > screen.visibleFrame.size.width) {
		w			 = screen.visibleFrame.size.width;
		app->g.width = w * app->g.pixelScale;
	}

	NSRect windowRect = NSMakeRect(0, 0, w, h);

	window = [[NSWindow alloc]
		initWithContentRect:windowRect
				  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable | NSWindowStyleMaskClosable
					backing:NSBackingStoreBuffered
					  defer:NO
					 screen:screen];

	if (hasTransparentTitleBar) {
		window.titlebarAppearsTransparent = YES;
		window.styleMask |= NSWindowStyleMaskFullSizeContentView;
	}

	// green button / setWindowFullscreen() enter the native (Spaces) fullscreen
	window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
	window.acceptsMouseMovedEvents = YES;
	id appName					   = [[NSProcessInfo processInfo] processName];

	[window cascadeTopLeftFromPoint:NSMakePoint(20, 20)];
	[window setTitle:appName];

	return windowRect;
}

- (void)makeWindow {
	NSRect windowRect = [self setupWindow];

	if (hasTransparentTitleBar) {
		windowRect.size.height += windowRect.origin.y;
		windowRect.origin.y = 0;
	}
	view = [[EventsView alloc] initWithFrame:windowRect eventDispatcher:eventDispatcher];

	window.delegate = view;
	[[window contentView] addSubview:view];
	[window makeKeyAndOrderFront:nil];
	// Center on the target screen
	{
		NSScreen *screen = [self targetScreen];
		NSRect screenFrame = screen.visibleFrame;
		NSRect winFrame = window.frame;
		CGFloat x = screenFrame.origin.x + (screenFrame.size.width - winFrame.size.width) / 2.0;
		CGFloat y = screenFrame.origin.y + (screenFrame.size.height - winFrame.size.height) / 2.0;
		[window setFrameOrigin:NSMakePoint(x, y)];
	}
	[window makeMainWindow];

	// this doesn't work - there is no contentViewController
	app->viewController = (__bridge void *) window.windowController.contentViewController;

	app->windowHandle = (__bridge void *) window;
	app->viewHandle	  = (__bridge void *) view;

	[[NSNotificationCenter defaultCenter] addObserver:self
											 selector:@selector(screenDidChange:)
												 name:NSWindowDidChangeScreenNotification
											   object:window];
	// Also fires when the backing scale changes without a screen change
	// (e.g. Screen Sharing swapping in a retina virtual display).
	[[NSNotificationCenter defaultCenter] addObserver:self
											 selector:@selector(screenDidChange:)
												 name:NSWindowDidChangeBackingPropertiesNotification
											   object:window];

	// cascadeTopLeftFromPoint: and the centring above can move the window to a
	// screen other than the one setupWindow sized it for (it goes through the
	// main screen before landing on a --screen target), and that move happens
	// before the observers above exist. Re-sync with the scale it has now.
	if (app->g.pixelScale != (float) window.backingScaleFactor) {
		[self screenDidChange:[NSNotification notificationWithName:NSWindowDidChangeScreenNotification
															object:window]];
	}

	// When driving the app over the test server, force a draw every frame even
	// when the window is occluded/backgrounded. MTKView normally pauses drawing
	// in that state, which stalls the main-thread queue (runOnMainThreadAndWait
	// is drained inside the frame loop) and hangs every test-server request.
	if (hasCommandLineFlag("--start-test-server") || hasCommandLineFlag("--server")) {
		// Stop App Nap from throttling our run loop / draw timer while the app
		// is backgrounded - otherwise test-server requests stall for seconds.
		backgroundActivity =
			[[[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiated
															reason:@"koala test server"] retain];

		// Keep the window on top and on every Space so it is never occluded.
		// MTKView pauses drawing when its window is hidden/occluded, which stalls
		// the main-thread queue (drained inside the frame loop) and means there
		// is no valid drawable to screenshot. This lets the harness drive and
		// capture the UI without having to bring the app to the foreground.
		if (!hasCommandLineFlag("--background")) {
			window.level = NSFloatingWindowLevel;
		}
		window.collectionBehavior |= NSWindowCollectionBehaviorCanJoinAllSpaces
									 | NSWindowCollectionBehaviorStationary;
		[window orderFrontRegardless];

		// Capture the view (lives for the app lifetime) rather than self, to
		// avoid a retain cycle. This file is compiled without ARC, so no __weak.
		id drawView		   = view;
		NSTimer *drawTimer = [NSTimer timerWithTimeInterval:1.0 / 60.0
													repeats:YES
													  block:^(NSTimer *_Nonnull timer) {
														if ([drawView isKindOfClass:[MTKView class]]) {
															[(MTKView *) drawView draw];
														}
													  }];
		[[NSRunLoop mainRunLoop] addTimer:drawTimer forMode:NSRunLoopCommonModes];
	}
}

- (void)about:(id)event {
	// THIS CRASHES WHEN YOU CLOSE THE WINDOW

	NSUInteger windowStyle = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable;

	// Window bounds (x, y, width, height).
	NSRect windowRect	 = NSMakeRect(100, 100, 200, 200);
	NSWindow *win		 = [[NSWindow alloc] initWithContentRect:windowRect
												   styleMask:windowStyle
													 backing:NSBackingStoreBuffered
													   defer:NO];
	win.level			 = NSFloatingWindowLevel;
	NSTextView *textView = [[NSTextView alloc] initWithFrame:windowRect];

	[win setContentView:textView];
	id appName = [[NSProcessInfo processInfo] processName];
	[win cascadeTopLeftFromPoint:NSMakePoint(40, 40)];
	[textView setString:[@"About " stringByAppendingString:appName]];
	[win orderFrontRegardless];
}

- (void)makeMenus {
	std::string appName = [[[NSProcessInfo processInfo] processName] UTF8String];

	auto appMenu = MacMenuBar::instance().getMenu(appName);
	appMenu->addItem("Quit " + appName, "q", []() { [[NSApplication sharedApplication] terminate:nil]; });
}

- (void)applicationWillFinishLaunching:(NSNotification *)notification {
//	Log::d() << "applicationWillFinishLaunching";
}

- (void)applicationDidFinishLaunching:(NSNotification *)aNotification {
//	Log::d() << "applicationDidFinishLaunching";

	signal(SIGTERM, handleTerminateSignal);

	eventDispatcher = std::make_shared<EventDispatcher>(app);

	if (!app->isHeadless()) {
		[self makeMenus];
		if (app->isWebView()) {
			auto webViewApp = std::dynamic_pointer_cast<WebViewApp>(app);
			NSString *url	= [NSString stringWithUTF8String:webViewApp->customUrl.c_str()];
			[self makeWebView:url];
			eventDispatcher->setup();
		} else {
			[self makeWindow];
		}
	}

	// Flush any URLs that arrived before the eventDispatcher existed.
	for (auto &u: pendingUrls) {
		eventDispatcher->openUrl(ScopedUrl::create(u));
	}
	pendingUrls.clear();
}
// Dispatch a URL now if the app is ready, otherwise queue it until
// applicationDidFinishLaunching has created the eventDispatcher. Without this,
// a custom-scheme / universal link that cold-launches the app derefs a null
// eventDispatcher and crashes.
- (void)handleIncomingUrl:(const std::string &)url {
	if (eventDispatcher) {
		eventDispatcher->openUrl(ScopedUrl::create(url));
	} else {
		pendingUrls.push_back(url);
	}
}

- (void)application:(NSApplication *)application openURLs:(NSArray<NSURL *> *)urls {
	if ([urls count] > 0) {
		[self handleIncomingUrl:std::string([[urls[0] absoluteString] UTF8String])];
	}
}

// Universal Links (e.g. https://koalaver.se/verify/<token>) routed through the
// same openUrl() path as custom schemes.
- (BOOL)application:(NSApplication *)application
	continueUserActivity:(NSUserActivity *)userActivity
	  restorationHandler:(void (^)(NSArray<id<NSUserActivityRestoring>> *))restorationHandler {
	if ([userActivity.activityType isEqualToString:NSUserActivityTypeBrowsingWeb] && userActivity.webpageURL) {
		[self handleIncomingUrl:std::string([[userActivity.webpageURL absoluteString] UTF8String])];
		return YES;
	}
	return NO;
}

- (void)screenDidChange:(NSNotification *)notification {
	// The window moved to a screen with a (possibly) different backing scale.
	// g.width/g.height are in pixels, so they have to be recomputed from the
	// window's point size at the new scale - otherwise drawing stays at the
	// old scale while mouse events (converted with the window's current
	// backingScaleFactor) land in the wrong place. The view's windowResized:
	// does exactly that recomputation.
	app->g.pixelScale = window.backingScaleFactor;
	if ([view respondsToSelector:@selector(windowResized:)]) {
		[view windowResized:notification];
	}
}

- (void)applicationWillTerminate:(NSNotification *)aNotification {
	[[NSNotificationCenter defaultCenter] removeObserver:self];

	[view shutdown];
	eventDispatcher = nullptr;
	app				= nullptr;
}

- (BOOL)application:(NSApplication *)sender openFile:(NSString *)filename {
	std::string fn	   = [filename UTF8String];
	auto evtDispatcher = eventDispatcher;
	app->main.runOnMainThread(true, [evtDispatcher, fn]() {
		if (evtDispatcher) evtDispatcher->openUrl(ScopedUrl::create(fn));
	});
	return YES;
}

@end
