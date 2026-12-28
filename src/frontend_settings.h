#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { SETTINGS_PAUSE = 1, SETTINGS_DISPLAY, SETTINGS_AUDIO, SETTINGS_GROOVY,
       SETTINGS_TELEPORT, SETTINGS_APPEARANCE, SETTINGS_REMAP, SETTINGS_BINDINGS, SETTINGS_ASSIGN,
       SETTINGS_CHAPTERS, SETTINGS_CONTINUE, SETTINGS_NEW_PLUS, SETTINGS_BOSS_RUSH, SETTINGS_RUSH_RESULTS,
       SETTINGS_SURVIVAL, SETTINGS_SURVIVAL_RESULTS, SETTINGS_END_SURVIVAL };
/* Groovy's subpages are contiguous in menu order for selection and Back. */
enum { GROOVY_FIRST = SETTINGS_TELEPORT, GROOVY_ROWS = SETTINGS_APPEARANCE - GROOVY_FIRST + 1 };
enum { REMAP_INVERT_X, REMAP_INVERT_Y, REMAP_STICK, REMAP_PROMPTS, REMAP_BUTTONS, REMAP_RESTORE, REMAP_ROWS };
enum { APPEARANCE_ART, APPEARANCE_COSTUMES, APPEARANCE_LIGHTING, APPEARANCE_ROWS };
enum { CONTROLLER_BUTTONS = 16 };
enum { AUDIO_ASHLEY_VOICE = 6, AUDIO_ROWS };
/* The guest builds a contiguous list up to DISPLAY_ROWS. Keep IDs that its
 * shared preset-refresh code references outside the SDL menu. */
#ifdef _WIN32
enum { DISPLAY_PRESET, DISPLAY_RESOLUTION, DISPLAY_WINDOW_MODE, DISPLAY_FRAME_RATE, DISPLAY_VSYNC, DISPLAY_FOV, DISPLAY_SUBTITLE_SCALE,
       DISPLAY_ANTIALIAS, DISPLAY_TEXTURE_FILTER, DISPLAY_REFLECTIONS, DISPLAY_FOCUS, DISPLAY_MOVIES, DISPLAY_ROWS };
#else
enum { DISPLAY_FRAME_RATE, DISPLAY_VSYNC, DISPLAY_WINDOW_MODE, DISPLAY_SUBTITLE_SCALE, DISPLAY_FOCUS, DISPLAY_ROWS,
       DISPLAY_PRESET, DISPLAY_RESOLUTION, DISPLAY_ANTIALIAS, DISPLAY_TEXTURE_FILTER, DISPLAY_REFLECTIONS };
#endif
typedef struct { unsigned width, height; } RecompDisplaySize;
RecompDisplaySize recomp_display_size(void);
int recomp_frontend_widescreen(void);
float recomp_frontend_aspect(void);
int recomp_frontend_click(float *x, float *y);
void recomp_quit_to_desktop(void);
int recomp_movie_fill(void);
int recomp_window_mode(void);
unsigned recomp_subtitle_percent(void);
void recomp_draw_dialogue_subtitle(void);
int recomp_show_costumes(void);
int recomp_controller_prompts(void);
int recomp_remap_icons_active(void);
int recomp_prompt_style(void);
enum { MENU_GROOVY=1, MENU_PAUSE_GROOVY };
int recomp_take_menu_shortcut(int screen);
void recomp_native_menu_input(int active);
int recomp_teleport_count(void);
const char *recomp_choose_teleport(unsigned index);
const char *recomp_button_name(unsigned index);
unsigned recomp_bound_button(unsigned logical);
void recomp_bind_button(unsigned logical, unsigned physical);
void recomp_settings_label(int page, int row, char *out, size_t size);
void recomp_settings_adjust(int page, int row, int direction);
unsigned recomp_settings_master_level(void);
int recomp_vibration_preference(int original);
void recomp_confirm_vibration(int enabled);
void recomp_settings_audio_begin(void);
void recomp_settings_audio_end(int cancel);
#ifdef __cplusplus
}
#endif
