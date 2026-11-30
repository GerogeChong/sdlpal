/*
 * Direct PSP GU 8-bit CLUT (GU_PSM_T8) video backend for SDLPAL.
 *
 * Eliminates SDL2's software 8->32 bit blit, triple texture memcpy, and
 * full-CPU sceKernelDcacheWritebackAll() every frame. Sends only the 64 KB
 * 8-bit indexed surface + 1 KB hardware CLUT palette directly to PSP GU
 * using 32-texel vertical strips (6.4 KB per strip, 100% hit rate in PSP's
 * 8 KB GU texture cache).
 */
#include "main.h"
#include "video.h"

#include <malloc.h>
#include <stdint.h>
#include <string.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>
#include <psputils.h>

#define PSP_SCR_W       480
#define PSP_SCR_H       272
#define PSP_BUF_W       512
#define PSP_FB_SIZE     (PSP_BUF_W * PSP_SCR_H * 4) /* 0x88000 bytes */
#define PSP_TEX_W       512
#define PSP_TEX_H       256
#define PSP_SLICE_TEX   32 /* 32 * 200 = 6.4 KB < 8 KB GU texture cache */

SDL_Surface    *gpScreen           = NULL;
SDL_Surface    *gpScreenBak        = NULL;
SDL_Window     *gpWindow           = NULL;
volatile BOOL   g_bRenderPaused    = FALSE;
volatile BOOL   g_bAppInBackground = FALSE;

static SDL_Palette *gpPalette      = NULL;
static WORD         g_wShakeTime   = 0;
static WORD         g_wShakeLevel  = 0;
static BOOL         s_guReady      = FALSE;

static unsigned int __attribute__((aligned(16))) s_guList[16384];
static uint32_t     __attribute__((aligned(64))) s_clut[2][256];
static uint32_t                                  s_clutMaster[256];
static uint8_t     *s_tex8[2]      = { NULL, NULL };
static uint16_t    *s_tex16        = NULL;
static int          s_bufIdx       = 0;

static float        s_dstX         = 22.0f;
static float        s_dstY         = 0.0f;
static float        s_dstW         = 436.0f;
static float        s_dstH         = 272.0f;

typedef struct {
   float u, v;
   float x, y, z;
} PspVertex2DF;

static void
psp_calc_viewport(void)
{
   if (gConfig.fKeepAspectRatio && gConfig.dwTextureWidth > 0 && gConfig.dwTextureHeight > 0)
   {
      float aspect = (float)gConfig.dwTextureWidth / (float)gConfig.dwTextureHeight;
      int w = (int)((float)PSP_SCR_H * aspect + 0.5f);
      if (w > PSP_SCR_W) w = PSP_SCR_W;
      if (w < 64) w = 64;
      w = (w + 1) & ~1; /* keep symmetric left/right borders */
      s_dstW = (float)w;
      s_dstH = (float)PSP_SCR_H;
      s_dstX = (float)((PSP_SCR_W - w) / 2);
      s_dstY = 0.0f;
   }
   else
   {
      s_dstX = 0.0f;
      s_dstY = 0.0f;
      s_dstW = (float)PSP_SCR_W;
      s_dstH = (float)PSP_SCR_H;
   }
}

static int
psp_get_tex_filter(void)
{
   if (gConfig.pszScaleQuality && gConfig.pszScaleQuality[0] != '\0' && gConfig.pszScaleQuality[0] != '0')
      return GU_LINEAR;
   return GU_NEAREST;
}

static void
psp_draw_strips(
   float srcW,
   float v0,
   float v1,
   float dstX,
   float dstY0,
   float dstW,
   float dstY1
)
{
   int nSlices = ((int)srcW + PSP_SLICE_TEX - 1) / PSP_SLICE_TEX;
   PspVertex2DF *verts = (PspVertex2DF *)sceGuGetMemory((size_t)(nSlices * 2) * sizeof(PspVertex2DF));
   int i;

   for (i = 0; i < nSlices; i++)
   {
      float u0 = (float)(i * PSP_SLICE_TEX);
      float u1 = u0 + (float)PSP_SLICE_TEX;
      if (u1 > srcW) u1 = srcW;

      float x0 = dstX + dstW * (u0 / srcW);
      float x1 = dstX + dstW * (u1 / srcW);

      verts[i * 2 + 0].u = u0;
      verts[i * 2 + 0].v = v0;
      verts[i * 2 + 0].x = x0;
      verts[i * 2 + 0].y = dstY0;
      verts[i * 2 + 0].z = 0.0f;

      verts[i * 2 + 1].u = u1;
      verts[i * 2 + 1].v = v1;
      verts[i * 2 + 1].x = x1;
      verts[i * 2 + 1].y = dstY1;
      verts[i * 2 + 1].z = 0.0f;
   }

   sceGuDrawArray(
      GU_SPRITES,
      GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
      nSlices * 2,
      NULL,
      verts
   );
}

