//
//  EventsView.m
//  mzgl macOS
//
//  Created by Marek Bereza on 03/02/2021.
//  Copyright © 2021 Marek Bereza. All rights reserved.
//

#import "EventsView.h"
#include "util.h"

#include "NSEventDispatcher.h"
#include "EventDispatcher.h"
#include "PluginKeyPolicy.h"
#include "log.h"
#include "filesystem.h"

#include <algorithm>
#include <mutex>

int nsEventToKey(NSEvent *evt);

// the view that most recently received a left-mouse down/drag - this is the
// view a startNativeFileDrag() call refers to (there can be several EventsViews
// alive at once when running as a plugin with multiple editor windows open).
// MRC file so no __weak - cleared in shutdown to avoid dangling.
static EventsView *currentDragSourceView = nil;

// A file promise with a plain file-URL fallback on the same pasteboard item.
// Promise-aware receivers (Finder, Mail, ...) ask us to write the file into a
// destination they choose, so they own their copy; receivers that ignore
// promises (most DAWs) read the URL and get the already-written file as before.
// userInfo holds the source file's absolute path (NSString).
@interface MZGLFilePromiseProvider : NSFilePromiseProvider
@end

@implementation MZGLFilePromiseProvider

- (NSArray<NSPasteboardType> *)writableTypesForPasteboard:(NSPasteboard *)pasteboard {
	NSMutableArray *types = [[[super writableTypesForPasteboard:pasteboard] mutableCopy] autorelease];
	[types addObject:NSPasteboardTypeFileURL];
	return types;
}

- (NSPasteboardWritingOptions)writingOptionsForType:(NSPasteboardType)type pasteboard:(NSPasteboard *)pasteboard {
	if ([type isEqualToString:NSPasteboardTypeFileURL]) return 0;
	return [super writingOptionsForType:type pasteboard:pasteboard];
}

- (id)pasteboardPropertyListForType:(NSPasteboardType)type {
	if ([type isEqualToString:NSPasteboardTypeFileURL]) {
		return [[NSURL fileURLWithPath:(NSString *) self.userInfo] pasteboardPropertyListForType:type];
	}
	return [super pasteboardPropertyListForType:type];
}

@end

static NSDictionary<NSString *, NSString *> *utisByExtension() {
	static NSDictionary<NSString *, NSString *> *utis = nil;
	if (utis == nil) {
		utis = [@ {
			@"wav" : @"com.microsoft.waveform-audio",
			@"aif" : @"public.aiff-audio",
			@"aiff" : @"public.aiff-audio",
			@"mp3" : @"public.mp3",
			@"m4a" : @"com.apple.m4a-audio",
			@"flac" : @"org.xiph.flac",
			@"ogg" : @"org.xiph.ogg-audio",
			@"caf" : @"com.apple.coreaudio-format",
		} retain];
	}
	return utis;
}

static NSString *utiForFileAtPath(NSString *path) {
	NSString *uti = utisByExtension()[path.pathExtension.lowercaseString];
	return uti != nil ? uti : @"public.data";
}

// Reverse lookup, for putting an extension on a promised file that doesn't
// have a name yet - see promisedFileNames().
static NSString *extensionForUTI(NSString *uti) {
	NSDictionary<NSString *, NSString *> *utis = utisByExtension();
	for (NSString *extension in utis) {
		if ([utis[extension] isEqualToString:uti]) return extension;
	}
	return nil;
}

@interface EventsView () <NSDraggingSource, NSFilePromiseProviderDelegate>
- (BOOL)receivePromisedFiles:(NSArray<NSFilePromiseReceiver *> *)promises;
@end

