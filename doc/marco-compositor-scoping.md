# marco as Cinnamon's compositor — scoping and cost

Status: scoping only. No behaviour changes in this branch.

The question: can Cinnamon run with MATE's marco as the window manager and
compositor instead of Muffin? The answer is not "flip a setting", and this
document exists so nobody has to guess which parts cost what.

Everything below was measured against linuxmint/muffin and linuxmint/cinnamon
`master` (muffin 6.8.x / cinnamon 6.8.x, 2026-12). Line numbers are from that
tree.

## What was tested first

On a scratch X display (`Xvfb :2`), with the currently packaged muffin 6.8.9:

1. `marco -c` → `_NET_SUPPORTING_WM_CHECK = "Metacity (Marco)"`, compositing on.
2. `cinnamon --replace` → within seconds: `marco DEAD`,
   `_NET_SUPPORTING_WM_CHECK = "Mutter (Muffin)"`, Cinnamon alive.

Cinnamon does not "use" a compositor, it *is* the compositor. `cinnamon
--replace` talks the existing WM out of the selection and takes the WM slot —
macro simply loses the race by design.

There is also no key to turn it off:

- `cinnamon --help` has `--x11`, `--wayland`, `--nested`, `--no-x11`,
  `--display-server` — no compositor flag.
- `org.cinnamon.muffin` has no compositor toggle (only focus/tile/animation
  prefs).

## How the two halves are glued together today

`/usr/bin/cinnamon` links `libmuffin.so.0`, `libmuffin-clutter-0.so.0`,
`libst.so`, `libcjs.so.0`. The JS shell (panels, applets, desklets, expo, the
window switcher) runs **inside the Muffin process**. There is no IPC boundary
between "the shell" and "the window manager"; they are the same process and the
same `MetaDisplay`.

Where the WM/compositor role is claimed, in tree:

| what | file:line |
|---|---|
| `_NET_SUPPORTING_WM_CHECK` / WM_S0 selection taken | `src/x11/meta-x11-display.c:675` (`take_manager_selection`), called at `:1374` |
| the existing-WM check that `--replace` bypasses | `src/x11/meta-x11-display.c:699` |
| `SubstructureRedirectMask` selected on root (this is what makes you the WM) | `src/x11/meta-x11-display.c:825` (`init_event_masks`) |
| compositing manager selection `_NET_WM_CM_Sx` | `src/x11/meta-x11-display.c:1903`, called from `src/core/display.c:752` |
| compositor creation, picked by backend | `src/core/display.c:625` (`create_compositor`), `:914` |
| compositor implementations | `src/compositor/compositor.c`, `meta-compositor-x11.c`, `meta-compositor-native.c`, `meta-compositor-server.c` |

Muffin is a Mutter fork; the window model, constraints, workspace model and
compositing are one machine. Cinnamon's JS reaches into it everywhere:

- 62,632 lines of JS in `js/` (138 files)
- 108 of those 138 files touch the Meta/window/workspace API
- 349 explicit `Meta.*` references in 45 files
  (top classes: `Meta.WindowType` 47, `Meta.MotionDirection` 41,
  `Meta.is_wayland_compositor` 31, `Meta.KeyBindingAction` 25,
  `Meta.TileMode` 16, `Meta.Rectangle` 16, `Meta.Barrier*` 24,
  `Meta.MaximizeFlags` 10, `Meta.GrabOp` 8, `Meta.WindowActor` 3 …)
- plus the instance API on the objects themselves, as string counts over
  `js/` (not an AST pass, so read them as order-of-magnitude):
  `.get_workspace(` 19, `.activate(` 29, `.minimize(` 5 / `.unminimize(` 1,
  `.get_monitor(` 13, `get_compositor_private` 22,
  `global.display.focus_window` + `get_focus_window` 30,
  `global.workspace_manager.*` 105.

Sizes of the C code being replaced or adapted (muffin, `find -name '*.c' -o -name '*.h' | wc -l`):

