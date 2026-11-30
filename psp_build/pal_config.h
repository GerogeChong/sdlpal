/* PlayStation Portable configuration for SDLPAL (SDL2). */
#ifndef PAL_CONFIG_H
# define PAL_CONFIG_H

# define PAL_PREFIX            "./"
# define PAL_SAVE_PREFIX       "./"
# define PAL_CONFIG_PREFIX     "./"
# define PAL_SCREENSHOT_PREFIX "./"

# define PAL_DEFAULT_WINDOW_WIDTH    480
# define PAL_DEFAULT_WINDOW_HEIGHT   272
# define PAL_DEFAULT_TEXTURE_WIDTH   320
# define PAL_DEFAULT_TEXTURE_HEIGHT  200

# define PAL_VIDEO_INIT_FLAGS  (SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN)
# define PAL_SDL_INIT_FLAGS    (SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_JOYSTICK)

# define PAL_HAS_JOYSTICKS        1
# define PAL_HAS_TOUCH            0
# define PAL_HAS_GLSL             0
# define PAL_HAS_CONFIG_PAGE      0
# define PAL_HAS_NATIVEMIDI       0
# define PAL_HAS_OPUS             0
# define PAL_HAS_PLATFORM_STARTUP 1

# define PLATFORM_DEFAULT_SAMPLERATE    22050
# define PAL_AUDIO_DEFAULT_BUFFER_SIZE  2048

# define PAL_FILESYSTEM_IGNORE_CASE 0
# define PAL_LARGE static

# define PAL_PLATFORM          "PlayStation Portable"
# define PAL_CREDIT            "SDLPAL"
# define PAL_PORTYEAR          "2026"

# include <sys/time.h>

#endif
