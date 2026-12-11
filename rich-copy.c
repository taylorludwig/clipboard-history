// rich-copy: put one clip on the Wayland clipboard under several MIME types
// at once (wl-copy offers only one). paste-entry.sh uses it so a history
// entry keeps its text/html etc. when it is pasted again.
//
// Usage: rich-copy TYPE FILE [TYPE FILE ...]
//
// Reads every FILE into memory, takes the clipboard through
// ext-data-control-v1, then forks to the background and serves paste
// requests until another client takes the clipboard. The parent exits only
// after the selection is set, so a paste right after it sees the new clip.
//
// Built on demand by paste-entry.sh (needs cc and wayland-scanner).

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-data-control-v1-client-protocol.h"

struct offer {
  const char *mime;
  char *data;
  size_t len;
};

static struct offer *offers;
static int noffers;
static struct wl_seat *seat;
static struct ext_data_control_manager_v1 *manager;
static int cancelled;

static void global_add(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t version) {
  (void)data;
  (void)version;
  if (!seat && strcmp(iface, wl_seat_interface.name) == 0)
    seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
  else if (strcmp(iface, ext_data_control_manager_v1_interface.name) == 0)
    manager = wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1);
}

static void global_remove(void *data, struct wl_registry *reg, uint32_t name) {
  (void)data;
  (void)reg;
  (void)name;
}

static const struct wl_registry_listener registry_listener = {global_add, global_remove};

static void source_send(void *data, struct ext_data_control_source_v1 *src,
                        const char *mime, int32_t fd) {
  (void)data;
  (void)src;
  for (int i = 0; i < noffers; i++) {
    if (strcmp(offers[i].mime, mime) != 0) continue;
    size_t off = 0;
    while (off < offers[i].len) {
      ssize_t n = write(fd, offers[i].data + off, offers[i].len - off);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      off += (size_t)n;
    }
    break;
  }
  close(fd);
}

static void source_cancelled(void *data, struct ext_data_control_source_v1 *src) {
  (void)data;
  (void)src;
  cancelled = 1;
}

static const struct ext_data_control_source_v1_listener source_listener = {
    source_send, source_cancelled};

static int read_file(const char *path, char **out, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return -1;
  size_t cap = 65536, n = 0;
  char *buf = malloc(cap);
  for (;;) {
    if (!buf) break;
    if (n == cap) {
      cap *= 2;
      char *next = realloc(buf, cap);
      if (!next) { free(buf); buf = NULL; break; }
      buf = next;
    }
    size_t r = fread(buf + n, 1, cap - n, f);
    n += r;
    if (r == 0) break;
  }
  int err = ferror(f) || !buf;
  fclose(f);
  if (err) { free(buf); return -1; }
  *out = buf;
  *len = n;
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3 || (argc - 1) % 2 != 0) {
    fprintf(stderr, "usage: %s TYPE FILE [TYPE FILE ...]\n", argv[0]);
    return 2;
  }
  signal(SIGPIPE, SIG_IGN);

  noffers = (argc - 1) / 2;
  offers = calloc((size_t)noffers, sizeof *offers);
  if (!offers) return 1;
  for (int i = 0; i < noffers; i++) {
    offers[i].mime = argv[1 + 2 * i];
    if (read_file(argv[2 + 2 * i], &offers[i].data, &offers[i].len) != 0) {
      fprintf(stderr, "rich-copy: can't read %s\n", argv[2 + 2 * i]);
      return 1;
    }
  }

  struct wl_display *display = wl_display_connect(NULL);
  if (!display) {
    fprintf(stderr, "rich-copy: no Wayland display\n");
    return 1;
  }
  struct wl_registry *registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &registry_listener, NULL);
  wl_display_roundtrip(display);
  if (!seat || !manager) {
    fprintf(stderr, "rich-copy: compositor lacks ext-data-control-v1\n");
    return 1;
  }

  struct ext_data_control_device_v1 *device =
      ext_data_control_manager_v1_get_data_device(manager, seat);
  struct ext_data_control_source_v1 *source =
      ext_data_control_manager_v1_create_data_source(manager);
  ext_data_control_source_v1_add_listener(source, &source_listener, NULL);
  for (int i = 0; i < noffers; i++)
    ext_data_control_source_v1_offer(source, offers[i].mime);
  ext_data_control_device_v1_set_selection(device, source);
  if (wl_display_roundtrip(display) < 0) return 1;

  pid_t pid = fork();
  if (pid < 0) return 1;
  if (pid > 0) _exit(0);

  setsid();
  if (chdir("/") != 0) { /* not fatal */ }
  int null = open("/dev/null", O_RDWR);
  if (null >= 0) {
    dup2(null, 0);
    dup2(null, 1);
    dup2(null, 2);
    if (null > 2) close(null);
  }
  while (!cancelled && wl_display_dispatch(display) != -1) {
  }
  return 0;
}
