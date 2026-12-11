#define _GNU_SOURCE
#include "jni_shim.h"

#include <SDL2/SDL.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "egl_shim.h"
#include "iap_shim.h"
#include "mouse.h"
#include "opensles_shim.h"
#include "so_util.h"
#include "so_util_x64.h"

#ifndef GV_KB_MOUSE
#define GV_KB_MOUSE 0
#endif

extern Module mod_game;

typedef int jint;
typedef int jsize;
typedef unsigned char jboolean;
typedef signed char jbyte;
typedef void *jobject;
typedef jobject jclass;
typedef jobject jstring;
typedef jobject jarray;
typedef jobject jobjectArray;
typedef jobject jbyteArray;
typedef void *jmethodID;
typedef union {
  jboolean z;
  jbyte b;
  char c;
  short s;
  jint i;
  long long j;
  float f;
  double d;
  jobject l;
} jvalue;
#define JNI_FALSE 0
#define JNI_TRUE 1

#define JNI_MAGIC_ASSET ((void *)0xA55E7001u)

typedef struct {
  uint32_t magic;
  const char *text;
} FakeJString;
typedef struct {
  uint32_t magic;
  const char *name;
} FakeClass;
typedef struct {
  uint32_t magic;
  char rettype;
  const char *name;
} FakeMethod;
typedef struct {
  int count;
  void *item[32];
} FakeArray;

static FakeClass g_game_class;
#define JNI_CLASS (&g_game_class)

static jstring jni_NewStringUTF(void *env, const char *s);

static void *g_vm = NULL;
static void *g_env = NULL;
static void *vm_obj[2];
static void *env_obj[2];

static SDL_GameController *g_pad;
static int g_screen_w = 0, g_screen_h = 0;

static char g_kb_text[512];
static int g_kb_visible;

static void jni_keyboard_send(void) {
  static int (*send_fn)(void *, void *, void *);
  if (!send_fn)
    send_fn = (int (*)(void *, void *, void *))so_find_addr_safe(
        "Java_com_gameloft_android_GAND_GloftGGSS_GLUtils_SUtils_nativeSendKeyboardData");
  if (send_fn && g_kb_visible) {
    jstring js = jni_NewStringUTF(g_env, g_kb_text);
    send_fn(g_env, JNI_CLASS, js);
  }
}

void jni_keyboard_text(const char *utf8) {
  if (!utf8 || !*utf8) return;
  size_t l = strlen(g_kb_text), a = strlen(utf8);
  if (l + a >= sizeof(g_kb_text)) a = sizeof(g_kb_text) - l - 1;
  memcpy(g_kb_text + l, utf8, a);
  g_kb_text[l + a] = 0;
  jni_keyboard_send();
}

void jni_keyboard_backspace(void) {
  size_t l = strlen(g_kb_text);
  if (!l) return;
  l--;
  while (l > 0 && ((unsigned char)g_kb_text[l] & 0xc0) == 0x80) l--;
  g_kb_text[l] = 0;
  jni_keyboard_send();
}

#define AKEYCODE_DPAD_UP 19
#define AKEYCODE_DPAD_DOWN 20
#define AKEYCODE_DPAD_LEFT 21
#define AKEYCODE_DPAD_RIGHT 22
#define AKEYCODE_BACK 4
#define AKEYCODE_DPAD_CENTER 23
#define AKEYCODE_MENU 82

static intptr_t jni_zero(void *env, ...) {
  (void)env;
  return 0;
}
static void jni_void(void *env, ...) {
  (void)env;
}

static jint jni_GetVersion(void *env) {
  (void)env;
  return 0x10004;
}

static jclass jni_FindClass(void *env, const char *name) {
  (void)env;
  FakeClass *c = calloc(1, sizeof(*c));
  c->magic = 0xC1A5;
  c->name = name ? strdup(name) : "";
  return (jclass)c;
}

static char jni_ret_type(const char *sig) {
  const char *p = sig ? strrchr(sig, ')') : NULL;
  return (p && p[1]) ? p[1] : 'V';
}

static jmethodID jni_make_method(const char *name, const char *sig) {
  FakeMethod *m = calloc(1, sizeof(*m));
  m->magic = 0xD1D0;
  m->rettype = jni_ret_type(sig);
  m->name = name ? strdup(name) : "";
  return (jmethodID)m;
}

static jmethodID jni_GetMethodID(void *env, jclass c, const char *name, const char *sig) {
  (void)env;
  (void)c;
  fprintf(stderr, "[jni] GetMethodID(%s %s)\n", name ? name : "?", sig ? sig : "?");
  return jni_make_method(name, sig);
}

static jmethodID jni_GetStaticMethodID(void *env, jclass c, const char *name, const char *sig) {
  (void)env;
  (void)c;
  fprintf(stderr, "[jni] GetStaticMethodID(%s %s)\n", name ? name : "?", sig ? sig : "?");
  return jni_make_method(name, sig);
}

static const char *device_env(const char *name, const char *def) {
  const char *v = getenv(name);
  return (v && *v) ? v : def;
}

