#include <ctype.h> // isgraph
#include <zlib.h>
#include "sdl-display.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
// Blit the //e framebuffer (SDL_PIXELFORMAT_RGB888 = 0xXXRRGGBB) straight to the
// page canvas as ImageData. Bypasses SDL_Renderer, and sizes the canvas to match.
EM_JS(void, aiie_present, (unsigned int *buf, int w, int h), {
  var c = Module.canvas; if (!c) return;
  if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
  var ctx = c.getContext('2d'); if (!ctx) return;
  var img = ctx.createImageData(w, h), d = img.data, base = buf >> 2, n = w*h;
  for (var i = 0; i < n; i++) {
    var px = HEAPU32[base + i];
    d[i*4]   = (px >> 16) & 255;
    d[i*4+1] = (px >> 8) & 255;
    d[i*4+2] = px & 255;
    d[i*4+3] = 255;
  }
  ctx.putImageData(img, 0, 0);
});
#endif

#include "images.h"

#include "globals.h"
#include "applevm.h"

#include "apple/appleui.h"

#include "images.h"

#define RA8875_WIDTH 800
#define RA8875_HEIGHT 480
#define ILI9341_WIDTH 320
#define ILI9341_HEIGHT 240

#ifndef min
#define min(a,b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a,b) (((a) > (b)) ? (a) : (b))
#endif


static void rgb_to_hsv(double r, double g, double b, double *h, double *s, double *v)
{
  // Range for these equations is [0..1] not [0..255]
  r = r / 255.0;
  g = g / 255.0;
  b = b / 255.0;
  
  // h, s, v = hue, saturation, value
  double cmax = max(r, max(g, b)); // maximum of r, g, b
  double cmin = min(r, min(g, b)); // minimum of r, g, b
  double diff = cmax - cmin; // diff of cmax and cmin.
  
  // if cmax and cmax are equal then h = 0
  if (cmax == cmin)
    *h = 0;
  
  // if cmax equal r then compute h
  else if (cmax == r)
    *h = (int)(60 * ((g - b) / diff) + 360) % 360;
  
  // if cmax equal g then compute h
  else if (cmax == g)
    *h = (int)(60 * ((b - r) / diff) + 120) % 360;
  
  // if cmax equal b then compute h
  else if (cmax == b)
    *h = (int)(60 * ((r - g) / diff) + 240) % 360;
  
  // if cmax equal zero
  if (cmax == 0)
    *s = 0;
  else
    *s = (diff / cmax) * 100;
  
  // compute v
  *v = cmax * 100;
}

static void hsv_to_rgb(double H, double S, double V, uint8_t *R, uint8_t *G, uint8_t *B)
{
  float s = S/100;
  float v = V/100;
  float C = s*v;
  float X = C*(1-fabs(fmod(H/60.0, 2)-1));
  float m = v-C;
  float r,g,b;
  if(H >= 0 && H < 60){
    r = C,g = X,b = 0;
  }
  else if(H >= 60 && H < 120){
    r = X,g = C,b = 0;
  }
  else if(H >= 120 && H < 180){
    r = 0,g = C,b = X;
  }
  else if(H >= 180 && H < 240){
    r = 0,g = X,b = C;
  }
  else if(H >= 240 && H < 300){
    r = X,g = 0,b = C;
  }
  else{
    r = C,g = 0,b = X;
  }
  *R = (r+m)*255;
  *G = (g+m)*255;
  *B = (b+m)*255;
}

// blend two 24-bit packed colors
uint32_t blendColors(uint32_t a, uint32_t b)
{
  uint8_t r1, r2, g1, g2, b1, b2;
  r1 = (a & 0xFF0000) >> 16;
  g1 = (a & 0x00FF00) >> 8;
  b1 = (a & 0x0000FF);
  r2 = (b & 0xFF0000) >> 16;
  g2 = (b & 0x00FF00) >> 8;
  b2 = (b & 0x0000FF);

  double h1, s1, v1, h2, s2, v2;
  rgb_to_hsv(r1, g1, b1, &h1, &s1, &v1);
  rgb_to_hsv(r2, g2, b2, &h2, &s2, &v2);
  
  hsv_to_rgb((h1+h2)/2, (s1+s2)/2, (v1+v2)/2, &r1, &g1, &b1);
  uint32_t ret = (r1 << 16) | (g1 << 8) | (b1);

  return ret;
}

extern bool use8875;

