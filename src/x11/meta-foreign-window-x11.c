/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/*
 * MetaForeignWindow — EWMH-backed proxy for a window owned by another WM.
 *
 * Why: in --foreign-wm mode (PoC-1 of doc/marco-compositor-scoping.md) muffin
 * does not manage windows; marco does. Everything here is read from EWMH/ICCCM
 * properties on the client window and every action is an EWMH/ICCCM client
 * message - the same traffic a pager or a panel uses. No X state is changed
 * behind marco's back.
 */

#include "config.h"

#include <string.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include "core/display-private.h"
#include "meta/display.h"
#include "meta/meta-foreign-window.h"
#include "meta/meta-enum-types.h"
#include "meta/meta-x11-errors.h"
#include "meta/util.h"
#include "x11/meta-x11-display-private.h"
#include "x11/xprops.h"

enum
{
  PROP_0,
  PROP_XWINDOW,
  PROP_TITLE,
  PROP_WM_CLASS,
  PROP_PID,
  PROP_WINDOW_TYPE,
  PROP_SKIP_TASKBAR,
  PROP_DESKTOP,
  PROP_ON_ALL_WORKSPACES,
  PROP_MINIMIZED,
  PROP_MAXIMIZED,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

struct _MetaForeignWindow
{
  GObject parent_instance;

  guint32 xwindow;