static void *jni_call_value(jmethodID method) {
  FakeMethod *m = (FakeMethod *)method;
  if (!m || m->magic != 0xD1D0) return NULL;
  const char *n = m->name;
  if (m->rettype == '[') {
    FakeArray *a = calloc(1, sizeof(*a));
    a->count = 0;
    return a;
  }
  if (m->rettype != 'L') {
    return NULL;
  }

  const char *text = "";
  if (!strcmp(n, "getPackage"))
    text = "com.gameloft.android.GAND.GloftGGSS";
  else if (!strcmp(n, "getGameName"))
    text = "GangstarVegas";
  else if (!strcmp(n, "getSDFolder")) {
    const char *o = getenv("GV_SDFOLDER");
    text = o && *o ? o : (getenv("GV_DATA") ? getenv("GV_DATA") : ".");
  } else if (!strcmp(n, "getSaveFolder")) {
    static char save_dir[2048];
    const char *o = getenv("GV_SAVEFOLDER");
    if (o && *o)
      snprintf(save_dir, sizeof(save_dir), "%s", o);
    else
      snprintf(save_dir, sizeof(save_dir), "%s/saves", getenv("GV_DATA") ? getenv("GV_DATA") : ".");
    text = save_dir;
  } else if (!strcmp(n, "GetApkPath")) {
    static char apk_path[2048];
    const char *o = getenv("GV_APKPATH");
    if (o && *o)
      snprintf(apk_path, sizeof(apk_path), "%s", o);
    else
      snprintf(
          apk_path, sizeof(apk_path), "%s/game.apk", getenv("GV_DATA") ? getenv("GV_DATA") : ".");
    text = apk_path;
  } else if (!strcmp(n, "GetObbPath")) {
    const char *o = getenv("GV_OBBPATH");
    text = o && *o ? o : (getenv("GV_DATA") ? getenv("GV_DATA") : ".");
  } else if (!strcmp(n, "GetMainObbName"))
    text = "main.obb";
  else if (!strcmp(n, "GetPatchObbName"))
    text = "patch.obb";
  else if (!strcmp(n, "GetExtraObbName"))
    text = "";
  else if (!strcmp(n, "getUserAgent"))
    text = "Linux";
  else if (!strcmp(n, "getMetaDataValue"))
    text = "";

  else if (!strcmp(n, "getHDIDFV") || !strcmp(n, "getNHDIDFV"))
    text = "9f86d081884c7d65";
  else if (!strcmp(n, "getHDIDFVVersion"))
    text = "2";

  else if (!strcmp(n, "GetPhoneManufacturer") || !strcmp(n, "getPhoneManufacturer"))
    text = device_env("GV_DEVICE_MANUFACTURER", "NVIDIA");
  else if (!strcmp(n, "GetPhoneModel") || !strcmp(n, "getPhoneModel") ||
           !strcmp(n, "getPhoneDevice") || !strcmp(n, "getPhoneProduct"))
    text = device_env("GV_DEVICE_MODEL", "Nexus 7");
  else if (!strcmp(n, "GetPhoneCPUName") || !strcmp(n, "GetPhoneCPUPart"))
    text = device_env("GV_DEVICE_CPU", "ARM Cortex-A9");
  else if (!strcmp(n, "GetPhoneCPUArch"))
    text = device_env("GV_DEVICE_ARCH", "ARMv7");
  else if (!strcmp(n, "GetPhoneGPUName") || !strcmp(n, "getManufacturerModel") ||
           !strcmp(n, "getPhoneBrandModel") || !strcmp(n, "getDeviceName"))
    text = device_env("GV_DEVICE_GPU", "NVIDIA Tegra 3");
  else if (!strcmp(n, "GetPhoneFirmware") || !strcmp(n, "getDeviceFirmware"))
    text = device_env("GV_DEVICE_FIRMWARE", "4.4.2");
  return jni_NewStringUTF(NULL, text);
}

static jobject jni_NewGlobalRef(void *env, jobject o) {
  (void)env;
  return o;
}
static jobject jni_NewLocalRef(void *env, jobject o) {
  (void)env;
  return o;
}
static void jni_DeleteRef(void *env, jobject o) {
  (void)env;
  (void)o;
}

static jstring jni_NewStringUTF(void *env, const char *s) {
  (void)env;
  FakeJString *js = calloc(1, sizeof(*js));
  js->magic = 0x5712;
  js->text = s ? s : "";
  return (jstring)js;
}

static const char *jni_GetStringUTFChars(void *env, jstring s, jboolean *copy) {
  (void)env;
  if (copy) *copy = JNI_FALSE;
  if (!s || ((FakeJString *)s)->magic != 0x5712) return "";
  return ((FakeJString *)s)->text;
}

static jsize jni_GetStringUTFLength(void *env, jstring s) {
  (void)env;
  const char *p = jni_GetStringUTFChars(env, s, NULL);
  return p ? (jsize)strlen(p) : 0;
}

#define KV_MAX 256
typedef struct {
  char key[128];
  char val[512];
} KV;
static KV g_kv[KV_MAX];
static int g_kv_count = 0;

