/* Test program for binary mode. It checks, from the inside, the things
 * Basin promises an unmodified program: that the clock is virtual, that
 * sleeping advances it by exactly the requested amount, and that threads,
 * locks and join behave. Then it serves requests like toy_server, but
 * only if every check passed, so the test can tell from the outside.
 *
 *     probe <ignored>
 */

#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static int64_t now_ns(clockid_t clock) {
  struct timespec ts;
  clock_gettime(clock, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void* count(void* unused) {
  (void)unused;
  for (int i = 0; i < 200; i++) {
    pthread_mutex_lock(&lock);
    long seen = counter;
    /* Sleeping while holding the lock forces the other threads to block
     * on it, which exercises the futex path rather than the fast path. */
    struct timespec nap = {0, 1000000};
    nanosleep(&nap, NULL);
    counter = seen + 1;
    pthread_mutex_unlock(&lock);
  }
  return NULL;
}

int main(void) {
  int ok = 1;

  /* The wall clock starts at Basin's fixed epoch, 2026-01-01. */
  ok &= now_ns(CLOCK_REALTIME) / 1000000000 / 86400 == 1767225600 / 86400;

  int64_t before = now_ns(CLOCK_MONOTONIC);
  struct timespec nap = {2, 500000000};
  nanosleep(&nap, NULL);
  int64_t slept = now_ns(CLOCK_MONOTONIC) - before;
  /* Exact up to the CPU charged for the calls themselves. */
  ok &= slept >= 2500000000 && slept < 2501000000;

  pthread_t threads[4];
  for (int i = 0; i < 4; i++) pthread_create(&threads[i], NULL, count, NULL);
  for (int i = 0; i < 4; i++) pthread_join(threads[i], NULL);
  ok &= counter == 800;
  /* 800 one-millisecond naps under one lock cannot overlap. */
  ok &= now_ns(CLOCK_MONOTONIC) - before >= 2500000000 + 800 * 1000000LL;

  int listener = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(7071)};
  if (bind(listener, (struct sockaddr*)&address, sizeof address) != 0 || listen(listener, 16) != 0) return 1;
  for (;;) {
    int connection = accept(listener, NULL, NULL);
    uint64_t request[2];
    if (read(connection, request, sizeof request) == (ssize_t)sizeof request && ok) {
      if (write(connection, &request[0], sizeof request[0]) < 0) return 1;
    }
    close(connection);
  }
}
