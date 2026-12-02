/**
 * linuxUtil.cpp
 *
 * Native dialogs on Linux. The dialogs themselves are GTK (linuxGtkDialogs.cpp);
 * this file decides WHERE they run:
 *
 *  - the standalone app owns its process and has already called gtk_init()
 *    (GLFWAppRunner, which then calls linuxDialogsUseInProcessGtk()), so it
 *    shows them directly.
 *
 *  - a plug-in must not. gtk_init() installs GTK's event handler on the GDK
 *    that the whole process shares (gdk_event_handler_set), replacing whatever
 *    the host had there. REAPER draws its UI through GDK without GTK, so from
 *    the first dialog on none of its windows got another event: menus, the
 *    transport and close buttons were dead until it was killed. A GTK2 host
 *    would fare worse. So a plug-in runs each dialog in mzgl-dialog-helper, a
 *    small executable shipped inside the plug-in bundle
 *    (mzgl_plugin_bundle_dialog_helper() in cmake/plugin/mzgl-plugin.cmake),
 *    and reads the outcome from its stdout.
 *
 * Either way these calls block until the dialog is gone - callers rely on the
 * callback having run by the time they return.
 */

#include "linuxUtil.h"
#include "linuxGtkDialogs.h"
#include "log.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <dlfcn.h>
#include <fcntl.h>
#include <glib.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

using namespace std;
using linuxGtkDialogs::Result;

namespace {
	atomic<bool> useInProcessGtk {false};

	constexpr auto helperName = "mzgl-dialog-helper";

	// Next to the module this code is linked into: <bundle>/Contents/<arch>-linux/
	// for a VST3, <name>.clap.res/ for a CLAP (a .clap is a lone file).
	string findHelper() {
		Dl_info info {};
		if (dladdr(reinterpret_cast<void *>(&findHelper), &info) == 0 || info.dli_fname == nullptr) {
			Log::e() << "linuxUtil: can't locate our own module";
			return {};
		}
		const string module = info.dli_fname;
		const auto slash	= module.find_last_of('/');
		const string dir	= slash == string::npos ? "." : module.substr(0, slash);
		for (const auto &path: {dir + "/" + helperName, module + ".res/" + helperName}) {
			if (access(path.c_str(), X_OK) == 0) return path;
		}
		Log::e() << "linuxUtil: no " << helperName << " next to " << module << " - dialogs unavailable";
		return {};
	}

	// Runs the helper and waits for it. While waiting, the default GLib main
	// context keeps being iterated: that is what a GLib based host (REAPER,
	// Ardour, anything Qt) is driven by, so its windows - and through its run
	// loop, ours - keep repainting instead of freezing behind the dialog. It is
	// also what gtk_dialog_run() did when these dialogs ran inside the host.
	Result runHelper(const vector<string> &args) {
		// that iterating means a click in our own window can ask for a second
		// dialog while the first is still up
		static bool running = false;
		if (running) {
			Log::e() << "linuxUtil: a dialog is already open, not showing '" << args[0] << "'";
			return {};
		}

		static const string helper = findHelper();
		if (helper.empty()) return {};

		int fds[2];
		if (pipe2(fds, O_CLOEXEC) != 0) {
			Log::e() << "linuxUtil: pipe failed: " << strerror(errno);
			return {};
		}

		vector<char *> argv;
		argv.push_back(const_cast<char *>(helper.c_str()));
		for (const auto &a: args)
			argv.push_back(const_cast<char *>(a.c_str()));
		argv.push_back(nullptr);

		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
		pid_t pid		= 0;
		const int error = posix_spawn(&pid, helper.c_str(), &actions, nullptr, argv.data(), environ);
		posix_spawn_file_actions_destroy(&actions);
		close(fds[1]);
		if (error != 0) {
			Log::e() << "linuxUtil: couldn't start " << helper << ": " << strerror(error);
			close(fds[0]);
			return {};
		}

		running = true;
		string output;
		for (;;) {
			pollfd p {fds[0], POLLIN, 0};
			const int ready = poll(&p, 1, 10);
			if (ready > 0) {
				char buf[4096];
				const auto n = read(fds[0], buf, sizeof(buf));
				if (n > 0) {
					output.append(buf, static_cast<size_t>(n));
				} else if (n == 0 || errno != EINTR) {
					break; // end of file: the helper is done (or died)
				}
			} else if (ready < 0 && errno != EINTR) {
				break;
			}
			for (int i = 0; i < 100 && g_main_context_iteration(nullptr, FALSE); i++)
				;
		}
		running = false;
		close(fds[0]);

		int status = 0;
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			Log::e() << "linuxUtil: " << helperName << " failed showing '" << args[0] << "'";
			return {};
		}

