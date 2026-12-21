#ifndef ECD_EMUTLS_H
#define ECD_EMUTLS_H

/* Frees the calling thread's copies of the __thread variables. Call it
 * as the thread's last act: a later __thread access allocates again. */
void ecd_tls_thread_exit(void);

#ifndef ECD_RELEASE
/* Logs whether a kernel thread and a pthread each get their own copy. */
void ecd_tls_selftest(void);
#endif

#endif
