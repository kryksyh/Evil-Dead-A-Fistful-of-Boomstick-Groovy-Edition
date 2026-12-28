#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
int recomp_player_controls_active(void);
// The native selector uses modes 0 and 1. The remaining modes only apply
// to a fresh stick deflection during an existing actor lock.
enum { AIM_LEFT=2, AIM_RIGHT, AIM_FAR, AIM_NEAR };
typedef struct AimTarget {
    uint32_t actor;
    float x,z;
} AimTarget;
unsigned recomp_aim_flick(float x,float y,int locked);
uint32_t recomp_aim_neighbor(unsigned direction,float eye_x,float eye_z,float forward_x,float forward_z,
                            AimTarget current,const AimTarget *available,unsigned count);
int recomp_ground_gait(uint32_t animation);
uint32_t recomp_ground_stop(uint32_t gait, uint32_t requested);
void recomp_shape_player_sticks(const int16_t raw[4], float axes[4]);
void recomp_ground_steer(volatile float *facing_x, volatile float *facing_z, float target_x, float target_z,
                         float pressure_squared, float speed, float step, volatile float *move_x, volatile float *move_z);
void recomp_camera_look(float *x, float *y);
void recomp_camera_response(float *x, float *y, float horizontal, float vertical);
float recomp_camera_follow(float step);
float recomp_camera_tilt(float input, float step);
void recomp_reset_camera_tilt(void);
int recomp_museum_camera(int simulation_update);
void recomp_museum_stride(uint32_t actor);
void recomp_museum_body(uint32_t render_row);
#ifdef __cplusplus
}
#endif
