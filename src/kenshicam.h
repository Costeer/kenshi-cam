#pragma once
#define KC_VERSION "0.1.0"

typedef struct { float x, y, z; } vec3;

// State the overlay reads from the render thread. Plain floats/ints: a torn read only
// misplaces one frame of the marker.
typedef struct {
    vec3 focus;
    int show_pivot, orbiting, free;
    int yaw_dir;        // +1 / -1: last direction the camera turned
    float orbit_floor_deg;   // lowest orbit angle; below it the view tilts up in place
    vec3 sun; int have_sun;  // unit sun direction as the engine reports it
    int menu_open; volatile long menu_wheel;
    float marker_scale, marker_rgb[3]; int marker_covered;
    void *render_cam;
} kc_shared;

extern kc_shared g_shared;

// Recently written camera positions and the focus point each one was built around, so the
// overlay can draw the marker for the frame actually on screen (rendering lags the game).
#define KC_POSE_HIST 16
typedef struct { volatile long seq; vec3 pos, focus; } kc_pose_rec;
extern kc_pose_rec g_pose_hist[KC_POSE_HIST];
extern volatile long g_pose_head;
double kc_now(void);
void kc_log(const char *fmt, ...);
void overlay_install(void);
void overlay_after_scene(void);
// settings menu (menu.c)
extern unsigned char g_mbtn[8];
int menu_cursor_over(void);
void kc_ini_set(const char *sect, const char *key, const char *val);
void kc_reset_config(void);
