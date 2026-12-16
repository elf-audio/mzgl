//
//  EventDispatcher.h
//  MZGL
//
//  Created by Marek Bereza on 24/01/2018.
//  Copyright © 2018 Marek Bereza. All rights reserved.
//

#pragma once
#include "WebViewApp.h"
#include "ScopedUrl.h"
#include "util.h"
#include "GraphicsAPI.h"
#include "TextInput.h"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

#if defined(__APPLE__)
#	include <mach/mach.h>
// Resident memory (phys_footprint) in MB, or -1 on failure. Apple-only.
static inline double mzPhysFootprintMB() {
	task_vm_info_data_t info;
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) {
		return -1.0;
	}
	return static_cast<double>(info.phys_footprint) / (1024.0 * 1024.0);
}
#endif

class EventDispatcher {
public:
	EventDispatcher(std::shared_ptr<App> app) { this->app = app; }

	virtual ~EventDispatcher() { printf("Bye bye event dispatcher\n"); }

	void androidDrawLoading() { app->androidDrawLoading(); }

	// KEYS
	void keyDown(int key) {
		if (app->root->_keyDown(key)) {
			return;
		}
		app->keyDown(key);
	}

	void keyUp(int key) {
		if (app->root->_keyUp(key)) {
			return;
		}
		app->keyUp(key);
	}

	// TEXT INPUT — routed to the currently-focused text field
	// (app->g.textInputReceiver), set via Graphics::showKeyboard().
	// setString: native buffer authoritative (iOS/Android). insert/backspace:
	// hardware-keyboard char events (mac/glfw). done: return/enter.
	void textInput(const std::string &utf8) {
		if (app->g.textInputReceiver) app->g.textInputReceiver->insertText(utf8);
	}
	void textBackspace() {
		if (app->g.textInputReceiver) app->g.textInputReceiver->deleteBackward();
	}
	void textSetString(const std::string &utf8) {
		if (app->g.textInputReceiver) app->g.textInputReceiver->setText(utf8);
	}
	void textDone() {
		if (app->g.textInputReceiver) app->g.textInputReceiver->onTextDone();
	}
	void textMoveCaret(TextInputReceiver::CaretMove move, bool selecting = false) {
		if (app->g.textInputReceiver == nullptr) return;
		if (selecting) app->g.textInputReceiver->moveCaretSelecting(move);
		else app->g.textInputReceiver->moveCaret(move);
	}
	void textEditCommand(TextInputReceiver::EditCommand command) {
		if (app->g.textInputReceiver) app->g.textInputReceiver->editCommand(command);
	}
	// A letter key with cmd/ctrl held while a text field is focused. Returns
	// true if it was one of the field's editing shortcuts.
	bool textShortcut(int letter) {
		if (app->g.textInputReceiver == nullptr) return false;
		using EditCommand = TextInputReceiver::EditCommand;
		switch (letter) {
			case 'a':
			case 'A': textEditCommand(EditCommand::SelectAll); return true;
			case 'c':
			case 'C': textEditCommand(EditCommand::Copy); return true;
			case 'x':
			case 'X': textEditCommand(EditCommand::Cut); return true;
			case 'v':
			case 'V': textEditCommand(EditCommand::Paste); return true;
			default: return false;
		}
	}
	void textDeleteForward() {
		if (app->g.textInputReceiver) app->g.textInputReceiver->deleteForward();
	}
	void textTab(bool backwards) {
		if (app->g.textInputReceiver) app->g.textInputReceiver->onTextTab(backwards);
	}
	// Arrow keys while a text field is focused: left/right move its caret, and
	// up/down go to the field too (onTextArrow) so they can't drive whatever list
	// sits behind it. Tab goes to the field as well, so a form can move focus.
	// Returns true if the key was consumed and must not be dispatched.
	bool textKeyDown(int key, bool shift = false) {
		if (app->g.textInputReceiver == nullptr) return false;
		switch (key) {
			case MZ_KEY_LEFT: textMoveCaret(TextInputReceiver::CaretMove::Left, shift); return true;
			case MZ_KEY_RIGHT: textMoveCaret(TextInputReceiver::CaretMove::Right, shift); return true;
			case MZ_KEY_UP: app->g.textInputReceiver->onTextArrow(false); return true;
			case MZ_KEY_DOWN: app->g.textInputReceiver->onTextArrow(true); return true;
			case MZ_KEY_TAB: textTab(false); return true;
			case MZ_KEY_SHIFT_TAB: textTab(true); return true;
			default: return false;
		}
	}

	void iosViewWillPause(bool pausing) { app->iosViewWillPause(pausing); }

	virtual bool canOpenFiles(const std::vector<std::string> &paths) { return app->canOpenFiles(paths); }

	//	virtual void fileDragBegin(float x, float y, int touchId, int numItems) {
	//		app->fileDragBegin(x, y, touchId, numItems);
	//	}

	virtual void fileDragUpdate(float x, float y, int touchId, int numItems) {
		app->fileDragUpdate(x, y, touchId, numItems);
	}

	void filesDropped(const std::vector<ScopedUrlRef> &paths, int touchId) { app->filesDropped(paths, touchId); }
	void fileDragExited(float x, float y, int id) { app->fileDragExited(x, y, id); }

	void fileDragCancelled(int touchId) { return app->fileDragCancelled(touchId); }

