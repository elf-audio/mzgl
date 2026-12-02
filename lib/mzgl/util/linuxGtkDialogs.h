/**
 * linuxGtkDialogs.h
 *
 * The GTK dialogs themselves, blocking, with plain results instead of callbacks.
 * Deliberately free of any other mzgl code: this file is compiled both into
 * libmzgl (the standalone app shows the dialogs in its own process) and into
 * mzgl-dialog-helper, the tiny executable a plug-in runs them in - see
 * linuxUtil.cpp for why a plug-in must never start GTK inside its host.
 */

#pragma once

#include <string>
#include <vector>

namespace linuxGtkDialogs {
	// code 0 is always "cancelled / closed / couldn't be shown"
	struct Result {
		int code = 0;
		std::string text;
	};

	// gtk_init_check(). Safe to call repeatedly; false if there's no display.
	bool init();

	// code 1 + the chosen path in text
	Result saveFile(const std::string &msg, const std::string &defaultFileName);
	Result openFile(const std::string &msg, const std::vector<std::string> &allowedExtensions);
	Result chooseFolder(const std::string &msg);

	// code 1 + the entered text if OK was pressed
	Result textbox(const std::string &title, const std::string &msg, const std::string &text);

	// code 1 once dismissed
	Result alert(const std::string &title, const std::string &msg);

	// code 1 for OK
	Result confirm(const std::string &title, const std::string &msg);

	// code is the 1-based index of the button pressed; with withCancel a "Cancel"
	// button is added after them, which (like closing the window) gives 0
	Result buttons(const std::string &title,
				   const std::string &msg,
				   const std::vector<std::string> &labels,
				   bool withCancel);
} // namespace linuxGtkDialogs
