/* Features owned by the Windows renderer, overlay and DirectShow graph.
 * Keep the stock model, camera, materials and movie-skip paths on SDL. */
#include "debug_menu.h"
#include "frontend_settings.h"
#include "cheat_codes.h"
#include "lake_result.h"
#include "player_controls.h"
#include "wardrobe_portal.h"
#include "input/xinput_xbox.h"

void recomp_play_story_intro(const char *path) { (void)path; }
void recomp_filter_movie_skip(XBOX_INPUT_STATE *state) { (void)state; }
void recomp_play_lake_opening(void) {}
int recomp_play_lake_revival(const LakeResult *result) { (void)result; return 0; }
int crystal_lake_waypoint(float x, float z, float *dx, float *dz) { return 0; }
void recomp_capture_stage_camera(void) {}
void recomp_extend_town_horizon(void *data, uint32_t bytes) {}
void recomp_museum_graphics(void *data, uint32_t bytes) {}
int recomp_museum_camera(int update) { return 0; }
void recomp_museum_stride(uint32_t actor) {}
void recomp_museum_body(uint32_t row) {}
int recomp_wardrobe_holds_world(void) { return 0; }
int recomp_wardrobe_pose(int16_t *joints, int16_t *saved) { return 0; }
uint32_t recomp_wardrobe_transform_player(float *world) { return 0; }
void recomp_wardrobe_restore_player(uint32_t actor, const float *world) {}
int recomp_show_costumes(void) { return 0; }
void recomp_debug_set_extra_costumes(int count) {}
AshCostume recomp_debug_ash_costume(void) { return ASH_ORIGINAL; }
int recomp_use_ashley_voice(AshCostume costume) { return 0; }
int recomp_debug_medieval_ash(void) { return 0; }
int recomp_enhanced_art(void) { return 0; }
int recomp_enhanced_lighting(void) { return 0; }
uint32_t recomp_debug_world_lens(uint32_t focal, float unit, unsigned height) { return focal; }
int recomp_debug_antialias(void) { return 0; }
int recomp_debug_reflections(void) { return 0; }
unsigned recomp_texture_filtering(void) { return 1; }
int recomp_interpolate_view(void) { return 0; }
int recomp_movie_fill(void) { return 0; }
void recomp_debug_enable_video(int wide) {}
void recomp_debug_open_map_page(void) {}
void recomp_debug_open_costumes(void) {}
int recomp_reference_holds_world(void) { return 0; }
unsigned recomp_debug_cheats(void) { return 0; }
enum CodeSound recomp_take_code_sound(void) { return CODE_SILENT; }
int recomp_test_ash_quip_pressed(void) { return 0; }
int recomp_take_menu_shortcut(int screen) { return 0; }
int recomp_teleport_count(void) { return 0; }
const char *recomp_choose_teleport(unsigned index) { return "Unavailable"; }
int recomp_frontend_click(float *x, float *y) { return 0; }