static const char *kv_get(const char *key) {
  if (!key) return NULL;
  for (int i = 0; i < g_kv_count; i++)
    if (!strcmp(g_kv[i].key, key)) return g_kv[i].val;
  return NULL;
}
static void kv_set(const char *key, const char *val) {
  if (!key) return;
  for (int i = 0; i < g_kv_count; i++) {
    if (!strcmp(g_kv[i].key, key)) {
      snprintf(g_kv[i].val, sizeof(g_kv[i].val), "%s", val ? val : "");
      return;
    }
  }
  if (g_kv_count >= KV_MAX) return;
  snprintf(g_kv[g_kv_count].key, sizeof(g_kv[g_kv_count].key), "%s", key);
  snprintf(g_kv[g_kv_count].val, sizeof(g_kv[g_kv_count].val), "%s", val ? val : "");
  g_kv_count++;
}

static jobjectArray jni_NewObjectArray(void *env, jsize n, jclass c, jobject init) {
  (void)env;
  (void)c;
  FakeArray *a = calloc(1, sizeof(*a));
  a->count = n > 32 ? 32 : n;
  for (int i = 0; i < a->count; i++) a->item[i] = init;
  return (jobjectArray)a;
}

static jsize jni_GetArrayLength(void *env, jarray a) {
  (void)env;
  return a ? ((FakeArray *)a)->count : 0;
}

static jobject jni_GetObjectArrayElement(void *env, jobjectArray a, jsize i) {
  (void)env;
  if (!a || i < 0 || i >= ((FakeArray *)a)->count) return NULL;
  return ((FakeArray *)a)->item[i];
}

static void jni_SetObjectArrayElement(void *env, jobjectArray a, jsize i, jobject o) {
  (void)env;
  if (!a || i < 0 || i >= 32) return;
  ((FakeArray *)a)->item[i] = o;
  if (i >= ((FakeArray *)a)->count) ((FakeArray *)a)->count = i + 1;
}

static jbyteArray jni_NewByteArray(void *env, jsize n) {
  (void)env;
  FakeArray *a = calloc(1, sizeof(*a));
  a->count = n;
  return (jbyteArray)a;
}

static jbyte *jni_GetByteArrayElements(void *env, jbyteArray a, jboolean *copy) {
  (void)env;
  (void)a;
  if (copy) *copy = JNI_TRUE;
  static jbyte buf[65536];
  return buf;
}

static int gluid_buf[8] = {0x12345678u, 0x9abcdef0u, 0x0f0f0f0fu, 0xdeadbeefu, 0, 0, 0, 0};
static void *jni_GetIntArrayElements(void *env, jarray a, jboolean *copy) {
  (void)env;
  (void)a;
  if (copy) *copy = JNI_TRUE;
  return gluid_buf;
}
static void *jni_GetPrimArrayElements(void *env, jarray a, jboolean *copy) {
  (void)env;
  (void)a;
  if (copy) *copy = JNI_TRUE;
  static char buf[256];
  return buf;
}

static jint jni_GetJavaVM(void *env, void **vm) {
  (void)env;
  if (vm) *vm = g_vm;
  return 0;
}

static jint vm_AttachCurrentThread(void *vm, void **env, void *args) {
  (void)vm;
  (void)args;
  if (env) *env = g_env;
  return 0;
}

static jint vm_GetEnv(void *vm, void **env, jint version) {
  (void)vm;
  (void)version;
  if (env) *env = g_env;
  return 0;
}

static jobject jni_CallObject(void *env, ...) {
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  const char *name = (m && m->magic == 0xD1D0) ? m->name : "";
  void *r = NULL;

  if (!strcmp(name, "getPreferenceString")) {
    jstring key = va_arg(ap, jstring);
    jstring def = va_arg(ap, jstring);
    const char *v = kv_get(jni_GetStringUTFChars(env, key, NULL));
    if (!v) v = jni_GetStringUTFChars(env, def, NULL);
    r = jni_NewStringUTF(env, v ? v : "");
  } else if (!strcmp(name, "getSharedValue")) {
    jstring key = va_arg(ap, jstring);
    const char *v = kv_get(jni_GetStringUTFChars(env, key, NULL));
    r = jni_NewStringUTF(env, v ? v : "");
  } else if (!strcmp(name, "GetVirtualKeyboardText")) {
    r = jni_NewStringUTF(env, g_kb_text);
  } else if (!strcmp(name, "setSharedValue")) {
    jstring key = va_arg(ap, jstring);
    jstring val = va_arg(ap, jstring);
    kv_set(jni_GetStringUTFChars(env, key, NULL), jni_GetStringUTFChars(env, val, NULL));
  } else {
    r = jni_call_value((jmethodID)m);
  }
  va_end(ap);
  return r;
}

static int jni_is_connectivity_name(const char *n) {
  if (!n) return 0;
  static const char *names[] = {"initCheckConnectionType",
                                "retrieveConnectionType",
                                "getConnectionType",
                                "hasAnyInternetConnection",
                                "hasInternetViaWifi",
                                "hasInternetViaMobile",
                                "isWifiEnabled",
                                "isConnected",
                                "IsConnected",
                                "hasConnectivity",
                                "HasConnectivity",
                                "hasNetworkConnection",
                                "isOnline",
                                "IsOnline",
                                NULL};
  for (int i = 0; names[i]; i++)
    if (!strcmp(n, names[i])) return 1;
  return 0;
}