// RGB map of each of the lowres colors
const uint8_t loresPixelColors[16][3] = { { 0, 0, 0 }, // black
					  { 0xAC, 0x12, 0x4C }, // magenta
					  { 0x00, 0x07, 0x83 }, // dark blue
					  { 0xAA, 0x1A, 0xD1 }, // purple
					  { 0x00, 0x83, 0x2F }, // dark green
					  { 0x9F, 0x97, 0x7E }, // drak grey
					  { 0x00, 0x8A, 0xB5 }, // medium blue
					  { 0x9F, 0x9E, 0xFF }, // light blue
					  { 0x7A, 0x5F, 0x00 }, // brown
					  { 0xFF, 0x72, 0x47 }, // orange
					  { 0x78, 0x68, 0x7F }, // light gray
					  { 0xFF, 0x7A, 0xCF }, // pink
					  { 0x6F, 0xE6, 0x2C }, // green
					  { 0xFF, 0xF6, 0x7B }, // yellow
					  { 0x6C, 0xEE, 0xB2 }, // aqua
					  { 0xFF, 0xFF, 0xFF } // white
};

#define color16To32(x) ( (((x) & 0xF800) << 8) | (((x) & 0x07E0) << 5) | (((x) & 0x001F)<<3) )
#define packColor32(x) ( (x[0] << 16) | (x[1] << 8) | (x[2]) )
#define unpackRed(x) ( ((x) & 0xFF0000) >> 16 )
#define unpackGreen(x) ( ((x) & 0xFF00) >> 8 )
#define unpackBlue(x) ( ((x) & 0xFF) )
// FIXME this blend could be optimized - and it's a dumb blend that
// just averages RGB values individually, rather than trying to find a
// sane blend of 2 pixels. Needs thought.
#define blendPackedColor(x,y) ( (((unpackRed(x) + unpackRed(y))/2) << 16) + (((unpackGreen(x) + unpackGreen(y))/2) << 8) + ((unpackBlue(x) + unpackBlue(y))/2) )
#define luminanceFromRGB(r,g,b) ( ((r)*0.2126) + ((g)*0.7152) + ((b)*0.0722) )

static int resizeEventWatch(void *userdata, SDL_Event *event)
{
  if (event->type == SDL_WINDOWEVENT &&
      event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
    SDLDisplay *d = (SDLDisplay *)userdata;
    // Only our own window: the printer window resizes too (its paper stock
    // changes its width), and its size must not be applied to the emulator.
    if (event->window.windowID != SDL_GetWindowID(d->getWindow()))
      return 0;
    d->windowResized(event->window.data1, event->window.data2);
    d->blit();
  }
  return 0;
}