static void
psp_present_8bit(SDL_Surface *surf, BOOL applyShake)
{
   int b;
   int filter;
   int y;
   uint8_t *dst;
   const uint8_t *src;
   float v0 = 0.0f, v1 = 200.0f;
   float y0 = s_dstY, y1 = s_dstY + s_dstH;

   if (!s_guReady || !surf || !surf->pixels || g_bRenderPaused || g_bAppInBackground)
      return;

   b = s_bufIdx;
   s_bufIdx ^= 1;

   /* Copy 320x200 8-bit indexed surface into 64-byte-aligned 512x256 buffer
    * with 1-texel right/bottom edge duplication for clean GU_LINEAR clamping. */
   dst = s_tex8[b];
   src = (const uint8_t *)surf->pixels;
   for (y = 0; y < 200; y++)
   {
      memcpy(dst, src, 320);
      dst[320] = dst[319];
      dst += PSP_TEX_W;
      src += surf->pitch;
   }
   memcpy(dst, dst - PSP_TEX_W, 321);

   memcpy(s_clut[b], s_clutMaster, sizeof(s_clutMaster));

   sceKernelDcacheWritebackRange(s_tex8[b], 201 * PSP_TEX_W);
   sceKernelDcacheWritebackRange(s_clut[b], sizeof(s_clut[b]));

   if (applyShake && g_wShakeTime != 0)
   {
      float shakeSrc = (float)g_wShakeLevel;
      float shakeDst = s_dstH * (shakeSrc / 200.0f);
      if (shakeSrc > 199.0f) shakeSrc = 199.0f;
      if (g_wShakeTime & 1)
      {
         v0 = shakeSrc;
         v1 = 200.0f;
         y0 = s_dstY;
         y1 = s_dstY + s_dstH - shakeDst;
      }
      else
      {
         v0 = 0.0f;
         v1 = 200.0f - shakeSrc;
         y0 = s_dstY + shakeDst;
         y1 = s_dstY + s_dstH;
      }
      g_wShakeTime--;
   }

   filter = psp_get_tex_filter();

   sceGuStart(GU_DIRECT, s_guList);
   sceGuClearColor(0xFF000000);
   sceGuClear(GU_COLOR_BUFFER_BIT);

   sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
   sceGuClutLoad(256 / 8, s_clut[b]);
   sceGuTexMode(GU_PSM_T8, 0, 0, GU_FALSE);
   sceGuTexImage(0, PSP_TEX_W, PSP_TEX_H, PSP_TEX_W, s_tex8[b]);
   sceGuTexFlush();
   sceGuTexFilter(filter, filter);

   psp_draw_strips(320.0f, v0, v1, s_dstX, y0, s_dstW, y1);

   sceGuFinish();
   sceGuSync(0, 0);
   sceDisplayWaitVblankStart();
   sceGuSwapBuffers();
}