  gchar *title;
  gchar *wm_class;
  int pid;
  MetaWindowType window_type;
  gboolean skip_taskbar;
  int desktop; /* -1 means on all workspaces */
  gboolean minimized;
  gboolean maximized;
};

G_DEFINE_TYPE (MetaForeignWindow, meta_foreign_window, G_TYPE_OBJECT)

static MetaX11Display *
foreign_x11_display (void)
{
  MetaDisplay *display = meta_get_display ();

  if (display == NULL)
    return NULL;

  return display->x11_display;
}

static gchar *
read_text_property (Display *xdisplay,
                    Window   xwindow,
                    Atom     atom,
                    Atom     required_type)
{
  Atom actual_type = None;
  int actual_format = 0;
  unsigned long n_items = 0;
  unsigned long bytes_after = 0;
  unsigned char *data = NULL;
  gchar *result = NULL;

  if (XGetWindowProperty (xdisplay, xwindow, atom, 0, 65536, False,
                          required_type, &actual_type, &actual_format,
                          &n_items, &bytes_after, &data) == Success &&
      data != NULL)
    {
      if (actual_format == 8)
        result = g_strndup ((const gchar *) data, n_items);
      XFree (data);
    }

  return result;
}

static Atom *
read_atom_list (Display *xdisplay,
                Window   xwindow,
                Atom     atom,
                int     *n_atoms)
{
  Atom actual_type = None;
  int actual_format = 0;
  unsigned long n_items = 0;
  unsigned long bytes_after = 0;
  unsigned char *data = NULL;
  Atom *result = NULL;

  *n_atoms = 0;

  if (XGetWindowProperty (xdisplay, xwindow, atom, 0, 1024, False, XA_ATOM,
                          &actual_type, &actual_format, &n_items, &bytes_after,
                          &data) == Success && data != NULL)
    {
      if (actual_format == 32)
        {
          /* why: Xlib returns format-32 properties as an array of long (64 bit
           * here), not Atom (32 bit) - copy them down item by item. */
          unsigned long *longs = (unsigned long *) data;
          unsigned long i;

          result = g_new (Atom, n_items);
          for (i = 0; i < n_items; i++)
            result[i] = (Atom) longs[i];
          *n_atoms = (int) n_items;
        }
      XFree (data);
    }

  return result;
}

static gchar *
read_wm_class (Display *xdisplay,
               Window   xwindow)
{
  XClassHint hint;
  gchar *result = NULL;

  if (XGetClassHint (xdisplay, xwindow, &hint))
    {
      result = g_strdup (hint.res_class ? hint.res_class :
                         (hint.res_name ? hint.res_name : ""));

      if (hint.res_name)
        XFree (hint.res_name);
      if (hint.res_class)
        XFree (hint.res_class);
    }

  return result;
}

static gboolean
window_type_skips_taskbar (MetaWindowType type)
{
  switch (type)
    {
    case META_WINDOW_DESKTOP:
    case META_WINDOW_DOCK:
    case META_WINDOW_TOOLBAR:
    case META_WINDOW_MENU:
    case META_WINDOW_UTILITY:
    case META_WINDOW_SPLASHSCREEN:
    case META_WINDOW_DROPDOWN_MENU:
    case META_WINDOW_POPUP_MENU:
    case META_WINDOW_TOOLTIP:
    case META_WINDOW_NOTIFICATION:
    case META_WINDOW_COMBO:
    case META_WINDOW_DND:
      return TRUE;
    default:
      return FALSE;
    }
}

static void
foreign_read (MetaForeignWindow *self,
              gchar            **title,
              gchar            **wm_class,
              int               *pid,
              MetaWindowType    *window_type,
              gboolean          *skip_taskbar,
              int               *desktop,
              gboolean          *minimized,
              gboolean          *maximized)
{
  MetaX11Display *x11_display = foreign_x11_display ();
  Display *xdisplay;
  Atom *atoms = NULL;
  int n_atoms = 0;
  int i;
  guint32 cardinal = 0;
  MetaWindowType type = META_WINDOW_NORMAL;
  gboolean skip = FALSE;
  gboolean min = FALSE;
  gboolean max = FALSE;
  int desk = -1;

  *title = NULL;
  *wm_class = NULL;
  *pid = 0;
  *window_type = META_WINDOW_NORMAL;
  *skip_taskbar = FALSE;
  *desktop = -1;
  *minimized = FALSE;
  *maximized = FALSE;

  if (x11_display == NULL)
    return;

  xdisplay = meta_x11_display_get_xdisplay (x11_display);

  *title = read_text_property (xdisplay, self->xwindow,
                               x11_display->atom__NET_WM_NAME,
                               x11_display->atom_UTF8_STRING);
  if (*title == NULL)
    *title = read_text_property (xdisplay, self->xwindow,
                                 XA_WM_NAME, XA_STRING);

  *wm_class = read_wm_class (xdisplay, self->xwindow);

  if (meta_prop_get_cardinal (x11_display, self->xwindow,
                              x11_display->atom__NET_WM_PID, &cardinal))
    *pid = (int) cardinal;

  /* _NET_WM_WINDOW_TYPE: first known atom wins, per EWMH */
  atoms = read_atom_list (xdisplay, self->xwindow,
                          x11_display->atom__NET_WM_WINDOW_TYPE, &n_atoms);
  for (i = 0; i < n_atoms; i++)
    {
      MetaWindowType mapped = META_WINDOW_NORMAL;
      gboolean known = TRUE;

      if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_DESKTOP)
        mapped = META_WINDOW_DESKTOP;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_DOCK)
        mapped = META_WINDOW_DOCK;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_TOOLBAR)
        mapped = META_WINDOW_TOOLBAR;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_MENU)
        mapped = META_WINDOW_MENU;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_UTILITY)
        mapped = META_WINDOW_UTILITY;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_SPLASH)
        mapped = META_WINDOW_SPLASHSCREEN;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_DIALOG)
        mapped = META_WINDOW_DIALOG;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_DROPDOWN_MENU)
        mapped = META_WINDOW_DROPDOWN_MENU;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_POPUP_MENU)
        mapped = META_WINDOW_POPUP_MENU;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_TOOLTIP)
        mapped = META_WINDOW_TOOLTIP;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_NOTIFICATION)
        mapped = META_WINDOW_NOTIFICATION;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_COMBO)
        mapped = META_WINDOW_COMBO;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_DND)
        mapped = META_WINDOW_DND;
      else if (atoms[i] == x11_display->atom__NET_WM_WINDOW_TYPE_NORMAL)
        mapped = META_WINDOW_NORMAL;
      else
        known = FALSE;

      if (known)
        {
          type = mapped;
          break;
        }
    }
  g_free (atoms);

  /* _NET_WM_STATE */
  atoms = read_atom_list (xdisplay, self->xwindow,
                          x11_display->atom__NET_WM_STATE, &n_atoms);
  for (i = 0; i < n_atoms; i++)
    {
      if (atoms[i] == x11_display->atom__NET_WM_STATE_HIDDEN ||
          atoms[i] == x11_display->atom__NET_WM_STATE_SHADED)
        min = TRUE;
      else if (atoms[i] == x11_display->atom__NET_WM_STATE_MAXIMIZED_VERT ||
               atoms[i] == x11_display->atom__NET_WM_STATE_MAXIMIZED_HORZ)
        max = TRUE;
      else if (atoms[i] == x11_display->atom__NET_WM_STATE_SKIP_TASKBAR)
        skip = TRUE;
    }
  g_free (atoms);

  if (meta_prop_get_cardinal (x11_display, self->xwindow,
                              x11_display->atom__NET_WM_DESKTOP, &cardinal))
    desk = (cardinal == 0xFFFFFFFF) ? -1 : (int) cardinal;

  *window_type = type;
  *skip_taskbar = skip || window_type_skips_taskbar (type);
  *desktop = desk;
  *minimized = min;
  *maximized = max;
}