SDLDisplay::SDLDisplay()
{
  driveIndicator[0] = driveIndicator[1] = true; // assume on so they will redraw the first time

  shellImage = NULL;
  d1OpenImage = d1ClosedImage = d2OpenImage = d2ClosedImage = NULL;
  hdLoadedImage = hdEmptyImage = NULL;
  hd1LoadedImage = hd1EmptyImage = hd2LoadedImage = hd2EmptyImage = NULL;
  appleImage = NULL;

  if (use8875) {
    videoBuffer = (uint32_t *)calloc(RA8875_HEIGHT * RA8875_WIDTH, sizeof(uint32_t));
    getImageInfoAndData(IMG_8875_SHELL, &shellWidth, &shellHeight, &shellImage);
    getImageInfoAndData(IMG_8875_D1OPEN, &driveWidth, &driveHeight, &d1OpenImage);
    getImageInfoAndData(IMG_8875_D1CLOSED, &driveWidth, &driveHeight, &d1ClosedImage);
    getImageInfoAndData(IMG_8875_D2OPEN, &driveWidth, &driveHeight, &d2OpenImage);
    getImageInfoAndData(IMG_8875_D2CLOSED, &driveWidth, &driveHeight, &d2ClosedImage);
    getImageInfoAndData(IMG_8875_HDLOADED, &driveWidth, &driveHeight, &hdLoadedImage);
    getImageInfoAndData(IMG_8875_HDEMPTY, &driveWidth, &driveHeight, &hdEmptyImage);
    getImageInfoAndData(IMG_8875_HD1LOADED, &driveWidth, &driveHeight, &hd1LoadedImage);
    getImageInfoAndData(IMG_8875_HD1EMPTY, &driveWidth, &driveHeight, &hd1EmptyImage);
    getImageInfoAndData(IMG_8875_HD2LOADED, &driveWidth, &driveHeight, &hd2LoadedImage);
    getImageInfoAndData(IMG_8875_HD2EMPTY, &driveWidth, &driveHeight, &hd2EmptyImage);
    getImageInfoAndData(IMG_8875_APPLEBATTERY, &appleImageWidth, &appleImageHeight, &appleImage);
  } else {
    videoBuffer = (uint32_t *)calloc(ILI9341_HEIGHT * ILI9341_WIDTH, sizeof(uint32_t));
    getImageInfoAndData(IMG_9341_SHELL, &shellWidth, &shellHeight, &shellImage);
    getImageInfoAndData(IMG_9341_D1OPEN, &driveWidth, &driveHeight, &d1OpenImage);
    getImageInfoAndData(IMG_9341_D1CLOSED, &driveWidth, &driveHeight, &d1ClosedImage);
  getImageInfoAndData(IMG_9341_D2OPEN, &driveWidth, &driveHeight, &d2OpenImage);
  getImageInfoAndData(IMG_9341_D2CLOSED, &driveWidth, &driveHeight, &d2ClosedImage);
  getImageInfoAndData(IMG_9341_APPLEBATTERY, &appleImageWidth, &appleImageHeight, &appleImage);
  }
  
  
  screen = SDL_CreateWindow("Aiie!",
			    SDL_WINDOWPOS_UNDEFINED,
			    SDL_WINDOWPOS_UNDEFINED,
                            use8875 ? RA8875_WIDTH : ILI9341_WIDTH*2,
                            use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT*2,
			    SDL_WINDOW_SHOWN|SDL_WINDOW_RESIZABLE);

  // SDL_RENDERER_SOFTWARE because, at least on my Mac, this has some
  // serious issues with hardware accelerated drawing (flashing and crashing).
  renderer = SDL_CreateRenderer(screen, -1, SDL_RENDERER_SOFTWARE);
  SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255); // set to white
  SDL_RenderClear(renderer); // clear it to the selected color
  SDL_RenderPresent(renderer); // perform the render

  buffer = SDL_CreateTexture(renderer,
                             SDL_PIXELFORMAT_RGB888,
                             SDL_TEXTUREACCESS_STREAMING,
                             use8875 ? RA8875_WIDTH : ILI9341_WIDTH,
                             use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT);

  SDL_AddEventWatch(resizeEventWatch, this);
}

SDLDisplay::~SDLDisplay()
{
  SDL_Quit();
}

void SDLDisplay::flush()
{
  blit();
  // blit() called SDL_RenderPresent already
  //  SDL_RenderPresent(renderer);
}

static void pngPut32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static void pngChunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
  uint8_t h[8];
  pngPut32(h, len); memcpy(h + 4, type, 4);
  fwrite(h, 1, 8, f);
  if (len) fwrite(data, 1, len, f);
  uLong crc = crc32(crc32(0, Z_NULL, 0), (const Bytef *)type, 4);
  if (len) crc = crc32(crc, (const Bytef *)data, len);
  uint8_t c[4]; pngPut32(c, (uint32_t)crc);
  fwrite(c, 1, 4, f);
}

bool SDLDisplay::savePng(const char *path, bool screenOnly)
{
  // The whole panel, or just the video area inside the bezel. Either way the
  // source is videoBuffer, whose row stride is the panel width.
  const uint32_t pitch = use8875 ? RA8875_WIDTH : ILI9341_WIDTH;
  const uint32_t x0 = screenOnly ? (use8875 ? SCREENINSET_8875_X : SCREENINSET_9341_X) : 0;
  const uint32_t y0 = screenOnly ? (use8875 ? SCREENINSET_8875_Y : SCREENINSET_9341_Y) : 0;
  const uint32_t w = screenOnly ? (use8875 ? SCREENWIDTH_8875 : SCREENWIDTH_9341)
                                : pitch;
  const uint32_t h = screenOnly ? (use8875 ? SCREENHEIGHT_8875 : SCREENHEIGHT_9341)
                                : (use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT);
  const size_t stride = (size_t)w * 3 + 1;
  const size_t rawLen = stride * h;
  uint8_t *raw = (uint8_t *)malloc(rawLen);
  if (!raw) return false;
  for (uint32_t y = 0; y < h; y++) {
    uint8_t *r = raw + (size_t)y * stride;
    r[0] = 0;
    for (uint32_t x = 0; x < w; x++) {
      uint32_t px = videoBuffer[(size_t)(y + y0) * pitch + (x + x0)];
      r[1 + x*3]     = (uint8_t)(px >> 16);
      r[1 + x*3 + 1] = (uint8_t)(px >> 8);
      r[1 + x*3 + 2] = (uint8_t)px;
    }
  }
  uLongf compLen = compressBound(rawLen);
  uint8_t *comp = (uint8_t *)malloc(compLen);
  if (!comp) { free(raw); return false; }
  if (compress(comp, &compLen, raw, rawLen) != Z_OK) {
    free(raw); free(comp); return false;
  }
  free(raw);

  FILE *f = fopen(path, "wb");
  if (!f) { free(comp); return false; }
  static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
  fwrite(sig, 1, 8, f);
  uint8_t ihdr[13];
  pngPut32(ihdr + 0, w);
  pngPut32(ihdr + 4, h);
  ihdr[8] = 8;
  ihdr[9] = 2;
  ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
  pngChunk(f, "IHDR", ihdr, 13);
  pngChunk(f, "IDAT", comp, (uint32_t)compLen);
  pngChunk(f, "IEND", NULL, 0);
  fclose(f);
  free(comp);
  return true;
}

