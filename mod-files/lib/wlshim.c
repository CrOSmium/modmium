/*
 * written by fd21d69f9adc05e461ac
 *
 * wlshim: LD_PRELOAD shim that lets Wayland clients built for newer protocol versions talk to Exo
 * (ChromeOS), which is stuck on older ones.
 *
 * what it does:
 *   - advertises selected globals at a higher version than Exo offers, and downgrades the version
 *     on the wire when the client binds them
 *   - rewrites wl_surface.damage_buffer (v4) into wl_surface.damage
 *   - fakes zwp_linux_dmabuf_feedback_v1 (dmabuf v4) locally so Mesa can find the render node and
 *     use dmabuf buffers instead of wl_shm
 *   - optionally caps the commit rate of buffer-bearing surfaces
 *   - optionally reports the compositor's logical screen size (xdg_output) as the wl_output mode, so
 *     Wine's monitor rectangle matches what the compositor can actually show (see WLSHIM_LOGICAL_MODE)
 *   - completes the frame callbacks of cursor surfaces for Xwayland (WLSHIM_CURSOR_FRAME)
 *   - keeps child processes from inheriting the audio server connection (WLSHIM_CRAS_CLOEXEC)
 *   - gives a wl_touch listener the shape and orientation handlers it's missing, so a tap doesn't
 *     abort Xwayland (WLSHIM_TOUCH_STUBS)
 *   - announces XRGB8888 shm buffers as ARGB8888 and marks their surface opaque, since Exo swaps
 *     their red and blue (WLSHIM_SHM_ARGB)
 *
 * environment:
 *   WLSHIM_FAKE          name=version,... globals to upgrade
 *                        (default: wl_compositor=4)
 *   WLSHIM_RENDER_NODE   render node for the fake feedback
 *                        (default: /dev/dri/renderD128)
 *   WLSHIM_FPS           frame cap per surface, 0 or unset = off
 *   WLSHIM_LOGICAL_MODE  1 = replace the wl_output current mode with the xdg_output logical size.
 *                        Wine builds its monitor rectangle from the mode, so on a scaled display
 *                        (physical 1920x1200, logical 1500x937) fullscreen and maximized windows
 *                        overshoot the screen. off by default, since it changes what every client sees.
 *   WLSHIM_CURSOR_FRAME  1 = complete the frame callbacks of cursor surfaces (the ones passed to
 *                        wl_pointer.set_cursor) right away. needed for Xwayland on Exo: Xwayland waits
 *                        for such a callback before sending the next cursor image, Exo never sends it,
 *                        so the cursor freezes on the first one.
 *   WLSHIM_TOUCH_STUBS   1 = add do-nothing handlers for wl_touch.shape and wl_touch.orientation
 *                        (events 5 and 6, wl_seat version 6) to every wl_touch listener registered.
 *                        needed for Xwayland on Exo: Exo sends them and Xwayland 24.1 has no handler,
 *                        so libwayland aborts it ("listener function for opcode 5 of wl_touch is NULL")
 *                        on the first touch. only for clients that register the five handlers up to
 *                        wl_touch.cancel and nothing after, like Xwayland does.
 *   WLSHIM_CRAS_CLOEXEC  default on, 0 = off. stops child processes from inheriting the connection to
 *                        the ChromeOS audio server (CRAS). libcras opens it without close-on-exec, so
 *                        a Wine process that starts another one (a launcher starting a game) hands its
 *                        connection on. when the first process exits, CRAS still sees the connection
 *                        open and keeps that process's stream, which nobody feeds any more; since it
 *                        mixes only as fast as its slowest stream, all audio stops until the second
 *                        process ends.
 *   WLSHIM_SHM_ARGB      default on, 0 = off. Exo shows XRGB8888 shm buffers with red and blue
 *                        swapped. their create_buffer format is changed to ARGB8888, and the surface's
 *                        opaque region is set so Exo ignores the alpha byte the XRGB client leaves
 *                        undefined (buffers that are ARGB8888 to begin with, like cursors, are never
 *                        touched).
 *   WLSHIM_DEBUG         log what the shim does
 *   WLSHIM_BT            print a backtrace on SIGSEGV
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <stddef.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

struct wl_proxy;
struct wl_interface;

typedef void *(*marshal_fn)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, uint32_t, ...);
typedef const char *(*class_fn)(struct wl_proxy *);
typedef int (*add_listener_fn)(struct wl_proxy *, void (**)(void), void *);
typedef void (*global_fn)(void *, struct wl_proxy *, uint32_t, const char *, uint32_t);
typedef void (*set_ud_fn)(struct wl_proxy *, void *);
typedef void *(*get_ud_fn)(struct wl_proxy *);
typedef uint32_t (*get_ver_fn)(struct wl_proxy *);
typedef void (*set_queue_fn)(struct wl_proxy *, void *);
typedef int (*dq_fn)(void *, void *);
typedef int (*d_fn)(void *);
typedef void (*mode_fn)(void *, struct wl_proxy *, uint32_t, int32_t, int32_t, int32_t);
typedef void (*proxy_fn)(void *, struct wl_proxy *);
typedef void (*size_fn)(void *, struct wl_proxy *, int32_t, int32_t);
typedef void (*out_scale_fn)(void *, struct wl_proxy *, int32_t);

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* number of variadic words forwarded to wl_proxy_marshal_flags; covers every
 * core request (reads past the real arguments are harmless on x86-64) */
#define NWORDS 12

#define MARSHAL_FLAG_DESTROY 1

/* wl_registry */
#define REGISTRY_BIND 0
/* wl_surface */
#define SURFACE_DESTROY 0
#define SURFACE_ATTACH 1
#define SURFACE_COMMIT 6
#define SURFACE_DAMAGE 2
#define SURFACE_FRAME 3
#define SURFACE_DAMAGE_BUFFER 9
#define SHM_CREATE_POOL 0
#define SHM_POOL_CREATE_BUFFER 0
#define SHM_POOL_DESTROY 1
#define SHM_POOL_RESIZE 2
#define BUFFER_DESTROY 0
/* wl_pointer */
#define POINTER_SET_CURSOR 0
/* zwp_linux_dmabuf_v1 */
#define DMABUF_GET_DEFAULT_FEEDBACK 2
#define DMABUF_GET_SURFACE_FEEDBACK 3

#define MAX_FAKE_GLOBALS 16
#define MAX_BOUND_GLOBALS 128
#define MAX_FAKE_PROXIES 64
#define MAX_PACED_SURFACES 64
#define MAX_TRACKED 16 /* registries / outputs / xdg_outputs */
/* zxdg_output_manager_v1 */
#define XDG_OUTPUT_MANAGER_GET_XDG_OUTPUT 1
/* wl_output.mode flags */
#define WL_OUTPUT_MODE_CURRENT 1u
#define CURSOR_BASE_SIZE 24

