/* PlayStation Portable platform glue for SDLPAL (SDL2). */
#include "main.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <psppower.h>

/*
 * Lock SDLPAL's smooth-movement pacing (and RNG playback) directly to PSP's
 * hardware VBlank counter (59.94 Hz). With frequency=60 and PAL_MOVE_INTERP_FPS=30,
 * uStepTicks = 60/30 = exact 2 hardware VBlanks per sub-frame, eliminating any
 * phase drift or beat jitter against PSP's 59.94 Hz LCD.
 */
Uint64
__wrap_SDL_GetPerformanceFrequency(void)
{
   return 60;
}

Uint64
__wrap_SDL_GetPerformanceCounter(void)
{
   static uint32_t s_last = 0;
   static Uint64   s_high = 0;
   uint32_t cur = sceDisplayGetVcount();
   if (cur < s_last)
   {
      s_high += 0x100000000ULL;
   }
   s_last = cur;
   return s_high | (Uint64)cur;
}

/* Leave 2 MB for kernel/OS and give the main thread a generous 512 KB stack. */
PSP_HEAP_SIZE_KB(-2048);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);

static char s_pspBaseDir[256] = "./";

/*
 * Cache read-only files <= 1 MB in RAM via funopen() and immediately close the
 * underlying ms0: descriptor. Real PSP fatms/CFW environments can cap
 * simultaneously open ms0: handles around 8-10, while SDLPAL otherwise keeps
 * ~10 MKF files open concurrently (causing later opens like pat.mkf to fail
 * with SCE_KERNEL_ERROR_MFILE, which libcglue __set_errno leaves as stale errno=2).
 */
#define PSP_MEMFILE_MAX_SIZE (1024 * 1024)

#ifdef __LARGE64_FILES
typedef _fpos64_t psp_mem_fpos_t;
#else
typedef fpos_t psp_mem_fpos_t;
#endif

typedef struct {
   unsigned char *data;
   long           size;
   long           pos;
} PSPMemFile;

static int
psp_memfile_read(void *cookie, char *buf, _READ_WRITE_BUFSIZE_TYPE n)
{
   PSPMemFile *mf = (PSPMemFile *)cookie;
   long avail;
   if (!mf || n <= 0) return 0;
   avail = mf->size - mf->pos;
   if (avail <= 0) return 0;
   if ((long)n > avail) n = (_READ_WRITE_BUFSIZE_TYPE)avail;
   memcpy(buf, mf->data + mf->pos, (size_t)n);
   mf->pos += (long)n;
   return (int)n;
}

static psp_mem_fpos_t
psp_memfile_seek(void *cookie, psp_mem_fpos_t offset, int whence)
{
   PSPMemFile *mf = (PSPMemFile *)cookie;
   long next;
   if (!mf) return (psp_mem_fpos_t)-1;
   if (whence == SEEK_SET)
      next = (long)offset;
   else if (whence == SEEK_CUR)
      next = mf->pos + (long)offset;
   else if (whence == SEEK_END)
      next = mf->size + (long)offset;
   else
      return (psp_mem_fpos_t)-1;

   if (next < 0) return (psp_mem_fpos_t)-1;
   if (next > mf->size) next = mf->size;
   mf->pos = next;
   return (psp_mem_fpos_t)mf->pos;
}

static int
psp_memfile_close(void *cookie)
{
   PSPMemFile *mf = (PSPMemFile *)cookie;
   if (mf)
   {
      free(mf->data);
      free(mf);
   }
   return 0;
}

extern FILE *__real_fopen(const char *path, const char *mode);

FILE *
__wrap_fopen(const char *path, const char *mode)
{
   FILE *fp = __real_fopen(path, mode);
   int saved_errno;
   long sz;

   if (!fp || !mode) return fp;
   if (strcmp(mode, "rb") != 0 && strcmp(mode, "r") != 0) return fp;

   saved_errno = errno;
   if (fseek(fp, 0, SEEK_END) == 0)
   {
      sz = ftell(fp);
      if (sz > 0 && sz <= PSP_MEMFILE_MAX_SIZE && fseek(fp, 0, SEEK_SET) == 0)
      {
         PSPMemFile *mf = (PSPMemFile *)malloc(sizeof(PSPMemFile));
         unsigned char *buf = (unsigned char *)malloc((size_t)sz);
         if (mf && buf && fread(buf, 1, (size_t)sz, fp) == (size_t)sz)
         {
            FILE *memfp;
            mf->data = buf;
            mf->size = sz;
            mf->pos  = 0;
            memfp = funopen(mf, psp_memfile_read, NULL, psp_memfile_seek, psp_memfile_close);
            if (memfp)
            {
               fclose(fp);
               errno = saved_errno;
               return memfp;
            }
         }
         free(buf);
         free(mf);
      }
   }

   fseek(fp, 0, SEEK_SET);
   errno = saved_errno;
   return fp;
}

/* SDL2 PSP joystick button indices (src/joystick/psp/SDL_sysjoystick.c):
 * 0: Triangle, 1: Circle, 2: Cross, 3: Square,
 * 4: L, 5: R, 6: Down, 7: Left, 8: Up, 9: Right,
 * 10: Select, 11: Start
 */
static Uint8 s_pspDpadHat = SDL_HAT_CENTERED;

