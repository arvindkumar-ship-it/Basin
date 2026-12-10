/* A small, ordinary TCP server: the system under test for binary mode.
 *
 *     toy_server <workers> [port]
 *
 * A pool of worker threads takes connections off one listening socket.
 * Each connection carries one request: 8 bytes of id and 8 bytes saying
 * how much work to do. The worker does the work and writes the id back.
 *
 * Nothing in here knows about Basin. It uses blocking sockets, pthreads
 * and the clock, exactly as it would in production, and it runs on a real
 * port if started by hand. Under Basin the same binary sees virtual time
 * and a simulated network.
 */

#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

struct request {
  uint64_t id;
  uint64_t work; /* loop iterations */
};

static int listener;

/* Deliberately branchy and impossible to optimise away: the cost of a
 * request is the number of iterations, nothing else. */
static uint64_t burn(uint64_t iterations) {
  volatile uint64_t state = 0x9e3779b97f4a7c15u;
  for (uint64_t i = 0; i < iterations; i++) {
    uint64_t x = state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state = x;
  }
  return state;
}

static void* worker(void* unused) {
  (void)unused;
  for (;;) {
    int connection = accept(listener, NULL, NULL);
    if (connection < 0) continue;
    struct request request;
    if (read(connection, &request, sizeof request) == (ssize_t)sizeof request) {
      burn(request.work);
      if (write(connection, &request.id, sizeof request.id) < 0) perror("write");
    }
    close(connection);
  }
  return NULL;
}

int main(int argc, char** argv) {
  int workers = argc > 1 ? atoi(argv[1]) : 8;
  int port = argc > 2 ? atoi(argv[2]) : 7070;

  listener = socket(AF_INET, SOCK_STREAM, 0);
  int yes = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(listener, (struct sockaddr*)&address, sizeof address) != 0 || listen(listener, 1024) != 0) {
    perror("listen");
    return 1;
  }

  pthread_t* threads = calloc((size_t)workers, sizeof *threads);
  for (int i = 0; i < workers; i++) pthread_create(&threads[i], NULL, worker, NULL);
  for (int i = 0; i < workers; i++) pthread_join(threads[i], NULL);
  return 0;
}
