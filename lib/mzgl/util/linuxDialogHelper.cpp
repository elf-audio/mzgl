/**
 * linuxDialogHelper.cpp - main() of mzgl-dialog-helper
 *
 * Shows ONE GTK dialog and prints the outcome, for plug-ins, which can't start
 * GTK inside their host (see linuxUtil.cpp, which is also the only caller and
 * the other end of this protocol).
 *
 *   mzgl-dialog-helper save    <msg> <defaultFileName>
 *   mzgl-dialog-helper open    <msg> [extension...]
 *   mzgl-dialog-helper folder  <msg>
 *   mzgl-dialog-helper text    <title> <msg> <text>
 *   mzgl-dialog-helper alert   <title> <msg>
 *   mzgl-dialog-helper confirm <title> <msg>
 *   mzgl-dialog-helper buttons <title> <msg> <withCancel 0|1> <label>...
 *
 * stdout: the result code on the first line, then the result text (a path, or
 * the text typed) raw, up to end of file.
 */

#include "linuxGtkDialogs.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char **argv) {
	const std::vector<std::string> args(argv + 1, argv + argc);
	if (args.empty()) {
		fprintf(stderr, "mzgl-dialog-helper: shows a dialog for an mzgl plug-in, not meant to be run by hand\n");
		return 2;
	}
	const auto &type = args[0];
	const auto arg	 = [&args](size_t i) { return i < args.size() ? args[i] : std::string(); };

	if (!linuxGtkDialogs::init()) {
		fprintf(stderr, "mzgl-dialog-helper: gtk_init_check failed\n");
		return 1;
	}

	linuxGtkDialogs::Result result;
	if (type == "save") {
		result = linuxGtkDialogs::saveFile(arg(1), arg(2));
	} else if (type == "open") {
		result = linuxGtkDialogs::openFile(arg(1), {args.begin() + std::min<size_t>(2, args.size()), args.end()});
	} else if (type == "folder") {
		result = linuxGtkDialogs::chooseFolder(arg(1));
	} else if (type == "text") {
		result = linuxGtkDialogs::textbox(arg(1), arg(2), arg(3));
	} else if (type == "alert") {
		result = linuxGtkDialogs::alert(arg(1), arg(2));
	} else if (type == "confirm") {
		result = linuxGtkDialogs::confirm(arg(1), arg(2));
	} else if (type == "buttons") {
		result = linuxGtkDialogs::buttons(
			arg(1), arg(2), {args.begin() + std::min<size_t>(4, args.size()), args.end()}, arg(3) == "1");
	} else {
		fprintf(stderr, "mzgl-dialog-helper: unknown dialog '%s'\n", type.c_str());
		return 2;
	}

	printf("%d\n", result.code);
	fwrite(result.text.data(), 1, result.text.size(), stdout);
	fflush(stdout);
	return 0;
}
