/* Compile the Blue Ridge artwork for Finder's 6x6x6 Macintosh colour cube.
 * cc -O2 desktop/tools/mkwall.c $(libpng-config --cflags --ldflags) -o /tmp/mkwall
 * /tmp/mkwall docs/branding/blue-ridge.png 640 > desktop/blue-ridge-640.idx
 * /tmp/mkwall docs/branding/blue-ridge.png 800 > desktop/blue-ridge-800.idx
 */
#include <png.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	png_image im = {.version = PNG_IMAGE_VERSION};
	if (argc != 3 || !png_image_begin_read_from_file(&im, argv[1])) return 1;
	int w = atoi(argv[2]), h = w*3/4;
	if (w != 640 && w != 800) return 1;
	im.format = PNG_FORMAT_RGB;
	unsigned char *src = malloc(PNG_IMAGE_SIZE(im));
	if (!src || !png_image_finish_read(&im, NULL, src, 0, NULL)) return 1;
	/* Box filter, then ordered dithering. The menu covers the top 20 rows. */
	static const int bayer[] = {0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
	for (int y = 20; y < h; y++) {
		for (int x = 0; x < w; x++) {
			int sum[3] = {0}, n = 0;
			for (int j = y*im.height/h; j < (y+1)*im.height/h; j++)
				for (int i = x*im.width/w; i < (x+1)*im.width/w; i++) {
					for (int c = 0; c < 3; c++) sum[c] += src[3*(j*im.width+i)+c];
					n++;
				}
			if (!n) return 1;
			int bias = 6 + bayer[(y%4)*4+x%4]*5/2;
			int idx = 0;
			for (int c = 0; c < 3; c++) idx = 6*idx + 5 - (sum[c]/n + bias)/51;
			putchar(idx == 215 ? 255 : idx);
		}
	}
	free(src);
	return fflush(stdout) || ferror(stdout);
}
