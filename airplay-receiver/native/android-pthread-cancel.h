/*
 * Cooperative pthread cancellation for Shairport Sync on bionic.
 * Bionic intentionally does not provide pthread_cancel or the POSIX state
 * controls. The build wraps pthread_create and blocking cancellation points;
 * cleanup handlers still run through the platform pthread_exit implementation.
 */
#ifndef MATON_ANDROID_PTHREAD_CANCEL_H
#define MATON_ANDROID_PTHREAD_CANCEL_H

#include <pthread.h>

#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DISABLE 1
#define PTHREAD_CANCELED ((void *)-1)
#define pthread_cancel maton_pthread_cancel
#define pthread_setcancelstate maton_pthread_setcancelstate
#define pthread_testcancel maton_pthread_testcancel

int maton_pthread_cancel(pthread_t thread);
int maton_pthread_setcancelstate(int state, int *old_state);
void maton_pthread_testcancel(void);

#endif