static void
meta_foreign_window_init (MetaForeignWindow *self)
{
  self->desktop = -1;
  self->window_type = META_WINDOW_NORMAL;
}

static void
meta_foreign_window_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  MetaForeignWindow *self = META_FOREIGN_WINDOW (object);

  switch (prop_id)
    {
    case PROP_XWINDOW:
      self->xwindow = g_value_get_uint (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_foreign_window_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  MetaForeignWindow *self = META_FOREIGN_WINDOW (object);

  switch (prop_id)
    {
    case PROP_XWINDOW:
      g_value_set_uint (value, self->xwindow);
      break;
    case PROP_TITLE:
      g_value_set_string (value, self->title);
      break;
    case PROP_WM_CLASS:
      g_value_set_string (value, self->wm_class);
      break;
    case PROP_PID:
      g_value_set_int (value, self->pid);
      break;
    case PROP_WINDOW_TYPE:
      g_value_set_enum (value, self->window_type);
      break;
    case PROP_SKIP_TASKBAR:
      g_value_set_boolean (value, self->skip_taskbar);
      break;
    case PROP_DESKTOP:
      g_value_set_int (value, self->desktop);
      break;
    case PROP_ON_ALL_WORKSPACES:
      g_value_set_boolean (value, self->desktop < 0);
      break;
    case PROP_MINIMIZED:
      g_value_set_boolean (value, self->minimized);
      break;
    case PROP_MAXIMIZED:
      g_value_set_boolean (value, self->maximized);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_foreign_window_finalize (GObject *object)
{
  MetaForeignWindow *self = META_FOREIGN_WINDOW (object);

  g_clear_pointer (&self->title, g_free);
  g_clear_pointer (&self->wm_class, g_free);

  G_OBJECT_CLASS (meta_foreign_window_parent_class)->finalize (object);
}

static void
meta_foreign_window_class_init (MetaForeignWindowClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = meta_foreign_window_set_property;
  object_class->get_property = meta_foreign_window_get_property;
  object_class->finalize = meta_foreign_window_finalize;

  props[PROP_XWINDOW] =
    g_param_spec_uint ("xwindow", "XWindow", "X window ID",
                       0, G_MAXUINT32, 0,
                       G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY |
                       G_PARAM_STATIC_STRINGS);
  props[PROP_TITLE] =
    g_param_spec_string ("title", "Title", "Window title",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_WM_CLASS] =
    g_param_spec_string ("wm-class", "WM class", "WM_CLASS class part",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_PID] =
    g_param_spec_int ("pid", "PID", "_NET_WM_PID",
                      G_MININT, G_MAXINT, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_WINDOW_TYPE] =
    g_param_spec_enum ("window-type", "Window type", "Mapped EWMH window type",
                       META_TYPE_WINDOW_TYPE, META_WINDOW_NORMAL,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_SKIP_TASKBAR] =
    g_param_spec_boolean ("skip-taskbar", "Skip taskbar", "Skip taskbar",
                          FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_DESKTOP] =
    g_param_spec_int ("desktop", "Desktop", "_NET_WM_DESKTOP (-1 = all)",
                      G_MININT, G_MAXINT, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_ON_ALL_WORKSPACES] =
    g_param_spec_boolean ("on-all-workspaces", "On all workspaces",
                          "Sticky window", FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_MINIMIZED] =
    g_param_spec_boolean ("minimized", "Minimized", "Iconified / shaded",
                          FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_MAXIMIZED] =
    g_param_spec_boolean ("maximized", "Maximized", "Maximized",
                          FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, N_PROPS, props);
}

MetaForeignWindow *
meta_foreign_window_new (guint32 xwindow)
{
  MetaForeignWindow *self;
  MetaX11Display *x11_display;

  self = g_object_new (META_TYPE_FOREIGN_WINDOW, "xwindow", xwindow, NULL);

  meta_foreign_window_refresh (self);

  x11_display = foreign_x11_display ();
  if (x11_display != NULL)
    {
      Display *xdisplay = meta_x11_display_get_xdisplay (x11_display);

      /* why: so PropertyNotify/DestroyNotify on this one window reach the
       * foreign-wm event handler (events.c) and refresh the proxy. This
       * selects events only for our own connection - marco is unaffected. */
      meta_x11_error_trap_push (x11_display);
      XSelectInput (xdisplay, xwindow, PropertyChangeMask | StructureNotifyMask);
      meta_x11_error_trap_pop (x11_display);
    }

  return self;
}

void
meta_foreign_window_refresh (MetaForeignWindow *self)
{
  gchar *title, *wm_class;
  int pid, desktop;
  MetaWindowType window_type;
  gboolean skip_taskbar, minimized, maximized;

  foreign_read (self, &title, &wm_class, &pid, &window_type,
                &skip_taskbar, &desktop, &minimized, &maximized);

  if (g_strcmp0 (self->title, title) != 0)
    {
      g_free (self->title);
      self->title = title;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_TITLE]);
    }
  else
    g_free (title);

  if (g_strcmp0 (self->wm_class, wm_class) != 0)
    {
      g_free (self->wm_class);
      self->wm_class = wm_class;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_WM_CLASS]);
    }
  else
    g_free (wm_class);

  if (self->pid != pid)
    {
      self->pid = pid;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_PID]);
    }

  if (self->window_type != window_type)
    {
      self->window_type = window_type;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_WINDOW_TYPE]);
    }

  if (self->skip_taskbar != skip_taskbar)
    {
      self->skip_taskbar = skip_taskbar;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_SKIP_TASKBAR]);
    }

  if (self->desktop != desktop)
    {
      self->desktop = desktop;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DESKTOP]);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ON_ALL_WORKSPACES]);
    }

  if (self->minimized != minimized)
    {
      self->minimized = minimized;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_MINIMIZED]);
    }

  if (self->maximized != maximized)
    {
      self->maximized = maximized;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_MAXIMIZED]);
    }
}

