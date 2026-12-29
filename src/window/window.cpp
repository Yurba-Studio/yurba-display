#include <yurba/display/window.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef HID_USAGE_PAGE_GENERIC
#define HID_USAGE_PAGE_GENERIC  0x01
#define HID_USAGE_GENERIC_MOUSE 0x02
#endif

namespace yurba
{
	namespace display
	{
		namespace
		{
			const UINT_PTR size_move_timer = 0x59440001; // an id the program is unlikely to use

			struct icon_request
			{
					int size = 0;
					HICON icon = nullptr;
			};

			// the name is gone after the enumeration, so the icon is loaded here
			BOOL CALLBACK load_first_icon(HMODULE mod, LPCWSTR, LPWSTR name, LONG_PTR param)
			{
				auto& request = *reinterpret_cast<icon_request*>(param);
				request.icon = (HICON) LoadImageW(mod, name, IMAGE_ICON, request.size, request.size, LR_DEFAULTCOLOR);
				return FALSE;
			}

			int frame_x(UINT dpi)
			{
				return GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
			}

			int frame_y(UINT dpi)
			{
				return GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
			}

			// The resize edges of a frameless window: outside what is seen of it, as those of other windows. The top one is
			// inside, since a non-client top would show a title bar.
			RECT outside_edges(const window_options& o, UINT dpi)
			{
				if(o.frame || o.popup || o.parent || !o.resizable) return {};
				return {frame_x(dpi), 0, frame_x(dpi), frame_y(dpi)};
			}

			void grow(RECT& r, const RECT& edges)
			{
				r.left -= edges.left;
				r.top -= edges.top;
				r.right += edges.right;
				r.bottom += edges.bottom;
			}

			LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
		} // namespace

		bool system_dark()
		{
			DWORD light = 1;
			DWORD size = sizeof(light);

			const LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
			                               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);

			return r == ERROR_SUCCESS && light == 0;
		}

		HICON app_icon(int size)
		{
			icon_request request;
			request.size = size;
			EnumResourceNamesW(GetModuleHandleW(nullptr), RT_GROUP_ICON, load_first_icon, reinterpret_cast<LONG_PTR>(&request));
			return request.icon ? request.icon : LoadIcon(nullptr, IDI_APPLICATION);
		}

		struct window::impl
		{
				window* self = nullptr;
				window_events* events = nullptr;
				window_options opt;
				HWND hwnd = nullptr;
				bool transparent = false;
				int width = 1;
				int height = 1;
				float scale = 1;
				bool fullscreen = false;
				// what full screen replaced, to put it back
				LONG_PTR saved_style = 0;
				LONG_PTR saved_ex_style = 0;
				RECT saved_rect{};
				bool saved_maximized = false;
				// on_resize() already ran during the last SetWindowPos
				bool resized = false;
				HMONITOR mon = nullptr;
				// set when this is deleted, for the innermost watch
				bool* dead = nullptr;
				bool destroying = false;

				cursor_mode cursor = cursor_mode::normal;
				bool active = false;
				bool size_move = false;
				bool clipped = false;
				bool raw = false;
				// where a locked cursor goes back to, once it was held in the middle
				POINT saved_cursor{};
				bool held = false;
				// last position of a mouse that reports positions (remote desktop, virtual machines)
				bool have_abs = false;
				int abs_x = 0;
				int abs_y = 0;

				~impl()
				{
					if(dead) *dead = true;
					if(clipped) ClipCursor(nullptr);
					register_raw(false);
					if(hwnd) SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
				}

				bool child() const { return opt.parent != nullptr; }

				// popups and children: no frame, DPI or backdrop handling
				bool plain() const { return opt.popup || child(); }

				DWORD style() const { return (DWORD) GetWindowLongW(hwnd, GWL_STYLE); }

				DWORD ex_style() const { return (DWORD) GetWindowLongW(hwnd, GWL_EXSTYLE); }

				bool caption_less() const { return opt.frame && !opt.caption; }