@implementation EventsView {
	NSInteger acceptedDraggingSequenceNo;
	NSEvent *lastLeftMouseEvent;
	bool dropped;
	bool lastShiftState;
	bool lastFnState;
	bool lastControlState;
	bool lastOptionState;
	bool lastCommandState;
}
- (id)initWithFrame:(NSRect)frame eventDispatcher:(std::shared_ptr<EventDispatcher>)evtDispatcher {
	self = [super initWithFrame:frame eventDispatcher:evtDispatcher];
	if (self != nil) {
		dropped										   = false;
		lastShiftState								   = false;
		lastFnState									   = false;
		lastControlState							   = false;
		lastOptionState								   = false;
		lastCommandState							   = false;
		_handlesKeyboard							   = YES;
		NSMutableArray<NSPasteboardType> *draggedTypes = [NSMutableArray arrayWithObject:NSPasteboardTypeFileURL];
		[draggedTypes addObjectsFromArray:[NSFilePromiseReceiver readableDraggedTypes]];
		[self registerForDraggedTypes:draggedTypes];
	}
	return self;
}

- (BOOL)mouseDownCanMoveWindow {
	return !_embeddedInHost;
}

// Whether key events are ours to look at right now. In a host that follows the
// editor's opt-in (and any text field being edited), so it can change at runtime.
- (BOOL)wantsKeyboard {
	if (!_handlesKeyboard) return NO;
	if (_filtersKeysForHost) return mzgl::pluginWantsKeyboardFocus(*eventDispatcher->app);
	return YES;
}

// NO = this key belongs to the host: pass it up the responder chain.
- (BOOL)shouldCaptureKeyEvent:(NSEvent *)event {
	if (!_filtersKeysForHost) return YES;
	const bool commandDown = (event.modifierFlags & NSEventModifierFlagCommand) != 0;
	return mzgl::pluginShouldCaptureKey(*eventDispatcher->app, nsEventToKey(event), commandDown);
}

// A click doesn't make us first responder while wantsKeyboard is NO, which it
// still is when that click is the one focusing a text field - catch up after.
- (void)claimKeyboardIfWanted {
	if (!_filtersKeysForHost || ![self wantsKeyboard]) return;
	if (self.window != nil && self.window.firstResponder != self) [self.window makeFirstResponder:self];
}

- (BOOL)acceptsFirstResponder {
	return [self wantsKeyboard];
}

- (BOOL)becomeFirstResponder {
	return [self wantsKeyboard];
}

// this is for vst so the window becomes focused and accepts
// the first mouse event when unfocussed.
- (BOOL)acceptsFirstMouse:(NSEvent *)theEvent {
	return YES;
}

- (BOOL)isOpaque {
	return YES;
}

int nsEventToKey(NSEvent *evt) {
	std::string s = [[evt characters] UTF8String];
	if (s.size() == 1) {
		return s[0];
	}
	auto keyCode = [evt keyCode];
	switch (keyCode) {
		case 123: return MZ_KEY_LEFT;
		case 124: return MZ_KEY_RIGHT;
		case 125: return MZ_KEY_DOWN;
		case 126: return MZ_KEY_UP;
		default: break;
	}
	printf("keycode: %u\n", keyCode);
	return keyCode;
}