		Result result;
		const auto newline = output.find('\n');
		result.code		   = atoi(output.substr(0, newline).c_str());
		if (newline != string::npos) result.text = output.substr(newline + 1);
		return result;
	}

	vector<string> join(vector<string> a, const vector<string> &b) {
		a.insert(a.end(), b.begin(), b.end());
		return a;
	}

	Result buttons(const string &title, const string &msg, const vector<string> &labels, bool withCancel) {
		if (useInProcessGtk) return linuxGtkDialogs::buttons(title, msg, labels, withCancel);
		return runHelper(join({"buttons", title, msg, withCancel ? "1" : "0"}, labels));
	}
} // namespace

void linuxDialogsUseInProcessGtk() {
	useInProcessGtk = true;
}

void linuxSaveFileDialog(string msg, string defaultFileName, function<void(string, bool)> completionCallback) {
	const auto r = useInProcessGtk ? linuxGtkDialogs::saveFile(msg, defaultFileName)
								   : runHelper({"save", msg, defaultFileName});
	completionCallback(r.text, r.code == 1);
}

void linuxLoadFileDialog(string msg,
						 const vector<string> &allowedExtensions,
						 function<void(string, bool)> completionCallback) {
	const auto r = useInProcessGtk ? linuxGtkDialogs::openFile(msg, allowedExtensions)
								   : runHelper(join({"open", msg}, allowedExtensions));
	completionCallback(r.text, r.code == 1);
}

void linuxChooseFolderDialog(std::string msg, std::function<void(std::string, bool)> completionCallback) {
	const auto r = useInProcessGtk ? linuxGtkDialogs::chooseFolder(msg) : runHelper({"folder", msg});
	completionCallback(r.text, r.code == 1);
}

void linuxTextboxDialog(std::string title,
						std::string msg,
						std::string text,
						function<void(string, bool)> completionCallback) {
	const auto r =
		useInProcessGtk ? linuxGtkDialogs::textbox(title, msg, text) : runHelper({"text", title, msg, text});
	completionCallback(r.text, r.code == 1);
}

void linuxAlertDialog(string title, string msg) {
	if (useInProcessGtk) {
		linuxGtkDialogs::alert(title, msg);
	} else {
		runHelper({"alert", title, msg});
	}
}

void linuxConfirmDialog(std::string title,
						std::string msg,
						std::function<void()> okPressed,
						std::function<void()> cancelPressed) {
	const auto r = useInProcessGtk ? linuxGtkDialogs::confirm(title, msg) : runHelper({"confirm", title, msg});
	if (r.code == 1) {
		okPressed();
	} else {
		cancelPressed();
	}
}

void linuxTwoOptionCancelDialog(std::string title,
								std::string msg,
								std::string buttonOneText,
								std::function<void()> buttonOnePressed,
								std::string buttonTwoText,
								std::function<void()> buttonTwoPressed,
								std::function<void()> cancelPressed) {
	const auto r = buttons(title, msg, {buttonOneText, buttonTwoText}, true);
	if (r.code == 1) {
		buttonOnePressed();
	} else if (r.code == 2) {
		buttonTwoPressed();
	} else {
		cancelPressed();
	}
}

void linuxTwoOptionDialog(std::string title,
						  std::string msg,
						  std::string buttonOneText,
						  std::function<void()> buttonOnePressed,
						  std::string buttonTwoText,
						  std::function<void()> buttonTwoPressed) {
	const auto r = buttons(title, msg, {buttonOneText, buttonTwoText}, false);
	if (r.code == 1) {
		buttonOnePressed();
	} else if (r.code == 2) {
		buttonTwoPressed();
	}
}

void linuxThreeOptionCancelDialog(std::string title,
								  std::string msg,
								  std::string buttonOneText,
								  std::function<void()> buttonOnePressed,
								  std::string buttonTwoText,
								  std::function<void()> buttonTwoPressed,
								  std::string buttonThreeText,
								  std::function<void()> buttonThreePressed,
								  std::function<void()> cancelPressed) {
	const auto r = buttons(title, msg, {buttonOneText, buttonTwoText, buttonThreeText}, true);
	if (r.code == 1) {
		buttonOnePressed();
	} else if (r.code == 2) {
		buttonTwoPressed();
	} else if (r.code == 3) {
		buttonThreePressed();
	} else {
		cancelPressed();
	}
}