guint32
meta_foreign_window_get_xwindow (MetaForeignWindow *self)
{
  return self->xwindow;
}

const char *
meta_foreign_window_get_title (MetaForeignWindow *self)
{
  return self->title;
}

const char *
meta_foreign_window_get_wm_class (MetaForeignWindow *self)
{
  return self->wm_class;
}

int
meta_foreign_window_get_pid (MetaForeignWindow *self)
{
  return self->pid;
}

MetaWindowType
meta_foreign_window_get_window_type (MetaForeignWindow *self)
{
  return self->window_type;
}

gboolean
meta_foreign_window_is_skip_taskbar (MetaForeignWindow *self)
{
  return self->skip_taskbar;
}

int
meta_foreign_window_get_desktop (MetaForeignWindow *self)
{
  return self->desktop;
}

gboolean
meta_foreign_window_is_on_all_workspaces (MetaForeignWindow *self)
{
  return self->desktop < 0;
}

gboolean
meta_foreign_window_is_minimized (MetaForeignWindow *self)
{
  return self->minimized;
}

gboolean
meta_foreign_window_is_maximized (MetaForeignWindow *self)
{
  return self->maximized;
}

void
meta_foreign_window_get_frame_rect (MetaForeignWindow *self,
                                    MetaRectangle     *rect)
{
  MetaX11Display *x11_display = foreign_x11_display ();
  Display *xdisplay;
  XWindowAttributes attrs;
  int x = 0, y = 0;
  Window child;

  memset (rect, 0, sizeof (*rect));

  if (x11_display == NULL)
    return;

  xdisplay = meta_x11_display_get_xdisplay (x11_display);

  /* why: marco reparents the client into a frame, so the client's own x/y are
   * frame-relative; translate to root for a screen rect. */
  if (!XGetWindowAttributes (xdisplay, self->xwindow, &attrs))
    return;

  if (!XTranslateCoordinates (xdisplay, self->xwindow,
                              meta_x11_display_get_xroot (x11_display),
                              0, 0, &x, &y, &child))
    return;

  rect->x = x;
  rect->y = y;
  rect->width = attrs.width;
  rect->height = attrs.height;
}

