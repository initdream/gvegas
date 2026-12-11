#ifndef JNI_SHIM_H
#define JNI_SHIM_H

#ifdef __cplusplus
extern "C" {
#endif

void *NVThreadGetCurrentJNIEnv(void);
void jni_load(void);
void jni_init_input(void);

void jni_gamepad_connect(int which);
void jni_gamepad_disconnect(int instance);
void jni_pump_gamepad(void);
void jni_mark_can_render(void);
void jni_update(void);
int jni_draw_frame(void *env, float dt);
void jni_keyboard_text(const char *utf8);
void jni_keyboard_backspace(void);
void jni_keyboard_key(int android_keycode, int down);
void jni_left_stick(int x, int y);
void jni_right_stick(int x, int y);
void jni_call_app_pause(void);
void jni_call_app_resume(void);

#ifdef __cplusplus
}
#endif

#endif
