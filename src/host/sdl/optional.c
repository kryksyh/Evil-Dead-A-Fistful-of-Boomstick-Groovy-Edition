/* Hooks outside the SDL frontend, movie player and renderer. */
#include "debug_menu.h"
#include "lake_result.h"
#include "player_controls.h"
#include "wardrobe_portal.h"

void recomp_play_lake_opening(void) {}
int recomp_play_lake_revival(const LakeResult *result) { (void)result; return 0; }
int crystal_lake_waypoint(float x, float z, float *dx, float *dz) { return 0; }
void recomp_museum_graphics(void *data, uint32_t bytes) {}
int recomp_museum_camera(int update) { return 0; }
void recomp_museum_stride(uint32_t actor) {}
void recomp_museum_body(uint32_t row) {}
int recomp_wardrobe_holds_world(void) { return 0; }
int recomp_wardrobe_pose(int16_t *joints, int16_t *saved) { return 0; }
uint32_t recomp_wardrobe_transform_player(float *world) { return 0; }
void recomp_wardrobe_restore_player(uint32_t actor, const float *world) {}
int recomp_interpolate_view(void) { return 0; }

int recomp_reference_holds_world(void) { return 0; }
int recomp_test_ash_quip_pressed(void) { return 0; }
