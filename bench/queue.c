// Benchmark of the queue between a host thread and a uv thread, in the host to
// worklet direction.
//
// Usage:
//   bench_queue stream [seconds=5]    The host writes as fast as the ring
//                                     allows and the uv thread drains it.
//                                     Reports messages/s.
//   bench_queue pingpong [seconds=5]  The host writes one message and waits
//                                     for the uv thread to echo it back.
//                                     Reports round trips/s and latency.
//
// Neither side spins: a host that finds the ring full, or is waiting for a
// reply, sleeps until the queue signals it, like a real host run loop.
//
// BENCH_SIZE sets the message size in bytes (default 256).
//
// When built with coz.h available (HAVE_COZ), every message the uv thread
// receives in stream mode, and every round trip in pingpong mode, is a coz
// throughput progress point ("message" and "roundtrip").
//
// BENCH_SPIN_PRODUCER and BENCH_SPIN_CONSUMER (iterations) add a busy-loop of
// known cost per message on the host or uv side, for checking coz's
// predictions against measured results.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "../src/queue.h"

#ifdef HAVE_COZ
#include <coz.h>
#else
#define COZ_PROGRESS_NAMED(name)
#endif

static volatile uint64_t spin_sink;

static uint64_t spin_producer = 0;
static uint64_t spin_consumer = 0;

static void
spin_host(void) {
  for (uint64_t i = 0; i < spin_producer; i++)
    spin_sink += i; // SPIN_PRODUCER
}

static void
spin_uv(void) {
  for (uint64_t i = 0; i < spin_consumer; i++)
    spin_sink += i; // SPIN_CONSUMER
}

static bare_queue_t *queue;
static uv_loop_t loop;
static uv_sem_t opened;
static uv_sem_t signaled;

static bool pingpong = false;
static size_t size = 256;

static uint64_t received = 0; // uv thread only
static uint64_t wakes = 0;    // uv thread only
static uint64_t refused = 0;  // Host thread only

#define LATENCY_BUCKETS 64

static uint64_t latency[LATENCY_BUCKETS]; // Round trips by log2(ns)

static void
on_signal(bare_queue_port_t *port) {
  uv_sem_post(&signaled);
}

static void
on_recv_uv(bare_queue_port_t *port) {
  void *data;
  size_t len;

  wakes++;

  while (bare_queue_read(port, &data, &len) == bare_queue_ok) {
    if (len == 0) {
      uv_unref((uv_handle_t *) &port->queue->async);
      return;
    }

    spin_uv();

    received++;

    if (pingpong) {
      int written = bare_queue_write(port, data, len);

      if (written != (int) len) abort();
    } else {
      COZ_PROGRESS_NAMED("message");
    }

    free(data);
  }
}

static void
on_thread(void *arg) {
  bare_queue_open_uv(queue, &loop, on_recv_uv, NULL);

  uv_sem_post(&opened);

  uv_run(&loop, UV_RUN_DEFAULT);
}

static uint64_t
run_stream(bare_queue_port_t *port, const char *message, uint64_t deadline) {
  uint64_t sent = 0;

  while (uv_hrtime() < deadline) {
    spin_host();

    int written;

    while ((written = bare_queue_write(port, message, size)) == bare_queue_would_block) {
      refused++;

      uv_sem_wait(&signaled);
    }

    if (written != (int) size) abort();

    sent++;
  }

  return sent;
}

static uint64_t
run_pingpong(bare_queue_port_t *port, const char *message, uint64_t deadline) {
  uint64_t sent = 0;

  while (uv_hrtime() < deadline) {
    uint64_t start = uv_hrtime();

    spin_host();

    if (bare_queue_write(port, message, size) != (int) size) abort();

    void *data;
    size_t len;

    while (bare_queue_read(port, &data, &len) == bare_queue_would_block) {
      uv_sem_wait(&signaled);
    }

    if (len != size) abort();

    free(data);

    COZ_PROGRESS_NAMED("roundtrip");

    uint64_t elapsed = uv_hrtime() - start;

    int bucket = 0;
    while (bucket < LATENCY_BUCKETS - 1 && (UINT64_C(1) << (bucket + 1)) <= elapsed)
      bucket++;

    latency[bucket]++;

    sent++;
  }

  return sent;
}

static uint64_t
percentile(uint64_t total, double p) {
  uint64_t target = (uint64_t) (total * p);
  uint64_t seen = 0;

  for (int i = 0; i < LATENCY_BUCKETS; i++) {
    seen += latency[i];
    if (seen > target) return UINT64_C(1) << (i + 1);
  }

  return 0;
}

static uint64_t
env(const char *name, uint64_t fallback) {
  const char *value = getenv(name);

  return value ? strtoull(value, NULL, 10) : fallback;
}

int
main(int argc, char **argv) {
  int err;

  if (argc < 2 || (strcmp(argv[1], "stream") != 0 && strcmp(argv[1], "pingpong") != 0)) {
    fprintf(stderr, "usage: %s <stream | pingpong> [seconds]\n", argv[0]);
    return 1;
  }

  pingpong = strcmp(argv[1], "pingpong") == 0;

  double seconds = argc > 2 ? atof(argv[2]) : 5;

  size = (size_t) env("BENCH_SIZE", 256);
  spin_producer = env("BENCH_SPIN_PRODUCER", 0);
  spin_consumer = env("BENCH_SPIN_CONSUMER", 0);

  if (size == 0) {
    fprintf(stderr, "BENCH_SIZE must be at least 1\n");
    return 1;
  }

  char *message = malloc(size);
  memset(message, 'x', size);

  queue = bare_queue_create();

  err = uv_loop_init(&loop);
  if (err < 0) abort();

  uv_sem_init(&opened, 0);
  uv_sem_init(&signaled, 0);

  bare_queue_port_t *port = bare_queue_open_thread(queue, on_signal, NULL);

  uv_thread_t consumer;
  err = uv_thread_create(&consumer, on_thread, NULL);
  if (err < 0) abort();

  uv_sem_wait(&opened);

  uint64_t start = uv_hrtime();
  uint64_t deadline = start + (uint64_t) (seconds * 1e9);

  uint64_t sent = pingpong ? run_pingpong(port, message, deadline) : run_stream(port, message, deadline);

  bare_queue_close(port);

  uv_thread_join(&consumer);

  double elapsed = (uv_hrtime() - start) / 1e9;

  if (received != sent) {
    fprintf(stderr, "sent %llu but received %llu\n", (unsigned long long) sent, (unsigned long long) received);
    return 1;
  }

  if (pingpong) {
    printf("%.0f round trips/s, p50 < %llu ns, p99 < %llu ns over %.2fs (%zu bytes)\n", sent / elapsed, (unsigned long long) percentile(sent, 0.5), (unsigned long long) percentile(sent, 0.99), elapsed, size);
  } else {
    printf("%.0f messages/s, %.1f MB/s, %.1f messages per wake, %.1f%% of writes refused over %.2fs (%zu bytes)\n", sent / elapsed, sent * size / elapsed / 1e6, (double) received / wakes, 100.0 * refused / (sent + refused), elapsed, size);
  }

  bare_queue_shutdown_uv(queue);

  uv_run(&loop, UV_RUN_DEFAULT);

  bare_queue_destroy(queue);

  uv_loop_close(&loop);

  uv_sem_destroy(&opened);
  uv_sem_destroy(&signaled);

  free(message);

  return 0;
}