static jboolean jni_CallBoolean(void *env, ...) {
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  jboolean r = JNI_FALSE;
  if (m && m->magic == 0xD1D0 && !strcmp(m->name, "isSharedValue")) {
    jstring key = va_arg(ap, jstring);
    r = kv_get(jni_GetStringUTFChars(env, key, NULL)) ? JNI_TRUE : JNI_FALSE;
  } else if (m && m->magic == 0xD1D0 && !strcmp(m->name, "IsKeyboardVisible")) {
    r = g_kb_visible ? JNI_TRUE : JNI_FALSE;
  } else if (m && m->magic == 0xD1D0 && iap_offline_enabled() &&
             (!strcmp(m->name, "hasAnyInternetConnection") ||
              !strcmp(m->name, "HasInternetConnection") || !strcmp(m->name, "hasConnectivity") ||
              !strcmp(m->name, "HasConnectivity") || !strcmp(m->name, "isConnected") ||
              !strcmp(m->name, "IsConnected") || !strcmp(m->name, "hasNetworkConnection"))) {
    r = JNI_TRUE;
    static int logged;
    if (++logged <= 20) fprintf(stderr, "[iap] connectivity query %s -> true\n", m->name);
  }
  va_end(ap);
  if (m && m->magic == 0xD1D0 && jni_is_connectivity_name(m->name)) {
    static int logged;
    if (++logged <= 200) fprintf(stderr, "[iap] connectivity-bool %s -> %d\n", m->name, r);
  }
  return r;
}
static void jni_CallVoid(void *env, ...) {
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  const char *name = (m && m->magic == 0xD1D0) ? m->name : "";
  if (!strcmp(name, "ShowKeyboard")) {
    jstring s = va_arg(ap, jstring);
    const char *t = jni_GetStringUTFChars(env, s, NULL);
    snprintf(g_kb_text, sizeof(g_kb_text), "%s", t ? t : "");
    g_kb_visible = 1;
    fprintf(stderr, "[input] keyboard shown, initial='%s'\n", g_kb_text);
  } else if (!strcmp(name, "buyItem")) {
    jstring sku_s = va_arg(ap, jstring);
    const char *sku = jni_GetStringUTFChars(env, sku_s, NULL);
    fprintf(stderr, "[iap] buyItem sku=%s (offline grant)\n", sku ? sku : "?");
    iap_complete_purchase(sku, 1);

    static void (*send_data)(void *, void *, void *);
    if (!send_data)
      send_data = (void (*)(void *, void *, void *))so_find_addr_safe(
          "Java_com_gameloft_android_GAND_GloftGGSS_iab_InAppBilling_nativeSendData");
    if (send_data && sku) {
      char payload[512];
      snprintf(payload, sizeof(payload), "{\"result\":0,\"sku\":\"%s\",\"owned\":1}", sku);
      send_data(g_env, JNI_CLASS, jni_NewStringUTF(env, payload));
    }
  } else if (!strcmp(name, "HideKeyboard")) {
    g_kb_visible = 0;
  }
  va_end(ap);
}

static void kb_show(void *env, jstring s, jint maxlen) {
  (void)maxlen;
  const char *t = jni_GetStringUTFChars(env, s, NULL);
  snprintf(g_kb_text, sizeof(g_kb_text), "%s", t ? t : "");
  g_kb_visible = 1;
  fprintf(stderr, "[input] keyboard shown, initial='%s'\n", g_kb_text);
}

static void jni_CallVoidV(void *env, ...) {
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  char *args = va_arg(ap, char *);
  const char *name = (m && m->magic == 0xD1D0) ? m->name : "";
  if (!strcmp(name, "ShowKeyboard") && args)
    kb_show(env, *(jstring *)args, *(jint *)(args + 4));
  else if (!strcmp(name, "HideKeyboard"))
    g_kb_visible = 0;
  va_end(ap);
}

static void jni_CallVoidA(void *env, ...) {
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  jvalue *args = va_arg(ap, jvalue *);
  const char *name = (m && m->magic == 0xD1D0) ? m->name : "";
  if (!strcmp(name, "ShowKeyboard") && args)
    kb_show(env, args[0].l, args[1].i);
  else if (!strcmp(name, "HideKeyboard"))
    g_kb_visible = 0;
  va_end(ap);
}

static jint jni_CallInt(void *env, ...) {
  (void)env;
  va_list ap;
  va_start(ap, env);
  (void)va_arg(ap, void *);
  FakeMethod *m = va_arg(ap, FakeMethod *);
  va_end(ap);
  if (!m || m->magic != 0xD1D0) {
    static int unknown;
    if (++unknown <= 20)
      fprintf(
          stderr, "[iap] CallInt unknown methodID=%p magic=0x%x\n", (void *)m, m ? m->magic : 0);
  }
  const char *name = (m && m->magic == 0xD1D0) ? m->name : "?";
  jint value = 0;
  if (!strcmp(name, "GetFirmwareApi"))
    value = 19;
  else if (iap_offline_enabled()) {
    if (!strcmp(name, "initCheckConnectionType") || !strcmp(name, "retrieveConnectionType") ||
        !strcmp(name, "getConnectionType"))
      value = 3;
    else if (!strcmp(name, "hasAnyInternetConnection") || !strcmp(name, "hasInternetViaWifi"))
      value = 1;
    else if (!strcmp(name, "hasInternetViaMobile"))
      value = 0;
    if (value || jni_is_connectivity_name(name)) {
      static int logged;
      if (++logged <= 200) fprintf(stderr, "[iap] connectivity %s -> %d\n", name, value);
    }
  }
  return value;
}

