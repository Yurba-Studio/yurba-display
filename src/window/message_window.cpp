#include <yurba/display/window.h>

namespace yurba
{
	namespace display
	{
		struct message_window::impl
		{
				handler h;
				HWND hwnd = nullptr;

				static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
				{
					if(msg == WM_NCCREATE) SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR) ((CREATESTRUCTW*) lp)->lpCreateParams);

					auto* m = (impl*) GetWindowLongPtrW(hwnd, GWLP_USERDATA);

					if(m && msg == WM_NCDESTROY)
					{
						SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
						m->hwnd = nullptr;
					}
					else if(m && m->h)
					{
						bool handled = false;
						LRESULT r = m->h(msg, wp, lp, handled);
						if(handled) return r;
					}

					return DefWindowProcW(hwnd, msg, wp, lp);
				}
		};

		message_window::message_window() : m(new impl)
		{
		}

		message_window::~message_window()
		{
			if(m->hwnd) DestroyWindow(m->hwnd);
		}

		std::unique_ptr<message_window> message_window::create(handler h, const wchar_t* class_name)
		{
			HINSTANCE inst = GetModuleHandleW(nullptr);
			WNDCLASSEXW wc{sizeof(wc)};
			if(!GetClassInfoExW(inst, class_name, &wc))
			{
				wc = {sizeof(wc)};
				wc.lpfnWndProc = impl::proc;
				wc.hInstance = inst;
				wc.lpszClassName = class_name;

				if(!RegisterClassExW(&wc)) return nullptr;
			}

			std::unique_ptr<message_window> w(new message_window);
			w->m->h = std::move(h);

			w->m->hwnd = CreateWindowExW(0, class_name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, w->m.get());
			if(!w->m->hwnd) return nullptr;

			return w;
		}

		HWND message_window::hwnd() const
		{
			return m->hwnd;
		}

		void message_window::set_handler(handler h)
		{
			m->h = std::move(h);
		}
	} // namespace display
} // namespace yurba
