// Windows IPlugView: a child HWND of the host's window, rendered with the
// D3D11 backend (native, or sokol/D3D11) off a WM_TIMER. The macOS
// counterpart is MzglVST3View.mm.
#ifdef _WIN32

#	include "MzglVST3View.h"

#	include "Plugin.h"
#	include "PluginEditor.h"
#	include "Graphics.h"
#	include "EventDispatcher.h"
#	include "PluginKeyPolicy.h"
#	include "util.h"
#	include "winUtil.h"
#	include "filesystem.h"
#	include "log.h"
#	include "DesktopWindowFileDragHandler.h"
#	include "Win32Touch.h"

#	include <windows.h>
#	include <windowsx.h>

#	include "D3D11Context.h"
#	if defined(MZGL_SOKOL)
#		include "sokol_gfx.h"
#		include "SokolSetup.h"
#	elif defined(MZGL_D3D11)
#		include "D3D11API.h"
#		include "D3D11Internal.h"
#	else
#		error "The Windows VST3 editor view renders with D3D11 - build with MZGL_GRAPHICS_BACKEND=D3D11 or Sokol"
#	endif

#	include <cstring>

using namespace Steinberg;

// The DLL's own HINSTANCE (not the host's) for the window class.
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace mzglvst {

	namespace {
		constexpr wchar_t kWindowClassName[] = L"MzglVST3View";
		constexpr UINT_PTR kFrameTimerId	 = 1;
		constexpr UINT kFrameIntervalMs		 = 16;

		HINSTANCE dllInstance() {
			return reinterpret_cast<HINSTANCE>(&__ImageBase);
		}

		// One D3D11 device per DLL: the first editor opened creates it, later
		// editors (another instance of the plugin in the same host, or the editor
		// reopened) share it and only get their own swap chain. The device is
		// never torn down. With sokol that is because sokol has exactly one
		// sg_setup() per DLL and mzgl caches sokol handles in statics; the native
		// backend keeps per-editor resources alive only as long as the editor, but
		// the shared device registry (mzglD3D11) is process-global, so the device
		// stays for the DLL's lifetime too.
		struct SharedGpu {
			ID3D11Device *device = nullptr;
		};
		SharedGpu &sharedGpu() {
			static SharedGpu gpu;
			return gpu;
		}

		// Tell mzgl where data/ is inside our bundle. libmzgl was built without
		// MZGL_PLUGIN_VST, so its baked-in dataPath() resolves relative to the host
		// exe. The bundle layout is <Name>.vst3/Contents/x86_64-win/<Name>.vst3 with
		// data in <Name>.vst3/Contents/Resources/data.
		void overrideDataPathToBundleResources() {
			const fs::path dll = getDLLPath();
			if (dll.empty()) return;
			const fs::path data = dll.parent_path().parent_path() / "Resources" / "data";
			if (!fs::is_directory(data)) {
				Log::e() << "MzglVST3View: no data folder at " << data.string();
			}
			setDataPath(data.string());
		}

		// Physical px per logical px for the monitor the window is on. Resolved at
		// runtime: GetDpiForWindow is Win10 1607+ and mzgl targets Win7 headers.
		float dpiScaleForWindow(HWND hwnd) {
			using GetDpiForWindowFn = UINT(WINAPI *)(HWND);
			static const auto fn	= [] {
				const HMODULE user32 = GetModuleHandleW(L"user32.dll");
				return user32 ? reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"))
							  : nullptr;
			}();
			if (fn == nullptr) return 1.f;
			const UINT dpi = fn(hwnd);
			return dpi > 0 ? dpi / 96.f : 1.f;
		}

		// Same mapping as GLFWAppRunner's convertGlfwKeyToMzgl: letters/digits are
		// their (uppercase) ASCII in both VK codes and GLFW keys.
		int vkToMzglKey(WPARAM vk) {
			switch (vk) {
				case VK_LEFT: return MZ_KEY_LEFT;
				case VK_RIGHT: return MZ_KEY_RIGHT;
				case VK_DOWN: return MZ_KEY_DOWN;
				case VK_UP: return MZ_KEY_UP;
				case VK_BACK:
				case VK_DELETE: return MZ_KEY_DELETE;
				case VK_TAB: return MZ_KEY_TAB;
				case VK_ESCAPE: return MZ_KEY_ESCAPE;
				case VK_RETURN: return MZ_KEY_RETURN;
				case VK_SHIFT:
				case VK_LSHIFT:
				case VK_RSHIFT: return MZ_KEY_SHIFT;
				case VK_CONTROL:
				case VK_LCONTROL:
				case VK_RCONTROL: return MZ_KEY_CTRL;
				case VK_MENU:
				case VK_LMENU:
				case VK_RMENU: return MZ_KEY_ALT;
				case VK_LWIN:
				case VK_RWIN: return MZ_KEY_CMD;
				case VK_PRIOR: return MZ_KEY_INCREMENT;
				case VK_NEXT: return MZ_KEY_DECREMENT;
				default: return static_cast<int>(vk);
			}
		}

		bool isModifierKey(int mzKey) {
			return mzKey == MZ_KEY_SHIFT || mzKey == MZ_KEY_CTRL || mzKey == MZ_KEY_ALT || mzKey == MZ_KEY_CMD;
		}

		std::string utf16ToUtf8(const std::wstring &w) {
			if (w.empty()) return {};
			const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), nullptr, 0, nullptr, nullptr);
			std::string s(n, '\0');
			WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), s.data(), n, nullptr, nullptr);
			return s;
		}