	bool openUrl(ScopedUrlRef url) { return app->openUrl(url); }

	// TOUCHES
	void touchOver(float x, float y) {
		mouse = glm::vec2(x, y);
		app->touchOver(x, y);
		app->root->_touchOver(x, y);
	}

	void touchDown(float x, float y, int id) {
		mouse			= glm::vec2(x, y);
		downTouches[id] = true;
		app->touchDown(x, y, id);
		app->root->_touchDown(x, y, id);
	}

	void touchMoved(float x, float y, int id) {
		mouse			= glm::vec2(x, y);
		downTouches[id] = true;
		app->touchMoved(x, y, id);
		app->root->_touchMoved(x, y, id);
	}

	void touchUp(float x, float y, int id) {
		mouse			= glm::vec2(x, y);
		downTouches[id] = false;
		app->touchUp(x, y, id);
		app->root->_touchUp(x, y, id);
	}

	void mouseScrolled(float x, float y, float dx, float dy) {
		app->mouseScrolled(x, y, dx, dy);
		app->root->_mouseScrolled(x, y, dx, dy);
	}

	void mouseZoomed(float x, float y, float zoom) {
		app->mouseZoomed(x, y, zoom);
		app->root->_mouseZoomed(x, y, zoom);
	}

	void didEnterBackground() { app->didEnterBackground(); }

	void willEnterForeground() { app->willEnterForeground(); }

	void memoryWarning() { app->memoryWarning(); }

	void exit() { app->exit(); }

	// EVENTS
	void resized() { app->resized(); }

	// LIFE-CYCLE
	void setup() {
		app->setup();
		hasCalledSetup = true;
	}

	bool hasSetup() { return hasCalledSetup; }

	void updateDeprecated() {
		app->updateDeprecated();
		app->g.runRegisteredUpdaters();
	}

	void draw() {
		app->draw();
		app->root->drawSelfAndChildren();
		app->drawAfterUI();
	}

	void androidOnPause() { app->androidOnPause(); }

	void androidOnResume() { app->androidOnResume(); }

	std::shared_ptr<App> app;
	glm::vec2 mouse;
	std::map<int, bool> downTouches;
	bool hasCalledSetup = false;

	void runFrame() {
		app->g.setupView();
		app->updateInternal();

		updateFrame();
	}

	void updateFrame() {
		updateDeprecated();

		auto s = getSeconds();

		app->g.frameDelta	 = s - app->g.currFrameTime;
		app->g.currFrameTime = s;
		app->g.frameNum++;

		if (perfEnabled) {
			auto _t0 = std::chrono::steady_clock::now();
			draw();
			auto _t1  = std::chrono::steady_clock::now();
			double ms = std::chrono::duration<double, std::milli>(_t1 - _t0).count();
			perfRecord(ms, s);
		} else {
			draw();
		}
	}

	// --- draw-call perf instrumentation (enabled with --perf-log) ---
	// Times just the draw() call (UI render command submission, excludes vsync/swap)
	// and prints a one-line summary once per second to stdout for offline parsing.
	bool perfEnabled		  = hasCommandLineFlag("--perf-log");
	bool perfStarted		  = false;
	double perfRunStart		  = 0.0;
	double perfWindowStart	  = 0.0;
	uint64_t perfFramesWindow = 0;
	double perfMsWindow		  = 0.0;
	double perfMinWindow	  = 1e30;
	double perfMaxWindow	  = 0.0;

	void perfRecord(double drawMs, double now) {
		if (!perfStarted) {
			perfStarted		= true;
			perfRunStart	= now;
			perfWindowStart = now;
			printf("[PERF] backend=%s draw-call timing started\n", app->g.getAPI().getBackendName().c_str());
			fflush(stdout);
		}
		perfFramesWindow++;
		perfMsWindow += drawMs;
		if (drawMs < perfMinWindow) perfMinWindow = drawMs;
		if (drawMs > perfMaxWindow) perfMaxWindow = drawMs;

		double winElapsed = now - perfWindowStart;
		if (winElapsed >= 1.0) {
			double avg	 = perfMsWindow / static_cast<double>(perfFramesWindow);
			double fps	 = static_cast<double>(perfFramesWindow) / winElapsed;
			double rssMB = -1.0;
#if defined(__APPLE__)
			rssMB = mzPhysFootprintMB();
#endif
			// draw_load_pct = fraction of one CPU core spent in draw() (avg_ms * fps / 10)
			printf("[PERF] t=%6.2f backend=%s fps=%5.1f frames=%llu "
				   "draw_avg_ms=%.4f draw_min_ms=%.4f draw_max_ms=%.4f draw_load_pct=%.2f rss_mb=%.1f\n",
				   now - perfRunStart,
				   app->g.getAPI().getBackendName().c_str(),
				   fps,
				   static_cast<unsigned long long>(perfFramesWindow),
				   avg,
				   perfMinWindow,
				   perfMaxWindow,
				   avg * fps / 10.0,
				   rssMB);
			fflush(stdout);
			perfFramesWindow = 0;
			perfMsWindow	 = 0.0;
			perfMinWindow	 = 1e30;
			perfMaxWindow	 = 0.0;
			perfWindowStart	 = now;
		}
	}

	virtual void receivedJSMessage(const std::string &key, const std::string &value) {
		std::dynamic_pointer_cast<WebViewApp>(app)->receivedJSMessage(key, value);
	}
};
