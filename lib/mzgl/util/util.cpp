//
//  util.cpp
//  MZGL
//
//  Created by Marek Bereza on 15/01/2018.
//  Copyright © 2018 Marek Bereza. All rights reserved.
//

#include "util.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <thread>
#include <stdlib.h>
#include <stdio.h>
#include <optional>
#include <iomanip>
#include <algorithm>
#include <chrono>
#include <fstream>

#include <charconv>
#include <sstream>
#include <cerrno>
#include <clocale>
#include <cmath>
#include <type_traits>
#if defined(__APPLE__)
#	include <xlocale.h>
#endif

#include "mzgl_platform.h"
#include "log.h"
#include "filesystem.h"
#include "App.h"
#include "mainThread.h"

#ifdef __APPLE__
#	include <os/log.h>
#	include <TargetConditionals.h>
#	include <Foundation/Foundation.h>
#	include "util_apple.h"
#	if TARGET_OS_IOS
#		import <UIKit/UIKit.h>
#	else
#		include <Cocoa/Cocoa.h>
#	endif
#endif

#ifdef __ANDROID__
#	include "androidUtil.h"
#	include "koalaAndroidUtil.h"
#elif defined(__linux__)
#	include "linuxUtil.h"
#	include "util_linux.h"
#endif

#ifdef _WIN32
#	include "winUtil.h"
#	include "util_windows.h"
#	include <windows.h>
#	include <winuser.h>
#	include <commdlg.h>
#	include <direct.h>
#	define _WIN32_DCOM
#	include <shlobj.h>
#	include <shellapi.h>
#	include <tchar.h>
#	include <ShObjIdl_core.h>
#	include <locale>
#	include <codecvt>
#	include <locale>
#	include <sstream>
#	include <processthreadsapi.h>
#	include <io.h>
#	include <fcntl.h>
#	include <windows.h>
#	include <random>
#	include <climits>
#	include <sys/stat.h>
#else
#	include <pwd.h>
#	include <unistd.h>
#	include <fcntl.h>
#	include <sys/stat.h>
#endif

#include "pathUtil.h"

// std::from_chars<float> where the standard library has it (gcc 11+, msvc),
// otherwise strtof_l/strtod_l pinned to the "C" locale. Apple's libc++ does
// not define __cpp_lib_to_chars even on Xcode 26, and android's lacks
// floating-point from_chars, so every Apple/Android build takes the fallback.
// Both paths ignore the global C locale, unlike std::stof/strtod.
//
// Not an istringstream: libc++'s num_get rejects "nan"/"inf", and older
// versions (Xcode 16) also tokenise "7.25px" as a hex-float ('p' exponent)
// then fail, so the fallback disagreed with from_chars on inputs callers
// rely on.
template <typename T>
static bool tryParseNumberLocaleIndependent(const std::string &s, T &outValue) {
	const char *b = s.data();
	const char *e = s.data() + s.size();
	while (b < e && (*b == ' ' || *b == '\t' || *b == '\n' || *b == '\r')) {
		++b;
	}
	if (b < e && *b == '+') ++b; // from_chars rejects a leading '+', stof allowed it
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
	T value		= {};
	auto result = std::from_chars(b, e, value);
	if (result.ec != std::errc {} || result.ptr == b) return false;
	outValue = value;
	return true;
#else
	static const locale_t cLocale = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(nullptr));
	const std::string buf(b, e); // strto*_l wants a null terminator
	char *end = nullptr;
	errno	  = 0;
	T value	  = {};
	if constexpr (std::is_same_v<T, float>) {
		value = strtof_l(buf.c_str(), &end, cLocale);
	} else {
		value = strtod_l(buf.c_str(), &end, cLocale);
	}
	if (end == buf.c_str()) return false;
	// overflow -> fail like from_chars' result_out_of_range; underflow keeps the
	// (zero/denormal) value, which is what callers expect for tiny numbers.
	if (errno == ERANGE && std::isinf(value)) return false;
	outValue = value;
	return true;
#endif
}

bool tryParseFloat(const std::string &s, float &outValue) {
	return tryParseNumberLocaleIndependent(s, outValue);
}

float parseFloat(const std::string &s, float defaultValue) {
	float v = defaultValue;
	tryParseFloat(s, v);
	return v;
}

bool tryParseDouble(const std::string &s, double &outValue) {
	return tryParseNumberLocaleIndependent(s, outValue);
}

double parseDouble(const std::string &s, double defaultValue) {
	double v = defaultValue;
	tryParseDouble(s, v);
	return v;
}

void setThreadName(const std::string &name) {
#if defined(__APPLE__)
	pthread_setname_np(name.c_str());
#elif defined(_WIN32)
	const wchar_t *wName = reinterpret_cast<const wchar_t *>(name.data());
	HRESULT hr			 = SetThreadDescription(GetCurrentThread(), wName);
	if (FAILED(hr)) {
		Log::e() << "Error setting thread name: " << hr;
	}
#else
	pthread_setname_np(pthread_self(), name.c_str());
#endif
}

#ifndef _WIN32
#	ifdef __APPLE__
std::string getHomeDirectory() {
	return [NSHomeDirectory() UTF8String];
}
#	else

std::string getHomeDirectory() {
	const char *homeDir = getenv("HOME");

	if (!homeDir) {
		struct passwd *pwd = getpwuid(getuid());
		if (pwd) homeDir = pwd->pw_dir;
	}
	return homeDir;
}
#	endif
#endif
std::string utf8decomposedToPrecomposed(const std::string &str) {
#ifdef __APPLE__
	// Convert std::string to NSString
	NSString *decomposedNSString = [NSString stringWithUTF8String:str.c_str()];

	// Normalize the NSString to precomposed form
	NSString *precomposedNSString = [decomposedNSString precomposedStringWithCanonicalMapping];

	return [precomposedNSString UTF8String];

#else
	// no implementation yet
	return str;
#endif
}

std::string utf8precomposedToDecomposed(const std::string &str) {
#ifdef __APPLE__
	// Convert std::string to NSString
	NSString *precomposedNSString = [NSString stringWithUTF8String:str.c_str()];

	// Normalize the NSString to decomposed form
	NSString *decomposedNSString = [precomposedNSString decomposedStringWithCanonicalMapping];

	return [decomposedNSString UTF8String];

#else
	// no implementation yet
	return str;
#endif
}

void deleteOrTrash(const std::string &path) {
	if (!fs::exists(fs::path {path})) {
		return;
	}

	auto stdDeleteFn = [path]() {
		try {
			fs::remove_all(path);
		} catch (const fs::filesystem_error &e) {
			Log::e() << "Error deleting file: " << e.what();
		}
	};
#ifdef __APPLE__
	if ([[NSFileManager defaultManager] respondsToSelector:@selector(trashItemAtURL:resultingItemURL:error:)]) {
		NSError *error = nil;
		if (@available(iOS 11.0, *)) {
			BOOL success = [[NSFileManager defaultManager]
				  trashItemAtURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]]
				resultingItemURL:nil
						   error:&error];
			if (!success || error) {
				NSLog(@ "Error moving file to trash: %@", error);
				stdDeleteFn();
			}
		} else {
			stdDeleteFn();
		}
	} else {
		stdDeleteFn();
	}
