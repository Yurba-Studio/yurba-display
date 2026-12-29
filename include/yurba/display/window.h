#pragma once

#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace yurba
{
	namespace display
	{
		enum class backdrop
		{
			none,
			mica,
			acrylic,
			transparent, // frameless windows only
		};

		enum class title_theme
		{
			system,
			light,
			dark,
		};

		// Windows 11 corners; older Windows ignores this.
		enum class corners
		{
			system,
			round,
			round_small,
			square,
		};

		// What the mouse cursor does over a window.
		enum class cursor_mode
		{
			normal,
			// not shown over the client area
			hidden,
			// kept inside the client area while the window is active
			confined,
			// hidden and held still while the window is active; moves come as on_mouse_delta()
			locked,
		};

		struct window_options
		{
				std::wstring title;
				// Client area in DIPs. 0 x 0 lets Windows pick the size and position.
				int width = 800;
				int height = 600;
				int min_width = 0;
				int min_height = 0;
				// Outer top-left in screen pixels, without the resize edges around a frameless window. INT32_MIN centres the
				// window on the monitor under the cursor.
				int x = INT32_MIN;
				int y = INT32_MIN;

				// false: no title bar or borders to see; on_hit_test() says where the caption is. A resizable window has
				// invisible resize edges outside its left, right and bottom sides, and one inside the top.
				bool frame = true;
				// false with a frame: only the title bar goes, the borders stay for resizing.
				bool caption = true;
				bool resizable = true;
				bool maximizable = true;
				bool taskbar = true;
				bool always_on_top = false;
				backdrop background = backdrop::none;
				title_theme theme = title_theme::system;
				corners corner = corners::system;
				// Client width / height kept while resizing; 0 means free.
				double aspect_ratio = 0;

				// Content is a swap chain only, so the window needs no GDI bitmap.
				bool no_redirection = true;
				// 0xRRGGBB shown until the first frame covers the window; -1 for none. Needs no_redirection = false.
				int32_t background_color = -1;

				// A menu or tooltip: no frame, no DPI handling, position and size taken as screen pixels.
				bool popup = false;
				// Makes a child window inside this window's client area: position and size in its pixels, no frame and no
				// DPI handling. on_message() sees every message of a child first; what it handles skips the window's own
				// handling, on_resize() included.
				HWND parent = nullptr;
				// Owned windows stay above the owner and minimize and close with it.
				HWND owner = nullptr;
				// false: never activated, not even by a click.
				bool activate = true;
				// Mouse input goes to whatever is under the window.
				bool click_through = false;
				// Shown through present_layered() instead of a swap chain.
				bool layered = false;
				// Hidden by DWM while "visible": for a window that only hosts a swap chain shown elsewhere.
				bool cloaked = false;
				// false: no animation when the window opens, closes, minimizes or restores.
				bool animations = true;

				// The window class is registered on first use; later windows of the class keep its first settings.
				const wchar_t* class_name = L"YurbaDisplayWindow";
				bool double_clicks = false;
				// false: the program answers WM_SETCURSOR itself.
				bool arrow_cursor = false;
		};

		class window;

		// Callbacks for a window, all on the window's thread.
		struct window_events
		{
				virtual ~window_events() = default;

				// Client size in device pixels changed, or only the DPI did (scale = DPI / 96). Not called when minimized.
				virtual void on_resize(window&, int width, int height, float scale) {}

				virtual void on_minimize(window&) {}

				// window::state() changed.
				virtual void on_state(window&) {}

				// Return HTCAPTION where dragging should move the window.
				virtual LRESULT on_hit_test(window&, int x, int y) { return HTCLIENT; }

				// Every 16 ms while the user drags or resizes the window; draw here so the content doesn't freeze.
				virtual void on_size_move_tick(window&) {}

				// The window moved to another monitor, or a monitor changed its mode, refresh rate or HDR setting.
				virtual void on_monitor(window&) {}

				// Mouse movement in cursor_mode::locked, in the mouse's own units: no pointer acceleration.
				virtual void on_mouse_delta(window&, int dx, int dy) {}

				// Any other message; leave handled false for the default handling. A child window's messages come here first.
				virtual LRESULT on_message(window&, UINT msg, WPARAM wp, LPARAM lp, bool& handled) { return 0; }

				// The HWND is still valid here.
				virtual void on_destroy(window&) {}
		};

		class window
		{
			public:
				// The window starts hidden: show it once the first frame is drawn. events must outlive the window; deleting the
				// window inside one of its callbacks is fine.
				static std::unique_ptr<window> create(const window_options& o, window_events* events);
				~window();
				window(const window&) = delete;
				window& operator=(const window&) = delete;

				HWND hwnd() const;
				bool alive() const;
				const window_options& options() const;
				// Client size in device pixels.
				int width() const;
				int height() const;
				float scale() const;
				// The backdrop needs a swap chain with alpha.
				bool transparent() const;
				// "normal", "maximized", "minimized" or "fullscreen".
				std::string state() const;

				// Borderless full screen on the window's monitor.
				void set_fullscreen(bool on);
				bool fullscreen() const;
				// Client size in DIPs.
				void set_size(int width, int height);
				void set_min_size(int width, int height);
				void center();
				void set_always_on_top(bool on);
				void set_theme(title_theme t);
				void set_title(const std::wstring& title);
				void set_background_color(int32_t rgb);
				void set_aspect_ratio(double ratio);
				// Takes effect while the window is active; given back to the system while it isn't or while it's dragged.
				void set_cursor_mode(cursor_mode mode);
				cursor_mode cursor() const;
				// The monitor that has most of the window.
				HMONITOR monitor() const;
				// Content of a layered window: a memory DC with a premultiplied 32-bit bitmap, placed at pos in screen pixels.
				bool present_layered(HDC source, POINT pos, SIZE size, BYTE alpha = 255);
				void destroy();
				// Detaches the HWND: it keeps living, its messages go to DefWindowProc, and no more events are called.
				HWND release();

				struct impl;

			private:
				window();
				std::unique_ptr<impl> m;
		};

		// A message-only window: a PostMessage and timer target on the thread that made it.
		class message_window
		{
			public:
				using handler = std::function<LRESULT(UINT msg, WPARAM wp, LPARAM lp, bool& handled)>;
				static std::unique_ptr<message_window> create(handler h, const wchar_t* class_name = L"YurbaDisplayMessages");
				~message_window();
				message_window(const message_window&) = delete;
				message_window& operator=(const message_window&) = delete;

				HWND hwnd() const;
				void set_handler(handler h);

				struct impl;

			private:
				message_window();
				std::unique_ptr<impl> m;
		};

		// Windows is set to dark mode for apps.
		bool system_dark();
		// The exe's first icon at this size, or the default application icon.
		HICON app_icon(int size);
	} // namespace display
} // namespace yurba