- (void)flagsChanged:(NSEvent *)event {
	if (![self wantsKeyboard]) {
		[super flagsChanged:event];
		return;
	}
	// in a host the modifiers are the host's too - we only track them
	if (_filtersKeysForHost) [super flagsChanged:event];
	if ((event.modifierFlags & NSEventModifierFlagShift) && !lastShiftState) {
		lastShiftState = true;

		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyDown(MZ_KEY_SHIFT); });
	} else if (!(event.modifierFlags & NSEventModifierFlagShift) && lastShiftState) {
		lastShiftState = false;
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyUp(MZ_KEY_SHIFT); });
	} else if ((event.modifierFlags & NSEventModifierFlagFunction) && !lastFnState) {
		lastFnState = true;
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyDown(MZ_KEY_FN); });

	} else if (!(event.modifierFlags & NSEventModifierFlagFunction) && lastFnState) {
		lastFnState = false;
		//Fn released - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyUp(MZ_KEY_FN); });
	} else if ((event.modifierFlags & NSEventModifierFlagControl) && !lastControlState) {
		lastControlState = true;
		//Control pressed - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyDown(MZ_KEY_CTRL); });
	} else if (!(event.modifierFlags & NSEventModifierFlagControl) && lastControlState) {
		lastControlState = false;
		//Control released - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyUp(MZ_KEY_CTRL); });
	} else if ((event.modifierFlags & NSEventModifierFlagOption) && !lastOptionState) {
		lastOptionState = true;
		//Option pressed - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyDown(MZ_KEY_ALT); });
	} else if (!(event.modifierFlags & NSEventModifierFlagOption) && lastOptionState) {
		lastOptionState = false;
		//Option released - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyUp(MZ_KEY_ALT); });
	} else if ((event.modifierFlags & NSEventModifierFlagCommand) && !lastCommandState) {
		lastCommandState = true;
		//Command pressed - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyDown(MZ_KEY_CMD); });
	} else if (!(event.modifierFlags & NSEventModifierFlagCommand) && lastCommandState) {
		lastCommandState = false;
		//Command released - do something
		eventDispatcher->app->main.runOnMainThread(true, [self]() { eventDispatcher->keyUp(MZ_KEY_CMD); });
	}

	else
		NSLog(@"Other");
}

- (void)keyDown:(NSEvent *)event {
	if (![self wantsKeyboard] || ![self shouldCaptureKeyEvent:event]) {
		[super keyDown:event];
		return;
	}
	// If a text field is focused, route keystrokes to it as text instead of
	// dispatching them as app hotkeys.
	if (eventDispatcher->app->g.textInputReceiver != nullptr) {
		NSString *chars = [event characters];
		std::string s	= chars ? std::string([chars UTF8String]) : std::string();
		unichar first	= [chars length] > 0 ? [chars characterAtIndex:0] : 0;
		const bool cmd	= (event.modifierFlags & NSEventModifierFlagCommand) != 0;
		const bool shift = (event.modifierFlags & NSEventModifierFlagShift) != 0;
		eventDispatcher->app->main.runOnMainThread(true, [self, s, first, cmd, shift]() {
			using CaretMove = TextInputReceiver::CaretMove;
			Graphics &g		= eventDispatcher->app->g;
			if (g.textInputReceiver == nullptr) return;
			// Arrows, home/end and friends arrive as "characters" in AppKit's
			// private-use function-key range (0xF700-0xF8FF). They are editing
			// keys, never text.
			if (first >= 0xF700 && first <= 0xF8FF) {
				// shift extends the selection
				if (first == NSLeftArrowFunctionKey) {
					eventDispatcher->textMoveCaret(cmd ? CaretMove::Start : CaretMove::Left, shift);
				} else if (first == NSRightArrowFunctionKey) {
					eventDispatcher->textMoveCaret(cmd ? CaretMove::End : CaretMove::Right, shift);
				} else if ((first == NSUpArrowFunctionKey || first == NSDownArrowFunctionKey) && !shift) {
					// (the field's: start / end, or out of it, see onTextArrow)
					g.textInputReceiver->onTextArrow(first == NSDownArrowFunctionKey);
				} else if (first == NSHomeFunctionKey || first == NSUpArrowFunctionKey) {
					eventDispatcher->textMoveCaret(CaretMove::Start, shift);
				} else if (first == NSEndFunctionKey || first == NSDownArrowFunctionKey) {
					eventDispatcher->textMoveCaret(CaretMove::End, shift);
				} else if (first == NSDeleteFunctionKey) {
					eventDispatcher->textDeleteForward();
				}
				return;
			}
			// cmd-A/C/X/V edit; any other cmd combination is a shortcut, not text
			if (cmd) {
				if (s.size() == 1) eventDispatcher->textShortcut(s[0]);
				return;
			}
			if (first == 8 || first == 127) { // backspace / delete
				eventDispatcher->textBackspace();
			} else if (first == NSTabCharacter || first == NSBackTabCharacter) { // shift-tab is a back-tab
				eventDispatcher->textTab(first == NSBackTabCharacter);
			} else if (first == 13 || first == 10 || first == 3) { // return / newline / enter
				eventDispatcher->textDone();
			} else if (first == 27) { // escape
				g.hideKeyboard();
			} else if (!s.empty() && (unsigned char) s[0] >= 32) {
				eventDispatcher->textInput(s);
			}
		});
		return;
	}
	auto keyCode = nsEventToKey(event);
	eventDispatcher->app->main.runOnMainThread(true, [self, keyCode]() { eventDispatcher->keyDown(keyCode); });
	NSEventDispatcher::instance().dispatch(event, self);
}
- (void)keyUp:(NSEvent *)event {
	if (![self wantsKeyboard]) {
		[super keyUp:event];
		return;
	}
	// The app always hears the release (the matching press may have been ours
	// even if a modifier went down since); the host hears the ones it owns too.
	if (![self shouldCaptureKeyEvent:event]) [super keyUp:event];
	auto keyCode = nsEventToKey(event);
	eventDispatcher->app->main.runOnMainThread(true, [self, keyCode]() { eventDispatcher->keyUp(keyCode); });
	NSEventDispatcher::instance().dispatch(event, self);
}
- (vec2)pixelPointFromWindowPoint:(NSPoint)windowPoint {
	NSPoint local	 = [self convertPoint:windowPoint fromView:nil];
	float pixelScale = self.window != nil ? self.window.backingScaleFactor : 1.f;
	float x			 = local.x * pixelScale;
	float y			 = (self.bounds.size.height - local.y) * pixelScale;
	return vec2(x, y);
}
- (vec2)transformMouse:(NSEvent *)event {
	return [self pixelPointFromWindowPoint:event.locationInWindow];
}
- (void)mouseMoved:(NSEvent *)event {
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(true,
											   [self, mouse]() { eventDispatcher->touchOver(mouse.x, mouse.y); });
	NSEventDispatcher::instance().dispatch(event, self);
}