INT
VIDEO_Startup(VOID)
{
   psp_calc_viewport();

   s_tex8[0] = (uint8_t *)memalign(64, PSP_TEX_W * PSP_TEX_H);
   s_tex8[1] = (uint8_t *)memalign(64, PSP_TEX_W * PSP_TEX_H);
   if (!s_tex8[0] || !s_tex8[1])
      return -1;
   memset(s_tex8[0], 0, PSP_TEX_W * PSP_TEX_H);
   memset(s_tex8[1], 0, PSP_TEX_W * PSP_TEX_H);
   memset(s_clutMaster, 0, sizeof(s_clutMaster));

   gpScreen = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 200, 8, 0, 0, 0, 0);
   gpScreenBak = SDL_CreateRGBSurface(SDL_SWSURFACE, 320, 200, 8, 0, 0, 0, 0);
   gpPalette = SDL_AllocPalette(256);
   if (!gpScreen || !gpScreenBak || !gpPalette)
   {
      VIDEO_Shutdown();
      return -2;
   }

   sceGuInit();
   sceGuStart(GU_DIRECT, s_guList);
   sceGuDrawBuffer(GU_PSM_8888, (void *)0, PSP_BUF_W);
   sceGuDispBuffer(PSP_SCR_W, PSP_SCR_H, (void *)PSP_FB_SIZE, PSP_BUF_W);
   sceGuOffset(2048 - (PSP_SCR_W / 2), 2048 - (PSP_SCR_H / 2));
   sceGuViewport(2048, 2048, PSP_SCR_W, PSP_SCR_H);
   sceGuScissor(0, 0, PSP_SCR_W, PSP_SCR_H);
   sceGuEnable(GU_SCISSOR_TEST);
   sceGuDisable(GU_DEPTH_TEST);
   sceGuDisable(GU_ALPHA_TEST);
   sceGuDisable(GU_BLEND);
   sceGuDisable(GU_CULL_FACE);
   sceGuEnable(GU_TEXTURE_2D);
   sceGuTexWrap(GU_CLAMP, GU_CLAMP);
   sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
   sceGuClearColor(0xFF000000);
   sceGuClear(GU_COLOR_BUFFER_BIT);
   sceGuFinish();
   sceGuSync(0, 0);

   sceDisplayWaitVblankStart();
   sceGuSwapBuffers();

   sceGuStart(GU_DIRECT, s_guList);
   sceGuClearColor(0xFF000000);
   sceGuClear(GU_COLOR_BUFFER_BIT);
   sceGuFinish();
   sceGuSync(0, 0);

   sceDisplayWaitVblankStart();
   sceGuDisplay(GU_TRUE);
   s_guReady = TRUE;

   return 0;
}

VOID
VIDEO_Shutdown(VOID)
{
   if (s_guReady)
   {
      sceGuDisplay(GU_FALSE);
      sceGuTerm();
      s_guReady = FALSE;
   }

   if (gpScreen)    { SDL_FreeSurface(gpScreen);    gpScreen = NULL; }
   if (gpScreenBak) { SDL_FreeSurface(gpScreenBak); gpScreenBak = NULL; }
   if (gpPalette)   { SDL_FreePalette(gpPalette);   gpPalette = NULL; }

   free(s_tex8[0]); s_tex8[0] = NULL;
   free(s_tex8[1]); s_tex8[1] = NULL;
   free(s_tex16);   s_tex16   = NULL;
}

VOID
VIDEO_UpdateScreen(const SDL_Rect *lpRect)
{
   (void)lpRect;
   psp_present_8bit(gpScreen, lpRect == NULL);
}

VOID
VIDEO_RenderCopy(VOID)
{
   psp_present_8bit(gpScreen, FALSE);
}

VOID
VIDEO_SetPalette(SDL_Color rgPalette[256])
{
   int i;
   if (!rgPalette) return;

   SDL_SetPaletteColors(gpPalette, rgPalette, 0, 256);
   if (gpScreen)    SDL_SetSurfacePalette(gpScreen, gpPalette);
   if (gpScreenBak) SDL_SetSurfacePalette(gpScreenBak, gpPalette);

   for (i = 0; i < 256; i++)
   {
      s_clutMaster[i] =
         ((uint32_t)rgPalette[i].r) |
         ((uint32_t)rgPalette[i].g << 8) |
         ((uint32_t)rgPalette[i].b << 16) |
         0xFF000000u;
   }

   psp_present_8bit(gpScreen, FALSE);
}

BOOL
VIDEO_SetPaletteFade(
   INT              iMode,
   const SDL_Color *rgPalette,
   const SDL_Color *rgPaletteTo,
   INT              iStep,
   BYTE             bColor
)
{
   (void)iMode;
   (void)rgPalette;
   (void)rgPaletteTo;
   (void)iStep;
   (void)bColor;
   return FALSE;
}

VOID
VIDEO_Blit(
   SDL_Surface    *lpSrc,
   const SDL_Rect *lpSrcRect,
   SDL_Surface    *lpDst,
   const SDL_Rect *lpDstRect
)
{
   SDL_BlitSurface(lpSrc, (SDL_Rect *)lpSrcRect, lpDst, (SDL_Rect *)lpDstRect);
}

VOID
VIDEO_FillRect(
   SDL_Surface    *lpDst,
   const SDL_Rect *lpRect,
   BYTE            bColor
)
{
   SDL_FillRect(lpDst, (SDL_Rect *)lpRect, bColor);
}

VOID
VIDEO_FreeSurface(SDL_Surface *lpSurface)
{
   SDL_FreeSurface(lpSurface);
}