#else
	stdDeleteFn();
#endif
}

bool copyDir(const fs::path &source, const fs::path &destination, std::string &errMsg) {
	try {
		// Check whether the function call is valid
		if (!fs::exists(source) || !fs::is_directory(source)) {
			errMsg = "Source directory " + source.string() + " does not exist or is not a directory.";
			return false;
		}

		if (fs::exists(destination)) {
			errMsg = "Destination directory " + destination.string() + " already exists.";
			return false;
		}

		// Create the destination directory
		if (!fs::create_directory(destination)) {
			errMsg = "Unable to create destination directory" + destination.string();
			return false;
		}
	} catch (fs::filesystem_error const &e) {
		errMsg = std::string(e.what());
		return false;
	}

	// Iterate through the source directory
	for (fs::directory_iterator file(source); file != fs::directory_iterator(); ++file) {
		try {
			fs::path current(file->path());
			if (fs::is_directory(current)) {
				// Found directory: Recursion
				if (!copyDir(current, destination / current.filename(), errMsg)) return false;

			} else {
				// Found file: Copy
				fs::copy_file(current, destination / current.filename());
			}
		} catch (fs::filesystem_error const &e) {
			errMsg = std::string(e.what());
			return false;
		}
	}
	return true;
}

bool copyDir(const std::string &source, const std::string &destination, std::string &errMsg) {
	return copyDir(fs::path(source), fs::path(destination), errMsg);
}

void sleepMillis(long ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void sleepMicros(long ms) {
	std::this_thread::sleep_for(std::chrono::microseconds(ms));
}

bool is_number(const std::string &s) {
	return !s.empty() && std::find_if(s.begin(), s.end(), [](char c) { return !std::isdigit(c); }) == s.end();
}

std::string uniquerizePath(const std::string &path) {
	fs::path p(path);
	std::string outPath = p.string();
	if (fs::exists(p)) {
		std::string filenameBase = p.stem().string();
		int lastSlash			 = (int) filenameBase.rfind("-");

		int startingIndex = 1;
		if (lastSlash != -1) {
			std::string ending = filenameBase.substr(lastSlash + 1);
			if (is_number(ending)) {
				filenameBase  = filenameBase.substr(0, lastSlash);
				startingIndex = stoi(ending) + 1;
			}
		}

		for (int i = startingIndex; i < 10000; i++) {
			auto filename = p.stem();
			auto pp		  = p.parent_path() / (filenameBase + "-" + std::to_string(i) + p.extension().string());

			if (!fs::exists(pp)) {
				outPath = pp.string();
				break;
			}
		}
		if (fs::exists(outPath)) {
			Log::e() << "ERROR: can't make unique file name, ran out of numbers!!";
		}
	}
	return outPath;
}

namespace Globals {
	std::string launchUrl = "";
	std::chrono::system_clock::time_point startTime;
	std::vector<std::string> commandLineArgs;
} // namespace Globals

void loadCommandLineArgs(int argc, const char *argv[]) {
	Globals::commandLineArgs.clear();
	for (int i = 0; i < argc; i++) {
		Globals::commandLineArgs.emplace_back(argv[i]);
	}
}

std::vector<std::string> getCommandLineArgs() {
	return Globals::commandLineArgs;
}

void addCommandLineFlag(const std::string &flag) {
	Globals::commandLineArgs.emplace_back(flag);
}

bool hasCommandLineFlag(const std::string &flag) {
#if MZGL_MAC || MZGL_WIN || MZGL_IOS || defined(DEBUG)
	auto args = getCommandLineArgs();
	return std::find_if(std::begin(args), std::end(args), [flag](auto &&arg) { return arg == flag; })
		   != std::end(args);
#else
	return false;
#endif
}

std::string convertToSettingString(const std::string &setting) {
	return setting + "=";
}

bool hasCommandLineSetting(const std::string &setting) {
	auto args = getCommandLineArgs();
	return std::find_if(
			   std::begin(args),
			   std::end(args),
			   [setting](auto &&arg) { return arg.find(convertToSettingString(setting)) != std::string::npos; })
		   != std::end(args);
}

std::string getCommandLineSetting(const std::string &setting, const std::string &defaultValue) {
	auto args = getCommandLineArgs();
	auto iter = std::find_if(std::begin(args), std::end(args), [setting](auto &&arg) {
		return arg.find(convertToSettingString(setting)) != std::string::npos;
	});

	if (iter == std::end(args)) {
		return defaultValue;
	}

	auto arg = *iter;
	arg.erase(0, convertToSettingString(setting).length());
	return arg;
}

int getCommandLineSetting(const std::string &setting, int defaultValue) {
	auto str = getCommandLineSetting(setting, std::to_string(defaultValue));
	try {
		return std::stoi(str);
	} catch (const std::exception &) {
		Log::e() << "Invalid integer value '" << str << "' for command line setting '" << setting
				 << "', using default " << defaultValue;
		return defaultValue;
	}
}

float getSeconds() {
	auto end									  = std::chrono::system_clock::now();
	std::chrono::duration<double> elapsed_seconds = end - Globals::startTime;
	return elapsed_seconds.count();
}

#ifdef __APPLE__
#	if !TARGET_OS_IOS
#		include "MacAppDelegate.h"
#		include "EventsView.h"
#	endif
#endif
#include "EventDispatcher.h"
void setWindowSize(int w, int h) {
#ifdef __APPLE__
#	if TARGET_OS_IOS
	// do nothing. iPhones have fixed window size
#	else
	// mainWindow is nil while the app is inactive (e.g. driven by the test
	// server on an unattended Mac) - fall back to the key window, then any window.
	NSWindow *win = [NSApp mainWindow];
	if (win == nil) win = [NSApp keyWindow];
	if (win == nil) win = [[NSApp windows] firstObject];
	if (win == nil) return;
	NSRect frame   = win.frame;
	NSSize newSize = CGSizeMake(w, h);

	frame.origin.y -= frame.size.height;
	frame.origin.y += newSize.height;
	frame.size = newSize;
	dispatch_async(dispatch_get_main_queue(), ^(void) {
	  [win setFrame:frame display:YES animate:NO];
	  EventsView *delegate = (EventsView *) win.delegate;
	  if (delegate == nullptr) {
		  return;
	  }
	  auto dispatcher			= [delegate getEventDispatcher];
	  dispatcher->app->g.width	= w;
	  dispatcher->app->g.height = h;
	  dispatcher->resized();

	  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (USEC_PER_SEC)), dispatch_get_main_queue(), ^{
		EventsView *view = (EventsView *) win.delegate;
		[view windowResized:[[NSNotification alloc] initWithName:@ "" object:win userInfo:nil]];
		[win display];
		[win center];
	  });
	});