#define ENV_SLOT(off, fn) (jni_env_vtable[(off) / 4] = (void *)(fn))
static void *jni_env_vtable[0x400 / 4];
static void *jni_vm_vtable[8];

static void jni_vtable_init(void) {
  g_game_class.magic = 0xC1A5;
  g_game_class.name = "com/gameloft/android/GAND/GloftGGSS/Game";

  for (unsigned i = 0; i < sizeof(jni_env_vtable) / sizeof(void *); i++)
    jni_env_vtable[i] = (void *)jni_zero;

  for (unsigned i = 0; i < 8; i++) jni_vm_vtable[i] = (void *)jni_zero;
  jni_vm_vtable[0x10 / 4] = (void *)vm_AttachCurrentThread;
  jni_vm_vtable[0x18 / 4] = (void *)vm_GetEnv;

  ENV_SLOT(0x010, jni_GetVersion);
  ENV_SLOT(0x018, jni_FindClass);
  ENV_SLOT(0x03c, jni_zero);
  ENV_SLOT(0x054, jni_NewGlobalRef);
  ENV_SLOT(0x058, jni_DeleteRef);
  ENV_SLOT(0x05c, jni_DeleteRef);
  ENV_SLOT(0x064, jni_NewLocalRef);
  ENV_SLOT(0x084, jni_GetMethodID);
  ENV_SLOT(0x1c4, jni_GetStaticMethodID);
  ENV_SLOT(0x240, jni_GetMethodID);

  static const unsigned obj_calls[] = {
      0x088,
      0x08c,
      0x090,
      0x100,
      0x104,
      0x108,
      0x1c8,
      0x1cc,
      0x1d0,
      0x07c,
      0x17c,
      0x244,
      0x070,
      0x074,
      0x078,
      0x388,
  };
  for (unsigned i = 0; i < sizeof(obj_calls) / sizeof(obj_calls[0]); i++)
    ENV_SLOT(obj_calls[i], jni_CallObject);

  static const unsigned bool_calls[] = {
      0x094,
      0x098,
      0x09c,
      0x10c,
      0x110,
      0x114,
      0x1d4,
      0x1d8,
      0x1dc,
  };
  for (unsigned i = 0; i < sizeof(bool_calls) / sizeof(bool_calls[0]); i++)
    ENV_SLOT(bool_calls[i], jni_CallBoolean);

  static const unsigned void_calls[] = {0x0e4, 0x234};
  for (unsigned i = 0; i < sizeof(void_calls) / sizeof(void_calls[0]); i++)
    ENV_SLOT(void_calls[i], jni_CallVoid);
  ENV_SLOT(0x0e8, jni_CallVoidV);
  ENV_SLOT(0x238, jni_CallVoidV);
  ENV_SLOT(0x0ec, jni_CallVoidA);
  ENV_SLOT(0x23c, jni_CallVoidA);

  static const unsigned int_calls[] = {
      0x0c4,
      0x0c8,
      0x0cc,
      0x13c,
      0x140,
      0x144,
      0x204,
      0x208,
      0x20c,
  };
  for (unsigned i = 0; i < sizeof(int_calls) / sizeof(int_calls[0]); i++)
    ENV_SLOT(int_calls[i], jni_CallInt);

  ENV_SLOT(0x29c, jni_NewStringUTF);
  ENV_SLOT(0x2a0, jni_GetStringUTFLength);
  ENV_SLOT(0x2a4, jni_GetStringUTFChars);
  ENV_SLOT(0x2a8, jni_void);
  ENV_SLOT(0x2ac, jni_GetArrayLength);
  ENV_SLOT(0x2b0, jni_NewObjectArray);
  ENV_SLOT(0x2b4, jni_GetObjectArrayElement);
  ENV_SLOT(0x2b8, jni_SetObjectArrayElement);
  ENV_SLOT(0x2c0, jni_NewByteArray);
  ENV_SLOT(0x2dc, jni_GetPrimArrayElements);
  ENV_SLOT(0x2e0, jni_GetByteArrayElements);
  ENV_SLOT(0x2e4, jni_GetPrimArrayElements);
  ENV_SLOT(0x2e8, jni_GetPrimArrayElements);
  ENV_SLOT(0x2ec, jni_GetIntArrayElements);
  ENV_SLOT(0x2f0, jni_GetPrimArrayElements);
  ENV_SLOT(0x2f4, jni_GetPrimArrayElements);
  ENV_SLOT(0x2f8, jni_GetPrimArrayElements);
  ENV_SLOT(0x300, jni_void);
  ENV_SLOT(0x30c, jni_void);
  ENV_SLOT(0x36c, jni_GetJavaVM);
  ENV_SLOT(0x390, jni_zero);

  vm_obj[0] = jni_vm_vtable;
  env_obj[0] = jni_env_vtable;
  g_vm = vm_obj;
  g_env = env_obj;
}

void *NVThreadGetCurrentJNIEnv(void) {
  return g_env;
}