				void apply_backdrop()
				{
					if(child()) return;

					if(opt.corner != corners::system)
					{
						int pref = opt.corner == corners::round ? 2 : opt.corner == corners::round_small ? 3 : 1;

						DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
					}

					if(opt.popup) return;

					if(!opt.frame || transparent)
					{
						// one pixel of frame keeps the shadow of a frameless window
						MARGINS m = transparent ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 1, 0};

						DwmExtendFrameIntoClientArea(hwnd, &m);
					}

					if(opt.background == backdrop::mica || opt.background == backdrop::acrylic)
					{
						int type = opt.background == backdrop::mica ? 2 : 3;

						DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof(type));
					}
				}

				void apply_theme()
				{
					BOOL dark = opt.theme == title_theme::dark || (opt.theme == title_theme::system && system_dark());

					DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
				}

				// from the client area to the whole window
				void add_frame(RECT& r, UINT dpi) const
				{
					const LONG top = r.top;

					if(opt.frame) AdjustWindowRectExForDpi(&r, style(), FALSE, ex_style(), dpi);
					if(caption_less()) r.top = top;
					grow(r, outside_edges(opt, dpi));
				}

				// Outer size of a w x h DIP client area.
				SIZE outer(int w, int h, UINT dpi) const
				{
					float s = dpi / 96.0f;
					RECT r = {0, 0, (LONG) std::lround(w * s), (LONG) std::lround(h * s)};
					add_frame(r, dpi);

					return {r.right - r.left, r.bottom - r.top};
				}

				// Keeps the client area's aspect ratio while an edge is dragged.
				void keep_aspect(WPARAM edge, RECT* r)
				{
					RECT probe = {0, 0, 100, 100};
					add_frame(probe, GetDpiForWindow(hwnd));

					const int fw = probe.right - probe.left - 100;
					const int fh = probe.bottom - probe.top - 100;

					int w = r->right - r->left - fw;
					int h = r->bottom - r->top - fh;

					if(edge == WMSZ_TOP || edge == WMSZ_BOTTOM)
						w = (int) std::lround(h * opt.aspect_ratio);
					else
						h = (int) std::lround(w / opt.aspect_ratio);

					w += fw;
					h += fh;

					if(edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT)
						r->left = r->right - w;
					else
						r->right = r->left + w;

					if(edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT)
						r->top = r->bottom - h;
					else
						r->bottom = r->top + h;
				}

				LRESULT client_hit_test(int sx, int sy)
				{
					POINT p = {sx, sy};
					ScreenToClient(hwnd, &p);
					return events->on_hit_test(*self, p.x, p.y);
				}

				// Invisible resize borders of a frameless window: left, right and bottom are outside the client area. A
				// corner reaches twice as far along its sides, else it would be a few pixels.
				LRESULT frameless_edge(int sx, int sy)
				{
					RECT wr;
					GetWindowRect(hwnd, &wr);
					const int b = frame_x(GetDpiForWindow(hwnd));

					const bool l = sx < wr.left + b;
					const bool r = sx >= wr.right - b;
					const bool t = sy < wr.top + b;
					const bool btm = sy >= wr.bottom - b;
					if(!l && !r && !t && !btm) return HTCLIENT;

					const bool near_left = sx < wr.left + b * 2;
					const bool near_right = sx >= wr.right - b * 2;
					const bool near_top = sy < wr.top + b * 2;
					const bool near_bottom = sy >= wr.bottom - b * 2;

					if(near_top && near_left) return HTTOPLEFT;
					if(near_top && near_right) return HTTOPRIGHT;
					if(near_bottom && near_left) return HTBOTTOMLEFT;
					if(near_bottom && near_right) return HTBOTTOMRIGHT;
					if(t) return HTTOP;
					if(btm) return HTBOTTOM;
					return l ? HTLEFT : HTRIGHT;
				}

				// Without a title bar the top border lies inside the client area: its first rows resize.
				LRESULT caption_less_top(int sx, int sy)
				{
					POINT p = {sx, sy};
					ScreenToClient(hwnd, &p);

					const UINT dpi = GetDpiForWindow(hwnd);
					if(p.y >= GetSystemMetricsForDpi(SM_CYFRAME, dpi)) return HTCLIENT;

					RECT cr;
					GetClientRect(hwnd, &cr);
					const int corner = GetSystemMetricsForDpi(SM_CXSIZE, dpi);

					if(p.x < corner) return HTTOPLEFT;
					if(p.x >= cr.right - corner) return HTTOPRIGHT;
					return HTTOP;
				}

				LRESULT hit_test(int sx, int sy)
				{
					if(opt.click_through) return HTTRANSPARENT;
					if(fullscreen) return HTCLIENT;
					if(plain()) return client_hit_test(sx, sy);

					const bool can_resize = opt.resizable && !IsZoomed(hwnd);

					if(!opt.frame)
					{
						// buttons the program draws reach over the resize edge at the top
						const LRESULT inside = client_hit_test(sx, sy);
						if(inside == HTMINBUTTON || inside == HTMAXBUTTON || inside == HTCLOSE) return inside;

						if(can_resize)
							if(LRESULT edge = frameless_edge(sx, sy); edge != HTCLIENT) return edge;

						return inside;
					}
					else
					{
						if(LRESULT r = DefWindowProcW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(sx, sy)); r != HTCLIENT) return r;
						if(caption_less() && can_resize)
							if(LRESULT edge = caption_less_top(sx, sy); edge != HTCLIENT) return edge;
					}

					return client_hit_test(sx, sy);
				}

				LRESULT calc_size(WPARAM wp, LPARAM lp)
				{
					auto p = (NCCALCSIZE_PARAMS*) lp;
					const bool maximized = IsZoomed(hwnd) && !fullscreen;

					if(!opt.frame)
					{
						// A maximized window's frame hangs off the monitor; keep the client area on it.
						if(maximized)
						{
							const UINT dpi = GetDpiForWindow(hwnd);
							p->rgrc[0].left += frame_x(dpi);
							p->rgrc[0].right -= frame_x(dpi);
							p->rgrc[0].top += frame_y(dpi);
							p->rgrc[0].bottom -= frame_y(dpi);
						}
						else if(!fullscreen)
						{
							const RECT edges = outside_edges(opt, GetDpiForWindow(hwnd));
							p->rgrc[0].left += edges.left;
							p->rgrc[0].right -= edges.right;
							p->rgrc[0].bottom -= edges.bottom;
						}

						return 0;
					}

					const LONG top = p->rgrc[0].top;
					LRESULT r = DefWindowProcW(hwnd, WM_NCCALCSIZE, wp, lp);
					p->rgrc[0].top = top + (maximized ? frame_y(GetDpiForWindow(hwnd)) : 0);

					return r;
				}

				void erase_background(HDC dc)
				{
					RECT cr;
					GetClientRect(hwnd, &cr);

					const int32_t c = opt.background_color;
					HBRUSH brush = CreateSolidBrush(RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF));

					FillRect(dc, &cr, brush);
					DeleteObject(brush);
				}

				void dpi_changed(WPARAM wp, const RECT& r, const bool& dead)
				{
					scale = HIWORD(wp) / 96.0f;

					resized = false;
					SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
					if(dead) return;

					// the scale changed even if the size in pixels didn't
					if(!resized) events->on_resize(*self, width, height, scale);
				}

				void register_raw(bool on)
				{
					if(on == raw) return;

					RAWINPUTDEVICE d{HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_MOUSE, on ? 0u : DWORD(RIDEV_REMOVE), on ? hwnd : nullptr};

					if(RegisterRawInputDevices(&d, 1, sizeof(d)) || !on) raw = on;

					have_abs = false;
				}

				// Holds the cursor in the client area, or still in its middle, while the window is active.
				void apply_cursor()
				{
					const bool hold = (cursor == cursor_mode::confined || cursor == cursor_mode::locked) && active && !size_move && hwnd &&
					                  !IsIconic(hwnd);

					if(hold)
					{
						RECT r;
						GetClientRect(hwnd, &r);
						MapWindowPoints(hwnd, nullptr, (POINT*) &r, 2);

						if(cursor == cursor_mode::locked)
						{
							const LONG x = (r.left + r.right) / 2;
							const LONG y = (r.top + r.bottom) / 2;
							r = {x, y, x + 1, y + 1};
							held = true;
						}

						ClipCursor(&r);
						clipped = true;
					}
					else if(clipped)
					{
						ClipCursor(nullptr);
						clipped = false;
					}

					register_raw(cursor == cursor_mode::locked && hwnd);
				}

				// Asks WM_SETCURSOR again when the cursor is over the client area.
				void refresh_cursor()
				{
					POINT p;
					if(!GetCursorPos(&p) || WindowFromPoint(p) != hwnd) return;

					const bool set = SendMessageW(hwnd, WM_SETCURSOR, (WPARAM) hwnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)) != 0;

					// nobody answered and the cursor is still the hidden one
					if(!set && !GetCursor()) SetCursor(LoadCursor(nullptr, IDC_ARROW));
				}

				void mouse_input(HRAWINPUT input)
				{
					RAWINPUT ri;
					UINT size = sizeof(ri);
					if(GetRawInputData(input, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == UINT(-1) ||
					   ri.header.dwType != RIM_TYPEMOUSE)
						return;

					const RAWMOUSE& m = ri.data.mouse;
					int dx = m.lLastX;
					int dy = m.lLastY;

					if(m.usFlags & MOUSE_MOVE_ABSOLUTE)
					{
						// 0..65535 across the screen, or across all monitors
						const bool all = m.usFlags & MOUSE_VIRTUAL_DESKTOP;
						const int x = int(m.lLastX / 65535.0 * GetSystemMetrics(all ? SM_CXVIRTUALSCREEN : SM_CXSCREEN));
						const int y = int(m.lLastY / 65535.0 * GetSystemMetrics(all ? SM_CYVIRTUALSCREEN : SM_CYSCREEN));

						dx = have_abs ? x - abs_x : 0;
						dy = have_abs ? y - abs_y : 0;

						have_abs = true;
						abs_x = x;
						abs_y = y;
					}

					if((dx || dy) && cursor == cursor_mode::locked && active) events->on_mouse_delta(*self, dx, dy);
				}

				void check_monitor()
				{
					HMONITOR now = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
					if(now == mon) return;

					mon = now;
					events->on_monitor(*self);
				}

				// dead is set if this is deleted during the call; nothing of it may be touched then.
				LRESULT proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, const bool& dead)
				{
					if(msg == WM_DESTROY)
					{
						// before any callback, which may delete the window
						destroying = true;

						KillTimer(hwnd, size_move_timer);
						if(clipped) ClipCursor(nullptr);
						clipped = false;
						register_raw(false);
					}

					if(child())
					{
						bool handled = false;
						const LRESULT r = events->on_message(*self, msg, wp, lp, handled);
						if(handled) return r;
						if(dead) return DefWindowProcW(h, msg, wp, lp);
					}

					switch(msg)
					{
					case WM_NCCALCSIZE:
						if(wp && !plain() && (!opt.frame || caption_less())) return calc_size(wp, lp);
						break;

					case WM_NCHITTEST:
						return hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));

					case WM_GETOBJECT:
						// the resize edges make Windows tell screen readers of a title bar that isn't there
						if(!opt.frame && (LONG) lp == OBJID_TITLEBAR) return (LRESULT) E_FAIL;
						break;

					case WM_MOUSEACTIVATE:
						if(!opt.activate) return MA_NOACTIVATE;
						break;

					case WM_SIZING:
						if(opt.aspect_ratio > 0)
						{
							keep_aspect(wp, (RECT*) lp);
							return TRUE;
						}
						break;

					case WM_GETMINMAXINFO:
						if(opt.min_width > 0 || opt.min_height > 0)
						{
							auto mmi = (MINMAXINFO*) lp;
							SIZE s = outer(opt.min_width, opt.min_height, GetDpiForWindow(hwnd));

							mmi->ptMinTrackSize.x = s.cx;
							mmi->ptMinTrackSize.y = s.cy;
							return 0;
						}
						break;

					case WM_SIZE:
						if(wp == SIZE_MINIMIZED)
							events->on_minimize(*self);
						else
						{
							width = std::max(1, (int) LOWORD(lp));
							height = std::max(1, (int) HIWORD(lp));
							resized = true;
							events->on_resize(*self, width, height, scale);
						}

						if(!dead) events->on_state(*self);
						return 0;

					case WM_WINDOWPOSCHANGED:
						if(clipped) apply_cursor();
						if(!child()) check_monitor();
						if(dead) return DefWindowProcW(h, msg, wp, lp);
						break;

					case WM_DISPLAYCHANGE:
						if(clipped) apply_cursor();
						events->on_monitor(*self);
						if(dead) return DefWindowProcW(h, msg, wp, lp);
						break;

					case WM_ACTIVATE:
						active = LOWORD(wp) != WA_INACTIVE;
						apply_cursor();
						break;

					case WM_SETCURSOR:
						if(LOWORD(lp) == HTCLIENT && (cursor == cursor_mode::hidden || cursor == cursor_mode::locked))
						{
							SetCursor(nullptr);
							return TRUE;
						}
						break;

					case WM_INPUT:
						if(raw) mouse_input((HRAWINPUT) lp);
						if(dead) return DefWindowProcW(h, msg, wp, lp);
						break;

					case WM_DPICHANGED:
						if(opt.popup) break; // popups are placed in pixels by the program
						dpi_changed(wp, *(RECT*) lp, dead);
						return 0;

					case WM_ENTERSIZEMOVE:
						SetTimer(hwnd, size_move_timer, 16, nullptr);
						size_move = true;
						apply_cursor();
						break;

					case WM_EXITSIZEMOVE:
						KillTimer(hwnd, size_move_timer);
						size_move = false;
						apply_cursor();
						break;

					case WM_TIMER:
						if(wp == size_move_timer)
						{
							events->on_size_move_tick(*self);
							return 0;
						}
						break;

					case WM_ERASEBKGND:
						if(opt.background_color >= 0) erase_background((HDC) wp);
						return 1;

					case WM_PAINT:
					{
						// Not ValidateRect: after PrintWindow on a hidden window it leaves WM_PAINT in the queue, and the message
						// loop never ends. BeginPaint sends WM_ERASEBKGND where needed.
						PAINTSTRUCT ps;
						BeginPaint(hwnd, &ps);
						EndPaint(hwnd, &ps);
						return 0;
					}

					case WM_SETTINGCHANGE:
						if(lp && !wcscmp((const wchar_t*) lp, L"ImmersiveColorSet")) apply_theme();
						break;

					case WM_DESTROY:
						events->on_destroy(*self);
						return 0;
					}

					if(child()) return DefWindowProcW(h, msg, wp, lp);

					bool handled = false;
					const LRESULT r = events->on_message(*self, msg, wp, lp, handled);
					return handled ? r : DefWindowProcW(h, msg, wp, lp);
				}
		};

		namespace
		{
			// The window may be deleted inside a callback: whoever goes on after one has a watch of its own, and a deletion
			// marks the watches it is nested in too.
			struct watch
			{
					window::impl* w;
					bool* outer;
					bool dead = false;

					explicit watch(window::impl* of) : w(of), outer(of->dead) { w->dead = &dead; }

					~watch()
					{
						if(!dead)
							w->dead = outer;
						else if(outer)
							*outer = true;
					}

					watch(const watch&) = delete;
					watch& operator=(const watch&) = delete;
			};

			LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
			{
				if(msg == WM_NCCREATE)
				{
					auto w = (window::impl*) ((CREATESTRUCTW*) lp)->lpCreateParams;

					w->hwnd = h;
					SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR) w);
					EnableNonClientDpiScaling(h);
				}

				auto w = (window::impl*) GetWindowLongPtrW(h, GWLP_USERDATA);
				if(!w) return DefWindowProcW(h, msg, wp, lp);

				watch life(w);
				if(msg != WM_NCDESTROY) return w->proc(h, msg, wp, lp, life.dead);

				SetWindowLongPtrW(h, GWLP_USERDATA, 0);
				bool handled = false;
				const LRESULT r = w->events->on_message(*w->self, msg, wp, lp, handled);

				if(!life.dead) w->hwnd = nullptr;
				return handled ? r : DefWindowProcW(h, msg, wp, lp);
			}

			bool register_class(const window_options& o)
			{
				WNDCLASSEXW wc{sizeof(wc)};
				if(GetClassInfoExW(GetModuleHandleW(nullptr), o.class_name, &wc)) return true;

				wc.cbSize = sizeof(wc);
				wc.style = o.double_clicks ? CS_DBLCLKS : 0;
				wc.lpfnWndProc = wndproc;
				wc.hInstance = GetModuleHandleW(nullptr);
				wc.lpszClassName = o.class_name;
				wc.hIcon = app_icon(GetSystemMetrics(SM_CXICON));
				wc.hIconSm = app_icon(GetSystemMetrics(SM_CXSMICON));
				wc.hCursor = o.arrow_cursor ? LoadCursor(nullptr, IDC_ARROW) : nullptr;

				return RegisterClassExW(&wc) != 0;
			}

			DWORD style_of(const window_options& o)
			{
				DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;

				if(!o.resizable) style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
				if(!o.maximizable) style &= ~WS_MAXIMIZEBOX;
				// without WS_SYSMENU, DWM's caption buttons don't show through a transparent title bar
				if(!o.frame) style &= ~WS_SYSMENU;

				return style;
			}

			DWORD ex_style_of(const window_options& o)
			{
				DWORD ex = o.no_redirection ? WS_EX_NOREDIRECTIONBITMAP : 0;

				if(!o.taskbar) ex |= WS_EX_TOOLWINDOW;
				if(o.always_on_top) ex |= WS_EX_TOPMOST;
				if(!o.activate) ex |= WS_EX_NOACTIVATE;
				if(o.click_through) ex |= WS_EX_TRANSPARENT;
				if(o.layered) ex |= WS_EX_LAYERED;

				return ex;
			}

			// Outer rectangle for a new window: DIPs scaled for the target monitor, centred unless placed.
			RECT initial_rect(const window_options& o, DWORD style, DWORD ex)
			{
				POINT pt;
				if(o.x != INT32_MIN && o.y != INT32_MIN)
					pt = {o.x, o.y};
				else
					GetCursorPos(&pt);

				HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);

				UINT dx = 96;
				UINT dy = 96;
				GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy);
				const float s = dx / 96.0f;

				RECT r = {0, 0, (LONG) std::lround(o.width * s), (LONG) std::lround(o.height * s)};
				if(o.frame) AdjustWindowRectExForDpi(&r, style, FALSE, ex, dx);
				if(o.frame && !o.caption) r.top = 0;

				MONITORINFO mi{sizeof(mi)};
				GetMonitorInfoW(mon, &mi);
				const RECT work = mi.rcWork;

				const int w = std::min<int>(r.right - r.left, work.right - work.left);
				const int h = std::min<int>(r.bottom - r.top, work.bottom - work.top);

				if(o.width == 0 && o.height == 0) return {CW_USEDEFAULT, 0, CW_USEDEFAULT, 0};

				RECT placed = {o.x, o.y, o.x + w, o.y + h};
				if(o.x == INT32_MIN || o.y == INT32_MIN)
				{
					const int x = work.left + (work.right - work.left - w) / 2;
					const int y = work.top + (work.bottom - work.top - h) / 2;
					placed = {x, y, x + w, y + h};
				}

				grow(placed, outside_edges(o, dx));
				return placed;
			}
		} // namespace

		window::window() : m(new impl)
		{
		}

		window::~window()
		{
			destroy();
		}

		std::unique_ptr<window> window::create(const window_options& o, window_events* events)
		{
			static window_events none;

			if(!register_class(o)) return nullptr;

			std::unique_ptr<window> w(new window);
			auto& m = *w->m;
			m.self = w.get();
			m.events = events ? events : &none;
			m.opt = o;

			const DWORD ex = ex_style_of(o);
			HINSTANCE inst = GetModuleHandleW(nullptr);

			if(o.popup || o.parent)
			{
				m.opt.frame = false;
				m.opt.background = backdrop::none;

				const int x = o.x == INT32_MIN ? 0 : o.x;
				const int y = o.y == INT32_MIN ? 0 : o.y;

				if(o.parent)
					CreateWindowExW(o.click_through ? WS_EX_TRANSPARENT : 0, o.class_name, o.title.c_str(), WS_CHILD | WS_CLIPSIBLINGS, x,
					                y, o.width, o.height, o.parent, nullptr, inst, &m);
				else
					CreateWindowExW(ex, o.class_name, o.title.c_str(), WS_POPUP, x, y, o.width, o.height, o.owner, nullptr, inst, &m);
			}
			else
			{
				if(m.opt.background == backdrop::transparent && o.frame) m.opt.background = backdrop::none;

				m.transparent = m.opt.background != backdrop::none;

				const DWORD style = style_of(o);
				const RECT r = initial_rect(o, style, ex);

				const int w = r.left == CW_USEDEFAULT ? CW_USEDEFAULT : r.right - r.left;
				const int h = r.left == CW_USEDEFAULT ? 0 : r.bottom - r.top;

				CreateWindowExW(ex, o.class_name, o.title.c_str(), style, r.left, r.top, w, h, o.owner, nullptr, inst, &m);
			}

			if(!m.hwnd) return nullptr;

			m.scale = GetDpiForWindow(m.hwnd) / 96.0f;
			m.mon = MonitorFromWindow(m.hwnd, MONITOR_DEFAULTTONEAREST);

			if(o.cloaked)
			{
				BOOL on = TRUE;
				DwmSetWindowAttribute(m.hwnd, DWMWA_CLOAK, &on, sizeof(on));
			}

			if(!o.animations)
			{
				BOOL off = TRUE;
				DwmSetWindowAttribute(m.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
			}

			// the first WM_NCCALCSIZE came before the window knew its options
			if(!m.plain() && (!o.frame || !o.caption))
				SetWindowPos(m.hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

			m.apply_backdrop();

			if(!m.plain()) m.apply_theme();

			RECT cr;
			GetClientRect(m.hwnd, &cr);
			m.width = std::max<int>(1, cr.right - cr.left);
			m.height = std::max<int>(1, cr.bottom - cr.top);

			return w;
		}

		HWND window::hwnd() const
		{
			return m->hwnd;
		}

		bool window::alive() const
		{
			return m->hwnd != nullptr;
		}

		const window_options& window::options() const
		{
			return m->opt;
		}

		int window::width() const
		{
			return m->width;
		}

		int window::height() const
		{
			return m->height;
		}

		float window::scale() const
		{
			return m->scale;
		}

		bool window::transparent() const
		{
			return m->transparent;
		}

		bool window::fullscreen() const
		{
			return m->fullscreen;
		}

		std::string window::state() const
		{
			if(m->fullscreen) return "fullscreen";
			if(!m->hwnd) return "normal";
			return IsIconic(m->hwnd) ? "minimized" : IsZoomed(m->hwnd) ? "maximized" : "normal";
		}

		void window::set_fullscreen(bool on)
		{
			if(on == m->fullscreen || !m->hwnd) return;

			HWND h = m->hwnd;
			watch life(m.get());

			if(on)
			{
				// Restore a maximized window first. Left maximized, Windows would refit it to the work area on a taskbar
				// or monitor change and later restore it to the wrong place.
				m->saved_maximized = IsZoomed(h) != FALSE;
				if(m->saved_maximized) SendMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
				if(life.dead) return;

				m->saved_style = GetWindowLongPtrW(h, GWL_STYLE);
				m->saved_ex_style = GetWindowLongPtrW(h, GWL_EXSTYLE);
				GetWindowRect(h, &m->saved_rect);

				MONITORINFO mi{sizeof(mi)};
				GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);

				m->fullscreen = true;

				const LONG_PTR edges = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;

				const LONG_PTR style = m->saved_style & ~(WS_CAPTION | WS_THICKFRAME);
				const LONG_PTR ex_style = m->saved_ex_style & ~edges;

				SetWindowLongPtrW(h, GWL_STYLE, style);
				SetWindowLongPtrW(h, GWL_EXSTYLE, ex_style);

				const RECT& r = mi.rcMonitor;
				SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
				             SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
			}
			else
			{
				m->fullscreen = false;

				const LONG_PTR style = m->saved_style;
				const LONG_PTR ex_style = m->saved_ex_style;
				const RECT r = m->saved_rect;
				const bool maximized = m->saved_maximized;

				SetWindowLongPtrW(h, GWL_STYLE, style);
				SetWindowLongPtrW(h, GWL_EXSTYLE, ex_style);
				SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
				             SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

				if(maximized) SendMessageW(h, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
			}

			if(!life.dead) m->events->on_state(*this);
		}

		void window::set_size(int width, int height)
		{
			if(!m->hwnd) return;

			SIZE s = m->outer(width, height, GetDpiForWindow(m->hwnd));

			SetWindowPos(m->hwnd, nullptr, 0, 0, s.cx, s.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		}

		void window::set_min_size(int width, int height)
		{
			m->opt.min_width = width;
			m->opt.min_height = height;
		}

		void window::center()
		{
			if(!m->hwnd) return;

			RECT wr;
			GetWindowRect(m->hwnd, &wr);

			MONITORINFO mi{sizeof(mi)};
			GetMonitorInfoW(MonitorFromWindow(m->hwnd, MONITOR_DEFAULTTONEAREST), &mi);
			RECT work = mi.rcWork;
			grow(work, outside_edges(m->opt, GetDpiForWindow(m->hwnd)));

			const int x = work.left + (work.right - work.left - (wr.right - wr.left)) / 2;
			const int y = work.top + (work.bottom - work.top - (wr.bottom - wr.top)) / 2;

			SetWindowPos(m->hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		}

		void window::set_always_on_top(bool on)
		{
			if(m->hwnd) SetWindowPos(m->hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		}

		void window::set_theme(title_theme t)
		{
			m->opt.theme = t;
			if(m->hwnd) m->apply_theme();
		}

		void window::set_title(const std::wstring& title)
		{
			m->opt.title = title;
			if(m->hwnd) SetWindowTextW(m->hwnd, title.c_str());
		}

		void window::set_background_color(int32_t rgb)
		{
			m->opt.background_color = rgb;
			if(m->hwnd) InvalidateRect(m->hwnd, nullptr, TRUE);
		}

		void window::set_aspect_ratio(double ratio)
		{
			m->opt.aspect_ratio = ratio;
		}

		void window::set_cursor_mode(cursor_mode mode)
		{
			if(mode == m->cursor || !m->hwnd) return;

			const cursor_mode was = m->cursor;
			if(mode == cursor_mode::locked) GetCursorPos(&m->saved_cursor);

			m->cursor = mode;
			m->active = GetActiveWindow() == m->hwnd;
			m->apply_cursor();

			// a locked cursor comes back where it was taken
			if(was == cursor_mode::locked && m->held) SetCursorPos(m->saved_cursor.x, m->saved_cursor.y);
			if(was == cursor_mode::locked) m->held = false;

			m->refresh_cursor();
		}

		cursor_mode window::cursor() const
		{
			return m->cursor;
		}

		HMONITOR window::monitor() const
		{
			return m->hwnd ? MonitorFromWindow(m->hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
		}

		bool window::present_layered(HDC source, POINT pos, SIZE size, BYTE alpha)
		{
			if(!m->hwnd || !source) return false;

			POINT src = {0, 0};
			BLENDFUNCTION blend = {AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};

			return UpdateLayeredWindow(m->hwnd, nullptr, &pos, &size, source, &src, 0, &blend, ULW_ALPHA) != FALSE;
		}

		void window::destroy()
		{
			if(m->hwnd && !m->destroying) DestroyWindow(m->hwnd);
		}

		HWND window::release()
		{
			HWND h = m->hwnd;
			if(!h) return nullptr;

			KillTimer(h, size_move_timer);
			if(m->clipped) ClipCursor(nullptr);
			m->clipped = false;
			m->register_raw(false);

			SetWindowLongPtrW(h, GWLP_USERDATA, 0);
			m->hwnd = nullptr;
			return h;
		}
	} // namespace display
} // namespace yurba
