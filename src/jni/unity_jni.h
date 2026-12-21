/* The Java side of the game, faked for libunity 4.7.2 and libmain.
 *
 * FalsoJNI (third_party/falso_jni) supplies the JavaVM, JNIEnv, strings
 * and arrays. unity_jni.c replaces its method, field and object handling:
 * fake objects carry their Java class, and each method a library looks
 * up is matched by class, name and signature against the table there.
 * Anything not in the table is logged once and returns a neutral value. */
#ifndef ECD_UNITY_JNI_H
#define ECD_UNITY_JNI_H

#include <jni.h>

void ecd_jni_init(void);

JavaVM *ecd_jni_vm(void);
JNIEnv *ecd_jni_env(void);

/* The UnityPlayer object (the natives' "this") and the activity. */
jobject ecd_jni_player(void);
jobject ecd_jni_activity(void);

/* A fake object of the given class (java/lang/... slash form). */
jobject ecd_jni_new_object(const char *cls);
jclass  ecd_jni_find_class(const char *name);
jstring ecd_jni_new_string(const char *s);

/* A native the libraries registered with RegisterNatives, or NULL.
 * cls may be NULL to match any class. */
void *ecd_jni_native(const char *cls, const char *name);
/* A fake direct java/nio/ByteBuffer over mem (GetDirectBufferAddress). */
jobject ecd_jni_direct_buffer(void *mem, int capacity);
/* 1 once if Java was asked to resize the surface since the last call. */
int ecd_jni_take_resize(void);

#endif