static void
foreign_send_message (MetaForeignWindow *self,
                      Atom               message_type,
                      long               d0,
                      long               d1)
{
  MetaX11Display *x11_display = foreign_x11_display ();
  Display *xdisplay;
  XEvent event;

  if (x11_display == NULL)
    return;

  xdisplay = meta_x11_display_get_xdisplay (x11_display);

  memset (&event, 0, sizeof (event));
  event.xclient.type = ClientMessage;
  event.xclient.window = self->xwindow;
  event.xclient.message_type = message_type;
  event.xclient.format = 32;
  event.xclient.data.l[0] = d0;
  event.xclient.data.l[1] = d1;

  /* why: EWMH root messages go to the root window with SubstructureRedirect |
   * SubstructureNotify - that is how a pager asks the WM for something. */
  XSendEvent (xdisplay,
              meta_x11_display_get_xroot (x11_display),
              False,
              SubstructureRedirectMask | SubstructureNotifyMask,
              &event);
  XFlush (xdisplay);
}

void
meta_foreign_window_activate (MetaForeignWindow *self,
                              guint32            timestamp)
{
  MetaX11Display *x11_display = foreign_x11_display ();

  if (x11_display == NULL)
    return;

  /* why: always a fresh server timestamp - the shell hands us a cached
   * client-side time, and metacity/marco ignore _NET_ACTIVE_WINDOW requests
   * older than their last user interaction. */
  (void) timestamp;
  timestamp = meta_x11_display_get_current_time_roundtrip (x11_display);

  /* why this order: metacity (marco) reads data.l[0] as the source indication
   * and data.l[1] as the timestamp - the reverse of the EWMH text, and the
   * same order xdotool windowactivate uses. Send what marco reads. */
  foreign_send_message (self, x11_display->atom__NET_ACTIVE_WINDOW,
                        2 /* pager */, (long) timestamp);
}

void
meta_foreign_window_minimize (MetaForeignWindow *self)
{
  MetaX11Display *x11_display = foreign_x11_display ();

  if (x11_display == NULL)
    return;

  /* why XIconifyWindow and not an EWMH message: EWMH has no minimize request;
   * ICCCM WM_CHANGE_STATE(IconicState) is what everyone (metacity included)
   * implements. Marco is an EWMH WM but the message is the same. */
  XIconifyWindow (meta_x11_display_get_xdisplay (x11_display),
                  self->xwindow,
                  DefaultScreen (meta_x11_display_get_xdisplay (x11_display)));
  XFlush (meta_x11_display_get_xdisplay (x11_display));
}

void
meta_foreign_window_unminimize (MetaForeignWindow *self)
{
  MetaX11Display *x11_display = foreign_x11_display ();

  if (x11_display == NULL)
    return;

  /* why: ICCCM says mapping an iconified window asks the WM to deiconify. */
  XMapWindow (meta_x11_display_get_xdisplay (x11_display), self->xwindow);
  XFlush (meta_x11_display_get_xdisplay (x11_display));
}

void
meta_foreign_window_close (MetaForeignWindow *self)
{
  MetaX11Display *x11_display = foreign_x11_display ();

  if (x11_display == NULL)
    return;

  /* why: marco reads l[0] = timestamp (0 makes it warn and use its own
   * clock); l[1] = source indication 2 (pager) */
  foreign_send_message (self, x11_display->atom__NET_CLOSE_WINDOW,
                        (long) meta_x11_display_get_current_time_roundtrip (x11_display),
                        2);
}
