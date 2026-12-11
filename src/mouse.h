#ifndef MOUSE_H
#define MOUSE_H

enum { MOUSE_CAM_OTHER = 0, MOUSE_CAM_FOOT = 1, MOUSE_CAM_VEHICLE = 2 };

void mouse_install_hooks(void);
int mouse_camera_mode(void);
void mouse_look(float dx, float dy);
void mouse_set_capture_active(int on);
void mouse_clear(void);
unsigned long mouse_animator_frame(void);
int mouse_engine_paused(void);

#endif
