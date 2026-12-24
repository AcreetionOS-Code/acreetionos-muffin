/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/* MetaForeignWindow — EWMH-backed proxy for a window owned by another WM.
 *
 * Why: in --foreign-wm mode (PoC-1 of doc/marco-compositor-scoping.md) muffin
 * does not manage any windows - marco does. The shell still needs to list,
 * read and act on the windows on screen. This object is the read/act side of
 * that: one MetaForeignWindow per _NET_CLIENT_LIST entry, filled from EWMH
 * properties and acting through EWMH client messages. It is not a MetaWindow;
 * Cinnamon's JS wraps it in a Meta.Window-shaped facade (see
 * js/ui/foreignWindowManager.js).
 */

#ifndef META_FOREIGN_WINDOW_H
#define META_FOREIGN_WINDOW_H

#include <glib-object.h>

#include "meta/boxes.h"
#include "meta/common.h"
#include "meta/types.h"
#include "meta/window.h"

G_BEGIN_DECLS

#define META_TYPE_FOREIGN_WINDOW (meta_foreign_window_get_type ())

META_EXPORT
G_DECLARE_FINAL_TYPE (MetaForeignWindow, meta_foreign_window,
                      META, FOREIGN_WINDOW, GObject)

META_EXPORT
MetaForeignWindow *meta_foreign_window_new           (guint32            xwindow);

META_EXPORT
guint32            meta_foreign_window_get_xwindow   (MetaForeignWindow *self);

META_EXPORT
const char        *meta_foreign_window_get_title     (MetaForeignWindow *self);

META_EXPORT
const char        *meta_foreign_window_get_wm_class  (MetaForeignWindow *self);

META_EXPORT
int                meta_foreign_window_get_pid       (MetaForeignWindow *self);

META_EXPORT
MetaWindowType     meta_foreign_window_get_window_type (MetaForeignWindow *self);

META_EXPORT
gboolean           meta_foreign_window_is_skip_taskbar (MetaForeignWindow *self);

META_EXPORT
int                meta_foreign_window_get_desktop   (MetaForeignWindow *self);

META_EXPORT
gboolean           meta_foreign_window_is_on_all_workspaces (MetaForeignWindow *self);

META_EXPORT
gboolean           meta_foreign_window_is_minimized  (MetaForeignWindow *self);

META_EXPORT
gboolean           meta_foreign_window_is_maximized  (MetaForeignWindow *self);

META_EXPORT
void               meta_foreign_window_get_frame_rect (MetaForeignWindow *self,
                                                        MetaRectangle     *rect);

META_EXPORT
void               meta_foreign_window_activate      (MetaForeignWindow *self,
                                                      guint32            timestamp);

META_EXPORT
void               meta_foreign_window_minimize      (MetaForeignWindow *self);

META_EXPORT
void               meta_foreign_window_unminimize    (MetaForeignWindow *self);

META_EXPORT
void               meta_foreign_window_close         (MetaForeignWindow *self);

META_EXPORT
void               meta_foreign_window_refresh       (MetaForeignWindow *self);

G_END_DECLS

#endif /* META_FOREIGN_WINDOW_H */