// with a transparent titlebar + full-size content view this view extends
// under the titlebar - clicks there should only drag the window, never
// reach the app. (drag/up events with no preceding down are ignored by
// the layer system, so only downs need filtering)
static BOOL eventIsInTitleBar(NSEvent *event) {
	return event.locationInWindow.y > NSMaxY(event.window.contentLayoutRect);
}

/// ----------------
- (void)mouseDown:(NSEvent *)event {
	if (!_embeddedInHost && eventIsInTitleBar(event)) return;
	[lastLeftMouseEvent release];
	lastLeftMouseEvent	  = [event retain];
	currentDragSourceView = self;
	auto mouse			  = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchDown(mouse.x, mouse.y, 0); });
	[self claimKeyboardIfWanted];
	NSEventDispatcher::instance().dispatch(event, self);
}
- (void)rightMouseDown:(NSEvent *)event {
	if (!_embeddedInHost && eventIsInTitleBar(event)) return;
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchDown(mouse.x, mouse.y, RightMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)otherMouseDown:(NSEvent *)event {
	if (!_embeddedInHost && eventIsInTitleBar(event)) return;
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchDown(mouse.x, mouse.y, MiddleMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}
/// ------------------------
- (void)mouseUp:(NSEvent *)event {
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(true,
											   [self, mouse]() { eventDispatcher->touchUp(mouse.x, mouse.y, 0); });
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)rightMouseUp:(NSEvent *)event {
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchUp(mouse.x, mouse.y, RightMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)otherMouseUp:(NSEvent *)event {
	auto mouse = [self transformMouse:event];
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchUp(mouse.x, mouse.y, MiddleMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}

/// ------------------------

- (void)mouseDragged:(NSEvent *)event {
	[lastLeftMouseEvent release];
	lastLeftMouseEvent	  = [event retain];
	currentDragSourceView = self;
	auto mouse			  = [self transformMouse:event];

	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchMoved(mouse.x, mouse.y, 0); });
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)rightMouseDragged:(NSEvent *)event {
	auto mouse = [self transformMouse:event];

	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchMoved(mouse.x, mouse.y, RightMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}
- (void)otherMouseDragged:(NSEvent *)event {
	auto mouse = [self transformMouse:event];

	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse]() { eventDispatcher->touchMoved(mouse.x, mouse.y, MiddleMouseButton); });
	NSEventDispatcher::instance().dispatch(event, self);
}

/// ------------------------

- (void)scrollWheel:(NSEvent *)event { // Mouse scroll wheel movement
	auto mouse = [self transformMouse:event];
	float dx   = event.deltaX;
	float dy   = event.deltaY;
	eventDispatcher->app->main.runOnMainThread(
		true, [self, mouse, dx, dy]() { eventDispatcher->mouseScrolled(mouse.x, mouse.y, dx, dy); });
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)swipeWithEvent:(NSEvent *)event { // Trackpad swipe gesture
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)rotateWithEvent:(NSEvent *)event { // Trackpad twist gesture
	NSEventDispatcher::instance().dispatch(event, self);
}

- (void)magnifyWithEvent:(NSEvent *)event { // Trackpad pinch gesture
	NSEventDispatcher::instance().dispatch(event, self);

	if (event.phase == NSEventPhaseChanged) {
		float zoom = event.magnification;
		auto p	   = [self pixelPointFromWindowPoint:event.locationInWindow];

		auto evtDispatcher = eventDispatcher;

		eventDispatcher->app->main.runOnMainThread(
			true, [p, zoom, evtDispatcher]() { evtDispatcher->mouseZoomed(p.x, p.y, zoom); });
	}
}

- (void)shutdown {
	if (currentDragSourceView == self) currentDragSourceView = nil;
	[lastLeftMouseEvent release];
	lastLeftMouseEvent = nil;
	// exit() is app-quit semantics (KoalaApp::exit tears down the audio system,
	// clears undo, removes temp files...). When embedded in a plugin host the
	// host owns the processor lifetime and keeps calling process() after the
	// editor window closes, so only the standalone app may exit here.
	if (!_embeddedInHost) eventDispatcher->exit();
	eventDispatcher = nullptr;
	[super shutdown];
}

- (std::shared_ptr<App>)getApp {
	return eventDispatcher->app;
}
- (std::shared_ptr<EventDispatcher>)getEventDispatcher {
	return eventDispatcher;
}

static BOOL isOwnFileDrag(id<NSDraggingInfo> sender) {
	return [[sender draggingSource] isKindOfClass:[EventsView class]];
}

static std::vector<std::string> filePathsOnPasteboard(NSPasteboard *pboard) {
	NSArray<NSURL *> *urls = [pboard readObjectsForClasses:@[ [NSURL class] ]
												   options:@{
													   NSPasteboardURLReadingFileURLsOnlyKey : @YES
												   }];
	std::vector<std::string> paths;
	for (NSURL *url in urls) {
		paths.push_back([[url path] UTF8String]);
	}

	id legacy = [pboard propertyListForType:@"NSFilenamesPboardType"];
	if ([legacy isKindOfClass:[NSArray class]]) {
		for (id path in (NSArray *) legacy) {
			if (![path isKindOfClass:[NSString class]]) {
				continue;
			}
			std::string p = [(NSString *) path UTF8String];
			if (std::find(paths.begin(), paths.end(), p) == paths.end()) {
				paths.push_back(p);
			}
		}
	}
	return paths;
}

static NSArray<NSFilePromiseReceiver *> *promisesOnPasteboard(NSPasteboard *pboard) {
	return [pboard readObjectsForClasses:@[ [NSFilePromiseReceiver class] ] options:@ {}];
}

static std::vector<std::string> promisedFileNames(NSArray<NSFilePromiseReceiver *> *promises) {
	std::vector<std::string> names;
	for (NSFilePromiseReceiver *promise in promises) {
		for (NSString *name in promise.fileNames) {
			names.push_back([name UTF8String]);
		}
		if (promise.fileNames.count > 0) continue;
		for (NSString *uti in promise.fileTypes) {
			NSString *extension = extensionForUTI(uti);
			if (extension == nil) continue;
			names.push_back([[@"promised." stringByAppendingString:extension] UTF8String]);
		}
	}
	return names;
}

static NSOperationQueue *promiseReceivingQueue() {
	static NSOperationQueue *queue = nil;
	if (queue == nil) {
		queue							  = [[NSOperationQueue alloc] init];
		queue.name						  = @"mzgl.file-promise-receiving";
		queue.maxConcurrentOperationCount = 1;
	}
	return queue;
}

static size_t numFilesPromisedBy(NSFilePromiseReceiver *promise) {
	return std::max<size_t>(std::max(promise.fileNames.count, promise.fileTypes.count), 1);
}

class PromisedFileBatch {
public:
	explicit PromisedFileBatch(size_t numExpectedFiles)
		: outstanding(numExpectedFiles) {}

	void fileReceived(ScopedUrlRef path) {
		std::lock_guard<std::mutex> lock(mutex);
		paths.push_back(std::move(path));
	}

	std::vector<ScopedUrlRef> fileFinished(size_t numFiles) {
		std::lock_guard<std::mutex> lock(mutex);
		if (outstanding > numFiles) {
			outstanding -= numFiles;
			return {};
		}
		outstanding = 0;
		auto batch	= std::move(paths);
		paths.clear();
		return batch;
	}

private:
	std::mutex mutex;
	size_t outstanding = 0;
	std::vector<ScopedUrlRef> paths;
};

static ScopedUrlRef scopedReceivedFile(NSURL *url) {
	std::string path = [[url path] UTF8String];
	return ScopedUrl::createWithCallback(path, [path]() {
		std::error_code err;
		fs::remove(path, err);
		fs::remove(fs::path(path).parent_path(), err);
	});
}

static NSURL *makePromisedFilesDir() {
	NSString *dir  = [[NSString stringWithUTF8String:tempDir().c_str()]
		 stringByAppendingPathComponent:[@"dropped-" stringByAppendingString:[[NSUUID UUID] UUIDString]]];
	NSError *error = nil;
	if (![[NSFileManager defaultManager] createDirectoryAtPath:dir
								   withIntermediateDirectories:YES
													attributes:nil
														 error:&error]) {
		Log::e() << "couldn't make a directory for dropped files: " << [[error localizedDescription] UTF8String];
		return nil;
	}
	return [NSURL fileURLWithPath:dir];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
	if (isOwnFileDrag(sender)) return NSDragOperationNone;
	NSPasteboard *pboard		   = [sender draggingPasteboard];
	std::vector<std::string> paths = filePathsOnPasteboard(pboard);
	if (paths.empty()) {
		paths = promisedFileNames(promisesOnPasteboard(pboard));
	}
	dropped = false;
	if (eventDispatcher->canOpenFiles(paths)) {
		acceptedDraggingSequenceNo = sender.draggingSequenceNumber;
		//		auto titleBarHeight = sender.draggingDestinationWindow.frame.size.height - sender.draggingDestinationWindow.contentView.frame.size.height;
		//		float pixelScale = eventDispatcher->app->g.pixelScale;

		//		float x = sender.draggingLocation.x * pixelScale;
		//		float y = (sender.draggingDestinationWindow.frame.size.height - sender.draggingLocation.y - titleBarHeight)  * pixelScale;
		//		runOnMainThread(true, [self,x, y]() {
		//			eventDispatcher->fileDragBegin(x,y,0);
		//		});

		return NSDragOperationCopy;
	} else {
		return NSDragOperationNone;
	}
}

- (void)draggingExited:(nullable id<NSDraggingInfo>)sender {
	auto p = [self pixelPointFromWindowPoint:sender.draggingLocation];
	eventDispatcher->app->main.runOnMainThread(true,
											   [self, p]() { eventDispatcher->fileDragExited(p.x, p.y, 0); });
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
	if (isOwnFileDrag(sender)) return NSDragOperationNone;
	if (sender.draggingSequenceNumber == acceptedDraggingSequenceNo) {
		auto p		  = [self pixelPointFromWindowPoint:sender.draggingLocation];
		auto numItems = sender.numberOfValidItemsForDrop;
		eventDispatcher->app->main.runOnMainThread(
			true, [self, p, numItems]() { eventDispatcher->fileDragUpdate(p.x, p.y, 0, (int) numItems); });

		return NSDragOperationCopy;
	} else {
		return NSDragOperationNone;
	}
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
	if (isOwnFileDrag(sender)) return NO;
	NSPasteboard *pboard = [sender draggingPasteboard];

	std::vector<ScopedUrlRef> paths;
	for (const auto &path: filePathsOnPasteboard(pboard)) {
		paths.push_back(ScopedUrl::create(path));
	}

	if (paths.empty()) {
		dropped = [self receivePromisedFiles:promisesOnPasteboard(pboard)] == YES;
		return dropped;
	}

	dropped = true;
	eventDispatcher->app->main.runOnMainThread(true, [self, paths]() { eventDispatcher->filesDropped(paths, 0); });

	return true;
}

- (BOOL)receivePromisedFiles:(NSArray<NSFilePromiseReceiver *> *)promises {
	if (promises.count == 0) {
		return NO;
	}

	size_t numExpectedFiles = 0;
	for (NSFilePromiseReceiver *promise in promises) {
		numExpectedFiles += numFilesPromisedBy(promise);
	}

	auto batch									= std::make_shared<PromisedFileBatch>(numExpectedFiles);
	std::shared_ptr<EventDispatcher> dispatcher = eventDispatcher;

	auto deliver = [dispatcher](std::vector<ScopedUrlRef> paths) {
		if (paths.empty()) {
			return;
		}
		dispatcher->app->main.runOnMainThread(true,
											  [dispatcher, paths]() { dispatcher->filesDropped(paths, 0); });
	};

	BOOL receivingAnything = NO;
	for (NSFilePromiseReceiver *promise in promises) {
		NSURL *destination = makePromisedFilesDir();
		if (destination == nil) {
			deliver(batch->fileFinished(numFilesPromisedBy(promise)));
			continue;
		}
		receivingAnything = YES;
		[promise receivePromisedFilesAtDestination:destination
										   options:@{}
									operationQueue:promiseReceivingQueue()
											reader:^(NSURL *url, NSError *error) {
											  if (error != nil) {
												  Log::e() << "couldn't receive dropped file: "
														   << [[error localizedDescription] UTF8String];
											  } else {
												  batch->fileReceived(scopedReceivedFile(url));
											  }
											  deliver(batch->fileFinished(1));
											}];
	}
	return receivingAnything;
}
- (void)draggingEnded:(id<NSDraggingInfo>)sender {
	if (!dropped) {
		eventDispatcher->fileDragCancelled(0);
	}
}

/// ------------------------ native drag-out (NSDraggingSource)

- (BOOL)startFileDrag:(NSString *)path {
	if (lastLeftMouseEvent == nil) return NO;

	MZGLFilePromiseProvider *provider = [[[MZGLFilePromiseProvider alloc] initWithFileType:utiForFileAtPath(path)
																				  delegate:self] autorelease];
	provider.userInfo				  = path;

	NSDraggingItem *item = [[[NSDraggingItem alloc] initWithPasteboardWriter:provider] autorelease];
	NSImage *icon		 = [[NSWorkspace sharedWorkspace] iconForFile:path];

	const CGFloat iconSize = 64;
	NSPoint p			   = [self convertPoint:lastLeftMouseEvent.locationInWindow fromView:nil];
	[item setDraggingFrame:NSMakeRect(p.x - iconSize / 2, p.y - iconSize / 2, iconSize, iconSize) contents:icon];

	NSDraggingSession *session = [self beginDraggingSessionWithItems:@[ item ]
															   event:lastLeftMouseEvent
															  source:self];

	session.animatesToStartingPositionsOnCancelOrFail = YES;
	return YES;
}

- (NSDragOperation)draggingSession:(NSDraggingSession *)session
	sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
	// drag-out is one-way: dropping back inside the app cancels (the image
	// springs back) rather than triggering the app's own file-drop handling
	return context == NSDraggingContextOutsideApplication ? NSDragOperationCopy : NSDragOperationNone;
}