static int psp_input_filter(const SDL_Event *lpEvent, volatile PALINPUTSTATE *state)
{
   if (lpEvent->type == SDL_JOYBUTTONDOWN || lpEvent->type == SDL_JOYBUTTONUP)
   {
      int down = (lpEvent->type == SDL_JOYBUTTONDOWN);
      Uint8 btn = lpEvent->jbutton.button;

      if (btn >= 6 && btn <= 9)
      {
         Uint8 bit = 0;
         SDL_Event ev;
         switch (btn)
         {
         case 6: bit = SDL_HAT_DOWN;  break;
         case 7: bit = SDL_HAT_LEFT;  break;
         case 8: bit = SDL_HAT_UP;    break;
         case 9: bit = SDL_HAT_RIGHT; break;
         }
         if (down)
            s_pspDpadHat |= bit;
         else
            s_pspDpadHat &= (Uint8)~bit;

         SDL_zero(ev);
         ev.type = SDL_JOYHATMOTION;
         ev.jhat.which = lpEvent->jbutton.which;
         ev.jhat.hat = 0;
         ev.jhat.value = s_pspDpadHat;
         SDL_PushEvent(&ev);
         return 1;
      }

      if (down)
      {
         switch (btn)
         {
         case 1:  state->dwKeyPress |= kKeySearch;            break; /* Circle: confirm/search */
         case 2:  state->dwKeyPress |= kKeyMenu;              break; /* Cross: cancel/menu */
         case 0:  state->dwKeyPress |= kKeyStatus;            break; /* Triangle: status */
         case 3:  state->dwKeyPress |= kKeyForce;             break; /* Square: magic/force */
         case 4:  state->dwKeyPress |= kKeyPgUp | kKeyRepeat; break; /* L: page up / repeat */
         case 5:  state->dwKeyPress |= kKeyPgDn | kKeyAuto;   break; /* R: page down / auto */
         case 10: state->dwKeyPress |= kKeyDefend | kKeyFlee; break; /* Select: defend / flee */
         case 11: state->dwKeyPress |= kKeyMenu;              break; /* Start: menu */
         default: break;
         }
      }
      return 1;
   }
   return 0;
}

BOOL
UTIL_GetScreenSize(
   DWORD *pdwScreenWidth,
   DWORD *pdwScreenHeight
)
{
   if (pdwScreenWidth) *pdwScreenWidth = 480;
   if (pdwScreenHeight) *pdwScreenHeight = 272;
   return TRUE;
}

BOOL
UTIL_IsAbsolutePath(
   LPCSTR lpszFileName
)
{
   if (!lpszFileName || !lpszFileName[0]) return FALSE;
   if (lpszFileName[0] == '/') return TRUE;
   /* PSP device paths such as ms0:/... or ef0:/... */
   for (const char *p = lpszFileName; *p && *p != '/'; p++)
   {
      if (*p == ':') return TRUE;
   }
   return FALSE;
}

INT
UTIL_Platform_Startup(
   int   argc,
   char *argv[]
)
{
   if (argc > 0 && argv && argv[0] && argv[0][0])
   {
      const char *slash = strrchr(argv[0], '/');
      if (slash)
      {
         size_t len = (size_t)(slash - argv[0]);
         if (len > 0 && len < sizeof(s_pspBaseDir) - 1)
         {
            memcpy(s_pspBaseDir, argv[0], len);
            s_pspBaseDir[len] = '\0';
            sceIoChdir(s_pspBaseDir);
            chdir(s_pspBaseDir);
         }
      }
   }
   return 0;
}

INT
UTIL_Platform_Init(
   int   argc,
   char *argv[]
)
{
   char check_path[256];
   (void)argc;
   (void)argv;

   scePowerSetClockFrequency(333, 333, 166);
   PAL_RegisterInputFilter(NULL, psp_input_filter, NULL);
   gConfig.fLaunchSetting = FALSE;

   /*
    * PSP Allegrex MIPS has no hardware double-precision FPU, and SDL2's PSP
    * audio thread runs at higher priority than the main thread. Default
    * OPLCore=DBFLT (software double) @ 49716 Hz + ResampleQuality=4 (32-tap
    * SINC) consumes >100% CPU and starves the main thread once BGM starts.
    * Force integer OPL2 at native output rate with fast resampling.
    */
   if (gConfig.eOPLCore == OPLCORE_DBFLT || gConfig.eOPLCore == OPLCORE_NUKED)
   {
      gConfig.eOPLCore = OPLCORE_DBINT;
   }
   gConfig.eOPLChip = OPLCHIP_OPL2;
   gConfig.fUseSurroundOPL = FALSE;
   if (gConfig.iOPLSampleRate != gConfig.iSampleRate)
   {
      gConfig.iOPLSampleRate = gConfig.iSampleRate;
   }
   if (gConfig.iResampleQuality > 1)
   {
      gConfig.iResampleQuality = 0;
   }
   if (gConfig.dwAudioBufferSize < 2048)
   {
      gConfig.dwAudioBufferSize = 2048;
   }

   /* Verify pat.mkf exists before opening MKF files, so a genuinely missing file
    * reports the exact directory and raw sceIoOpen status code. */
   if (!UTIL_GetFullPathName(check_path, sizeof(check_path), gConfig.pszGamePath, "pat.mkf"))
   {
      char cwd[256] = "(unknown)";
      char msg[384];
      SceUID fd = sceIoOpen("pat.mkf", PSP_O_RDONLY, 0777);
      if (fd >= 0)
      {
         sceIoClose(fd);
      }
      else
      {
         getcwd(cwd, sizeof(cwd));
         snprintf(msg, sizeof(msg),
            "Missing pat.mkf!\nDir: %s\nCWD: %s\nsceIoOpen=0x%08x\nPut all PAL98 files next to EBOOT.PBP.",
            s_pspBaseDir, cwd, (unsigned int)fd);
         SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "SDLPAL PSP", msg, NULL);
         sceKernelExitGame();
         return -1;
      }
   }

   return 0;
}

VOID
UTIL_Platform_Quit(
   VOID
)
{
   sceKernelExitGame();
}