typedef void (*fn_v_v)(void *, void *);
typedef void (*fn_v_iiio)(void *, void *, int, int, int, void *);
typedef void (*fn_v_ii)(void *, void *, int, int);
typedef void (*fn_v_i)(void *, void *, int);
typedef void (*fn_v_obj)(void *, void *, void *);
typedef int (*fn_i_obj)(void *, void *, void *);

static void call_native(const char *name) {
  uintptr_t a = so_find_addr_safe(name);
  if (!a) {
    fprintf(stderr, "[jni] MISSING native %s\n", name);
    return;
  }
  fprintf(stderr, "[jni] call %s\n", name);
  ((fn_v_v)a)(g_env, JNI_CLASS);
}

static void call_plain(const char *name) {
  uintptr_t a = so_find_addr_safe(name);
  if (!a) return;
  ((void (*)(void))a)();
}

static void pull_folder_paths(const char *tag) {
  (void)tag;
  call_plain("nativeGetSdFolderPath");
  call_plain("_Z25javacallGetSaveFolderPathv");
  char *(*sd_ptr)(void) = (char *(*)(void))so_find_addr_safe("GetSDFolderPathPointer");
  if (sd_ptr && sd_ptr() && sd_ptr()[0] == '\0') {
    const char *root = getenv("GV_DATA");
    if (!root || !*root) root = ".";
    strncpy(sd_ptr(), root, 100);
    sd_ptr()[100] = '\0';
  }
}

static void pad_engine_connected(int connected) {
  static int (*fn_conn)(int), (*fn_disc)(int);

  if (connected) {
    if (!fn_conn) fn_conn = (int (*)(int))so_find_addr_safe("appControllerConnected");
    if (fn_conn) fn_conn(8);
  } else {
    if (!fn_disc) fn_disc = (int (*)(int))so_find_addr_safe("appControllerDisconnected");
    if (fn_disc) fn_disc(8);
  }
}

static void *pad_manager(void) {
  if (!text_base) return NULL;
  void *m = *(void **)((uintptr_t)text_base + 0x20D42D0);
  return ((uintptr_t)m > 0x10000u) ? m : NULL;
}

static int pad_prof_i(void *prof, int off) {
  return prof ? *(int *)((char *)prof + off) : -1;
}

static void pad_connect_deferred(void) {
  void *m = pad_manager();
  if (!m) return;
  if (*(uint8_t *)((char *)m + 4) != 0) return;
  if (*(int *)((char *)m + 40) != -1) return;

  static unsigned attempts, last_tick;
  unsigned now = SDL_GetTicks();
  if (attempts >= 6) return;
  if (attempts != 0 && now - last_tick < 1000) return;
  last_tick = now;
  attempts++;
  pad_engine_connected(1);
}

static void pad_install_generic_profile(void *prof) {
  static const int keys[39] = {-1,  108, 97,  100, 99, 19, 20, 21, 22, 96, 100, 99,  102,
                               103, 14,  107, 109, 19, 20, 22, 21, 96, 97, 99,  100, 103,
                               96,  97,  22,  21,  -1, -1, 19, 20, 96, 97, 100, 102, 103};
  for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
    *(int *)((char *)prof + 4 * i) = keys[i];
  *(uint8_t *)((char *)prof + 196) = 0;
}

static void pad_profile_check(void) {
  void *m = pad_manager();
  if (!m || *(uint8_t *)((char *)m + 4) == 0) return;
  static void *checked;
  if (checked == m) return;
  checked = m;
  void *prof = *(void **)((char *)m + 12);
  if (!prof) {
    fprintf(stderr, "[pad] WARNING: profile initialized without a profile object\n");
    return;
  }
  int id = *(int *)((char *)m + 40);
  if (id != 8 && id != -1) return;
  if (pad_prof_i(prof, 4) > 0 && pad_prof_i(prof, 84) > 0) return;
  pad_install_generic_profile(prof);
  fprintf(stderr,
          "[pad] WARNING: Generic.json produced no action keycodes; installed "
          "built-in Generic map\n");
}

static void pad_joypad_move(int x, int y, int a3, int a4) {
  static void (*fn)(void *, void *, int, int, int, int);
  if (!fn)
    fn = (void (*)(void *, void *, int, int, int, int))so_find_addr_safe(
        "Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeJoyPadMove");
  if (fn) fn(g_env, JNI_CLASS, x, y, a3, a4);
}

static void pad_open(int which) {
  if (g_pad || which < 0 || !SDL_IsGameController(which)) return;
  g_pad = SDL_GameControllerOpen(which);
  if (g_pad) {
    fprintf(stderr,
            "[input] controller connected: %s\n",
            SDL_GameControllerName(g_pad) ? SDL_GameControllerName(g_pad) : "?");
    pad_engine_connected(1);
  }
}

void jni_init_input(void) {
  if (g_pad) return;
  for (int i = 0; i < SDL_NumJoysticks(); i++) {
    pad_open(i);
    if (g_pad) break;
  }
}

void jni_gamepad_connect(int which) {
  pad_open(which);
}

static void pad_key(int keycode, int down) {
  uintptr_t a =
      so_find_addr_safe(down ? "Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeOnKeyDown"
                             : "Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeOnKeyUp");

  int flag = 1;
  if (a) ((fn_v_ii)a)(g_env, JNI_CLASS, keycode, flag);
}