static marshal_fn real_marshal;
static class_fn real_class;
static add_listener_fn real_add_listener;
static int debug;
static int shm_argb;
static int logical_mode;
static int write_cursor; /* WLSHIM_WRITE_CURSOR_SIZE */
static int cursor_frame; /* WLSHIM_CURSOR_FRAME */
static int touch_stubs; /* WLSHIM_TOUCH_STUBS */
static int64_t cap_ns; /* frame interval in ns, 0 = no cap */
static int cras_cloexec; /* WLSHIM_CRAS_CLOEXEC */

/* one lock for all tables below; none of them are hot enough to matter */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* globals we advertise at a higher version than the compositor offers */
static struct {
  char name[64];
  uint32_t ver;
} fake_globals[MAX_FAKE_GLOBALS];
static int nfake_globals;

/* globals we actually upgraded, with the version the compositor really has */
static struct {
  struct wl_proxy *reg;
  uint32_t name, real;
} upgraded[MAX_BOUND_GLOBALS];
static int nupgraded;

static void segv_handler(int sig) {
  void *bt[40];
  int n = backtrace(bt, 40);
  fprintf(stderr, "wlshim: caught signal %d, backtrace:\n", sig);
  backtrace_symbols_fd(bt, n, 2);
  _exit(139);
}

__attribute__((constructor)) static void wlshim_init(void) {
  debug = getenv("WLSHIM_DEBUG") != NULL;
  { const char *e = getenv("WLSHIM_SHM_ARGB"); shm_argb = !(e && e[0] == '0'); }

  const char *cf = getenv("WLSHIM_CURSOR_FRAME");
  cursor_frame = cf && *cf && strcmp(cf, "0") != 0;

  const char *ts = getenv("WLSHIM_TOUCH_STUBS");
  touch_stubs = ts && *ts && strcmp(ts, "0") != 0;

  const char *lm = getenv("WLSHIM_LOGICAL_MODE");
  logical_mode = lm && *lm && strcmp(lm, "0") != 0;

  const char *wc = getenv("WLSHIM_WRITE_CURSOR_SIZE");
  write_cursor = wc && *wc && strcmp(wc, "0") != 0;

  const char *cc = getenv("WLSHIM_CRAS_CLOEXEC");
  cras_cloexec = !(cc && !strcmp(cc, "0")); /* on unless explicitly 0 */

  const char *fps = getenv("WLSHIM_FPS");
  if (fps && atoi(fps) > 0)
    cap_ns = 1000000000LL / atoi(fps);

  if (getenv("WLSHIM_BT"))
    signal(SIGSEGV, segv_handler);

  const char *e = getenv("WLSHIM_FAKE");
  char *s = strdup(e ? e : "wl_compositor=4");
  char *save = NULL;
  for (char *t = strtok_r(s, ",", &save); t && nfake_globals < MAX_FAKE_GLOBALS;
       t = strtok_r(NULL, ",", &save)) {
    char *eq = strchr(t, '=');
    if (!eq)
      continue;
    *eq = 0;
    snprintf(fake_globals[nfake_globals].name, sizeof fake_globals[0].name,
             "%s", t);
    fake_globals[nfake_globals].ver = (uint32_t)atoi(eq + 1);
    nfake_globals++;
  }
  free(s);
}

/* -- finding the real libwayland-client -- */

/* libwayland-client is usually loaded privately (e.g. wine dlopen()s winewayland.so), so it isn't in
 * the global scope and dlsym(RTLD_NEXT) can't see it. fall back to the copy that's already loaded. */
static void *find_real(const char *name) {
  void *p = dlsym(RTLD_NEXT, name);
  if (!p) {
    void *h = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (h)
      p = dlsym(h, name);
  }
  return p;
}

static void resolve(void) {
  if (!real_marshal)
    real_marshal = (marshal_fn)find_real("wl_proxy_marshal_flags");
  if (!real_class)
    real_class = (class_fn)find_real("wl_proxy_get_class");
  if (!real_add_listener)
    real_add_listener = (add_listener_fn)find_real("wl_proxy_add_listener");
  if (!real_marshal || !real_class || !real_add_listener) {
    fprintf(stderr, "wlshim: cannot find libwayland-client symbols\n");
    abort();
  }
}

/* -- fake proxies --
 *
 * objects that exist only inside this process. they must NOT come from wl_proxy_create(): that
 * consumes a real object ID which Exo never hears about, and Exo then rejects the next request with
 * a protocol error.
 */

static struct {
  void *p;
  void *ud;
  void (**impl)(void);
  void *data;
  int pending; /* listener added, events not yet delivered */
} fakes[MAX_FAKE_PROXIES];

/* lets the common case (no fakes alive) skip the lock and table scan */
static int nfakes_live;

static int fake_idx(const void *p) {
  int r = -1;
  if (!__atomic_load_n(&nfakes_live, __ATOMIC_ACQUIRE))
    return -1;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_FAKE_PROXIES; i++) {
    if (fakes[i].p && fakes[i].p == p) {
      r = i;
      break;
    }
  }
  pthread_mutex_unlock(&lock);
  return r;
}

static void *fake_new(void) {
  void *p = calloc(1, 64);
  pthread_mutex_lock(&lock);
  for (int i = 0; p && i < MAX_FAKE_PROXIES; i++) {
    if (!fakes[i].p) {
      memset(&fakes[i], 0, sizeof fakes[i]);
      fakes[i].p = p;
      __atomic_add_fetch(&nfakes_live, 1, __ATOMIC_RELEASE);
      pthread_mutex_unlock(&lock);
      return p;
    }
  }
  pthread_mutex_unlock(&lock);
  free(p);
  fprintf(stderr, "wlshim: out of fake proxies\n");
  return NULL;
}

static void fake_free(void *p) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_FAKE_PROXIES; i++) {
    if (fakes[i].p == p) {
      fakes[i].p = NULL;
      fakes[i].pending = 0;
      __atomic_sub_fetch(&nfakes_live, 1, __ATOMIC_RELEASE);
      break;
    }
  }
  pthread_mutex_unlock(&lock);
  free(p);
}

/* libwayland entry points Mesa may call on a feedback object. fakes are handled here, everything
 * else is forwarded. */

void wl_proxy_set_user_data(struct wl_proxy *p, void *d) {
  static set_ud_fn real;
  int i = fake_idx(p);
  if (i >= 0) {
    pthread_mutex_lock(&lock);
    fakes[i].ud = d;
    pthread_mutex_unlock(&lock);
    return;
  }
  if (!real)
    real = (set_ud_fn)find_real("wl_proxy_set_user_data");
  real(p, d);
}