void SDLDisplay::drawUIImage(uint8_t imageIdx)
{
  switch (imageIdx) {
  case IMG_SHELL:
    drawImageOfSizeAt(shellImage, shellWidth, shellHeight, 0, 0);
    break;
  case IMG_D1OPEN:
    drawImageOfSizeAt(d1OpenImage, driveWidth, driveHeight,
                      use8875 ? 4 : 55,
                      use8875 ? LATCH1_Y_8875 : 216);
    break;
  case IMG_D1CLOSED:
    drawImageOfSizeAt(d1ClosedImage, driveWidth, driveHeight,
                      use8875 ? 4 : 55,
                      use8875 ? LATCH1_Y_8875 : 216);
    break;
  case IMG_D2OPEN:
    drawImageOfSizeAt(d2OpenImage, driveWidth, driveHeight,
                      use8875 ? 4 : 189,
                      use8875 ? LATCH2_Y_8875 : 216);
    break;
  case IMG_D2CLOSED:
    drawImageOfSizeAt(d2ClosedImage, driveWidth, driveHeight,
                      use8875 ? 4 : 189,
                      use8875 ? LATCH2_Y_8875 : 216);
    break;
  case IMG_HDLOADED:
    if (use8875) drawImageOfSizeAt(hdLoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HDEMPTY:
    if (use8875) drawImageOfSizeAt(hdEmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD1LOADED:
    if (use8875) drawImageOfSizeAt(hd1LoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD1EMPTY:
    if (use8875) drawImageOfSizeAt(hd1EmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD_Y_8875);
    break;
  case IMG_HD2LOADED:
    if (use8875) drawImageOfSizeAt(hd2LoadedImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD2_Y_8875);
    break;
  case IMG_HD2EMPTY:
    if (use8875) drawImageOfSizeAt(hd2EmptyImage, driveWidth, driveHeight, LATCH_X_8875, LATCHHD2_Y_8875);
    break;
  case IMG_D1BLANK:
  case IMG_D2BLANK:
  case IMG_HDBLANK:
  case IMG_HD2BLANK:
    // No card behind this latch: paint the shell back over it (8875 only;
    // the small shell keeps its fixed latches).
    if (use8875) {
      uint16_t y0 = (imageIdx == IMG_D1BLANK) ? LATCH1_Y_8875 :
	(imageIdx == IMG_D2BLANK) ? LATCH2_Y_8875 :
	(imageIdx == IMG_HDBLANK) ? LATCHHD_Y_8875 : LATCHHD2_Y_8875;
      for (uint16_t y = 0; y < driveHeight; y++)
	for (uint16_t x = 0; x < driveWidth; x++)
	  drawPixel(LATCH_X_8875 + x, y0 + y, 0xCE37);
    }
    break;
  case IMG_APPLEBATTERY:
    // FIXME ***
    break;
  }
}

void SDLDisplay::drawDriveActivity(int8_t drive0, int8_t drive1, int8_t hd, int8_t hd2)
{
  // Always repaint both: the UI only asks when a state changed or when the
  // drive-door image, which overlaps the LEDs, was just redrawn over them.
  // Skipping an LED whose state "has not changed" left a spinning drive
  // with a dark light after every disk insert.
  for (int y=0; y<(use8875 ? LED_HEIGHT_8875 : LED_HEIGHT_9341); y++) {
    for (int x=0; x<(use8875 ? LED_WIDTH_8875 : LED_WIDTH_9341); x++) {
      if (drive0 >= 0)
	drawPixel(x+(use8875 ? LED1_X_8875 : LED1_X_9341), y+(use8875 ? LED1_Y_8875 : LED1_Y_9341), drive0 ? 0xFA00 : 0x58A2);
      if (drive1 >= 0)
	drawPixel(x+(use8875 ? LED2_X_8875 : LED2_X_9341), y+(use8875 ? LED2_Y_8875 : LED2_Y_9341), drive1 ? 0xFA00 : 0x58A2);
      if (use8875 && hd >= 0)
	drawPixel(x+LEDHD_X_8875, y+LEDHD_Y_8875, hd ? 0xFA00 : 0x58A2);
      if (use8875 && hd2 >= 0)
	drawPixel(x+LEDHD_X_8875, y+LEDHD2_Y_8875, hd2 ? 0xFA00 : 0x58A2);
    }
  }
  driveIndicator[0] = drive0;
  driveIndicator[1] = drive1;
}

void SDLDisplay::drawImageOfSizeAt(const uint8_t *img,
				   uint16_t sizex, uint16_t sizey,
				   uint16_t wherex, uint16_t wherey)
{
  const uint8_t *p = img;
  for (uint16_t y=0; y<sizey; y++) {
    for (uint16_t x=0; x<sizex; x++) {
      uint16_t v = *p++;
      v<<=8;
      v |= *p++;
      videoBuffer[(y+wherey) * (use8875 ? RA8875_WIDTH : ILI9341_WIDTH) +
                  (x+wherex)] = color16To32(v);
    }
  }
}

void SDLDisplay::blit()
{
#ifdef __EMSCRIPTEN__
  aiie_present(videoBuffer, use8875 ? RA8875_WIDTH : ILI9341_WIDTH,
                            use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT);
  return;
#endif
  uint32_t *pixels = NULL;
  int pitch = 0;
  SDL_LockTexture(buffer,
		  NULL,      // NULL means the *whole texture* here.
		  (void **)&pixels,
		  &pitch);
  // FIXME what if pitch isn't as expected? Should be width*4

  static uint32_t bufsize = 0;
  if (!bufsize) {
    bufsize = use8875 ? (RA8875_WIDTH*RA8875_HEIGHT*sizeof(uint32_t)) : (ILI9341_HEIGHT*ILI9341_WIDTH*sizeof(uint32_t));
  }
  memcpy(pixels, videoBuffer, bufsize);
  
  SDL_UnlockTexture(buffer);
  SDL_RenderCopy(renderer, buffer, NULL, NULL);
  SDL_RenderPresent(renderer);
}

inline void putpixel(SDL_Renderer *renderer, int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
  SDL_SetRenderDrawColor(renderer, r, g, b, 255);
  SDL_RenderDrawPoint(renderer, x, y);
}

void SDLDisplay::drawPixel(uint16_t x, uint16_t y, uint16_t color)
{
  if (use8875 && (x >= RA8875_WIDTH || y >= RA8875_HEIGHT)) {
    printf("err: out of bounds drawing\n");
    return;
  }
  if ((!use8875) && (x >= ILI9341_WIDTH || y >= ILI9341_HEIGHT)) {
    printf("err: out of bounds drawing\n");
    return;
  }

  videoBuffer[y*(use8875 ? RA8875_WIDTH : ILI9341_WIDTH) + x] = color16To32(color);
}

uint16_t SDLDisplay::width()
{
  return use8875 ? RA8875_WIDTH : ILI9341_WIDTH;
}

uint16_t SDLDisplay::height()
{
  return use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT;
}

void SDLDisplay::clrScr(uint8_t coloridx)
{
  uint32_t packedColor = packColor32(loresPixelColors[coloridx]);

  for (uint16_t y=0; y<(use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT); y++) {
    for (uint16_t x=0; x<(use8875 ? RA8875_WIDTH : ILI9341_WIDTH); x++) {
      videoBuffer[y*(use8875 ? RA8875_WIDTH : ILI9341_WIDTH) + x] = packedColor;
    }
  }
}

// What the monitor makes of a color the machine asked for. The color
// renderers emit the Apple's palette; the two monochrome display types
// are a property of the monitor, so they are applied here, once, for
// every pixel that reaches the screen (the bezel and its lamps are drawn
// by another path and stay as they are). Mono is a green screen, as in
// the framebuffer display: luminance into the green channel. B&W is
// white or black at the luminance cutoff.
static inline uint32_t monitorColor(uint32_t packedColor)
{
  if (g_displayType != m_monochrome && g_displayType != m_blackAndWhite)
    return packedColor;
  uint32_t luminance = luminanceFromRGB(unpackRed(packedColor),
                                        unpackGreen(packedColor),
                                        unpackBlue(packedColor));
  if (g_displayType == m_monochrome)
    return (luminance & 0xFF) << 8;
  return (luminance >= g_luminanceCutoff) ? 0xFFFFFF : 0x000000;
}

void SDLDisplay::cachePixel(uint16_t x, uint16_t y, uint8_t color)
{
  if (use8875) {
    uint32_t packed = monitorColor(packColor32(loresPixelColors[color]));
    for (int yoff=0; yoff<2; yoff++) {
      videoBuffer[((y*2)+SCREENINSET_8875_Y+yoff)*RA8875_WIDTH +
                  x+SCREENINSET_8875_X] = packed;
    }
  } else {
    if (x&1) {
      // The half-width display blends each pair of Apple pixels into one
      // of its own. The pair was stored unconverted (see below) so the
      // blend is of the machine's colors; the monitor is applied to the
      // result.
      uint32_t origColor =videoBuffer[(y+SCREENINSET_9341_Y)*ILI9341_WIDTH+(x>>1)+SCREENINSET_9341_X];
      uint32_t blendedColor = blendColors(origColor,
                                          packColor32(loresPixelColors[color]));
      cacheDoubleWidePixel(x>>1, y, monitorColor(blendedColor));
    } else {
      // The even pixel is parked unconverted, for the blend above to use.
      videoBuffer[(y+SCREENINSET_9341_Y)*ILI9341_WIDTH + (x>>1) + SCREENINSET_9341_X] = packColor32(loresPixelColors[color]);
    }
  }
}

// "DoubleWide" means "please double the X because I'm in low-res width mode"
void SDLDisplay::cacheDoubleWidePixel(uint16_t x, uint16_t y, uint8_t color)
{
  cacheDoubleWidePixel(x, y, monitorColor(packColor32(loresPixelColors[color])));
}

void SDLDisplay::cacheDoubleWidePixel(uint16_t x, uint16_t y, uint32_t packedColor)
{
  if (use8875) {
    for (int yoff=0; yoff<2; yoff++) {
      for (int xoff=0; xoff<2; xoff++) {
        videoBuffer[((y*2)+SCREENINSET_8875_Y+yoff)*RA8875_WIDTH +
                    (x*2)+SCREENINSET_8875_X+xoff] = packedColor;
      }
    }
  } else {
    videoBuffer[(y+SCREENINSET_9341_Y)*ILI9341_WIDTH + (x) + SCREENINSET_9341_X] = packedColor;
  }
}

void SDLDisplay::cacheFrame(const uint32_t *rgb, uint16_t w, uint16_t h)
{
  uint32_t pw = use8875 ? RA8875_WIDTH : ILI9341_WIDTH;
  uint32_t ph = use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT;
  for (uint32_t y = 0; y < ph; y++) {
    const uint32_t *src = rgb + (size_t)(y * h / ph) * w;
    for (uint32_t x = 0; x < pw; x++)
      videoBuffer[y * pw + x] = src[x * w / pw];
  }
}

void SDLDisplay::windowResized(uint32_t w, uint32_t h)
{
  static bool inResize = false;
  if (inResize)
    return;
  inResize = true;

  float nativeW = use8875 ? RA8875_WIDTH : ILI9341_WIDTH;
  float nativeH = use8875 ? RA8875_HEIGHT : ILI9341_HEIGHT;
  float nativeAspect = nativeW / nativeH;
  float currentAspect = (float)w / (float)h;

  if (currentAspect > nativeAspect) {
    w = (uint32_t)(h * nativeAspect + 0.5f);
  } else if (currentAspect < nativeAspect) {
    h = (uint32_t)(w / nativeAspect + 0.5f);
  }

  SDL_SetWindowSize(screen, w, h);

  inResize = false;
}

void SDLDisplay::setWindowSize(uint32_t w, uint32_t h)
{
  if (w && h)
    SDL_SetWindowSize(screen, w, h);
}