| subsystem | files | LOC |
|---|---:|---:|
| `src/backends` | 229 | 77,038 |
| `src/wayland` | 156 | 46,716 |
| `src/core` (WM: window, display, stack, constraints, workspace, keybindings) | 66 | 45,188 |
| `src/x11` (X11 WM: frames, properties, selection, events) | 40 | 20,798 |
| `src/compositor` (MetaCompositor, window actors, shadow, cullable) | 51 | 17,678 |
| `src/meta` (public headers / GI API) | 43 | 5,193 |
| `src/ui` | 6 | 4,236 |
| vendored `clutter/` + `cogl/` | 630 | 243,832 |

The shell's own rendering (St widgets, Cinnamon CSS, Clutter actors) comes from
`clutter/`, `cogl/` and cinnamon's `src/st` — that part we keep in any variant.
The cost lives in `src/core` + `src/x11` + `src/compositor` (≈ 84k LOC).

## The three cuts, and what each one costs

### A. Muffin as a shell-only Clutter overlay on top of marco (the only cut that keeps Cinnamon the desktop)

Muffin stops being a WM: it does not select `SubstructureRedirectMask`, does not
take WM_S0 or `_NET_WM_CM_Sx`, creates no `MetaWindow` from X events. Clutter
still runs, the stage becomes a full-screen ARGB overlay window above marco's
desktop, and Cinnamon's existing chrome input-region system
(`layout.js` `set_stage_input_region`) already solves pointer passthrough.
The JS shell gets a `MetaDisplay`/`MetaWindow`/`MetaWorkspaceManager`
**adapter** that talks EWMH to marco:

- focus: watch `_NET_ACTIVE_WINDOW` / `_NET_WM_NAME`, request activation with
  `_NET_ACTIVE_WINDOW` client messages, close via `_NET_CLOSE_WINDOW`, minimize
  via `WM_CHANGE_STATE`
- window list: `_NET_CLIENT_LIST` / `_NET_CLIENT_LIST_STACKING`, types from
  `_NET_WM_WINDOW_TYPE`, workspaces from `_NET_CURRENT_DESKTOP` /
  `_NET_NUMBER_OF_DESKTOPS` / `_NET_WORKAREA`
- geometry/monitors: already from the backend (mutter's monitor manager), keep

What breaks and has to be rebuilt against EWMH or dropped:

- **window actors** (`MetaWindowActor`, `get_compositor_private`): no Clutter
  textures for windows. Loses hover-peek thumbnails, expo/scale previews,
  alt-tab thumbnails, the "show window" animations, desktop cube
  (`get_compositor_private` has 22 call sites). Thumbnails could come back
  later via `XCompositeNameWindowPixmap` redirects (what docks and xfwm do),
  that is another subsystem, not part of a PoC.
- **tile/snap, edge resistance, constraints, placement** (`window.c` 9,863 LOC,
  `constraints.c` 1,950, `edge-resistance.c` 1,321, `place.c` 1,032): marco
  has its own simpler versions; Cinnamon's `push_tile`/gestures
  (`gestures/actions.js`, 44 Meta refs) go away or get sent through
  marco's keybindings (or get reimplemented as X moves — ugly).
- **workspaces model**: mutter's workspace manager is dynamic and coupled to
  windows; marco's is static `_NET_NUMBER_OF_DESKTOPS`. The workspace switcher
  and expo thumbnails read the mutter model.
- **keybinding ownership**: Muffin owns the keymap (`keybindings.c` 5,111 LOC).
  Under marco, marco grabs the keys; Cinnamon's keybindings (Super+…, Cinnamon
  settings) have to be re-registered and unlocked from WM actions.
- **window decorations**: Muffin draws X11 frames itself
  (`src/x11/window-x11.c`, `window-props.c`); under marco, marco draws them
  (GTK theme). Window-mapping animations and the applet-driven window menus
  (`windowMenu.js`) all assume muffin.

Rough cost for cut A (one dev, knows the code):