void *wl_proxy_get_user_data(struct wl_proxy *p) {
  static get_ud_fn real;
  int i = fake_idx(p);
  if (i >= 0) {
    pthread_mutex_lock(&lock);
    void *d = fakes[i].ud;
    pthread_mutex_unlock(&lock);
    return d;
  }
  if (!real)
    real = (get_ud_fn)find_real("wl_proxy_get_user_data");
  return real(p);
}

uint32_t wl_proxy_get_version(struct wl_proxy *p) {
  static get_ver_fn real;
  if (fake_idx(p) >= 0)
    return 4;
  if (!real)
    real = (get_ver_fn)find_real("wl_proxy_get_version");
  return real(p);
}

void wl_proxy_set_queue(struct wl_proxy *p, void *q) {
  static set_queue_fn real;
  if (fake_idx(p) >= 0)
    return; /* nothing is ever dispatched on a fake */
  if (!real)
    real = (set_queue_fn)find_real("wl_proxy_set_queue");
  real(p, q);
}

/* -- fake zwp_linux_dmabuf_feedback_v1 (Exo only has dmabuf v3) -- */

struct wl_array_ {
  size_t size, alloc;
  void *data;
};

/* listener layout, in event order */
struct fb_listener {
  void (*done)(void *, struct wl_proxy *);
  void (*format_table)(void *, struct wl_proxy *, int32_t, uint32_t);
  void (*main_device)(void *, struct wl_proxy *, struct wl_array_ *);
  void (*tranche_done)(void *, struct wl_proxy *);
  void (*tranche_target_device)(void *, struct wl_proxy *, struct wl_array_ *);
  void (*tranche_formats)(void *, struct wl_proxy *, struct wl_array_ *);
  void (*tranche_flags)(void *, struct wl_proxy *, uint32_t);
};

/* send the events a real compositor would: a format table, the main device, and a single tranche
 * covering every table entry. only implicit (INVALID) and linear modifiers are offered, so the
 * client never picks a tiled layout. */
static void emit_feedback(struct wl_proxy *fb, struct fb_listener *l,
                          void *data) {
  static const struct {
    uint32_t fmt, pad;
    uint64_t mod;
  } table[] = {
      {0x34325258, 0, 0x00ffffffffffffffULL}, {0x34325258, 0, 0}, /* XRGB8888 */
      {0x34325241, 0, 0x00ffffffffffffffULL}, {0x34325241, 0, 0}, /* ARGB8888 */
      {0x34324258, 0, 0x00ffffffffffffffULL}, {0x34324258, 0, 0}, /* XBGR8888 */
      {0x34324241, 0, 0x00ffffffffffffffULL}, {0x34324241, 0, 0}, /* ABGR8888 */
  };

  const char *node = getenv("WLSHIM_RENDER_NODE");
  struct stat st;
  if (stat(node ? node : "/dev/dri/renderD128", &st)) {
    fprintf(stderr, "wlshim: cannot stat render node\n");
    return;
  }
  dev_t dev = st.st_rdev;
  struct wl_array_ dev_arr = {sizeof dev, sizeof dev, &dev};

  uint16_t idx[ARRAY_LEN(table)];
  for (size_t i = 0; i < ARRAY_LEN(idx); i++)
    idx[i] = (uint16_t)i;
  struct wl_array_ idx_arr = {sizeof idx, sizeof idx, idx};

  int fd = memfd_create("wlshim-fmt", MFD_CLOEXEC);
  if (fd < 0 || write(fd, table, sizeof table) != (ssize_t)sizeof table) {
    fprintf(stderr, "wlshim: format table setup failed\n");
    if (fd >= 0)
      close(fd);
    return;
  }

  if (debug)
    fprintf(stderr, "wlshim: delivering fake dmabuf feedback, device %u:%u\n",
            major(dev), minor(dev));

  if (l->format_table)
    l->format_table(data, fb, fd, sizeof table); /* the client closes fd */
  else
    close(fd);
  if (l->main_device)
    l->main_device(data, fb, &dev_arr);
  if (l->tranche_target_device)
    l->tranche_target_device(data, fb, &dev_arr);
  if (l->tranche_flags)
    l->tranche_flags(data, fb, 0);
  if (l->tranche_formats)
    l->tranche_formats(data, fb, &idx_arr);
  if (l->tranche_done)
    l->tranche_done(data, fb);
  if (l->done)
    l->done(data, fb);
}

/* deliver events to fake objects whose listener was added since the last dispatch. real events only
 * arrive during a dispatch or roundtrip, and Mesa finishes setting up its state after add_listener,
 * so delivering any earlier crashes it. returns how many objects were served. */
static int flush_fakes(void) {
  int n = 0;
  for (;;) {
    void *p = NULL, *data = NULL;
    void (**impl)(void) = NULL;

    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_FAKE_PROXIES; i++) {
      if (fakes[i].p && fakes[i].pending && fakes[i].impl) {
        fakes[i].pending = 0;
        p = fakes[i].p;
        impl = fakes[i].impl;
        data = fakes[i].data;
        break;
      }
    }
    pthread_mutex_unlock(&lock);

    if (!p)
      return n;
    emit_feedback(p, (struct fb_listener *)impl,
                  data); /* p may be freed in here */
    n++;
  }
}

/* every dispatch/roundtrip entry point flushes pending fake events first. */

int wl_display_roundtrip_queue(void *d, void *q) {
  static dq_fn real;
  flush_fakes();
  if (!real)
    real = (dq_fn)find_real("wl_display_roundtrip_queue");
  return real(d, q);
}

int wl_display_roundtrip(void *d) {
  static d_fn real;
  flush_fakes();
  if (!real)
    real = (d_fn)find_real("wl_display_roundtrip");
  return real(d);
}

/* the blocking variants return right after delivering fake events instead of
 * waiting on the socket */

int wl_display_dispatch_queue(void *d, void *q) {
  static dq_fn real;
  int n = flush_fakes();
  if (n)
    return n;
  if (!real)
    real = (dq_fn)find_real("wl_display_dispatch_queue");
  return real(d, q);
}

int wl_display_dispatch(void *d) {
  static d_fn real;
  int n = flush_fakes();
  if (n)
    return n;
  if (!real)
    real = (d_fn)find_real("wl_display_dispatch");
  return real(d);
}

int wl_display_dispatch_queue_pending(void *d, void *q) {
  static dq_fn real;
  int n = flush_fakes();
  if (!real)
    real = (dq_fn)find_real("wl_display_dispatch_queue_pending");
  int r = real(d, q);
  return r < 0 ? r : r + n;
}