#	if defined(MZGL_SOKOL)
		constexpr int kSampleCount = mzglSokolSampleCount;
		sg_pass makePass(const D3D11Context &d3d11, int width, int height) {
			sg_pass pass					  = {};
			pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
			pass.action.colors[0].clear_value = {0.f, 0.f, 0.f, 1.f};
			pass.swapchain.width			  = width;
			pass.swapchain.height			  = height;
			pass.swapchain.sample_count		  = d3d11.getSampleCount();
			pass.swapchain.color_format		  = SG_PIXELFORMAT_BGRA8;
			pass.swapchain.depth_format		  = SG_PIXELFORMAT_NONE;
			if (d3d11.getSampleCount() > 1) {
				pass.swapchain.d3d11.render_view  = d3d11.getMSAARenderTargetView();
				pass.swapchain.d3d11.resolve_view = d3d11.getRenderTargetView();
			} else {
				pass.swapchain.d3d11.render_view = d3d11.getRenderTargetView();
			}
			pass.swapchain.d3d11.depth_stencil_view = d3d11.getDepthStencilView();
			return pass;
		}
#	else
		constexpr int kSampleCount = mzglD3D11SampleCount;
#	endif
	} // namespace

	// Needs access to handleMessage (friend of MzglVST3View).
	struct MzglVST3ViewWin32 {
		static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
			if (msg == WM_NCCREATE) {
				auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
			}
			auto *view = reinterpret_cast<MzglVST3View *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
			if (view != nullptr) {
				bool handled   = false;
				LRESULT result = view->handleMessage(msg, wParam, lParam, handled);
				if (handled) return result;
			}
			return DefWindowProcW(hwnd, msg, wParam, lParam);
		}

		static bool registerClass() {
			static const bool registered = [] {
				WNDCLASSEXW wc {};
				wc.cbSize		 = sizeof(wc);
				wc.style		 = CS_OWNDC | CS_DBLCLKS;
				wc.lpfnWndProc	 = wndProc;
				wc.hInstance	 = dllInstance();
				wc.hCursor		 = LoadCursorW(nullptr, IDC_ARROW);
				wc.lpszClassName = kWindowClassName;
				if (RegisterClassExW(&wc) != 0) return true;
				return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
			}();
			return registered;
		}
	};

	struct MzglVST3View::Impl {
		std::shared_ptr<Plugin> plugin;
		std::shared_ptr<PluginEditor> editor;
		std::shared_ptr<Graphics> graphics;
		std::shared_ptr<EventDispatcher> dispatcher;
		std::unique_ptr<D3D11Context> d3d11;
		HWND parent {nullptr};
		HWND hwnd {nullptr};
		bool needsSetup {true};
		bool inFrame {false};

		// OLE drop target on hwnd, so files dragged from Explorer reach the editor
		// (fileDragUpdate / filesDropped) exactly as in the GLFW standalone.
		file_drag_handler::Ptr fileDrag;

		// Native multitouch, as the GLFW standalone has (GLFWAppRunner): without it
		// Windows mouse-emulates touch on this window - one finger, with the
		// tap/press-and-hold delay and the hold-to-right-click.
		std::unique_ptr<Win32Touch> nativeTouch;

		// Mouse state, as DesktopWindowEventHandler keeps it for the GLFW app.
		float mouseX {0};
		float mouseY {0};
		enum Button { Left = 0, Right = 1, Middle = 2, NumButtons };
		bool buttons[NumButtons] {};

		bool anyButtonDown() const {
			for (bool b: buttons) {
				if (b) return true;
			}
			return false;
		}

		static int touchIdForButton(Button b) {
			switch (b) {
				case Right: return RightMouseButton;
				case Middle: return MiddleMouseButton;
				default: return 0;
			}
		}

		void teardown() {
			if (hwnd != nullptr) {
				KillTimer(hwnd, kFrameTimerId);
			}
			// Revokes the drop target: its listener holds a raw dispatcher pointer,
			// so it must go before the dispatcher and before the window. Same for
			// the touch subclass, whose callback goes through the dispatcher.
			fileDrag.reset();
			nativeTouch.reset();
			if (editor) {
				editor->pluginViewDisappeared();
			}
			// The editor's layer tree owns GPU resources: destroy it while the
			// device (never shut down, see SharedGpu) is still around.
			dispatcher.reset();
			editor.reset();
			graphics.reset();
			plugin.reset();
			if (d3d11) {
				d3d11->shutdown();
				d3d11.reset();
			}
			if (hwnd != nullptr) {
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
				DestroyWindow(hwnd);
				hwnd = nullptr;
			}
			parent = nullptr;
		}
	};

	MzglVST3View::MzglVST3View(MzglVST3PluginProvider *provider, const ViewConfig &_config)
		: impl(std::make_unique<Impl>())
		, provider(provider)
		, config(_config) {
		if (provider) {
			if (auto plugin = provider->getPlugin()) applySavedEditorSize(config, plugin->getSavedEditorSize());
		}
		viewRect = {0, 0, config.defaultWidth, config.defaultHeight};
	}

	MzglVST3View::~MzglVST3View() {
		if (impl) impl->teardown();
	}

	tresult PLUGIN_API MzglVST3View::queryInterface(const TUID iid, void **obj) {
		QUERY_INTERFACE(iid, obj, FUnknown::iid, IPlugView)
		QUERY_INTERFACE(iid, obj, IPlugView::iid, IPlugView)
		QUERY_INTERFACE(iid, obj, IPlugViewContentScaleSupport::iid, IPlugViewContentScaleSupport)
		*obj = nullptr;
		return kNoInterface;
	}

	tresult PLUGIN_API MzglVST3View::isPlatformTypeSupported(FIDString type) {
		if (type && strcmp(type, kPlatformTypeHWND) == 0) {
			return kResultTrue;
		}
		return kResultFalse;
	}

	ViewRect MzglVST3View::scaledRect(int logicalW, int logicalH) const {
		return {0, 0, (int32) (logicalW * contentScale + 0.5f), (int32) (logicalH * contentScale + 0.5f)};
	}

	tresult PLUGIN_API MzglVST3View::attached(void *parent, FIDString type) {
		if (!parent || !type) return kInvalidArgument;
		if (strcmp(type, kPlatformTypeHWND) != 0) return kResultFalse;
		if (!MzglVST3ViewWin32::registerClass()) return kResultFalse;

		overrideDataPathToBundleResources();

		impl->parent = static_cast<HWND>(parent);

		// A host that never told us its scale: size ourselves for the monitor the
		// parent is on, and let it know below once the window exists.
		bool sizeChanged = false;
		if (!hostSetContentScale) {
			const float scale = dpiScaleForWindow(impl->parent);
			if (scale != contentScale) {
				contentScale = scale;
				viewRect	 = scaledRect(config.defaultWidth, config.defaultHeight);
				sizeChanged	 = true;
			}
		}
		const int width	 = viewRect.getWidth();
		const int height = viewRect.getHeight();

		impl->hwnd = CreateWindowExW(0,
									 kWindowClassName,
									 L"",
									 WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
									 0,
									 0,
									 width,
									 height,
									 impl->parent,
									 nullptr,
									 dllInstance(),
									 this);
		if (impl->hwnd == nullptr) {
			Log::e() << "MzglVST3View: CreateWindowExW failed: " << GetLastError();
			impl->parent = nullptr;
			return kResultFalse;
		}

		// GPU first: an editor may create GPU resources (Vbos for its SVGs, say)
		// as soon as it is constructed, not only from setup().
		auto &gpu	= sharedGpu();
		impl->d3d11 = std::make_unique<D3D11Context>();
		if (!impl->d3d11->init(impl->hwnd, width, height, kSampleCount, gpu.device)) {
			Log::e() << "MzglVST3View: D3D11 init failed";
			impl->teardown();
			return kResultFalse;
		}
		if (gpu.device == nullptr) {
			gpu.device = impl->d3d11->getDevice();
			gpu.device->AddRef();
#	if defined(MZGL_SOKOL)
			sg_environment env		  = {};
			env.defaults.sample_count = impl->d3d11->getSampleCount();
			env.defaults.color_format = SG_PIXELFORMAT_BGRA8;
			env.defaults.depth_format = SG_PIXELFORMAT_NONE;
			env.d3d11.device		  = impl->d3d11->getDevice();
			env.d3d11.device_context  = impl->d3d11->getDeviceContext();
			mzglSokolSetup(env);
#	endif
		}
#	if defined(MZGL_D3D11)
		mzglD3D11::setDevice(gpu.device);
#	endif

		// Borrow the controller's plugin so user knob movements and host
		// parameter automation can flow through the same synth instance.
		impl->plugin					 = provider ? provider->getPlugin() : instantiatePlugin();
		impl->graphics					 = std::make_shared<Graphics>();
		impl->graphics->width			 = width;
		impl->graphics->height			 = height;
		impl->graphics->pixelScale		 = contentScale;
		impl->editor					 = instantiatePluginEditor(*impl->graphics, impl->plugin);
		impl->editor->nativeWindowHandle = impl->hwnd;
		impl->dispatcher				 = std::make_shared<EventDispatcher>(impl->editor);
		impl->fileDrag					 = file_drag_handler::initWithNativeWindow(
			impl->hwnd, file_drag_handler::makeFileDragListener(impl->dispatcher.get()));

		// x, y arrive in this window's client pixels - the space WM_LBUTTONDOWN's
		// lParam is in, which the mouse handlers below pass straight through. They
		// run in our wndProc, under the window's DPI awareness, as mouse messages do.
		Impl *touchImpl	  = impl.get();
		impl->nativeTouch = Win32Touch::createForHwnd(
			impl->hwnd, [touchImpl](NativeTouch::Phase phase, int id, double x, double y) {
				auto &I = *touchImpl;
				if (!I.dispatcher) return;
				const auto fx = static_cast<float>(x);
				const auto fy = static_cast<float>(y);
				switch (phase) {
					case NativeTouch::Phase::down:
						I.dispatcher->touchDown(fx, fy, id);
						// as WM_LBUTTONDOWN: take the keyboard if the editor wants it
						if (I.editor && mzgl::pluginWantsKeyboardFocus(*I.editor)) SetFocus(I.hwnd);
						break;
					case NativeTouch::Phase::moved: I.dispatcher->touchMoved(fx, fy, id); break;
					case NativeTouch::Phase::up: I.dispatcher->touchUp(fx, fy, id); break;
				}
			});
		if (!impl->nativeTouch) Log::d() << "VST3 editor: native touch unavailable, touch stays mouse-emulated";

		impl->needsSetup = true;
		impl->dispatcher->resized();
		renderFrame();
		SetTimer(impl->hwnd, kFrameTimerId, kFrameIntervalMs, nullptr);

		if (sizeChanged && plugFrame != nullptr) {
			plugFrame->resizeView(this, &viewRect);
		}
		return kResultTrue;
	}

	tresult PLUGIN_API MzglVST3View::removed() {
		impl->teardown();
		return kResultTrue;
	}

	void MzglVST3View::renderFrame() {
		if (!impl->d3d11 || !impl->dispatcher || impl->inFrame) return;
		impl->inFrame = true;

#	if defined(MZGL_SOKOL)
		sg_begin_pass(makePass(*impl->d3d11, impl->graphics->width, impl->graphics->height));
#	else
		auto *api = static_cast<D3D11API *>(&impl->graphics->getAPI());
		api->beginFrame(*impl->d3d11);
#	endif
		const bool firstFrame = impl->needsSetup;
		if (firstFrame) {
			// Same first-draw sequence as MZMetalView: mzgl's main-thread id and
			// timers, then the app's setup(), all with a pass open.
			initMZGL(impl->editor);
			impl->dispatcher->setup();
			impl->needsSetup = false;
		}
		impl->dispatcher->runFrame();
#	if defined(MZGL_SOKOL)
		sg_end_pass();
		sg_commit();
		// No vsync: Present(1) would block the host's UI thread for up to a frame.
		impl->d3d11->present(false);
#	else
		// No vsync: Present(1) would block the host's UI thread for up to a frame.
		if (!api->endFrame(false)) {
			// Device lost (reason logged). The shared device is dead for every
			// editor in this DLL: the first one to notice makes a fresh device and
			// publishes it, the others find it already replaced and only recreate
			// their swap chain on it. Shaders and buffers come back lazily from
			// their CPU copies; textures are dropped.
			auto &gpu = sharedGpu();
			if (gpu.device == impl->d3d11->getDevice()) {
				gpu.device->Release();
				gpu.device = nullptr;
				if (impl->d3d11->recreate(nullptr)) {
					gpu.device = impl->d3d11->getDevice();
					gpu.device->AddRef();
					mzglD3D11::setDevice(gpu.device);
				} else {
					Log::e() << "MzglVST3View: D3D11 device recreation failed";
				}
			} else if (gpu.device != nullptr) {
				impl->d3d11->recreate(gpu.device);
			}
		}
#	endif

		impl->inFrame = false;
		if (firstFrame) {
			impl->editor->pluginViewAppeared();
		}
	}

	std::intptr_t
		MzglVST3View::handleMessage(unsigned msg, std::uintptr_t wParam, std::intptr_t lParam, bool &handled) {
		auto &I = *impl;
		handled = true;
		switch (msg) {
			case WM_TIMER:
				if (wParam != kFrameTimerId) break;
				// A drag-out queued by startNativeFileDrag() runs here, before
				// this frame: DoDragDrop pumps messages until the drop, and the
				// timer's own frames keep drawing meanwhile.
				file_drag_handler::runPendingNativeDrag(nullptr);
				renderFrame();
				// Keyboard focus is only ours while the editor wants key events or a
				// text field is being edited (see WM_LBUTTONDOWN); otherwise hand
				// it back so host shortcuts keep working.
				if (I.editor && !mzgl::pluginWantsKeyboardFocus(*I.editor) && GetFocus() == I.hwnd) {
					SetFocus(I.parent);
				}
				return 0;

			case WM_PAINT: {
				ValidateRect(I.hwnd, nullptr);
				renderFrame();
				return 0;
			}
			case WM_ERASEBKGND: return 1;

			case WM_SIZE: {
				const int w = LOWORD(lParam);
				const int h = HIWORD(lParam);
				if (w > 0 && h > 0 && I.d3d11 && I.graphics && !I.inFrame) {
					I.d3d11->resize(w, h);
					I.graphics->width  = w;
					I.graphics->height = h;
					if (I.dispatcher) I.dispatcher->resized();
				}
				return 0;
			}

			case WM_MOUSEMOVE: {
				if (!I.dispatcher) return 0;
				I.mouseX = (float) GET_X_LPARAM(lParam);
				I.mouseY = (float) GET_Y_LPARAM(lParam);
				if (!I.anyButtonDown()) {
					I.dispatcher->touchOver(I.mouseX, I.mouseY);
				} else {
					for (int b = 0; b < Impl::NumButtons; b++) {
						if (I.buttons[b]) {
							I.dispatcher->touchMoved(I.mouseX, I.mouseY, Impl::touchIdForButton((Impl::Button) b));
						}
					}
				}
				return 0;
			}

			case WM_LBUTTONDOWN:
			case WM_LBUTTONDBLCLK:
			case WM_RBUTTONDOWN:
			case WM_RBUTTONDBLCLK:
			case WM_MBUTTONDOWN:
			case WM_MBUTTONDBLCLK: {
				if (!I.dispatcher) return 0;
				const Impl::Button b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK)	? Impl::Left
									   : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) ? Impl::Right
																							: Impl::Middle;
				I.mouseX			 = (float) GET_X_LPARAM(lParam);
				I.mouseY			 = (float) GET_Y_LPARAM(lParam);
				if (!I.anyButtonDown()) SetCapture(I.hwnd);
				I.buttons[b] = true;
				I.dispatcher->touchDown(I.mouseX, I.mouseY, Impl::touchIdForButton(b));
				// Keyboard focus stays with the host (it owns the global shortcuts)
				// unless the editor opted in to key events or a text field is
				// active, which the click may just have focused. With focus, the
				// keys PluginKeyPolicy.h refuses are passed on to the host below.
				if (I.editor && mzgl::pluginWantsKeyboardFocus(*I.editor)) {
					SetFocus(I.hwnd);
				}
				return 0;
			}

			case WM_LBUTTONUP:
			case WM_RBUTTONUP:
			case WM_MBUTTONUP: {
				if (!I.dispatcher) return 0;
				const Impl::Button b = msg == WM_LBUTTONUP	 ? Impl::Left
									   : msg == WM_RBUTTONUP ? Impl::Right
															 : Impl::Middle;
				I.mouseX			 = (float) GET_X_LPARAM(lParam);
				I.mouseY			 = (float) GET_Y_LPARAM(lParam);
				// Only report an up for a down we saw: the button may have gone
				// down outside our window (DesktopWindowEventHandler does the same).
				if (I.anyButtonDown()) {
					I.dispatcher->touchUp(I.mouseX, I.mouseY, Impl::touchIdForButton(b));
				}
				I.buttons[b] = false;
				if (!I.anyButtonDown() && GetCapture() == I.hwnd) ReleaseCapture();
				return 0;
			}

			case WM_MOUSEWHEEL:
			case WM_MOUSEHWHEEL: {
				if (!I.dispatcher) return 0;
				// Notches, same units GLFW reports (and it negates the horizontal
				// axis); then DesktopWindowEventHandler's Windows scroll gain, alt
				// = zoom, shift = swap axes.
				constexpr float scrollSpeed = 5.f;
				const float notches			= (float) GET_WHEEL_DELTA_WPARAM(wParam) / (float) WHEEL_DELTA;
				float dx					= msg == WM_MOUSEHWHEEL ? -notches : 0.f;
				float dy					= msg == WM_MOUSEWHEEL ? notches : 0.f;
				if (GetKeyState(VK_MENU) < 0) {
					I.dispatcher->mouseZoomed(I.mouseX, I.mouseY, dy * -0.03f);
					return 0;
				}
				dx *= scrollSpeed;
				dy *= scrollSpeed;
				if (GetKeyState(VK_SHIFT) < 0) std::swap(dx, dy);
				I.dispatcher->mouseScrolled(I.mouseX, I.mouseY, dx, dy);
				return 0;
			}

			case WM_KEYDOWN:
			case WM_SYSKEYDOWN: {
				if (!I.dispatcher || !I.graphics || !I.editor) return 0;
				{
					// The host's keys (ctrl combos, space - see PluginKeyPolicy.h) go
					// on to its window. Modifiers go both ways: we track their state,
					// and they are the host's too.
					const int key		= vkToMzglKey(wParam);
					const bool modifier = isModifierKey(key);
					const bool ours = mzgl::pluginShouldCaptureKey(*I.editor, key, GetKeyState(VK_CONTROL) < 0);
					if (!ours || modifier) PostMessage(I.parent, msg, wParam, lParam);
					if (!ours && !modifier) return 0;
				}
				// Editing keys for the focused text field; printable characters
				// arrive as WM_CHAR.
				if (I.graphics->textInputReceiver != nullptr) {
					if (wParam == VK_BACK) {
						I.dispatcher->textBackspace();
						return 0;
					}
					if (wParam == VK_DELETE) {
						I.dispatcher->textDeleteForward();
						return 0;
					}
					const bool shift = GetKeyState(VK_SHIFT) < 0;
					if (wParam == VK_HOME || wParam == VK_END) {
						I.dispatcher->textMoveCaret(wParam == VK_HOME ? TextInputReceiver::CaretMove::Start
																	  : TextInputReceiver::CaretMove::End,
													shift);
						return 0;
					}
					if (wParam == VK_TAB) {
						I.dispatcher->textTab(shift);
						return 0;
					}
					// ctrl + A/C/X/V; the letter virtual-key codes are their ASCII capitals
					if (GetKeyState(VK_CONTROL) < 0 && wParam >= 'A' && wParam <= 'Z') {
						if (I.dispatcher->textShortcut((int) wParam)) return 0;
					}
					if (I.dispatcher->textKeyDown(vkToMzglKey(wParam), shift)) return 0;
					if (wParam == VK_RETURN) {
						I.dispatcher->textDone();
						return 0;
					}
					if (wParam == VK_ESCAPE) {
						I.graphics->hideKeyboard();
						return 0;
					}
				}
				if (wParam == VK_TAB && GetKeyState(VK_SHIFT) < 0) {
					I.dispatcher->keyDown(MZ_KEY_SHIFT_TAB);
					return 0;
				}
				I.dispatcher->keyDown(vkToMzglKey(wParam));
				return 0;
			}
			case WM_KEYUP:
			case WM_SYSKEYUP: {
				if (!I.dispatcher || !I.editor) return 0;
				const int key = vkToMzglKey(wParam);
				// The app always hears the release (the matching press may have been
				// ours even if ctrl went down since); the host hears its own too.
				if (isModifierKey(key)
					|| !mzgl::pluginShouldCaptureKey(*I.editor, key, GetKeyState(VK_CONTROL) < 0)) {
					PostMessage(I.parent, msg, wParam, lParam);
				}
				I.dispatcher->keyUp(key);
				return 0;
			}
			case WM_CHAR: {
				if (!I.dispatcher || !I.graphics || I.graphics->textInputReceiver == nullptr) return 0;
				static wchar_t highSurrogate = 0;
				const auto ch				 = (wchar_t) wParam;
				if (ch < 32 || ch == 127) return 0; // control characters come via WM_KEYDOWN
				std::wstring w;
				if (IS_HIGH_SURROGATE(ch)) {
					highSurrogate = ch;
					return 0;
				}
				if (IS_LOW_SURROGATE(ch) && highSurrogate != 0) {
					w			  = {highSurrogate, ch};
					highSurrogate = 0;
				} else {
					w = {ch};
				}
				I.dispatcher->textInput(utf16ToUtf8(w));
				return 0;
			}

			case WM_GETDLGCODE: return DLGC_WANTALLKEYS;

			default: break;
		}
		handled = false;
		return 0;
	}

	tresult PLUGIN_API MzglVST3View::getSize(ViewRect *size) {
		if (!size) return kInvalidArgument;
		*size = viewRect;
		return kResultTrue;
	}

	tresult PLUGIN_API MzglVST3View::onSize(ViewRect *newSize) {
		if (!newSize) return kInvalidArgument;
		viewRect = *newSize;
		if (impl->hwnd != nullptr) {
			// WM_SIZE does the swap chain / Graphics / resized() work.
			SetWindowPos(impl->hwnd,
						 nullptr,
						 0,
						 0,
						 viewRect.getWidth(),
						 viewRect.getHeight(),
						 SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
		}
		// ViewRect is physical pixels here; the plugin keeps the logical size
		if (impl->plugin && contentScale > 0.f) {
			impl->plugin->editorSizeChanged((int) (viewRect.getWidth() / contentScale + 0.5f),
											(int) (viewRect.getHeight() / contentScale + 0.5f));
		}
		return kResultTrue;
	}

	tresult PLUGIN_API MzglVST3View::setFrame(IPlugFrame *frame) {
		plugFrame = frame;
		return kResultTrue;
	}

	tresult PLUGIN_API MzglVST3View::checkSizeConstraint(ViewRect *rect) {
		if (!rect) return kInvalidArgument;
		int width  = rect->right - rect->left;
		int height = rect->bottom - rect->top;

		const ViewRect minRect = scaledRect(config.minWidth, config.minHeight);
		const ViewRect maxRect = scaledRect(config.maxWidth, config.maxHeight);
		constrainViewSize(config,
						  minRect.getWidth(),
						  minRect.getHeight(),
						  maxRect.getWidth(),
						  maxRect.getHeight(),
						  width,
						  height);

		rect->right	 = rect->left + width;
		rect->bottom = rect->top + height;
		return kResultTrue;
	}

	tresult PLUGIN_API MzglVST3View::setContentScaleFactor(ScaleFactor factor) {
		if (factor <= 0.f) return kInvalidArgument;
		const float oldScale = contentScale;
		contentScale		 = factor;
		hostSetContentScale	 = true;
		if (impl->hwnd == nullptr) {
			// Before attached(): just our preferred size, which getSize() reports.
			viewRect = scaledRect(config.defaultWidth, config.defaultHeight);
			return kResultTrue;
		}
		// Live scale change (window dragged to another monitor): redraw at the new
		// scale and ask the host for the equivalent size.
		impl->graphics->pixelScale = contentScale;
		if (impl->dispatcher) impl->dispatcher->resized();
		if (plugFrame != nullptr && oldScale > 0.f) {
			ViewRect wanted = scaledRect((int) (viewRect.getWidth() / oldScale + 0.5f),
										 (int) (viewRect.getHeight() / oldScale + 0.5f));
			plugFrame->resizeView(this, &wanted);
		}
		return kResultTrue;
	}

} // namespace mzglvst

#endif // _WIN32
