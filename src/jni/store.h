/* A free in-game shop: the Java half of Unibill's Google Play billing,
 * answering every purchase with success. See store.c. */
#ifndef ECD_STORE_H
#define ECD_STORE_H

typedef void (*ecd_send_message_fn)(const char *obj, const char *method, const char *msg);

/* libunity's UnitySendMessage, used to deliver the replies. */
void ecd_store_bind(ecd_send_message_fn send);

/* com.outlinegames.unibill.UniBill, called from C# through JNI. */
void ecd_store_initialise(const char *json);
void ecd_store_purchase(const char *json);
void ecd_store_restore(void);

/* Game thread, between frames: delivers the queued replies. */
void ecd_store_pump(void);

#endif