| milestone | what it proves | estimate |
|---|---|---:|
| **PoC-0** "panel-only shell over marco" | stage overlay + panel/applets render and accept clicks while marco owns the WM; no window model at all; `--foreign-wm` flag; skip the 4 anchors in the table above | **2–4 dev weeks** |
| **PoC-1** EWMH window adapter | `Meta.Window` facade (title, wm_class, type, workspaces, activate, minimize, close, skip-taskbar, stable id), `_NET_ACTIVE_WINDOW` watch; window-list / grouped-window-list / app switcher / workspace switcher work against marco | **4–8 dev weeks** |
| **PoC-2** feature bring-back | tile/snap via X moves or marco, thumbnail previews via XComposite, keybinding bridge, expo/scale rewritten on top of the adapter | **8–16 dev weeks**, and this is where it stops being a fun project |

And after all that: it is a **fork that has to be rebased on every Linux Mint
release** (muffin 6.8 → 6.9 → …), because we are changing code Mint rewrites
every cycle, and Cinnamon's JS is written against Mint's Muffin API, not
against a stable interface.

### B. Port marco's (Metacity's) compositor inside Muffin

Metacity/marco's compositor draws with GDK/XRender into the composite overlay
window; Muffin's `MetaCompositor` paints window textures as Clutter actors on
the Cogl stage. They are not implementations of the same interface — marco's
compositor is not a module you can register into Muffin. "Putting marco's
compositor in muffin" means porting a second compositor into the Clutter
scene, i.e. replacing `src/compositor/*` (17,678 LOC) and the parts of
`clutter/` it leans on, while keeping the window model. Bigger than A for less
benefit: the shell still needs the Muffin window model, so A's adapter work is
not avoided.

### C. Drop the Cinnamon fork idea: marco + MATE shell (mate-panel) with the AcreetionOS theme

What MATE already is, with zero fork maintenance: marco as WM+compositor,
mate-panel as top bar (GTK3 CSS theme instead of Cinnamon CSS), the same
emerald/neon-purple palette. Loses Cinnamon's applets/desklets as-is (MATE has
its own), and is a separate desktop session, not "Cinnamon".

## Recommendation

Do **A, gated on PoC-0**. PoC-0 is 2–4 weeks and answers the only question that
matters before anything else: does Cinnamon's shell start and take input as a
Clutter overlay over a foreign WM? If PoC-0 does not produce a working panel on
top of marco, the whole fork is a dead end and we stop there — no rewriting
`window.c` on faith.

Order for the PoC-0 branch (all in `acreetionos-muffin`, branch
`features/marco-poc0`):

1. `muffin --foreign-wm` option in `src/core/main.c`; skip
   `take_manager_selection` (`meta-x11-display.c:1374`) and
   `meta_x11_display_set_cm_selection` (`display.c:752`).
2. `init_event_masks`: do not select `SubstructureRedirectMask`
   (`meta-x11-display.c:825`).
3. `create_compositor` (`display.c:625`): in foreign mode, create the
   compositor without taking `_NET_WM_CM_Sx`, and do not create window actors.
4. Stage: fullscreen override-redirect ARGB window; confirm the existing
   `set_stage_input_region` chrome rects keep clicks passing to marco's
   windows.
5. Empty `MetaWindow` layer: `global.display.get_tab_list()` returns `[]`,
   `focus_window` null; Cinnamon should come up with panel, menu, desklets,
   clock — and no window list.

Done for PoC-0: `marco -c & muffin --foreign-wm &` starts the Cinnamon shell,
the top bar is visible and clickable, desktop background shows, and closing
marco does not crash the shell.

## Open questions for Natalie

- X11 only (Cinnamon's Wayland session is a separate compositor path and is out
  of scope for a fork that starts with marco-as-X11-WM).
- Keep or drop the desktop cube / expo in the fork? ("keep" adds the XComposite
  thumbnail subsystem to the milestone list.)
- Does the fork live as `AcreetionOS-Code/acreetionos-muffin` +
  `acreetionos-cinnamon` (already created) and ship as a package for
  AcreetionOS only, or as a patch series against upstream Mint?