- (void)draggingSession:(NSDraggingSession *)session
		   endedAtPoint:(NSPoint)screenPoint
			  operation:(NSDragOperation)operation {
	// the OS swallowed the mouseUp while it owned the drag - synthesize a
	// touchUp so the layer system doesn't keep a stuck touch focused
	NSRect r = [self.window convertRectFromScreen:NSMakeRect(screenPoint.x, screenPoint.y, 0, 0)];
	auto p	 = [self pixelPointFromWindowPoint:r.origin];
	eventDispatcher->app->main.runOnMainThread(true, [self, p]() { eventDispatcher->touchUp(p.x, p.y, 0); });
}

/// ------------------------ NSFilePromiseProviderDelegate

- (NSString *)filePromiseProvider:(NSFilePromiseProvider *)filePromiseProvider
				  fileNameForType:(NSString *)fileType {
	return [(NSString *) filePromiseProvider.userInfo lastPathComponent];
}

- (void)filePromiseProvider:(NSFilePromiseProvider *)filePromiseProvider
		  writePromiseToURL:(NSURL *)url
		  completionHandler:(void (^)(NSError *errorOrNil))completionHandler {
	NSError *error = nil;
	[[NSFileManager defaultManager] copyItemAtPath:(NSString *) filePromiseProvider.userInfo
											toPath:url.path
											 error:&error];
	completionHandler(error);
}