int wl_display_dispatch_pending(void *d) {
  static d_fn real;
  int n = flush_fakes();
  if (!real)
    real = (d_fn)find_real("wl_display_dispatch_pending");
  int r = real(d);
  return r < 0 ? r : r + n;
}

/* -- listener wrappers --
 *
 * every wrapper is registered with the client's own user-data pointer, so the events we don't touch
 * (and the ones we forward) reach the client's handlers with the data they expect. our per-object
 * state is found by proxy instead. the contexts are never freed: one small alloc per registry/output.
 */

struct reg_ctx {
  struct wl_proxy *reg;
  void (*impl[2])(void); /* global, global_remove */
  global_fn orig_global;
};

struct out_ctx {
  struct wl_proxy *output;
  void (*impl[6])(void); /* geometry, mode, done, scale, name, description */
  mode_fn orig_mode;
  proxy_fn orig_done;
  out_scale_fn orig_scale;
  void *orig_data;
  uint32_t flags;
  int32_t refresh;
  int32_t raw_w, raw_h; /* mode as the compositor sent it */
  int32_t lw, lh;       /* xdg_output logical size, 0 = not known yet */
  int32_t sent_w, sent_h; /* current mode as last reported to the client */
};

struct xdg_ctx {
  struct wl_proxy *xdg;
  void (*impl[5])(void); /* logical_position, logical_size, done, name, description */
  size_fn orig_size;
  proxy_fn orig_done;
};

static struct reg_ctx *regs[MAX_TRACKED];
static int nregs;
static struct out_ctx *outs[MAX_TRACKED];
static int nouts;
static struct xdg_ctx *xdgs[MAX_TRACKED];
static int nxdgs;
static struct {
  struct wl_proxy *xdg, *output;
} xdg_pairs[MAX_TRACKED]; /* which wl_output an xdg_output describes */
static int nxdg_pairs;

#define DEFINE_FIND(fn, type, arr, cnt, field)                                 \
  static type *fn(struct wl_proxy *p) {                                        \
    type *r = NULL;                                                            \
    pthread_mutex_lock(&lock);                                                 \
    for (int i = 0; i < cnt; i++) {                                            \
      if (arr[i]->field == p) {                                                \
        r = arr[i];                                                            \
        break;                                                                 \
      }                                                                        \
    }                                                                          \
    pthread_mutex_unlock(&lock);                                               \
    return r;                                                                  \
  }
DEFINE_FIND(find_reg, struct reg_ctx, regs, nregs, reg)
DEFINE_FIND(find_out, struct out_ctx, outs, nouts, output)
DEFINE_FIND(find_xdg, struct xdg_ctx, xdgs, nxdgs, xdg)

static struct out_ctx *out_for_xdg(struct wl_proxy *x) {
  struct wl_proxy *op = NULL;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < nxdg_pairs; i++) {
    if (xdg_pairs[i].xdg == x) {
      op = xdg_pairs[i].output;
      break;
    }
  }
  pthread_mutex_unlock(&lock);
  return op ? find_out(op) : NULL;
}

/* -- wl_registry.global interception -- */

/* raise the advertised version of the globals listed in WLSHIM_FAKE and remember the real one, so
 * the bind can be downgraded on the wire. */
static void global_wrap(void *data, struct wl_proxy *reg, uint32_t name, const char *iface, uint32_t version) {
  struct reg_ctx *c = find_reg(reg);

  for (int i = 0; iface && i < nfake_globals; i++) {
    if (!strcmp(iface, fake_globals[i].name) && version < fake_globals[i].ver) {
      pthread_mutex_lock(&lock);
      if (nupgraded < MAX_BOUND_GLOBALS) {
        upgraded[nupgraded].reg = reg;
        upgraded[nupgraded].name = name;
        upgraded[nupgraded].real = version;
        nupgraded++;
      }
      pthread_mutex_unlock(&lock);

      if (debug)
        fprintf(stderr, "wlshim: advertising %s v%u as v%u\n", iface, version,
            fake_globals[i].ver);
      version = fake_globals[i].ver;
      break;
    }
  }

  if (c && c->orig_global)
    c->orig_global(data, reg, name, iface, version);
}

/* -- logical size as the wl_output mode -- */

/* if the logical size differs from the mode the client was last told about, send it a fresh
 * "current" mode with the logical dimensions. */
static void apply_logical(struct out_ctx *o) {
  int32_t w = 0, h = 0;

  pthread_mutex_lock(&lock);
  if (o->lw > 0 && o->lh > 0 && (o->lw != o->sent_w || o->lh != o->sent_h)) {
    w = o->lw;
    h = o->lh;
    o->sent_w = w;
    o->sent_h = h;
  }
  pthread_mutex_unlock(&lock);

  if (w && o->orig_mode) {
    if (debug)
      fprintf(stderr, "wlshim: output mode %dx%d -> logical %dx%d\n", o->raw_w,
              o->raw_h, w, h);
    o->orig_mode(o->orig_data, o->output, o->flags | WL_OUTPUT_MODE_CURRENT, w,
                 h, o->refresh);
  }
}

static void out_mode_wrap(void *data, struct wl_proxy *out, uint32_t flags,
                          int32_t w, int32_t h, int32_t refresh) {
  struct out_ctx *o = find_out(out);
  if (!o)
    return;

  int32_t fw = w, fh = h;
  pthread_mutex_lock(&lock);
  if (flags & WL_OUTPUT_MODE_CURRENT) {
    o->flags = flags;
    o->refresh = refresh;
    o->raw_w = w;
    o->raw_h = h;
    if (o->lw > 0 && o->lh > 0) {
      fw = o->lw;
      fh = o->lh;
    }
    o->sent_w = fw;
    o->sent_h = fh;
  }
  pthread_mutex_unlock(&lock);

  if (o->orig_mode)
    o->orig_mode(data, out, flags, fw, fh, refresh);
}

/* xdg_output v3 sends a wl_output.done after its properties, older versions
 * use xdg_output.done: correct the mode before the client sees either. */
static void out_done_wrap(void *data, struct wl_proxy *out) {
  struct out_ctx *o = find_out(out);
  if (o)
    apply_logical(o);
  if (o && o->orig_done)
    o->orig_done(data, out);
}

static void write_cursor_size(int32_t scale) {
  const char *path = getenv("WLSHIM_WRITE_CURSOR_SIZE");
  if (!path || !*path || !strcmp(path, "0"))
    return;
  char tmp[512], buf[32];
  int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
  if (n <= 0 || n >= (int)sizeof tmp)
    return;
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0)
    return;
  int len = snprintf(buf, sizeof buf, "%d\n", CURSOR_BASE_SIZE * scale);
  if (len > 0 && write(fd, buf, (size_t)len) == len && rename(tmp, path) == 0) {
    if (debug)
      fprintf(stderr, "wlshim: wrote cursor size %d to %s\n",
          CURSOR_BASE_SIZE * scale, path);
  } else {
    unlink(tmp);
  }
  close(fd);
}