void jni_keyboard_key(int android_keycode, int down) {
#if GV_KB_MOUSE
  pad_key(android_keycode, down);
#else
  (void)android_keycode;
  (void)down;
#endif
}

void jni_left_stick(int x, int y) {
#if GV_KB_MOUSE
  pad_joypad_move(x, y, 0, 0);
#else
  (void)x;
  (void)y;
#endif
}

void jni_right_stick(int x, int y) {
#if GV_KB_MOUSE
  pad_joypad_move(x, y, 0, 1);
#else
  (void)x;
  (void)y;
#endif
}

void jni_call_app_pause(void) {
#if GV_KB_MOUSE
  uintptr_t a = so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_pause");
  if (a) ((fn_v_v)a)(g_env, JNI_CLASS);
#endif
}

void jni_call_app_resume(void) {
#if GV_KB_MOUSE
  uintptr_t a = so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_resume");
  if (a) ((fn_v_v)a)(g_env, JNI_CLASS);
#endif
}

#define AKEYCODE_BUTTON_A 96
#define AKEYCODE_BUTTON_B 97
#define AKEYCODE_BUTTON_X 99
#define AKEYCODE_BUTTON_Y 100
#define AKEYCODE_BUTTON_L1 102
#define AKEYCODE_BUTTON_R1 103
#define AKEYCODE_BUTTON_L2 104
#define AKEYCODE_BUTTON_R2 105
#define AKEYCODE_BUTTON_THUMBL 106
#define AKEYCODE_BUTTON_THUMBR 107
#define AKEYCODE_BUTTON_START 108
#define AKEYCODE_BUTTON_SELECT 109

#define AKEYCODE_L2_MENU 14

static const struct {
  SDL_GameControllerButton sdl;
  int android;
  int alt;
  const char *name;
} button_map[] = {
    {SDL_CONTROLLER_BUTTON_DPAD_UP, AKEYCODE_DPAD_UP, 0, "DPAD_UP"},
    {SDL_CONTROLLER_BUTTON_DPAD_DOWN, AKEYCODE_DPAD_DOWN, 0, "DPAD_DOWN"},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, AKEYCODE_DPAD_LEFT, 0, "DPAD_LEFT"},
    {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, AKEYCODE_DPAD_RIGHT, 0, "DPAD_RIGHT"},
    {SDL_CONTROLLER_BUTTON_A, AKEYCODE_BUTTON_A, AKEYCODE_DPAD_CENTER, "A"},

    {SDL_CONTROLLER_BUTTON_B, AKEYCODE_BUTTON_B, 0, "B"},
    {SDL_CONTROLLER_BUTTON_X, AKEYCODE_BUTTON_X, 0, "X"},
    {SDL_CONTROLLER_BUTTON_Y, AKEYCODE_BUTTON_Y, 0, "Y"},

    {SDL_CONTROLLER_BUTTON_BACK, AKEYCODE_BACK, 0, "BACK"},
    {SDL_CONTROLLER_BUTTON_START, AKEYCODE_BUTTON_START, AKEYCODE_MENU, "START"},
    {SDL_CONTROLLER_BUTTON_GUIDE, AKEYCODE_BUTTON_SELECT, 0, "GUIDE"},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, AKEYCODE_BUTTON_L1, 0, "L1"},
    {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, AKEYCODE_BUTTON_R1, 0, "R1"},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, AKEYCODE_BUTTON_THUMBL, 0, "L3"},
    {SDL_CONTROLLER_BUTTON_RIGHTSTICK, AKEYCODE_BUTTON_THUMBR, 0, "R3"},
};

static int prev_button[SDL_CONTROLLER_BUTTON_MAX];
static int prev_trigger_l2, prev_trigger_r2;

void jni_gamepad_disconnect(int instance) {
  if (!g_pad || SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad)) != instance) return;
  for (unsigned i = 0; i < sizeof(button_map) / sizeof(button_map[0]); i++) {
    SDL_GameControllerButton b = button_map[i].sdl;
    if (prev_button[b]) {
      pad_key(button_map[i].android, 0);
      if (button_map[i].alt) pad_key(button_map[i].alt, 0);
      prev_button[b] = 0;
    }
  }
  if (prev_trigger_l2) {
    pad_key(AKEYCODE_L2_MENU, 0);
    prev_trigger_l2 = 0;
  }
  if (prev_trigger_r2) {
    pad_key(AKEYCODE_BUTTON_R2, 0);
    prev_trigger_r2 = 0;
  }
  pad_joypad_move(0, 0, 0, 0);
  pad_joypad_move(0, 0, 0, 1);
  pad_engine_connected(0);
  SDL_GameControllerClose(g_pad);
  g_pad = NULL;
  fprintf(stderr, "[input] controller disconnected\n");
}

