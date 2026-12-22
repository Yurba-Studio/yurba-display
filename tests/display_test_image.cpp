// Called from display_test.cpp.
#include <yurba/display/image.h>
#include <thread>

using namespace yurba::display;

// display_test.cpp's
void gpu_check(bool ok, const char* what);
#define check gpu_check

void test_image()
{
	// 2x2 RGBA: red, half-transparent green, blue, clear
	const uint8_t src[16] = {255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 255, 0, 0, 0, 0};

	std::string png;
	check(encode_image(src, 2, 2, 8, pixel_format::rgba8, image_container::png, png) && png.size() > 8 && png.compare(1, 3, "PNG") == 0,
	      "image png encode");

	image rgba = decode_image(png.data(), png.size(), pixel_format::rgba8);
	check(rgba.width == 2 && rgba.height == 2 && rgba.pixels.size() == 16 && std::equal(src, src + 16, rgba.pixels.begin()),
	      "image png round trip rgba8");

	image bgra = decode_image(png.data(), png.size(), pixel_format::pbgra8);
	check(bgra.pixels.size() == 16 && bgra.pixels[2] == 255 && bgra.pixels[3] == 255 && bgra.pixels[5] == 128 && bgra.pixels[7] == 128,
	      "image premultiplied bgra");

	image rgb = decode_image(png.data(), png.size(), pixel_format::rgb8);
	check(rgb.pixels.size() == 12 && rgb.pixels[0] == 255 && rgb.pixels[8] == 255, "image rgb8");

	uint32_t w = 0;
	uint32_t h = 0;
	check(image_size(png.data(), png.size(), w, h) && w == 2 && h == 2, "image size");

	uint32_t into[4] = {};
	check(decode_image_to(png.data(), png.size(), pixel_format::pbgra8,
	                      [&](uint32_t w, uint32_t h) { return w == 2 && h == 2 ? into : nullptr; }) &&
	          into[0] == 0xffff0000u,
	      "image decode to");
	check(!decode_image_to(png.data(), png.size(), pixel_format::pbgra8, [](uint32_t, uint32_t) { return nullptr; }),
	      "image decode to refused");

	const uint16_t grey[4] = {0, 1000, 40000, 65535};
	std::string png16;
	check(!encode_image(grey, 2, 2, 4, pixel_format::gray16, image_container::png, png16), "image gray16 encode refused");

	std::string jpeg;
	check(encode_image(src, 2, 2, 8, pixel_format::rgba8, image_container::jpeg, jpeg, 0.9f) && jpeg.size() > 2 &&
	          uint8_t(jpeg[0]) == 0xff && uint8_t(jpeg[1]) == 0xd8,
	      "image jpeg encode");
	check(decode_image(jpeg.data(), jpeg.size(), pixel_format::rgba8).width == 2, "image jpeg decode");

	check(decode_image("not a picture", 13, pixel_format::rgba8).empty(), "image garbage refused");

	decode_options small;
	small.max_side = 1;
	check(decode_image(png.data(), png.size(), pixel_format::rgba8, small).empty(), "image size limit");

	bool other_thread = false;
	std::thread([&] { other_thread = decode_image(png.data(), png.size(), pixel_format::rgba8).width == 2; }).join();
	check(other_thread, "image decode on another thread");

	check(load_image(std::string("does-not-exist.png"), pixel_format::rgba8).empty(), "image missing file");
}