static void out_scale_wrap(void *data, struct wl_proxy *out, int32_t factor) {
  struct out_ctx *o = find_out(out);
  if (write_cursor && factor > 0)
    write_cursor_size(factor);
  if (o && o->orig_scale)
    o->orig_scale(data, out, factor);
}

static void xdg_size_wrap(void *data, struct wl_proxy *x, int32_t w, int32_t h) {
  struct xdg_ctx *c = find_xdg(x);
  struct out_ctx *o = out_for_xdg(x);
  if (o) {
    pthread_mutex_lock(&lock);
    o->lw = w;
    o->lh = h;
    pthread_mutex_unlock(&lock);
  }
  if (c && c->orig_size)
    c->orig_size(data, x, w, h);
}

static void xdg_done_wrap(void *data, struct wl_proxy *x) {
  struct xdg_ctx *c = find_xdg(x);
  struct out_ctx *o = out_for_xdg(x);
  if (o)
    apply_logical(o);
  if (c && c->orig_done)
    c->orig_done(data, x);
}

/* -- cursor frame callbacks --
 *
 * Xwayland throttles cursor updates: it requests a wl_surface.frame callback on its cursor surface
 * and sends no further cursor image until that callback fires. Exo never completes frame callbacks
 * for cursor surfaces, so after the first cursor the pointer image is stuck. with WLSHIM_CURSOR_FRAME
 * set, the frame callback of a surface passed to wl_pointer.set_cursor is completed right away, from
 * inside wl_callback_add_listener. */

#define MAX_CURSOR_SURFACES 8
#define MAX_CURSOR_CBS 16

static void *cursor_surfs[MAX_CURSOR_SURFACES];
static int cursor_surf_next;
static void *cursor_cbs[MAX_CURSOR_CBS];
static int cursor_cb_next;
static unsigned cursor_done_count;

static int is_cursor_surface(void *s) {
  int r = 0;
  if (!cursor_frame || !s)
    return 0;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_CURSOR_SURFACES; i++)
    if (cursor_surfs[i] == s)
      r = 1;
  pthread_mutex_unlock(&lock);
  return r;
}

static void note_cursor_surface(void *s) {
  if (!s)
    return;
  pthread_mutex_lock(&lock);
  int have = 0;
  for (int i = 0; i < MAX_CURSOR_SURFACES; i++)
    if (cursor_surfs[i] == s)
      have = 1;
  if (!have) {
    cursor_surfs[cursor_surf_next] = s;
    cursor_surf_next = (cursor_surf_next + 1) % MAX_CURSOR_SURFACES;
    if (debug)
      fprintf(stderr, "wlshim: cursor surface %p\n", s);
  }
  pthread_mutex_unlock(&lock);
}

static void forget_cursor_surface(void *s) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_CURSOR_SURFACES; i++)
    if (cursor_surfs[i] == s)
      cursor_surfs[i] = NULL;
  pthread_mutex_unlock(&lock);
}

static void note_cursor_cb(void *cb) {
  pthread_mutex_lock(&lock);
  cursor_cbs[cursor_cb_next] = cb;
  cursor_cb_next = (cursor_cb_next + 1) % MAX_CURSOR_CBS;
  pthread_mutex_unlock(&lock);
}

static int take_cursor_cb(void *cb) {
  int r = 0;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_CURSOR_CBS; i++) {
    if (cursor_cbs[i] == cb) {
      cursor_cbs[i] = NULL;
      r = 1;
    }
  }
  pthread_mutex_unlock(&lock);
  return r;
}

typedef void (*cb_done_fn)(void *, struct wl_proxy *, uint32_t);
static int64_t now_ns(void);
static int damage_buffer_call(struct wl_proxy *proxy, uint32_t opcode);
/* -- wl_proxy_add_listener -- */

static void touch_ignore(void) {}

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**impl)(void), void *data) {
  resolve();

  /* fake feedback object: just remember the listener, flush_fakes() delivers */
  if (impl) {
    int i = fake_idx(proxy);
    if (i >= 0) {
      pthread_mutex_lock(&lock);
      fakes[i].impl = impl;
      fakes[i].data = data;
      fakes[i].pending = 1;
      pthread_mutex_unlock(&lock);
      return 0;
    }
  }

  const char *cls = real_class(proxy);

  /* callback of a cursor surface: register the listener, then fire done now. the client destroys the
   * callback in its handler, so the proxy must not be touched afterwards; a late done from the
   * compositor is dropped by libwayland */
  if (cursor_frame && cls && impl && !strcmp(cls, "wl_callback") &&
      take_cursor_cb(proxy)) {
    int r = real_add_listener(proxy, impl, data);
    cursor_done_count++;
    if (debug && cursor_done_count <= 3)
      fprintf(stderr, "wlshim: completed a cursor frame callback locally\n");
    if (r == 0 && impl[0])
      ((cb_done_fn)impl[0])(data, proxy, (uint32_t)(now_ns() / 1000000));
    return r;
  }

  if (cls && impl) {
    if (!strcmp(cls, "wl_registry")) {
      struct reg_ctx *c = calloc(1, sizeof *c);
      if (c) {
        c->reg = proxy;
        c->impl[0] = (void (*)(void))global_wrap;
        c->impl[1] = impl[1]; /* global_remove: untouched, client data */
        c->orig_global = (global_fn)impl[0];
        pthread_mutex_lock(&lock);
        int ok = nregs < MAX_TRACKED;
        if (ok)
          regs[nregs++] = c;
        pthread_mutex_unlock(&lock);
        if (ok)
          return real_add_listener(proxy, c->impl, data);
        free(c);
      }
    } else if (touch_stubs && !strcmp(cls, "wl_touch")) {
      /* wl_touch has seven events; the first five (down, up, motion, frame, cancel) come from the
       * client, shape and orientation are ignored. the table lives as long as the process, since
       * libwayland keeps pointing at it */
      void (**t)(void) = calloc(7, sizeof *t);
      if (t) {
        memcpy(t, impl, 5 * sizeof *t);
        t[5] = t[6] = touch_ignore;
        return real_add_listener(proxy, t, data);
      }
    } else if ((logical_mode || write_cursor) && !strcmp(cls, "wl_output")) {
      struct out_ctx *o = calloc(1, sizeof *o);
      if (o) {
        o->output = proxy;
        memcpy(o->impl, impl, sizeof o->impl);
        o->impl[1] = (void (*)(void))out_mode_wrap;
        o->impl[2] = (void (*)(void))out_done_wrap;
        o->impl[3] = (void (*)(void))out_scale_wrap;
        o->orig_mode = (mode_fn)impl[1];
        o->orig_done = (proxy_fn)impl[2];
        o->orig_scale = (out_scale_fn)impl[3];
        o->orig_data = data;
        pthread_mutex_lock(&lock);
        int ok = nouts < MAX_TRACKED;
        if (ok)
          outs[nouts++] = o;
        pthread_mutex_unlock(&lock);
        if (ok)
          return real_add_listener(proxy, o->impl, data);
        free(o);
      }
    } else if (logical_mode && !strcmp(cls, "zxdg_output_v1")) {
      struct xdg_ctx *x = calloc(1, sizeof *x);
      if (x) {
        x->xdg = proxy;
        memcpy(x->impl, impl, sizeof x->impl);
        x->impl[1] = (void (*)(void))xdg_size_wrap;
        x->impl[2] = (void (*)(void))xdg_done_wrap;
        x->orig_size = (size_fn)impl[1];
        x->orig_done = (proxy_fn)impl[2];
        pthread_mutex_lock(&lock);
        int ok = nxdgs < MAX_TRACKED;
        if (ok)
          xdgs[nxdgs++] = x;
        pthread_mutex_unlock(&lock);
        if (ok)
          return real_add_listener(proxy, x->impl, data);
        free(x);
      }
    }
  }

  return real_add_listener(proxy, impl, data);
}