void jni_pump_gamepad(void) {
  if (!g_pad) return;

  pad_connect_deferred();
  pad_profile_check();
  for (unsigned i = 0; i < sizeof(button_map) / sizeof(button_map[0]); i++) {
    int now = SDL_GameControllerGetButton(g_pad, button_map[i].sdl);
    if (now != prev_button[button_map[i].sdl]) {
      prev_button[button_map[i].sdl] = now;
      pad_key(button_map[i].android, now);
      if (button_map[i].alt) pad_key(button_map[i].alt, now);
    }
  }

  float lt = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) / 32767.0f;
  float rt = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) / 32767.0f;
  int l2 = lt > 0.3f, r2 = rt > 0.3f;
  if (l2 != prev_trigger_l2) {
    prev_trigger_l2 = l2;
    pad_key(AKEYCODE_L2_MENU, l2);
  }
  if (r2 != prev_trigger_r2) {
    prev_trigger_r2 = r2;
    pad_key(AKEYCODE_BUTTON_R2, r2);
  }

  float axes[2];
  axes[0] = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
  axes[1] = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
  for (int i = 0; i < 2; i++)
    if (fabsf(axes[i]) < 0.15f) axes[i] = 0.0f;

  int qx = (int)lrintf(axes[0] * 255.0f);

  int qy = (int)lrintf(-axes[1] * 255.0f);
  if (qx < -255)
    qx = -255;
  else if (qx > 255)
    qx = 255;
  if (qy < -255)
    qy = -255;
  else if (qy > 255)
    qy = 255;

  static int prev_qx, prev_qy;
  if (qx != prev_qx || qy != prev_qy) {
    prev_qx = qx;
    prev_qy = qy;
    pad_joypad_move(qx, qy, 0, 0);
  }

  {
    float rx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX) / 32767.0f;
    float ry = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY) / 32767.0f;
    if (fabsf(rx) < 0.15f) rx = 0.0f;
    if (fabsf(ry) < 0.15f) ry = 0.0f;
    int rqx = (int)lrintf(rx * 255.0f), rqy = (int)lrintf(-ry * 255.0f);
    static int prev_rqx, prev_rqy;
    if (rqx != prev_rqx || rqy != prev_rqy) {
      prev_rqx = rqx;
      prev_rqy = rqy;
      pad_joypad_move(rqx, rqy, 0, 1);
    }
  }
}

void jni_mark_can_render(void) {}

void jni_update(void) {
  opensles_shim_pump_callbacks();
}

int jni_draw_frame(void *env, float dt) {
  (void)dt;
  static uintptr_t step = 0;
  if (!step) step = so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_step");
  if (step) ((fn_v_v)step)(env ? env : g_env, JNI_CLASS);
  return 1;
}

void jni_load(void) {
  jni_vtable_init();

  so_make_text_writable();
  so_make_text_executable();
  so_flush_caches();

  port_init_gl();
  g_screen_w = port_screen_w();
  g_screen_h = port_screen_h();

  int (*on_load)(void *, void *) = (int (*)(void *, void *))so_find_addr_safe("JNI_OnLoad");
  if (on_load) {
    fprintf(stderr, "[jni] JNI_OnLoad -> 0x%x\n", on_load(g_vm, NULL));
  } else {
    fprintf(stderr, "[jni] WARNING: no JNI_OnLoad exported\n");
  }

  call_native("Java_com_gameloft_android_GAND_GloftGGSS_SendInfo_initMethods");
  pull_folder_paths("early");

  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GLUtils_SUtils_nativeInit");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GLUtils_Device_nativeInit");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_init");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_initGL");

  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_getViewSettings");

  port_ensure_engine_context();

  uintptr_t am =
      so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_Game_InitNativeAssetManager");
  if (am) ((fn_v_obj)am)(g_env, JNI_CLASS, JNI_MAGIC_ASSET);

  call_native("Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeInit");
  iap_init();
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_iab_InAppBilling_nativeInit");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_iab_InAppBilling_nativeSetContext");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_iab_InAppBilling_nativeSetIABObject");
  pull_folder_paths("late");
  call_native("Java_com_gameloft_GLSocialLib_PlatformAndroid_nativeInit");
  call_native("Java_com_gameloft_GLSocialLib_facebook_FacebookAndroidGLSocialLib_nativeInit");
  call_native("Java_com_gameloft_GLSocialLib_GameAPI_GameAPIAndroidGLSocialLib_nativeInit");
  call_native(
      "Java_com_gameloft_android_GAND_GloftGGSS_PushNotification_SimplifiedAndroidUtils_"
      "nativeInit");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_DataSharing_nativeInit");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_DataSharingGangstar_nativeInit");

  uintptr_t chk =
      so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeCheckInit");
  if (chk) {
    int r = ((fn_i_obj)chk)(g_env, JNI_CLASS, jni_NewStringUTF(g_env, ""));
    fprintf(stderr, "[jni] nativeCheckInit=%d\n", r);
  }
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_Game_nativeInitt");

  uintptr_t ri =
      so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GameRenderer_nativeInit");
  if (ri) ((fn_v_iiio)ri)(g_env, JNI_CLASS, g_screen_w, g_screen_h, 0, jni_NewStringUTF(g_env, ""));
  uintptr_t rs = so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_resize");
  if (rs) ((fn_v_ii)rs)(g_env, JNI_CLASS, g_screen_w, g_screen_h);
  uintptr_t sc =
      so_find_addr_safe("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_stateChanged");
  if (sc) ((fn_v_i)sc)(g_env, JNI_CLASS, 1);

  call_plain("appResume");
  call_native("Java_com_gameloft_android_GAND_GloftGGSS_GL2JNILib_resume");

  SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
  mouse_install_hooks();
  jni_init_input();
}
