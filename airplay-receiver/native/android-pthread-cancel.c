#define _GNU_SOURCE
#include "android-pthread-cancel.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct cancel_thread cancel_thread;
struct cancel_thread {
  pthread_t thread;
  void *(*start)(void *);
  void *arg;
  atomic_int canceled;
  int cancel_state;
  cancel_thread *next;
};

static pthread_mutex_t threads_mutex = PTHREAD_MUTEX_INITIALIZER;
static cancel_thread *threads;
static pthread_once_t signal_once = PTHREAD_ONCE_INIT;
static _Thread_local cancel_thread *current_thread;
static int cancellation_signal = SIGUSR2;
static const long cancellation_poll_ns = 100000000L;

extern int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

static void cancellation_signal_handler(int signal_number) { (void)signal_number; }

static void install_cancellation_signal(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_handler = cancellation_signal_handler;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;
  if (sigaction(cancellation_signal, &action, NULL) != 0) {
    int saved_errno = errno;
    fprintf(stderr, "MatonAirPlay pthread cancellation: sigaction failed errno=%d (%s)\n",
            saved_errno, strerror(saved_errno));
    abort();
  }
}

static void unregister_thread(cancel_thread *entry) {
  pthread_mutex_lock(&threads_mutex);
  cancel_thread **link = &threads;
  while (*link && *link != entry) link = &(*link)->next;
  if (*link == entry) *link = entry->next;
  pthread_mutex_unlock(&threads_mutex);
}

static void cancel_thread_cleanup(void *opaque) {
  cancel_thread *entry = opaque;
  unregister_thread(entry);
  current_thread = NULL;
  free(entry);
}

static void *cancel_thread_start(void *opaque) {
  cancel_thread *entry = opaque;
  current_thread = entry;
  void *result;
  pthread_cleanup_push(cancel_thread_cleanup, entry);
  result = entry->start(entry->arg);
  pthread_cleanup_pop(1);
  return result;
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
                          void *(*start)(void *), void *arg) {
  int once_result = pthread_once(&signal_once, install_cancellation_signal);
  if (once_result != 0) {
    fprintf(stderr, "MatonAirPlay pthread cancellation: pthread_once failed error=%d (%s)\n",
            once_result, strerror(once_result));
    return once_result;
  }
  cancel_thread *entry = calloc(1, sizeof(*entry));
  if (!entry) {
    fprintf(stderr, "MatonAirPlay pthread cancellation: thread context allocation failed\n");
    return ENOMEM;
  }
  entry->start = start;
  entry->arg = arg;
  entry->cancel_state = PTHREAD_CANCEL_ENABLE;
  atomic_init(&entry->canceled, 0);

  pthread_mutex_lock(&threads_mutex);
  int result = __real_pthread_create(thread, attributes, cancel_thread_start, entry);
  if (result == 0) {
    entry->thread = *thread;
    entry->next = threads;
    threads = entry;
  }
  pthread_mutex_unlock(&threads_mutex);
  if (result != 0) {
    fprintf(stderr, "MatonAirPlay pthread cancellation: pthread_create failed error=%d (%s)\n",
            result, strerror(result));
    free(entry);
  }
  return result;
}

void maton_pthread_testcancel(void) {
  cancel_thread *entry = current_thread;
  if (entry && entry->cancel_state == PTHREAD_CANCEL_ENABLE &&
      atomic_load_explicit(&entry->canceled, memory_order_acquire))
    pthread_exit(PTHREAD_CANCELED);
}

int maton_pthread_setcancelstate(int state, int *old_state) {
  cancel_thread *entry = current_thread;
  if (!entry) return 0;
  if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE) return EINVAL;
  if (old_state) *old_state = entry->cancel_state;
  entry->cancel_state = state;
  maton_pthread_testcancel();
  return 0;
}

int maton_pthread_cancel(pthread_t thread) {
  pthread_mutex_lock(&threads_mutex);
  cancel_thread *entry = threads;
  while (entry && !pthread_equal(entry->thread, thread)) entry = entry->next;
  if (entry) atomic_store_explicit(&entry->canceled, 1, memory_order_release);
  pthread_mutex_unlock(&threads_mutex);
  if (!entry) return ESRCH;
  int result = pthread_kill(thread, cancellation_signal);
  if (result != 0 && result != ESRCH) {
    fprintf(stderr, "MatonAirPlay pthread cancellation: pthread_kill failed error=%d (%s)\n",
            result, strerror(result));
    return result;
  }
  return 0;
}

extern ssize_t __real_read(int, void *, size_t);
ssize_t __wrap_read(int fd, void *buffer, size_t size) {
  maton_pthread_testcancel();
  ssize_t result = __real_read(fd, buffer, size);
  maton_pthread_testcancel();
  return result;
}

