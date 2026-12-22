#include <yurba/display/image.h>

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace yurba
{
	namespace display
	{
		namespace
		{
			// Keeps the MTA alive for the whole process instead of calling CoInitializeEx on the decoding thread. Decoding
			// runs on system thread pool workers too, and a worker left in the MTA breaks later pool tasks that need their
			// own apartment: the shell's Save dialog waited forever for one such task.
			void keep_mta_alive()
			{
				static std::once_flag once;
				std::call_once(once,
				               []
				               {
								   CO_MTA_USAGE_COOKIE cookie = nullptr;
								   CoIncrementMTAUsage(&cookie);
							   });
			}

			// kept per thread so the codecs it loads stay loaded
			IWICImagingFactory* thread_factory()
			{
				struct holder
				{
						ComPtr<IWICImagingFactory> factory;

						holder()
						{
							keep_mta_alive();
							CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
						}
				};

				thread_local holder h;
				return h.factory.Get();
			}

			const GUID& wic_format(pixel_format format)
			{
				switch(format)
				{
				case pixel_format::gray8:
					return GUID_WICPixelFormat8bppGray;
				case pixel_format::gray16:
					return GUID_WICPixelFormat16bppGray;
				case pixel_format::rgb8:
					return GUID_WICPixelFormat24bppRGB;
				case pixel_format::rgba8:
					return GUID_WICPixelFormat32bppRGBA;
				case pixel_format::bgra8:
					return GUID_WICPixelFormat32bppBGRA;
				default:
					return GUID_WICPixelFormat32bppPBGRA;
				}
			}

			// the first frame converted to format; null if unreadable
			ComPtr<IWICBitmapSource> open(const void* data, size_t size, pixel_format format, uint32_t& width, uint32_t& height)
			{
				IWICImagingFactory* factory = thread_factory();
				if(!factory || !data || size == 0 || size > 0xffffffffu) return nullptr;

				ComPtr<IWICStream> stream;
				if(FAILED(factory->CreateStream(&stream)) ||
				   FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(data)), static_cast<DWORD>(size))))
				{
					return nullptr;
				}

				ComPtr<IWICBitmapDecoder> decoder;
				if(FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
				{
					return nullptr;
				}

				ComPtr<IWICBitmapFrameDecode> frame;
				if(FAILED(decoder->GetFrame(0, &frame))) return nullptr;

				ComPtr<IWICFormatConverter> converter;
				if(FAILED(factory->CreateFormatConverter(&converter)) ||
				   FAILED(converter->Initialize(frame.Get(), wic_format(format), WICBitmapDitherTypeNone, nullptr, 0.0,
				                                WICBitmapPaletteTypeMedianCut)))
				{
					return nullptr;
				}

				UINT w = 0;
				UINT h = 0;
				converter->GetSize(&w, &h);
				width = w;
				height = h;
				return converter;
			}

			bool read_file(const std::wstring& path, std::string& out)
			{
				HANDLE file =
					CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
				if(file == INVALID_HANDLE_VALUE) return false;

				LARGE_INTEGER size{};
				bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < 0x7fffffff;
				if(ok)
				{
					out.resize(static_cast<size_t>(size.QuadPart));
					DWORD got = 0;
					ok = ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
				}

				CloseHandle(file);
				return ok;
			}

			std::wstring widen(const std::string& s)
			{
				const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
				std::wstring w(n, L'\0');
				MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
				return w;
			}
		} // namespace

		size_t bytes_per_pixel(pixel_format format)
		{
			switch(format)
			{
			case pixel_format::gray8:
				return 1;
			case pixel_format::gray16:
				return 2;
			case pixel_format::rgb8:
				return 3;
			default:
				return 4;
			}
		}

		bool decode_image_to(const void* data, size_t size, pixel_format format, const image_target& target, const decode_options& options)
		{
			uint32_t w = 0;
			uint32_t h = 0;
			ComPtr<IWICBitmapSource> source = open(data, size, format, w, h);
			if(!source) return false;

			if(!w || !h || w > options.max_side || h > options.max_side || uint64_t(w) * h > options.max_pixels) return false;

			void* into = target(w, h);
			if(!into) return false;

			const size_t stride = size_t(w) * bytes_per_pixel(format);
			return SUCCEEDED(
				source->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(stride * h), static_cast<BYTE*>(into)));
		}

		image decode_image(const void* data, size_t size, pixel_format format, const decode_options& options)
		{
			image out;
			const bool ok = decode_image_to(
				data, size, format,
				[&](uint32_t w, uint32_t h)
				{
					out.width = w;
					out.height = h;
					out.format = format;
					out.pixels.resize(size_t(w) * h * bytes_per_pixel(format));
					return static_cast<void*>(out.pixels.data());
				},
				options);

			if(!ok) out = {};
			return out;
		}

		image load_image(const std::wstring& path, pixel_format format, const decode_options& options)
		{
			std::string bytes;
			if(!read_file(path, bytes)) return {};

			return decode_image(bytes.data(), bytes.size(), format, options);
		}

		image load_image(const std::string& utf8_path, pixel_format format, const decode_options& options)
		{
			return load_image(widen(utf8_path), format, options);
		}

		bool image_size(const void* data, size_t size, uint32_t& width, uint32_t& height)
		{
			return open(data, size, pixel_format::pbgra8, width, height) != nullptr;
		}

		bool encode_image(const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format,
		                  image_container container, std::string& out, float quality)
		{
			out.clear();

			IWICImagingFactory* factory = thread_factory();
			if(!factory || !pixels || !width || !height || format == pixel_format::gray16) return false;

			// what WIC is given: 8-bit grey, BGR for JPEG, BGRA for PNG. A JPEG has no alpha: colours are put over black,
			// which premultiplied pixels already are.
			const bool jpeg = container == image_container::jpeg;
			const bool gray = format == pixel_format::gray8;
			const size_t out_bpp = gray ? 1 : jpeg ? 3 : 4;
			const size_t out_stride = size_t(width) * out_bpp;
			std::vector<uint8_t> buf(out_stride * height);

			for(uint32_t y = 0; y < height; y++)
			{
				const uint8_t* row = static_cast<const uint8_t*>(pixels) + y * stride;
				uint8_t* dst = buf.data() + y * out_stride;

				if(gray)
				{
					std::memcpy(dst, row, width);
					continue;
				}

				for(uint32_t x = 0; x < width; x++)
				{
					uint8_t b;
					uint8_t g;
					uint8_t r;
					uint8_t a;
					if(format == pixel_format::rgb8)
					{
						const uint8_t* s = row + x * 3;
						r = s[0];
						g = s[1];
						b = s[2];
						a = 255;
					}
					else if(format == pixel_format::rgba8)
					{
						const uint8_t* s = row + x * 4;
						r = s[0];
						g = s[1];
						b = s[2];
						a = s[3];
					}
					else
					{
						const uint8_t* s = row + x * 4;
						b = s[0];
						g = s[1];
						r = s[2];
						a = s[3];
					}

					const bool premultiplied = format == pixel_format::pbgra8;
					uint8_t* d = dst + x * out_bpp;
					if(jpeg)
					{
						const auto over_black = [&](uint8_t c)
						{
							return premultiplied ? c : static_cast<uint8_t>((c * a + 127) / 255);
						};
						d[0] = over_black(b);
						d[1] = over_black(g);
						d[2] = over_black(r);
						continue;
					}

					if(premultiplied)
					{
						const auto straight = [&](uint8_t c)
						{
							return a ? static_cast<uint8_t>(std::min(255u, (c * 255u + a / 2) / a)) : uint8_t(0);
						};
						b = straight(b);
						g = straight(g);
						r = straight(r);
					}

					d[0] = b;
					d[1] = g;
					d[2] = r;
					d[3] = a;
				}
			}

			ComPtr<IStream> stream;
			if(FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;

			ComPtr<IWICBitmapEncoder> encoder;
			if(FAILED(factory->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder)) ||
			   FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
			{
				return false;
			}

			ComPtr<IWICBitmapFrameEncode> frame;
			ComPtr<IPropertyBag2> props;
			if(FAILED(encoder->CreateNewFrame(&frame, &props))) return false;

			if(jpeg && props)
			{
				PROPBAG2 option = {};
				option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");

				VARIANT v;
				VariantInit(&v);
				v.vt = VT_R4;
				v.fltVal = std::clamp(quality, 0.0f, 1.0f);

				props->Write(1, &option, &v);
			}

			if(FAILED(frame->Initialize(props.Get()))) return false;

			frame->SetSize(width, height);

			WICPixelFormatGUID wf = gray ? GUID_WICPixelFormat8bppGray : jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
			frame->SetPixelFormat(&wf);

			if(FAILED(frame->WritePixels(height, static_cast<UINT>(out_stride), static_cast<UINT>(buf.size()), buf.data()))) return false;

			if(FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;

			HGLOBAL mem = nullptr;
			if(FAILED(GetHGlobalFromStream(stream.Get(), &mem))) return false;

			STATSTG st = {};
			stream->Stat(&st, STATFLAG_NONAME);

			if(const char* p = static_cast<const char*>(GlobalLock(mem)))
			{
				out.assign(p, static_cast<size_t>(st.cbSize.QuadPart));
				GlobalUnlock(mem);
			}

			return !out.empty();
		}

		bool scale_image(const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format, uint32_t new_width,
		                 uint32_t new_height, void* out)
		{
			if(bytes_per_pixel(format) != 4 || !pixels || !out || width == 0 || height == 0 || new_width == 0 || new_height == 0)
				return false;

			IWICImagingFactory* factory = thread_factory();
			ComPtr<IWICBitmap> source;
			ComPtr<IWICBitmapScaler> scaler;
			if(!factory ||
			   FAILED(factory->CreateBitmapFromMemory(width, height, wic_format(format), static_cast<UINT>(stride),
			                                          static_cast<UINT>(stride * height), static_cast<BYTE*>(const_cast<void*>(pixels)),
			                                          &source)) ||
			   FAILED(factory->CreateBitmapScaler(&scaler)) ||
			   FAILED(scaler->Initialize(source.Get(), new_width, new_height, WICBitmapInterpolationModeFant)))
				return false;

			const UINT row = new_width * 4;
			return SUCCEEDED(scaler->CopyPixels(nullptr, row, row * new_height, static_cast<BYTE*>(out)));
		}

		bool save_image(const std::wstring& path, const void* pixels, uint32_t width, uint32_t height, size_t stride, pixel_format format,
		                image_container container, float quality)
		{
			std::string bytes;
			if(!encode_image(pixels, width, height, stride, format, container, bytes, quality)) return false;

			HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if(file == INVALID_HANDLE_VALUE) return false;

			DWORD written = 0;
			const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
			CloseHandle(file);
			return ok;
		}

		bool save_image(const std::string& utf8_path, const void* pixels, uint32_t width, uint32_t height, size_t stride,
		                pixel_format format, image_container container, float quality)
		{
			return save_image(widen(utf8_path), pixels, width, height, stride, format, container, quality);
		}
	} // namespace display
} // namespace yurba