/// ------------------------

- (BOOL)windowShouldClose:(NSWindow *)sender {
	return YES;
}

- (void)windowDidBecomeKey:(NSNotification *)notification {
	NSWindow *window = notification.object;
	Graphics &g		 = eventDispatcher->app->g;
	// Never change pixelScale on its own: g.width/g.height are in pixels at that
	// scale, and mouse events are converted with the window's backing scale. If
	// they disagree, recompute the whole size the way a resize does.
	if (g.pixelScale != (float) window.backingScaleFactor) {
		[super windowResized:notification];
	}
}

- (void)windowWillClose:(NSNotification *)notification {
	[[NSApplication sharedApplication] terminate:nil];
}
- (void)windowWillStartLiveResize:(NSNotification *)notification {
	[super disableDrawing];
}
// this helps with crashing when resizing, but you don't get nice resizing
- (void)windowDidEndLiveResize:(NSNotification *)notification {
	[super windowResized:notification];
	[super enableDrawing];
}
// the fullscreen transitions are not live resizes - pick up the new frame
// the same way once they've finished
- (void)windowDidEnterFullScreen:(NSNotification *)notification {
	[super windowResized:notification];
}
- (void)windowDidExitFullScreen:(NSNotification *)notification {
	[super windowResized:notification];
}
// a resize that isn't a drag (zoom, window managers, accessibility, setFrame:)
// never reaches windowDidEndLiveResize:, so without this the layout keeps the
// old size and clicks stop matching what's drawn
- (void)windowDidResize:(NSNotification *)notification {
	NSWindow *window = notification.object;
	if (window.inLiveResize) return;
	[super windowResized:notification];
}

@end

// declared in util.h - non-mac platforms get a stub in util.cpp
bool startNativeFileDrag(const std::string &filePath) {
	EventsView *view = currentDragSourceView;
	if (view == nil) return false;
	return [view startFileDrag:[NSString stringWithUTF8String:filePath.c_str()]] == YES;
}