VOID
VIDEO_Resize(INT w, INT h)
{
   (void)w;
   (void)h;
   psp_calc_viewport();
   psp_present_8bit(gpScreen, FALSE);
}

SDL_Color *
VIDEO_GetPalette(VOID)
{
   return gpPalette ? gpPalette->colors : NULL;
}

VOID
VIDEO_ToggleFullscreen(VOID)
{
}

VOID
VIDEO_ChangeDepth(INT bpp)
{
   (void)bpp;
}

VOID
VIDEO_SaveScreenshot(VOID)
{
   if (gpScreen)
   {
      char filename[32];
      snprintf(filename, sizeof(filename), "screenshot_%u.bmp", (unsigned int)SDL_GetTicks());
      SDL_SaveBMP(gpScreen, PAL_CombinePath(0, gConfig.pszSavePath, filename));
   }
}

VOID
VIDEO_ShakeScreen(WORD wShakeTime, WORD wShakeLevel)
{
   g_wShakeTime = wShakeTime;
   g_wShakeLevel = wShakeLevel;
}

BOOL
VIDEO_IsShaking(VOID)
{
   return g_wShakeTime != 0;
}

VOID
VIDEO_SwitchScreen(WORD wSpeed)
{
   int i, j;
   const int rgIndex[6] = { 0, 3, 1, 5, 2, 4 };

   wSpeed++;
   wSpeed *= 10;

   for (i = 0; i < 6; i++)
   {
      for (j = rgIndex[i]; j < gpScreen->pitch * gpScreen->h; j += 6)
      {
         ((LPBYTE)(gpScreenBak->pixels))[j] = ((LPBYTE)(gpScreen->pixels))[j];
      }
      psp_present_8bit(gpScreenBak, FALSE);
      UTIL_Delay(wSpeed);
   }
}

VOID
VIDEO_CrossFadeStep(
   SDL_Surface *lpFrom,
   SDL_Surface *lpTo,
   INT          iPhase,
   BOOL         fStep
)
{
   int k;
   BYTE a, b;

   for (k = iPhase; k < lpTo->pitch * lpTo->h; k += 6)
   {
      a = ((LPBYTE)(lpFrom->pixels))[k];
      b = ((LPBYTE)(lpTo->pixels))[k];

      if (fStep)
      {
         if ((a & 0x0F) > (b & 0x0F))
            b++;
         else if ((a & 0x0F) < (b & 0x0F))
            b--;
      }

      ((LPBYTE)(lpTo->pixels))[k] = ((a & 0xF0) | (b & 0x0F));
   }
}

VOID
VIDEO_FadeScreen(WORD wSpeed)
{
   int i, j;
   DWORD time;
   const int rgIndex[6] = { 0, 3, 1, 5, 2, 4 };

   time = SDL_GetTicks();
   wSpeed++;
   wSpeed *= 10;

   for (i = 0; i < 12; i++)
   {
      for (j = 0; j < 6; j++)
      {
         PAL_ProcessEvent();
         while (!SDL_TICKS_PASSED(SDL_GetTicks(), time))
         {
            PAL_ProcessEvent();
            SDL_Delay(5);
         }
         time = SDL_GetTicks() + wSpeed;

         VIDEO_CrossFadeStep(gpScreen, gpScreenBak, rgIndex[j], i > 0);
         psp_present_8bit(gpScreenBak, TRUE);
      }
   }

   VIDEO_UpdateScreen(NULL);
}

const char *
VIDEO_GetGPUDriverName(VOID)
{
   return "PSP-GU-T8";
}

void
VIDEO_SetWindowTitle(const char *pszTitle)
{
   (void)pszTitle;
}

SDL_Surface *
VIDEO_DuplicateSurface(SDL_Surface *pSource, const SDL_Rect *pRect)
{
   SDL_Surface *pDest;
   if (!pSource) return NULL;
   pDest = pRect ? VIDEO_CreateCompatibleSizedSurface(pSource, pRect)
                 : VIDEO_CreateCompatibleSurface(pSource);
   if (pDest)
      SDL_BlitSurface(pSource, (SDL_Rect *)pRect, pDest, NULL);
   return pDest;
}

SDL_Surface *
VIDEO_CreateCompatibleSurface(SDL_Surface *pSource)
{
   if (!pSource) return NULL;
   SDL_Rect rect = { 0, 0, pSource->w, pSource->h };
   return VIDEO_CreateCompatibleSizedSurface(pSource, &rect);
}