/* -- frame cap -- */

/* per-surface pacing state. a frame is a commit that follows an attach of a non-null buffer, so
 * only those commits get delayed. */
static struct {
  void *surface;
  int armed;    /* a non-null buffer was attached since the last commit */
  int64_t next; /* earliest time the next frame may be committed */
} pacers[MAX_PACED_SURFACES];

static int64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* sleeps until an absolute deadline, so a late frame doesn't push all the later ones back. attach's
 * first argument is the buffer pointer (0 = detach). */
static void pace(void *surface, uint32_t op, uintptr_t attach_buffer) {
  int64_t at = 0, now = 0;
  int slot = -1, freeslot = -1;

  pthread_mutex_lock(&lock);
  for (int i = 0; i < MAX_PACED_SURFACES; i++) {
    if (pacers[i].surface == surface) {
      slot = i;
      break;
    }
    if (!pacers[i].surface && freeslot < 0)
      freeslot = i;
  }
  if (slot < 0 && op != SURFACE_DESTROY && freeslot >= 0) {
    slot = freeslot;
    pacers[slot].surface = surface;
    pacers[slot].armed = 0;
    pacers[slot].next = 0;
  }

  if (slot >= 0) {
    if (op == SURFACE_DESTROY) {
      pacers[slot].surface = NULL;
    } else if (op == SURFACE_ATTACH) {
      pacers[slot].armed = attach_buffer != 0;
    } else if (op == SURFACE_COMMIT && pacers[slot].armed) {
      pacers[slot].armed = 0;
      now = now_ns();
      at = pacers[slot].next;
      if (at < now)
        at = now;
      pacers[slot].next = at + cap_ns;
    }
  }
  pthread_mutex_unlock(&lock);

  if (now && at > now) {
    struct timespec ts = {at / 1000000000LL, at % 1000000000LL};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
  }
}

/* -- XRGB8888 shm buffers sent as ARGB8888 (see WLSHIM_SHM_ARGB) -- */

#define SHM_MAX 256

#define POOL_MAX 64
#define SURF_MAX 128

static struct {
  void *pool;
  void *addr;
  size_t size;
  int fd;
  int refs;
} pools[POOL_MAX];

static struct {
  void *buf;
  void *pool;
  int32_t off, w, h, stride;
} cbufs[SHM_MAX];

static struct {
  void *surf;
  void *buf;
} surf_buf[SURF_MAX];

static int pool_slot(void *pool) {
  for (int i = 0; i < POOL_MAX; i++)
    if (pools[i].pool == pool)
      return i;
  return -1;
}

static void pool_map(void *pool, int fd, size_t size) {
  int dup_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (dup_fd < 0)
    return;
  void *addr = size ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, dup_fd, 0)
                    : NULL;
  if (addr == MAP_FAILED) {
    close(dup_fd);
    return;
  }

  int placed = 0;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < POOL_MAX; i++) {
    if (!pools[i].pool) {
      pools[i].pool = pool;
      pools[i].addr = addr;
      pools[i].size = size;
      pools[i].fd = dup_fd;
      pools[i].refs = 1;
      placed = 1;
      break;
    }
  }
  pthread_mutex_unlock(&lock);

  if (!placed) {
    if (addr)
      munmap(addr, size);
    close(dup_fd);
    if (debug)
      fprintf(stderr, "wlshim: out of shm pool slots\n");
  }
}

static void pool_resize(void *pool, size_t size) {
  pthread_mutex_lock(&lock);
  int i = pool_slot(pool);
  if (i >= 0 && size > pools[i].size) {
    void *addr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, pools[i].fd, 0);
    if (addr != MAP_FAILED) {
      if (pools[i].addr)
        munmap(pools[i].addr, pools[i].size);
      pools[i].addr = addr;
      pools[i].size = size;
    }
  }
  pthread_mutex_unlock(&lock);
}

static void pool_unref_locked(int i) {
  if (i < 0 || --pools[i].refs > 0)
    return;
  if (pools[i].addr)
    munmap(pools[i].addr, pools[i].size);
  close(pools[i].fd);
  memset(&pools[i], 0, sizeof pools[i]);
}

static void pool_destroy(void *pool) {
  pthread_mutex_lock(&lock);
  pool_unref_locked(pool_slot(pool));
  pthread_mutex_unlock(&lock);
}

static void conv_add(void *buf, void *pool, int32_t off, int32_t w, int32_t h, int32_t stride) {
  pthread_mutex_lock(&lock);
  int p = pool_slot(pool);
  if (p >= 0) {
    for (int i = 0; i < SHM_MAX; i++) {
      if (!cbufs[i].buf) {
        cbufs[i].buf = buf;
        cbufs[i].pool = pool;
        cbufs[i].off = off;
        cbufs[i].w = w;
        cbufs[i].h = h;
        cbufs[i].stride = stride;
        pools[p].refs++;
        break;
      }
    }
  }
  pthread_mutex_unlock(&lock);
}

static void conv_del(void *buf) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < SHM_MAX; i++) {
    if (cbufs[i].buf == buf) {
      pool_unref_locked(pool_slot(cbufs[i].pool));
      memset(&cbufs[i], 0, sizeof cbufs[i]);
      break;
    }
  }
  pthread_mutex_unlock(&lock);
}

