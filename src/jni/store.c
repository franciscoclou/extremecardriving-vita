/* A free in-game shop.
 *
 * The game sells credits, car packs and "remove ads" through Unibill
 * (Assembly-CSharp-firstpass, Unibill.Impl.GooglePlayBillingService),
 * whose Java half, com.outlinegames.unibill.UniBill, talks to Google
 * Play. The Vita has no store, so this is that Java half, and every
 * purchase succeeds at no cost: the port is offline and single-player.
 *
 * Unibill calls (RawGooglePlayInterface):
 *   initialise({"publicKey": ..., "products": [{"productId", "consumable"}]})
 *   purchaseProduct({"productId", "developerPayload"})
 *   restoreTransactions(), finishTransaction(id), pollForConsumables()
 * and expects, through UnitySendMessage to the object
 * "GooglePlayCallbackMonoBehaviour":
 *   onProductListReceived({id: {price, localizedTitle,
 *       localizedDescription, isoCurrencyCode, priceDecimal, receipt,
 *       transactionId}})                    Util.DeserialiseProductList
 *   onPurchaseSucceeded({productId, signature, transactionId}), where
 *       "signature" is the receipt, itself JSON {json, signature};
 *       BillingManager.onPurchased reads productId from its "json".
 *   onTransactionsRestored("true")
 * The receipt check (GooglePlayBillingService.verifyReceipt, RSA with
 * Google's key) returns true through game/ilpatch.c.
 *
 * Replies are queued and sent from the game loop between frames, not
 * from inside the JNI call, as Java's would arrive later on Android. */
#include "jni/store.h"
#include "platform/log.h"

#include "android/bionic_sys.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CALLBACK_OBJ "GooglePlayCallbackMonoBehaviour"
#define MAX_QUEUED 16

typedef struct { const char *method; char *msg; } reply;

static ecd_send_message_fn s_send;
static reply s_queue[MAX_QUEUED];
static int s_n;
static unsigned s_txn;

void ecd_store_bind(ecd_send_message_fn send) { s_send = send; }

static void queue(const char *method, char *msg)
{
    if (s_n >= MAX_QUEUED) {
        LOGW("STORE: reply queue full, %s dropped", method);
        free(msg);
        return;
    }
    s_queue[s_n].method = method;
    s_queue[s_n].msg = msg;
    s_n++;
}

void ecd_store_pump(void)
{
    if (!s_n || !s_send) return;
    reply q[MAX_QUEUED];
    int n = s_n;
    memcpy(q, s_queue, sizeof(q[0]) * n);
    s_n = 0;                            /* replies may queue more */
    for (int i = 0; i < n; i++) {
        LOGI("STORE: -> %s(%.160s)", q[i].method, q[i].msg);
        s_send(CALLBACK_OBJ, q[i].method, q[i].msg);
        free(q[i].msg);
    }
}

/* A growing string. */
typedef struct { char *p; size_t n, cap; } sbuf;

static void sb_add(sbuf *b, const char *s, size_t len)
{
    if (b->n + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + len + 1) cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) return;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, len);
    b->n += len;
    b->p[b->n] = 0;
}
static void sb_str(sbuf *b, const char *s) { sb_add(b, s, strlen(s)); }

/* s as the inside of a JSON string literal. */
static void sb_escaped(sbuf *b, const char *s)
{
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') sb_add(b, "\\", 1);
        sb_add(b, s, 1);
    }
}

/* The next "productId" value at or after *p (Unibill's ids have no
 * escapes), or 0. */
static int next_product_id(const char **p, char *out, size_t n)
{
    const char *k = strstr(*p, "\"productId\"");
    if (!k) return 0;
    k = strchr(k + 11, ':');
    if (!k) return 0;
    k = strchr(k, '"');
    if (!k) return 0;
    k++;
    const char *e = strchr(k, '"');
    if (!e) return 0;
    size_t len = (size_t)(e - k) < n - 1 ? (size_t)(e - k) : n - 1;
    memcpy(out, k, len);
    out[len] = 0;
    *p = e + 1;
    return 1;
}

void ecd_store_initialise(const char *json)
{
    sbuf b = { 0 };
    char id[128];
    const char *p = json ? json : "";
    int n = 0;
    sb_str(&b, "{");
    while (next_product_id(&p, id, sizeof(id))) {
        if (n++) sb_str(&b, ",");
        sb_str(&b, "\"");
        sb_escaped(&b, id);
        sb_str(&b, "\":{\"price\":\"FREE\",\"localizedTitle\":\"");
        sb_escaped(&b, id);
        sb_str(&b, "\",\"localizedDescription\":\"\",\"isoCurrencyCode\":\"USD\","
                   "\"priceDecimal\":\"0\",\"receipt\":\"\",\"transactionId\":\"\"}");
    }
    sb_str(&b, "}");
    LOGI("STORE: initialise: %d products, all free", n);
    if (b.p) queue("onProductListReceived", b.p);
}

void ecd_store_purchase(const char *json)
{
    char id[128];
    const char *p = json ? json : "";
    if (!next_product_id(&p, id, sizeof(id))) {
        LOGW("STORE: purchaseProduct without a productId: %.200s", json ? json : "(null)");
        return;
    }
    /* receipt = {"json":"{\"productId\":\"<id>\"}","signature":"dml0YQ=="} */
    sbuf inner = { 0 }, receipt = { 0 }, b = { 0 };
    sb_str(&inner, "{\"productId\":\"");
    sb_escaped(&inner, id);
    sb_str(&inner, "\"}");
    sb_str(&receipt, "{\"json\":\"");
    sb_escaped(&receipt, inner.p ? inner.p : "");
    sb_str(&receipt, "\",\"signature\":\"dml0YQ==\"}");

    char txn[48];
    /* Unibill keeps every transaction id it has seen (PlayerPrefs) and
     * ignores a repeat, leaving the store's spinner up: ids must be
     * unique across launches, so they carry the clock. */
    snprintf(txn, sizeof(txn), "vita.%llx.%u", (unsigned long long)bionic_get_unix_us(), ++s_txn);
    sb_str(&b, "{\"productId\":\"");
    sb_escaped(&b, id);
    sb_str(&b, "\",\"signature\":\"");
    sb_escaped(&b, receipt.p ? receipt.p : "");
    sb_str(&b, "\",\"transactionId\":\"");
    sb_str(&b, txn);
    sb_str(&b, "\"}");
    free(inner.p);
    free(receipt.p);
    LOGI("STORE: purchaseProduct %s: free", id);
    if (b.p) queue("onPurchaseSucceeded", b.p);
}

void ecd_store_restore(void)
{
    queue("onTransactionsRestored", strdup("true"));
}