SDL_Surface *
VIDEO_CreateCompatibleSizedSurface(SDL_Surface *pSource, const SDL_Rect *pSize)
{
   SDL_Surface *pDest;
   if (!pSource || !pSize) return NULL;
   pDest = SDL_CreateRGBSurface(
      SDL_SWSURFACE, pSize->w, pSize->h,
      pSource->format->BitsPerPixel,
      pSource->format->Rmask, pSource->format->Gmask,
      pSource->format->Bmask, pSource->format->Amask
   );
   if (pDest && pDest->format->BitsPerPixel == 8 && gpPalette)
      SDL_SetSurfacePalette(pDest, gpPalette);
   return pDest;
}

void
VIDEO_UpdateSurfacePalette(SDL_Surface *pSurface)
{
   if (pSurface && pSurface->format->BitsPerPixel == 8 && gpPalette)
      SDL_SetSurfacePalette(pSurface, gpPalette);
}

VOID
VIDEO_DrawSurfaceToScreen(SDL_Surface *pSurface)
{
   int w, h, x, y, filter;

   if (!s_guReady || !pSurface || !pSurface->pixels || g_bRenderPaused || g_bAppInBackground)
      return;

   if (pSurface->format->BitsPerPixel == 8)
   {
      psp_present_8bit(pSurface, FALSE);
      return;
   }

   w = pSurface->w;
   h = pSurface->h;
   if (w <= 0 || h <= 0) return;
   if (w > PSP_TEX_W - 1) w = PSP_TEX_W - 1;
   if (h > PSP_TEX_H - 1) h = PSP_TEX_H - 1;

   if (!s_tex16)
   {
      s_tex16 = (uint16_t *)memalign(64, PSP_TEX_W * PSP_TEX_H * sizeof(uint16_t));
      if (!s_tex16) return;
   }

   /* Convert 15/16-bit RGB surface (aviplay.c creates XRGB1555 where SDL2
    * reports BitsPerPixel == 15, BytesPerPixel == 2) to PSP GU_PSM_5551. */
   if (pSurface->format->BytesPerPixel == 2)
   {
      BOOL is565 = (pSurface->format->Rmask == 0xF800u);
      for (y = 0; y < h; y++)
      {
         const uint16_t *src = (const uint16_t *)((const uint8_t *)pSurface->pixels + y * pSurface->pitch);
         uint16_t *dst = s_tex16 + y * PSP_TEX_W;
         if (is565)
         {
            for (x = 0; x < w; x++)
            {
               uint16_t c = src[x];
               uint16_t r = (c >> 11) & 0x1Fu;
               uint16_t g = (c >> 6)  & 0x1Fu;
               uint16_t b =  c        & 0x1Fu;
               dst[x] = (uint16_t)(0x8000u | (b << 10) | (g << 5) | r);
            }
         }
         else
         {
            for (x = 0; x < w; x++)
            {
               uint16_t c = src[x];
               dst[x] = (uint16_t)(0x8000u | ((c & 0x7C00u) >> 10) | (c & 0x03E0u) | ((c & 0x001Fu) << 10));
            }
         }
         dst[w] = dst[w - 1];
      }
      memcpy(s_tex16 + h * PSP_TEX_W, s_tex16 + (h - 1) * PSP_TEX_W, (size_t)(w + 1) * sizeof(uint16_t));
   }
   else
   {
      return;
   }

   sceKernelDcacheWritebackRange(s_tex16, (unsigned int)((h + 1) * PSP_TEX_W * sizeof(uint16_t)));

   filter = psp_get_tex_filter();

   sceGuStart(GU_DIRECT, s_guList);
   sceGuClearColor(0xFF000000);
   sceGuClear(GU_COLOR_BUFFER_BIT);

   sceGuTexMode(GU_PSM_5551, 0, 0, GU_FALSE);
   sceGuTexImage(0, PSP_TEX_W, PSP_TEX_H, PSP_TEX_W, s_tex16);
   sceGuTexFlush();
   sceGuTexFilter(filter, filter);

   psp_draw_strips((float)w, 0.0f, (float)h, s_dstX, s_dstY, s_dstW, s_dstY + s_dstH);

   sceGuFinish();
   sceGuSync(0, 0);
   sceDisplayWaitVblankStart();
   sceGuSwapBuffers();
}

VOID
VIDEO_SetupTouchArea(int window_w, int window_h, int draw_w, int draw_h)
{
   (void)window_w;
   (void)window_h;
   (void)draw_w;
   (void)draw_h;
}