static void surf_attach(void *surf, void *buf) {
  int conv = 0;
  pthread_mutex_lock(&lock);
  if (buf) {
    for (int i = 0; i < SHM_MAX; i++)
      if (cbufs[i].buf == buf) { conv = 1; break; }
  }
  int slot = -1, free_i = -1;
  for (int i = 0; i < SURF_MAX; i++) {
    if (surf_buf[i].surf == surf) { slot = i; break; }
    if (!surf_buf[i].surf && free_i < 0) free_i = i;
  }
  if (slot < 0 && conv && free_i >= 0) {
    slot = free_i;
    surf_buf[slot].surf = surf;
  }
  if (slot >= 0)
    surf_buf[slot].buf = conv ? buf : NULL;
  pthread_mutex_unlock(&lock);
}

static void surf_forget(void *surf) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < SURF_MAX; i++)
    if (surf_buf[i].surf == surf) { surf_buf[i].surf = surf_buf[i].buf = NULL; break; }
  pthread_mutex_unlock(&lock);
}

static void commit_fill(void *surf) {
  void *addr = NULL;
  size_t psize = 0;
  int32_t off = 0, w = 0, h = 0, stride = 0;
  int p = -1;

  pthread_mutex_lock(&lock);
  void *buf = NULL;
  for (int i = 0; i < SURF_MAX; i++)
    if (surf_buf[i].surf == surf) { buf = surf_buf[i].buf; break; }
  if (buf) {
    for (int i = 0; i < SHM_MAX; i++) {
      if (cbufs[i].buf != buf)
        continue;
      p = pool_slot(cbufs[i].pool);
      if (p >= 0 && pools[p].addr) {
        addr = pools[p].addr;
        psize = pools[p].size;
        off = cbufs[i].off;
        w = cbufs[i].w;
        h = cbufs[i].h;
        stride = cbufs[i].stride;
        pools[p].refs++;
      } else {
        p = -1;
      }
      break;
    }
  }
  pthread_mutex_unlock(&lock);

  if (addr && w > 0 && h > 0 && stride >= w * 4 && off >= 0 &&
      (int64_t)off + (int64_t)(h - 1) * stride + (int64_t)w * 4 <= (int64_t)psize) {
    uint8_t *base = (uint8_t *)addr + off;
    for (int32_t y = 0; y < h; y++) {
      uint8_t *row = base + (int64_t)y * stride;
      for (int32_t x = 0; x < w; x++)
        row[x * 4 + 3] = 0xFF;
    }
  }

  if (p >= 0) {
    pthread_mutex_lock(&lock);
    pool_unref_locked(p);
    pthread_mutex_unlock(&lock);
  }
}

/* -- request interception -- */

/* wl_registry.bind of a global we advertised higher: send the real version on the wire, the client
 * proxy keeps the upgraded one. every way of sending a bind goes through here (see the
 * wl_proxy_marshal_* functions below) */
static void downgrade_bind(struct wl_proxy *proxy, uint32_t gname, const char *iname, uint32_t *v) {
  const char *cls;

  if (fake_idx(proxy) >= 0 || !(cls = real_class(proxy)) || strcmp(cls, "wl_registry"))
    return;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < nupgraded; i++) {
    if (upgraded[i].reg == proxy && upgraded[i].name == gname && *v > upgraded[i].real) {
      if (debug)
        fprintf(stderr, "wlshim: bind %s v%u -> v%u on the wire\n", iname, *v, upgraded[i].real);
      *v = upgraded[i].real;
    }
  }
  pthread_mutex_unlock(&lock);
}


void *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *iface, uint32_t version,
    uint32_t flags, ...) {
  uintptr_t a[NWORDS];
  va_list ap;
  va_start(ap, flags);
  for (int i = 0; i < NWORDS; i++)
    a[i] = va_arg(ap, uintptr_t);
  va_end(ap);

  resolve();

  /* fake feedback object: the only request is destroy, swallow it */
  if (fake_idx(proxy) >= 0) {
    if (flags & MARSHAL_FLAG_DESTROY)
      fake_free(proxy);
    return NULL;
  }

  const char *cls = real_class(proxy);
  int is_surface = cls && !strcmp(cls, "wl_surface");

  /* cursor surfaces: remember them, and don't pace their (cheap) commits */
  int cursor_surf = 0;
  if (cursor_frame) {
    if (cls && opcode == POINTER_SET_CURSOR && !strcmp(cls, "wl_pointer"))
      note_cursor_surface((void *)a[1]);
    if (is_surface) {
      cursor_surf = is_cursor_surface(proxy);
      if (opcode == SURFACE_DESTROY)
        forget_cursor_surface(proxy);
    }
  }

  if (cap_ns && is_surface && !cursor_surf &&
      (opcode == SURFACE_DESTROY || opcode == SURFACE_ATTACH ||
       opcode == SURFACE_COMMIT))
    pace(proxy, opcode, a[0]);

  /* damage_buffer is v4 only: damage the whole surface instead */
  if (is_surface && opcode == SURFACE_DAMAGE_BUFFER) {
    static int once;
    if (debug && !once++)
      fprintf(stderr, "wlshim: damage_buffer -> damage (whole surface)\n");
    return real_marshal(proxy, SURFACE_DAMAGE, NULL, version, flags, (int32_t)0,
        (int32_t)0, (int32_t)INT32_MAX, (int32_t)INT32_MAX);
  }

  /* dmabuf feedback requests don't exist on Exo: hand back a process-local
   * object, send nothing and consume no object ID */
  if (cls && !strcmp(cls, "zwp_linux_dmabuf_v1") &&
      (opcode == DMABUF_GET_DEFAULT_FEEDBACK ||
       opcode == DMABUF_GET_SURFACE_FEEDBACK))
    return fake_new();

  int shm_conv = 0, pool_new = 0;
  if (shm_argb && cls) {
    if (!strcmp(cls, "wl_shm") && opcode == SHM_CREATE_POOL) {
      pool_new = 1;
    } else if (!strcmp(cls, "wl_shm_pool")) {
      if (opcode == SHM_POOL_CREATE_BUFFER && (uint32_t)a[5] == 1) {
        a[5] = 0;
        shm_conv = 1;
      } else if (opcode == SHM_POOL_RESIZE) {
        pool_resize(proxy, (size_t)a[1]);
      } else if (opcode == SHM_POOL_DESTROY) {
        pool_destroy(proxy);
      }
    } else if (!strcmp(cls, "wl_buffer") && opcode == BUFFER_DESTROY) {
      conv_del(proxy);
    } else if (is_surface) {
      if (opcode == SURFACE_ATTACH)
        surf_attach(proxy, (void *)a[0]);
      else if (opcode == SURFACE_COMMIT)
        commit_fill(proxy);
      else if (opcode == SURFACE_DESTROY)
        surf_forget(proxy);
    }
  }

  if (opcode == REGISTRY_BIND) {
    uint32_t v = (uint32_t)a[2];
    downgrade_bind(proxy, (uint32_t)a[0], (const char *)a[1], &v);
    a[2] = v;
  }

  void *ret = real_marshal(proxy, opcode, iface, version, flags, a[0], a[1],
      a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);

  if (pool_new && ret)
    pool_map(ret, (int)a[1], (size_t)a[2]);
  if (shm_conv && ret)
    conv_add(ret, proxy, (int32_t)a[1], (int32_t)a[2], (int32_t)a[3], (int32_t)a[4]);

  /* the frame callback of a cursor surface is completed in add_listener */
  if (cursor_surf && ret && opcode == SURFACE_FRAME)
    note_cursor_cb(ret);

  /* remember which wl_output each xdg_output describes (args: new_id, output) */
  if (logical_mode && ret && cls && opcode == XDG_OUTPUT_MANAGER_GET_XDG_OUTPUT &&
      !strcmp(cls, "zxdg_output_manager_v1")) {
    pthread_mutex_lock(&lock);
    if (nxdg_pairs < MAX_TRACKED) {
      xdg_pairs[nxdg_pairs].xdg = (struct wl_proxy *)ret;
      xdg_pairs[nxdg_pairs].output = (struct wl_proxy *)a[1];
      nxdg_pairs++;
    }
    pthread_mutex_unlock(&lock);
  }
  return ret;
}