extern ssize_t __real_recv(int, void *, size_t, int);
ssize_t __wrap_recv(int fd, void *buffer, size_t size, int flags) {
  maton_pthread_testcancel();
  ssize_t result = __real_recv(fd, buffer, size, flags);
  maton_pthread_testcancel();
  return result;
}

extern ssize_t __real_recvfrom(int, void *, size_t, int, struct sockaddr *, socklen_t *);
ssize_t __wrap_recvfrom(int fd, void *buffer, size_t size, int flags,
                        struct sockaddr *address, socklen_t *address_size) {
  maton_pthread_testcancel();
  ssize_t result = __real_recvfrom(fd, buffer, size, flags, address, address_size);
  maton_pthread_testcancel();
  return result;
}

extern int __real_select(int, fd_set *, fd_set *, fd_set *, struct timeval *);
int __wrap_select(int count, fd_set *read_set, fd_set *write_set, fd_set *error_set,
                  struct timeval *timeout) {
  maton_pthread_testcancel();
  int result = __real_select(count, read_set, write_set, error_set, timeout);
  maton_pthread_testcancel();
  return result;
}

extern int __real_poll(struct pollfd *, nfds_t, int);
int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout) {
  maton_pthread_testcancel();
  int result = __real_poll(fds, count, timeout);
  maton_pthread_testcancel();
  return result;
}

extern int __real_accept(int, struct sockaddr *, socklen_t *);
int __wrap_accept(int fd, struct sockaddr *address, socklen_t *address_size) {
  maton_pthread_testcancel();
  int result = __real_accept(fd, address, address_size);
  maton_pthread_testcancel();
  return result;
}

extern int __real_accept4(int, struct sockaddr *, socklen_t *, int);
int __wrap_accept4(int fd, struct sockaddr *address, socklen_t *address_size, int flags) {
  maton_pthread_testcancel();
  int result = __real_accept4(fd, address, address_size, flags);
  maton_pthread_testcancel();
  return result;
}

extern int __real_nanosleep(const struct timespec *, struct timespec *);
int __wrap_nanosleep(const struct timespec *request, struct timespec *remain) {
  maton_pthread_testcancel();
  int result = __real_nanosleep(request, remain);
  maton_pthread_testcancel();
  return result;
}

extern int __real_usleep(useconds_t);
int __wrap_usleep(useconds_t usec) {
  maton_pthread_testcancel();
  int result = __real_usleep(usec);
  maton_pthread_testcancel();
  return result;
}

extern int __real_pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);

static int timespec_compare(const struct timespec *left, const struct timespec *right) {
  if (left->tv_sec != right->tv_sec) return left->tv_sec < right->tv_sec ? -1 : 1;
  if (left->tv_nsec != right->tv_nsec) return left->tv_nsec < right->tv_nsec ? -1 : 1;
  return 0;
}

static struct timespec short_deadline(const struct timespec *requested_deadline) {
  struct timespec now;
  if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
    int saved_errno = errno;
    fprintf(stderr, "MatonAirPlay pthread cancellation: clock_gettime failed errno=%d (%s)\n",
            saved_errno, strerror(saved_errno));
    abort();
  }
  struct timespec slice = {.tv_sec = now.tv_sec, .tv_nsec = now.tv_nsec + cancellation_poll_ns};
  if (slice.tv_nsec >= 1000000000L) {
    slice.tv_sec++;
    slice.tv_nsec -= 1000000000L;
  }
  if (timespec_compare(requested_deadline, &slice) < 0) return *requested_deadline;
  return slice;
}

int __wrap_pthread_cond_wait(pthread_cond_t *condition, pthread_mutex_t *mutex) {
  for (;;) {
    maton_pthread_testcancel();
    struct timespec deadline;
    struct timespec far_deadline = {.tv_sec = INT64_MAX, .tv_nsec = 0};
    deadline = short_deadline(&far_deadline);
    int result = __real_pthread_cond_timedwait(condition, mutex, &deadline);
    maton_pthread_testcancel();
    if (result != ETIMEDOUT) return result;
  }
}

int __wrap_pthread_cond_timedwait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                                  const struct timespec *requested_deadline) {
  for (;;) {
    maton_pthread_testcancel();
    struct timespec deadline = short_deadline(requested_deadline);
    int result = __real_pthread_cond_timedwait(condition, mutex, &deadline);
    maton_pthread_testcancel();
    if (result != ETIMEDOUT || timespec_compare(&deadline, requested_deadline) == 0) return result;
  }
}
