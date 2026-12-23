#ifndef ECD_PLATFORM_H
#define ECD_PLATFORM_H

/* Vita-side services the loader and the Android reimplementations share. */

/* Where make_game_data.py's output lives on the Vita (lib/, assets/,
 * files/ for the game's saves). */
#define ECD_DATA_DIR "ux0:data/ecds"
/* The same with a trailing slash, for string concatenation (the
 * Bladeslinger-derived files in src/android/ use this name). */
#define DATA_PATH ECD_DATA_DIR "/"
/* The Android package name, as the game sees it in its paths. */
#define ECD_PACKAGE "com.aim.racing"

/* Show a message box until the user closes it. Brings up vitaGL first if
 * nothing has, so it works before the game owns the display. */
void ecd_vita_show_error(const char *msg);

/* The shader cache is (nearly) empty: this start will take minutes. */
int ecd_first_start(void);

/* Bring up vitaGL once (960x544, shader cache, memory pools). EGL's
 * eglInitialize calls it; so does ecd_vita_show_error if nothing has. */
void ecd_gl_init(void);
/* Starts ecd_gl_init's work on a thread; ecd_gl_init then waits for it. */
void ecd_gl_init_async(void);

#endif /* ECD_PLATFORM_H */