/* clients built against other libwayland-client headers send registry binds through
 * wl_proxy_marshal_array_flags or wl_proxy_marshal_constructor_versioned instead of
 * wl_proxy_marshal_flags (Qt does); they get the same downgrade. */
union wl_arg {
  int32_t i;
  uint32_t u;
  const char *s;
  void *p;
};

void *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *iface, uint32_t version, uint32_t flags,
    union wl_arg *args) {
  typedef void *(*fn)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, uint32_t, union wl_arg *);
  static fn real;

  resolve();
  if (!real)
    real = (fn)find_real("wl_proxy_marshal_array_flags");
  if (!real)
    abort();
  if (args && opcode == REGISTRY_BIND)
    downgrade_bind(proxy, args[0].u, args[1].s, &args[2].u);
  if (damage_buffer_call(proxy, opcode)) {   /* array form of the v4 damage_buffer */
    union wl_arg d[4] = {{.i = 0}, {.i = 0}, {.i = INT32_MAX}, {.i = INT32_MAX}};
    return real(proxy, SURFACE_DAMAGE, NULL, version, flags, d);
  }
  return real(proxy, opcode, iface, version, flags, args);
}

void *wl_proxy_marshal_constructor_versioned(struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *iface, uint32_t version, ...) {
  typedef void *(*fn)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, ...);
  static fn real;
  uintptr_t a[NWORDS];
  va_list ap;

  va_start(ap, version);
  for (int i = 0; i < NWORDS; i++)
    a[i] = va_arg(ap, uintptr_t);
  va_end(ap);

  resolve();
  if (!real)
    real = (fn)find_real("wl_proxy_marshal_constructor_versioned");
  if (!real)
    abort();
  if (opcode == REGISTRY_BIND) {
    uint32_t v = (uint32_t)a[2];
    downgrade_bind(proxy, (uint32_t)a[0], (const char *)a[1], &v);
    a[2] = v;
  }
  return real(proxy, opcode, iface, version, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7],
      a[8], a[9], a[10], a[11]);
}

static int damage_buffer_call(struct wl_proxy *proxy, uint32_t opcode) {
  const char *cls;
  if (opcode != SURFACE_DAMAGE_BUFFER || !(cls = real_class(proxy)) ||
      strcmp(cls, "wl_surface"))
    return 0;
  static int once;
  if (debug && !once++)
    fprintf(stderr, "wlshim: damage_buffer -> damage\n");
  return 1;
}

void wl_proxy_marshal(struct wl_proxy *proxy, uint32_t opcode, ...) {
  static void (*real)(struct wl_proxy *, uint32_t, ...);
  uintptr_t a[NWORDS];
  va_list ap;
  va_start(ap, opcode);
  for (int i = 0; i < NWORDS; i++)
    a[i] = va_arg(ap, uintptr_t);
  va_end(ap);
  resolve();
  if (!real)
    real = (void (*)(struct wl_proxy *, uint32_t, ...))find_real("wl_proxy_marshal");
  if (damage_buffer_call(proxy, opcode)) {
    real(proxy, SURFACE_DAMAGE, (int32_t)0, (int32_t)0, (int32_t)INT32_MAX, (int32_t)INT32_MAX);
    return;
  }
  real(proxy, opcode, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}

void wl_proxy_marshal_array(struct wl_proxy *proxy, uint32_t opcode, union wl_arg *args) {
  static void (*real)(struct wl_proxy *, uint32_t, union wl_arg *);
  resolve();
  if (!real)
    real = (void (*)(struct wl_proxy *, uint32_t, union wl_arg *))find_real("wl_proxy_marshal_array");
  if (damage_buffer_call(proxy, opcode)) {
    union wl_arg d[4] = {{.i = 0}, {.i = 0}, {.i = INT32_MAX}, {.i = INT32_MAX}};
    real(proxy, SURFACE_DAMAGE, d);
    return;
  }
  real(proxy, opcode, args);
}

/* -- CRAS: keep its connection out of child processes (WLSHIM_CRAS_CLOEXEC) -- */
int connect(int fd, const struct sockaddr *addr, socklen_t len) {
  static int (*real)(int, const struct sockaddr *, socklen_t);
  if (!real)
    real = dlsym(RTLD_NEXT, "connect");
  if (!real)
    return -1;
  int r = real(fd, addr, len);
  if (r == 0 && cras_cloexec && addr && addr->sa_family == AF_UNIX &&
      len > offsetof(struct sockaddr_un, sun_path)) {
    char path[108];
    size_t n = len - offsetof(struct sockaddr_un, sun_path);
    if (n > sizeof path - 1)
      n = sizeof path - 1;
    memcpy(path, ((const struct sockaddr_un *)addr)->sun_path, n);
    path[n] = 0;
    if (path[0] && strstr(path, "cras")) {
      int fl = fcntl(fd, F_GETFD);
      if (fl >= 0 && !(fl & FD_CLOEXEC))
        fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
      if (debug)
        fprintf(stderr, "wlshim: connection to %s set close-on-exec (fd %d)\n", path, fd);
    }
  }
  return r;
}