#	endif
#endif
}

// the GLFW (Windows / Linux / web) implementations live in app/glfw/GLFWAppRunner.cpp
#if defined(__APPLE__) && !TARGET_OS_IOS
bool isWindowFullscreen(void *windowHandle) {
	NSWindow *win = (__bridge NSWindow *) windowHandle;
	return win != nil && (win.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

void setWindowFullscreen(void *windowHandle, bool fullscreen) {
	NSWindow *win = (__bridge NSWindow *) windowHandle;
	if (win == nil || isWindowFullscreen(windowHandle) == fullscreen) return;
	// not synchronously: this is called from inside the app's setup()/draw,
	// and the transition re-enters the window delegate (windowResized:)
	dispatch_async(dispatch_get_main_queue(), ^(void) {
	  if (isWindowFullscreen((__bridge void *) win) != fullscreen) [win toggleFullScreen:nil];
	});
}
#elif defined(__APPLE__) || defined(__ANDROID__)
bool isWindowFullscreen(void *) {
	return false;
}
void setWindowFullscreen(void *, bool) {
}
#endif

// the mac implementation lives in EventsView.mm, the Windows one in
// app/glfw/DesktopWindowFileDragHandler_Windows.cpp
#if (!defined(__APPLE__) || TARGET_OS_IOS) && !defined(_WIN32)
bool startNativeFileDrag(const std::string &) {
	return false;
}
#endif
#if !defined(_WIN32)
bool startNativeFileDrag(std::function<std::string()> renderFile) {
	const auto path = renderFile ? renderFile() : std::string {};
	return !path.empty() && startNativeFileDrag(path);
}
#endif

std::string tempDir() {
#if defined(__APPLE__) // && TARGET_OS_IOS
	std::string _p;
	if (@available(macOS 10.12, *)) {
		NSURL *url = [[NSFileManager defaultManager] temporaryDirectory];
		_p		   = [[url path] UTF8String];
	} else {
		// Fallback on earlier versions
		_p = [NSTemporaryDirectory() UTF8String];
	}

#elif defined(__ANDROID__)
	std::string _p = getAndroidTempDir();
#else
	std::string _p = fs::temp_directory_path().string();
#endif
	return _p;
}

bool isOverridingDataPath	 = false;
std::string dataPathOverride = "";

void setDataPath(const std::string &path) {
	isOverridingDataPath = true;
	dataPathOverride	 = path;
}

#if defined(MZGL_PLUGIN_VST)
#	ifdef _WIN32
static fs::path getVSTBundlePath() {
	auto path			  = getDLLPath();
	const auto parentPath = std::string {".."};
	return fs::canonical(path / parentPath / parentPath / parentPath);
}
#	elif defined(__APPLE__)
#		include <dlfcn.h>
static fs::path getVSTBundlePath() {
	Dl_info info;
	if (dladdr((void *) &getVSTBundlePath, &info) && info.dli_fname) {
		// Binary is at .vst3/Contents/MacOS/PluginName — go up 3 levels
		return fs::path(info.dli_fname).parent_path().parent_path().parent_path();
	}
	return {};
}
#	elif defined(__linux__)
#		include <dlfcn.h>
static fs::path getVSTBundlePath() {
	Dl_info info;
	if (dladdr((void *) &getVSTBundlePath, &info) && info.dli_fname) {
		// Binary is at .vst3/Contents/<arch>-linux/PluginName.so — go up 3 levels
		return fs::path(info.dli_fname).parent_path().parent_path().parent_path();
	}
	return {};
}
#	endif
#endif

#if defined(__linux__) && !defined(__ANDROID__)
// Same reasoning as windowsExeDataRoot() below: "../data/" off the process CWD
// only works when the binary sits directly inside <install>/bin. The CMake build
// puts it in build/<platform>/bin, several levels below the data folder, so every
// asset load failed and it ended up segfaulting deep inside SVG parsing. Resolve
// the folder once relative to the executable instead, walking up until a data/
// turns up, so it also survives any later CWD change from a file dialog.
static const std::string &linuxExeDataRoot() {
	static const std::string root = [] {
		std::error_code ec;
		const auto exe = fs::read_symlink("/proc/self/exe", ec);
		if (!ec) {
			auto dir = exe.parent_path();
			// <install>/bin/Koala finds <install>/data one step up,
			// build/<platform>/bin/Koala finds <repo>/data four steps up.
			for (int i = 0; i < 6 && !dir.empty(); i++) {
				const auto candidate = dir / "data";
				if (fs::is_directory(candidate, ec)) return candidate.string();
				if (!dir.has_relative_path()) break;
				dir = dir.parent_path();
			}
		}
		return std::string("../data");
	}();
	return root;
}
#endif

// TODO: we would have an option for mac to load from its bundle rather than the dataPath (i.e. mac and iOS use same code)

#if defined(_WIN32) && !defined(MZGL_PLUGIN_VST)
// Cache the data folder resolved relative to Koala.exe so it survives any CWD
// change (file dialogs without OFN_NOCHANGEDIR / FOS_NOCHANGEDIR, launches from
// shortcuts without "Start in" set, etc.). Previously this used "../data/" off
// the process CWD and crashed deep inside SVG loading when CWD wasn't bin\.
static const std::string &windowsExeDataRoot() {
	static const std::string root = [] {
		wchar_t buf[MAX_PATH];
		DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
		if (n == 0 || n >= MAX_PATH) {
			return std::string("../data");
		}
		try {
			fs::path exe(buf);
			// bin\Koala.exe -> bin\..\data == <install>\data
			fs::path data = exe.parent_path().parent_path() / "data";
			return data.string();
		} catch (...) {
			return std::string("../data");
		}
	}();
	return root;
}
#endif

std::string dataPath(const std::string &path, const std::string &appBundleId) {
	// it's an absolute path, don't do anything to it ("C:\..." on Windows too -
	// callers sometimes hand back a path dataPath() already resolved)
	if (!path.empty() && (path[0] == '/' || std::filesystem::path(path).is_absolute())) return path;

	if (isOverridingDataPath) return dataPathOverride + "/" + path;

#if defined(MZGL_PLUGIN_VST)
	const auto bundlePath {getVSTBundlePath()};
	const auto dataPath {bundlePath / "Contents" / "Resources" / "data"};
	return (dataPath / path).string();
#endif

#if defined(__APPLE__)

	if (appBundleId.empty()) {
		// Resolved once. Normally the bundle's own data/ folder, but an app
		// extension (.appex) that doesn't ship its own data/ uses its host
		// app's copy instead - the appex lives inside the app bundle
		// (<app>/PlugIns/<name>.appex), which the extension process can read.
		// This lets an AUv3 share the app's data/ rather than bundling a
		// duplicate.
		static const std::string dataRoot = [] {
			NSBundle *bundle   = [NSBundle mainBundle];
			const fs::path own = fs::path {[[bundle resourcePath] UTF8String]} / "data";
			if (![[bundle bundlePath] hasSuffix:@".appex"] || fs::exists(own)) {
				return own.string();
			}
			// <app>/PlugIns/<name>.appex -> <app> on iOS, <app>/Contents on mac
			const fs::path appRoot = fs::path {[[bundle bundlePath] UTF8String]}.parent_path().parent_path();
			for (const auto &candidate: {appRoot / "data", appRoot / "Resources" / "data"}) {
				if (fs::exists(candidate)) {
					return candidate.string();
				}
			}
			Log::e() << "dataPath(): appex has no data/ and none found in host app bundle";
			return own.string();
		}();
		return dataRoot + "/" + path;
	} else {
		Log::e() << "Going for bundle" << appBundleId;
		NSBundle *pBundle = [NSBundle
			bundleWithIdentifier:[NSString stringWithCString:appBundleId.c_str() encoding:NSUTF8StringEncoding]];
		if (pBundle == nil) {
			return path;
		} else {
			std::string returnPath = std::string([[pBundle resourcePath] UTF8String]) + "/data/" + path;
			Log::e() << "final path: " << returnPath;

			return returnPath;
		}
	}
#elif defined(_WIN32)
	return windowsExeDataRoot() + "/" + path;
#elif defined(__linux__) && !defined(__ANDROID__)
	return linuxExeDataRoot() + "/" + path;
#else
	return "../data/" + path;
#endif
}

//#ifdef UNIT_TEST
bool isOverridingDocsPath	 = false;
std::string docsPathOverride = "";

void setDocsPath(const std::string &path) {
	isOverridingDocsPath = true;
	docsPathOverride	 = path;
}

bool isDocsPathOverridden() {
	return isOverridingDocsPath;
}
//#endif

std::optional<int64_t> getAvailableMemory() {
#if defined(__APPLE__)
	return appleGetAvailableMemory();
#elif defined(__ANDROID__)
	return androidGetAvailableMemory();
#elif defined(_WIN32)
	return windowsGetAvailableMemory();
#elif defined(__linux__)
	return linuxGetAvailableMemory();
#else
	static bool alreadyWarnedAboutGetAvailableMemory = false;
	if (!alreadyWarnedAboutGetAvailableMemory) {
		alreadyWarnedAboutGetAvailableMemory = true;
		Log::e() << "Warning - getAvailableMemory() doesn't work on this OS";
	}
	return std::nullopt;
#endif
}

namespace {
	constexpr auto timestampFormat = "%Y-%m-%d %H:%M:%S";
	constexpr auto utcSuffix	   = " UTC";

	enum class TimeZone { Local, UTC };

	// the one place a time is turned into text
	std::string formatTime(std::time_t time, const char *format, TimeZone zone) {
		std::tm parts {};
#ifdef _WIN32
		if (zone == TimeZone::UTC) gmtime_s(&parts, &time);
		else localtime_s(&parts, &time);
#else
		if (zone == TimeZone::UTC) gmtime_r(&time, &parts);
		else localtime_r(&time, &parts);
#endif
		std::ostringstream oss;
		oss << std::put_time(&parts, format);
		return oss.str();
	}
} // namespace

std::string timestampString(std::time_t time) {
	return formatTime(time, timestampFormat, TimeZone::UTC) + utcSuffix;
}

std::string timestampString() {
	return timestampString(std::time(nullptr));
}

std::time_t timeFromTimestampString(const std::string &timestamp) {
	std::tm parts {};
	std::istringstream in(timestamp);
	in >> std::get_time(&parts, timestampFormat);
	if (in.fail()) return 0;

	const bool isUtc =
		timestamp.size() >= std::strlen(utcSuffix)
		&& timestamp.compare(timestamp.size() - std::strlen(utcSuffix), std::string::npos, utcSuffix) == 0;
	if (isUtc) {
#ifdef _WIN32
		return _mkgmtime(&parts);
#else
		return timegm(&parts);
#endif
	}
	// an old one, written in local time. Let mktime work out whether daylight
	// saving applied: told it didn't (0), a summer time comes back an hour late.
	parts.tm_isdst = -1;
	return std::mktime(&parts);
}

std::string filenameTimestampString() {
	return formatTime(std::time(nullptr), "%Y-%m-%d--%H.%M.%S", TimeZone::UTC);
}

std::string friendlyTimeString(std::time_t time) {
	return formatTime(time, "%d %b %Y %H:%M", TimeZone::Local);
}

fs::path findNewestSubdirectory(const fs::path &parentPath) {
	fs::path newestSubdirectory;
	std::optional<fs::file_time_type> newestTime;

	for (const auto &entry: fs::directory_iterator(parentPath)) {
		if (entry.is_directory()) {
			auto lastModified = fs::last_write_time(entry);
			if (!newestTime.has_value() || lastModified > *newestTime) {
				newestTime		   = lastModified;
				newestSubdirectory = entry.path();
			}
		}
	}

	return newestSubdirectory;
}

// Every --reset-documents-directory launch makes a fresh timestamped documents
// dir and nothing else ever deletes them. On desktop the OS purges its temp dir,
// but an iOS Simulator app container's tmp lives forever, so a CI machine's
// simulator collected ~100GB of them in three weeks. Only day-old dirs go, so
// another test instance that is running right now keeps its documents.
static void removeStaleTestDocumentsDirectories(const fs::path &testDir) {
	std::error_code ec;
	const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);

	for (fs::directory_iterator it(testDir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code entryError;
		if (!it->is_directory(entryError) || entryError) continue;

		auto lastModified = fs::last_write_time(it->path(), entryError);
		if (entryError || lastModified > cutoff) continue;

		fs::remove_all(it->path(), entryError);
	}
}

void updateDocumentsDirectory() {
	fs::path testDir	  = fs::temp_directory_path() / "koala" / "unit-tests";
	fs::path documentsDir = testDir;

	if (hasCommandLineFlag("--reset-documents-directory")) {
		removeStaleTestDocumentsDirectories(testDir);
		documentsDir = testDir / filenameTimestampString();
		if (fs::exists(documentsDir)) {
			fs::remove_all(documentsDir);
		}
		fs::create_directories(documentsDir);
	} else if (hasCommandLineFlag("--use-last-documents-directory")) {
		documentsDir = findNewestSubdirectory(testDir);
	}

	Log::d() << "[TESTS]: Documents path: " << documentsDir.string().c_str();
	setDocsPath(documentsDir.string());

	if (!fs::exists(documentsDir / "settings")) {
		Log::d() << "[TESTS]: Documents path, making settings:  " << (documentsDir / "settings").string().c_str();
		fs::create_directories(documentsDir / "settings");
	}
}

void checkForDocumentsDirectoryUpdate() {
	static bool hasUpdated = false;
	if (hasUpdated) {
		return;
	}

	hasUpdated = true;

	if (!hasCommandLineFlag("--use-test-documents-directory")) {
		return;
	}

	updateDocumentsDirectory();
}

std::string docsPath(const std::string &path) {
	checkForDocumentsDirectoryUpdate();
	if (isOverridingDocsPath) {
		return docsPathOverride + "/" + path;
	}

#ifdef __APPLE__
	NSURL *url = [[[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask]
		lastObject];
	std::string _path = [[url path] UTF8String];
	return _path + "/" + path;
#elif defined(__ANDROID__)
	return getAndroidExternalDataPath() + "/" + path;
#elif defined(_WIN32)

	// ~\Documents\Koala Sampler - the user's real Documents folder (FOLDERID_Documents,
	// OneDrive-redirected if they've set that up), same convention Ableton uses.
	// NOT FOLDERID_AppDataDocuments: that was an accidental swap for CSIDL_PERSONAL
	// in the 2023 UTF-8 paths change and lands in the hidden %LOCALAPPDATA%\Documents.
	// Koala normally overrides this via setDocsPath() (KoalaWinDocs.cpp, which also
	// migrates the old folder), so this is only the fallback if that never ran.
	// Resolved once: this used to call SHGetKnownFolderPath + create_directories
	// on every docsPath() call.
	static const std::string base = []() -> std::string {
		PWSTR documentsDir = nullptr;
		HRESULT result =
			SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE | KF_FLAG_INIT, nullptr, &documentsDir);
		std::string ret;
		if (SUCCEEDED(result) && documentsDir != nullptr) {
			// winfs::path::string() is UTF-8 (u8string), so non-ASCII user names survive.
			const fs::path root = fs::path {std::filesystem::path {documentsDir}} / "Koala Sampler";
			ret					= root.string();
			std::error_code ec;
			fs::create_directories(root, ec);
			if (ec) Log::e() << "docsPath: couldn't create " << ret << ": " << ec.message();
		} else {
			Log::e() << "docsPath: SHGetKnownFolderPath(FOLDERID_Documents) failed, hr=" << (long) result;
		}
		if (documentsDir != nullptr) CoTaskMemFree(documentsDir);
		return ret;
	}();

	if (base.empty()) return "";
	return base + "\\" + path;

#elif defined(__linux__)
	std::string docsPath = "../Documents/Koala";
	fs::create_directories(docsPath);

	return docsPath + "/" + path;
#else
	Log::e() << "docsPath not implemented";
	return "";
#endif
}

std::string getAppId() {
#ifdef __APPLE__
	return [[[NSBundle mainBundle] bundleIdentifier] UTF8String];
#else
	Log::e() << "getAppId() does not work on this platform yet. Implement it in utils.cpp!";
	return "";
#endif
}

std::string appSupportPath(const std::string &path) {
#ifdef __APPLE__
#	if !TARGET_OS_IOS
	NSURL *url		  = [[[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory
																inDomains:NSUserDomainMask] lastObject];
	std::string _path = [[url path] UTF8String];
	_path += "/" + getAppId();

	fs::create_directories(_path);

	return _path + "/" + path;
#	else
	Log::e() << "appSupportPath() not available on iOS";
	return "";
#	endif
#else
	Log::e() << "appSupportPath() not available on non-apple platforms";
	return "";
#endif
}

std::string getOSVersion() {
#ifdef __APPLE__
#	if TARGET_OS_IOS
	return [[[UIDevice currentDevice] systemVersion] UTF8String];
#	else
	NSProcessInfo *pInfo = [NSProcessInfo processInfo];
	NSString *version	 = [pInfo operatingSystemVersionString];
	return [version UTF8String];
#	endif
#elif defined(__ANDROID__)
	return androidGetOSVersion();
#else
	return "not implemented";
#endif
}

std::string getPlatformName() {
#ifdef __APPLE__
#	if TARGET_OS_IOS
	return "iOS";
#	else
	return "macOS";
#	endif
#elif defined(__ANDROID__)
	return "Android";
#elif defined(_WIN32)
	return "Windows";
#elif defined(__RPI)
	return "Raspberry Pi";
#elif defined(__linux__)
	return "Linux";
#else
	return "Unknown";
#endif
}
uint64_t getStorageRemainingInBytes() {
#ifdef __APPLE__
	@autoreleasepool {
		NSURL *fileURL = [[[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
																 inDomains:NSUserDomainMask] lastObject];

		NSError *error = nil;

		if (@available(macOS 10.13, iOS 11, *)) {
			// on mac, the NSURLVolumeAvailableCapacityForImportantUsageKey is more accurate
			// but it spits out loads of garbage to the console, so for now just using
			// the less accurate version so I can read logs.
#	if TARGET_OS_IOS
			auto flag = NSURLVolumeAvailableCapacityForImportantUsageKey;
#	else
			auto flag = NSURLVolumeAvailableCapacityKey;
#	endif
			NSDictionary *results = [fileURL resourceValuesForKeys:@[ flag ] error:&error];

			if (!results) {
				NSLog(@ "Error retrieving resource keys: %@\n%@", [error localizedDescription], [error userInfo]);

				return 1000000000;
				//		abort();
			}

			NSNumber *n = results[flag];

			return n.longLongValue;
		} else {
			// Fallback on earlier versions
			Log::e() << "There's somethign wrong in getStorageRemainingInBytes()";
			return 1024 * 1024 * 1024;
		}
	}

#elif defined(__ANDROID__)
	return androidGetStorageRemainingInBytes();
//#elif defined(_WIN32)
#else
	// this might actually be pretty good for all platforms, but need to test
	try {
		auto si = fs::space(".");
		return si.available;
	} catch (fs::filesystem_error const &e) {
		Log::e() << "Error in getStorageRemainingInBytes() - " << e.what();
		return 1024 * 1024 * 1024;
	}
#endif
}

// on iOS/mac this'll give the launched url
std::string getLaunchUrl() {
	return Globals::launchUrl;
}

void setLaunchUrl(const std::string &url) {
	Globals::launchUrl = url;
}
std::string execute(std::string cmd, int *outExitCode) {
#ifdef __APPLE__
	//	printf("Executing %s\n", cmd.c_str());
	cmd += " 2>&1";
	FILE *pipe = popen(cmd.c_str(), "r");
	if (!pipe) return "ERROR";
	char buffer[128];
	std::string result = "";
	while (!feof(pipe)) {
		if (fgets(buffer, 128, pipe) != NULL) result += buffer;
	}

	int exitCode = pclose(pipe);
	if (outExitCode != nullptr) {
		*outExitCode = WEXITSTATUS(exitCode);
	}
	//	printf("%s\n", result.c_str());
	return result;
#else
	return "Error - can't do this";
#endif
}
void initMZGL(std::shared_ptr<App> app) {
	if (!app->isHeadless()) {
		app->g.init();
	}
	Globals::startTime	 = std::chrono::system_clock::now();
	app->g.frameDelta	 = 1.f / 60.f;
	app->g.currFrameTime = 0.f;
	app->main.setMainThreadId();
}

#if TARGET_OS_IOS
#	include <UIKit/UIKit.h>
//#	import <WebKit/WebKit.h>
#endif

void launchUrl(const std::string &url) {
#if MZGL_IOS

	NSURL *nsUrl = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];

	if ([[UIApplication sharedApplication] canOpenURL:nsUrl]) {
		[[UIApplication sharedApplication] openURL:nsUrl options:@{} completionHandler:nil];
	}
#elif MZGL_MAC
	NSString *urlStr = [NSString stringWithUTF8String:url.c_str()];
	[[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:urlStr]];
#elif MZGL_ANDROID
	androidLaunchUrl(url);
#elif defined(_WIN32)
	ShellExecuteW(nullptr, L"open", n2w(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__linux__)
	std::string quoted = "'";
	for (char c: url) {
		if (c == '\'') quoted += "'\\''";
		else quoted += c;
	}
	quoted += "'";
	(void) std::system(("xdg-open " + quoted + " >/dev/null 2>&1 &").c_str());
#else
	Log::e() << "Launch url not implemented";
#endif
}

std::string getAppVersionString() {
	std::string version;
#ifdef __APPLE__
	NSString *str = [[NSBundle mainBundle] objectForInfoDictionaryKey:@ "CFBundleShortVersionString"];
	if (str == nil) {
		return "not available";
	}
	std::string v = std::string([str UTF8String]);

	NSString *ver = [[NSBundle mainBundle] objectForInfoDictionaryKey:@ "CFBundleVersion"];
	if (ver != nil) {
		v += " (" + std::string([ver UTF8String]) + ")";
	}

	version = v;
#elif defined(__ANDROID__)
	version = androidGetAppVersionString();
#else
	version = "No version available";

#endif

#ifdef DEBUG
	version += " DEBUG";
#endif
#ifdef EXPERIMENTAL
	version += " EXPERIMENTAL";
#endif
	return version;
}

#if defined(__APPLE__) && !TARGET_OS_IOS
// ofSystemUtils.cpp is configured to build as
// objective-c++ so as able to use Cocoa dialog panels
// This is done with this compiler flag
//		-x objective-c++
// http://www.yakyak.org/viewtopic.php?p=1475838&sid=1e9dcb5c9fd652a6695ac00c5e957822#p1475838

#	include <Cocoa/Cocoa.h>
#	include <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#endif

void saveFileDialog(const std::string &msg,
					const std::string &defaultFileName,
					const std::vector<std::string> &allowedExtensions,
					std::function<void(std::string, bool)> completionCallback) {
#ifdef AUTO_TEST
	completionCallback(defaultFileName, randi(2) == 0);
	return;
#endif
#ifdef __APPLE__
#	if !TARGET_OS_IOS
	const auto msgCopy				 = msg;
	const auto defaultFileNameCopy	 = defaultFileName;
	const auto allowedExtensionsCopy = allowedExtensions;
	dispatch_async(dispatch_get_main_queue(), ^{
	  // do work here
	  NSModalResponse buttonClicked = -1;
	  std::string filePath;
	  @autoreleasepool {
		  NSSavePanel *saveDialog = [NSSavePanel savePanel];
		  [saveDialog setMessage:[NSString stringWithUTF8String:msgCopy.c_str()]];
		  [saveDialog setNameFieldStringValue:[NSString stringWithUTF8String:defaultFileNameCopy.c_str()]];

		  if (@available(macOS 11.0, *)) {
			  NSMutableArray<UTType *> *exts = [[NSMutableArray alloc] init];
			  for (const auto &ext: allowedExtensionsCopy) {
				  NSString *nsExt = [NSString stringWithUTF8String:ext.substr(1).c_str()];

				  if (UTType *type = [UTType typeWithFilenameExtension:nsExt]) {
					  [exts addObject:type];
				  }
			  }
			  [saveDialog setAllowedContentTypes:exts];
		  }

		  buttonClicked = [saveDialog runModal];

		  if ([[[saveDialog URL] path] compare:[[saveDialog directoryURL] path]] == NSOrderedSame) {
			  completionCallback("", false);
			  Log::e() << "No filename given, abort! abort!";
			  return;
		  }
		  if (buttonClicked == NSModalResponseOK) {
			  filePath = std::string([[[saveDialog URL] path] UTF8String]);
		  }
	  }
	  completionCallback(filePath, buttonClicked == NSModalResponseOK);
	});
#	endif
#elif defined(_WIN32)
	std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> converter;
	std::wstring wide = converter.from_bytes(defaultFileName);

	size_t extPos		  = defaultFileName.rfind('.');
	std::string extension = (extPos != std::string::npos) ? defaultFileName.substr(extPos + 1) : "";

	wchar_t fileName[MAX_PATH] = L"";
	wcsncpy(fileName, wide.c_str(), MAX_PATH - 1);
	fileName[MAX_PATH - 1] = 0; // null terminate, in case of long string

	OPENFILENAMEW ofn;
	memset(&ofn, 0, sizeof(OPENFILENAME));
	ofn.lStructSize = sizeof(OPENFILENAME);
#	if defined(MZGL_SOKOL) || defined(MZGL_D3D11)
	HWND hwnd = GetActiveWindow();
#	else
	HWND hwnd = WindowFromDC(wglGetCurrentDC());
#	endif
	ofn.hwndOwner	  = hwnd;
	ofn.hInstance	  = GetModuleHandle(0);
	ofn.nMaxFileTitle = 31;
	ofn.lpstrFile	  = fileName;
	ofn.nMaxFile	  = MAX_PATH;

	// lpstrFilter is a list of "description\0pattern\0" pairs ending in a
	// double NUL. Build it with explicit NULs - appending L"...\0..." literals
	// to a std::wstring stops at the first NUL and silently drops the rest,
	// which left Windows with one garbled entry and an empty pattern.
	std::wstring filter;
	auto appendFilter = [&filter](const std::wstring &description, const std::wstring &pattern) {
		filter += description;
		filter.push_back(L'\0');
		filter += pattern;
		filter.push_back(L'\0');
	};

	// Callers pass extensions with the leading dot (".koala"); lpstrDefExt
	// wants it without, as Windows adds its own dot when appending it.
	std::wstring defaultExtension;
	for (const auto &extension: allowedExtensions) {
		if (extension.empty()) continue;
		std::wstring wideExtension = converter.from_bytes(extension);
		if (wideExtension.front() != L'.') {
			wideExtension.insert(wideExtension.begin(), L'.');
		}
		appendFilter(wideExtension + L" Files (*" + wideExtension + L")", L"*" + wideExtension);
		if (defaultExtension.empty()) {
			defaultExtension = wideExtension.substr(1);
		}
	}
	appendFilter(L"All Files (*.*)", L"*.*");
	filter.push_back(L'\0');

	ofn.lpstrFilter = filter.c_str();
	ofn.lpstrDefExt = defaultExtension.empty() ? nullptr : defaultExtension.c_str();
	// OFN_NOCHANGEDIR: without this, the dialog moves the process CWD to the
	// selected folder, which breaks every later relative-path data load.
	ofn.Flags	   = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
	ofn.lpstrTitle = L"Select Output File";

	if (GetSaveFileNameW(&ofn)) {
		std::wstring ws(fileName);
		std::string fileNameUtf8 = std::wstring_convert<std::codecvt_utf8<wchar_t>>().to_bytes(ws);
		completionCallback(fileNameUtf8, true);
	} else {
		completionCallback("", false);
	}
#elif !defined(__ANDROID__) && defined(__linux__)
	linuxSaveFileDialog(msg, defaultFileName, completionCallback);
#endif
}

void setCursor(Cursor cursor) {
#if defined(__APPLE__) && !TARGET_OS_IOS
	switch (cursor) {
		case Cursor::ARROW: [[NSCursor arrowCursor] set]; break;
		case Cursor::IBEAM: [[NSCursor IBeamCursor] set]; break;
		case Cursor::CROSSHAIR: [[NSCursor crosshairCursor] set]; break;
		case Cursor::OPEN_HAND: [[NSCursor openHandCursor] set]; break;
		case Cursor::CLOSED_HAND: [[NSCursor closedHandCursor] set]; break;
		case Cursor::POINTING_HAND: [[NSCursor pointingHandCursor] set]; break;
		case Cursor::LEFT_RESIZE: [[NSCursor resizeLeftCursor] set]; break;
		case Cursor::RIGHT_RESIZE: [[NSCursor resizeRightCursor] set]; break;
		case Cursor::UP_RESIZE: [[NSCursor resizeUpCursor] set]; break;
		case Cursor::DOWN_RESIZE: [[NSCursor resizeDownCursor] set]; break;
		case Cursor::LEFT_RIGHT_RESIZE: [[NSCursor resizeLeftRightCursor] set]; break;
		case Cursor::UP_DOWN_RESIZE: [[NSCursor resizeUpDownCursor] set]; break;
	}
#endif
}

void showMouse() {
#ifdef __APPLE__
#	if !TARGET_OS_IOS
	[NSCursor unhide];
#	endif
#endif
}

void hideMouse() {
#ifdef __APPLE__
#	if !TARGET_OS_IOS
	[NSCursor hide];
#	endif
#endif
}

bool readFile(const std::string &filename, std::vector<unsigned char> &outData) {
	std::ifstream strm(u8path(filename), std::ios_base::binary);
	if (!strm) {
		printf("cannot open file with path '%s'\n", filename.c_str());
		return false;
	}

	strm.unsetf(std::ios_base::skipws);
	std::istream_iterator<unsigned char> isi(strm), isiEOF;
	outData.assign(isi, isiEOF);
	if (!strm.eof()) {
		printf("read error with file '%s'\n", filename.c_str());
		return false;
	}
	return true;
}

bool writeFile(const std::string &path, const std::vector<unsigned char> &data) {
	std::ofstream outfile(u8path(path), std::ios::out | std::ios::binary);
	if (outfile.fail()) return false;
	outfile.write(reinterpret_cast<const char *>(data.data()), data.size());
	if (outfile.fail()) return false;
	outfile.close();
	if (outfile.fail()) return false;
	return true;
}

std::vector<unsigned char> readFile(const std::string &filename) {
	std::vector<unsigned char> outData;
	readFile(filename, outData);
	return outData;
}

static inline void setErr(std::string *err, const std::string &msg) {
	if (err) *err = msg;
}

bool writeStringToFileAtomically(const std::string &pathUtf8, const std::string &data, std::string *err) {
	std::error_code ec;
	fs::path p(pathUtf8);
	fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();

#if defined(_WIN32)
	auto make_random_suffix = []() -> std::wstring {
		static thread_local std::random_device rd;
		static thread_local std::uniform_int_distribution<uint64_t> dist;
		uint64_t a = dist(rd), b = dist(rd);
		wchar_t buf[33];
		_snwprintf_s(buf,
					 _countof(buf),
					 _TRUNCATE,
					 L"%016llx%016llx",
					 static_cast<unsigned long long>(a),
					 static_cast<unsigned long long>(b));
		return std::wstring(buf);
	};

	const std::wstring baseName = p.filename().wstring();
	const std::wstring prefix	= baseName + L".tmp.";

	fs::path tmp;
	int fd = -1;
	for (int attempt = 0; attempt < 16; ++attempt) {
		tmp = dir / (prefix + make_random_suffix());
		fd	= _wopen(tmp.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
		if (fd >= 0) break;
		if (errno != EEXIST) {
			setErr(err, "open(tmp) failed: " + std::to_string(errno));
			return false;
		}
	}
	if (fd < 0) {
		setErr(err, "open(tmp) failed after retries");
		return false;
	}

	const char *buf = data.data();
	size_t left		= data.size();
	while (left) {
		unsigned int chunk = left > static_cast<size_t>(INT_MAX) ? static_cast<unsigned int>(INT_MAX)
																 : static_cast<unsigned int>(left);
		int n			   = _write(fd, buf, chunk);
		if (n <= 0) {
			setErr(err, "write failed: " + std::to_string(errno));
			_close(fd);
			_wunlink(tmp.c_str());
			return false;
		}
		buf += n;
		left -= static_cast<size_t>(n);
	}

	if (_commit(fd) != 0) {
		setErr(err, "commit failed: " + std::to_string(errno));
		_close(fd);
		_wunlink(tmp.c_str());
		return false;
	}

	if (_close(fd) != 0) {
		setErr(err, "close failed: " + std::to_string(errno));
		_wunlink(tmp.c_str());
		return false;
	}

	if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		setErr(err, "MoveFileExW failed: " + std::to_string(GetLastError()));
		_wunlink(tmp.c_str());
		return false;
	}

	return true;

#else
	fs::path tmp = p.filename();
	tmp += ".tmpXXXXXX";

	std::string tmplStr = (dir / tmp).string();
	std::vector<char> tmpl(tmplStr.begin(), tmplStr.end());
	tmpl.push_back('\0');

	int fd = ::mkstemp(tmpl.data());
	if (fd < 0) {
		setErr(err, std::string("mkstemp failed: ") + std::strerror(errno));
		return false;
	}

	const char *buf = data.data();
	size_t left		= data.size();
	while (left) {
		ssize_t n = ::write(fd, buf, left);
		if (n <= 0) {
			setErr(err, std::string("write failed: ") + std::strerror(errno));
			::close(fd);
			::unlink(tmpl.data());
			return false;
		}
		buf += static_cast<size_t>(n);
		left -= static_cast<size_t>(n);
	}

#	if defined(__APPLE__)
	if (::fsync(fd) != 0) {
		setErr(err, std::string("fsync failed: ") + std::strerror(errno));
		::close(fd);
		::unlink(tmpl.data());
		return false;
	}
#	else
	if (::fdatasync(fd) != 0) {
		setErr(err, std::string("fdatasync failed: ") + std::strerror(errno));
		::close(fd);
		::unlink(tmpl.data());
		return false;
	}
#	endif

	if (::close(fd) != 0) {
		setErr(err, std::string("close failed: ") + std::strerror(errno));
		::unlink(tmpl.data());
		return false;
	}

	if (::rename(tmpl.data(), p.string().c_str()) != 0) {
		setErr(err, std::string("rename failed: ") + std::strerror(errno));
		::unlink(tmpl.data());
		return false;
	}

	int dfd = ::open(dir.string().c_str(), O_RDONLY);
	if (dfd >= 0) {
		(void) ::fsync(dfd);
		::close(dfd);
	}
	return true;
#endif
}

bool writeStringToFile(const std::string &path, const std::string &data) {
	std::ofstream outfile(u8path(path), std::ios::out);
	if (outfile.fail()) {
		Log::e() << "writeStringToFile() open failed: " << strerror(errno) << path;
		return false;
	}
	outfile << data;
	if (outfile.fail()) {
		Log::e() << "writeStringToFile() data write failed: " << strerror(errno);
		return false;
	}
	outfile.close();
	if (outfile.fail()) {
		Log::e() << "writeStringToFile() close failed: " << strerror(errno);
		return false;
	}
	return true;
}
bool readStringFromFile(const std::string &path, std::string &outStr) {
	std::ifstream t(u8path(path));
	if (t.fail()) {
		Log::e() << "failed to open file at " << path;
		return false;
	}

	t.seekg(0, std::ios::end);
	if (t.fail()) {
		Log::e() << "failed to seek to end in " << path;
		return false;
	}
	outStr.reserve(t.tellg());
	if (t.fail()) {
		Log::e() << "failed to determine tellg " << path;
		return false;
	}
	t.seekg(0, std::ios::beg);
	if (t.fail()) {
		Log::e() << "failed to seek to beginning " << path;
		return false;
	}
	outStr.assign((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
	if (t.fail()) {
		Log::e() << "failed to read from " << path;
		return false;
	}
	return true;
}
bool moveFile(const std::string &from, const std::string &to) {
	try {
		if (!fs::copy_file(from, to)) {
			return false;
		}
		fs::remove(from);
		return true;
	} catch (const fs::filesystem_error &err) {
		Log::e() << "Exception thrown while attempting to move file - " << err.what();
		return false;
	}
}
#ifdef __APPLE__
os_log_t logObject = nullptr;
void oslog(const std::string &s) {
	if (logObject == nullptr) {
		logObject = os_log_create("com.elf-audio.koala", "testing log");
	}
	os_log_error(logObject, "%s", s.c_str());
}
#endif

#ifndef __APPLE__
#	include <random>
#	include <sstream>
/*
 * From here: https://stackoverflow.com/questions/24365331/how-can-i-generate-uuid-in-c-without-using-boost-library/58467162
 * aparently not unique enough, but for now it will do
 */
namespace uuid {
	static std::random_device rd;
	static std::mt19937 gen(rd());
	static std::uniform_int_distribution<> dis(0, 15);
	static std::uniform_int_distribution<> dis2(8, 11);

	std::string generate_uuid_v4() {
		std::stringstream ss;
		int i;
		ss << std::hex;
		for (i = 0; i < 8; i++) {
			ss << dis(gen);
		}
		ss << "-";
		for (i = 0; i < 4; i++) {
			ss << dis(gen);
		}
		ss << "-4";
		for (i = 0; i < 3; i++) {
			ss << dis(gen);
		}
		ss << "-";
		ss << dis2(gen);
		for (i = 0; i < 3; i++) {
			ss << dis(gen);
		}
		ss << "-";
		for (i = 0; i < 12; i++) {
			ss << dis(gen);
		};
		return ss.str();
	}
} // namespace uuid
#endif

std::string generateUUID() {
#ifdef __APPLE__
	NSUUID *uuid = [[NSUUID alloc] init];
	return {[uuid.UUIDString UTF8String]};
#else
	return uuid::generate_uuid_v4();
#endif
}
bool isIPad() {
#if defined(__APPLE__) && TARGET_OS_IOS
	return [[UIDevice currentDevice] userInterfaceIdiom] == UIUserInterfaceIdiomPad;
#endif
	return false;
}
bool isTabletDevice() {
#if defined(__APPLE__) && TARGET_OS_IOS
	return [[UIDevice currentDevice] userInterfaceIdiom] == UIUserInterfaceIdiomPad;
#elif defined(__ANDROID__)
	// TODO: don't know how to detect if its a tablet on android
	// but maybe something to do with screen resolution and aspect ratio
	return false;
#else
	// assume its a desktop, so lets call it tablet
	return true;
#endif
}

std::string getLockFilePath() {
	return docsPath("default-lock");
}

bool deleteLockFileIfExists() {
	const auto lockFilePath = getLockFilePath();
	try {
		if (fs::exists(lockFilePath)) {
			fs::remove(lockFilePath);
			return true;
		}
	} catch (fs::filesystem_error &err) {
		Log::e() << "Error deleting lockfile in deleteLockFileIfExists() - " << err.what();
	}
	return false;
}
static std::atomic<bool> lockFileDisabled {false};
void disableLockFileWriting() {
	lockFileDisabled = true;
	deleteLockFileIfExists();
}

void enableLockFileWriting() {
	lockFileDisabled = false;
}
void writeToLockFile(const std::string &msg) {
	if (lockFileDisabled) return;
	writeStringToFileAtomically(getLockFilePath(), msg + "-" + to_string(getSeconds(), 1));
}

std::string readFromLockFile() {
	std::string outStr;
	readStringFromFile(getLockFilePath(), outStr);
	return outStr;
}

SafeInsets getSafeInsets() {
#if MZGL_IOS && !MZGL_PLUGIN
	UIWindow *window = [[[UIApplication sharedApplication] delegate] window];
	if (@available(iOS 11.0, *)) {
		UIEdgeInsets insets = [window safeAreaInsets];
		auto scale			= [UIScreen mainScreen].scale;
		return {static_cast<int>(insets.top * scale),
				static_cast<int>(insets.right * scale),
				static_cast<int>(insets.bottom * scale),
				static_cast<int>(insets.left * scale)};
	}
#endif

#if MZGL_ANDROID
	SafeInsets insets;
	insets.top	  = callJNIForInt("getSafeInsetEdge", 0);
	insets.right  = callJNIForInt("getSafeInsetEdge", 1);
	insets.bottom = callJNIForInt("getSafeInsetEdge", 2);
	insets.left	  = callJNIForInt("getSafeInsetEdge", 3);
	return insets;
#endif
#if MZGL_MAC && !MZGL_PLUGIN
	//	NSWindow *window = [NSApp mainWindow];
	NSWindow *window = NSApp.windows.firstObject;
	if (window != nil) {
		int topInset = window.frame.size.height - window.contentLayoutRect.size.height;
		topInset *= window.backingScaleFactor;
		return {topInset + 10, 0, 0, 0};
	}
#endif

	return {0, 0, 0, 0};
}
