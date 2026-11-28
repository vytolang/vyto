# Events & input in Vyto

Keyboard, mouse, focus and gestures — how input reaches your code.

## 1. Two layers, pick one

```
vyto/surface          Layer 0: a classified event queue. You write the loop.
     │                          Games, emulators, custom renderers.
     ▼
vyto/ui Widget        Layer 1: the loop is Window.run(). You override
                                on_key / on_click / on_drag / …
```

They are the *same* events — `vyto/ui` runs a `vyto/surface` loop internally
and dispatches to widgets. Use Layer 0 when you own the frame clock; use
Layer 1 when you want focus traversal, hover, double-click, drag and
long-press already solved.

A third, unrelated layer exists for raw hardware: `vyto/hw/input` reads evdev
devices (`/dev/input/eventN`) through a `PollSet`. That is for reading a
gamepad or a barcode scanner as a *device*, not for driving a window — see
`docs/hardware.md` and `examples/54_input.vt`.

## 2. Layer 0 — `vyto/surface`

An event is an `int` class returned by the wait call. The payload is fetched
from accessors afterwards, so there is no event struct to allocate.

```js
import { Surface, EV_TIMER, EV_KEY, EV_CLOSE, EV_EXPOSE,
         KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ESC } from "vyto/surface";

fn main() {
    let s = new Surface("Snake", 640, 480);
    let running = true;
    while (running) {
        let ev = s.wait_timeout(120);          // ms; EV_TIMER when it elapses
        if (ev == EV_TIMER) {
            tick();
            draw(s);
            s.present();
        } else if (ev == EV_KEY) {
            let k = s.key();
            if (k == KEY_ESC) { running = false; }
            else if (k == KEY_UP) { setDir(0, -1); }
        } else if (ev == EV_CLOSE) {
            running = false;
        } else if (ev == EV_EXPOSE) {
            draw(s);
            s.present();
        }
    }
}
```

That is `apps/snake/snake.vt` in miniature.

### Waiting

| Call | Behaviour |
|---|---|
| `s.wait()` | block until an event arrives |
| `s.poll()` | return `EV_NONE` immediately if nothing is queued |
| `s.wait_timeout(ms)` | block up to `ms`, then deliver `EV_TIMER` |
| `s.waitTimeoutFds(ms, fds)` | as above, also waking on your own file descriptors |

`wait_timeout` is how a game gets a frame clock: input returns early, the
timeout is the tick.

`waitTimeoutFds` returns `EV_TIMER` both when the time ran out and when one of
your descriptors became readable, so **check your descriptors on every
return**. `s.canWaitFds()` says whether the backend really sleeps on them:

| Backend | Waits on your descriptors |
|---|---|
| X11 | yes |
| Win32 | yes for sockets (`WSAEventSelect`); anything else falls back to a wait of at most 16 ms |
| Android, Linux framebuffer, headless | no: a bounded wait, so the call stays correct but polls |

Where it is false, a loop that wants to sleep while idle still needs a timer
ceiling. In `vyto/ui` you do not call this yourself — see
[Waking on your own work](#waking-on-your-own-work).

### Event classes

| Constant | Meaning | Read it with |
|---|---|---|
| `EV_NONE` | nothing queued (from `poll()`) | — |
| `EV_EXPOSE` | the window needs repainting | redraw + `present()` |
| `EV_KEY` | a key went down | `key()`, `text_ev()`, `mods()` |
| `EV_KEY_UP` | a key came up | `key()`, `mods()` |
| `EV_MOUSE_DOWN` | left button pressed | `mouse_x()`, `mouse_y()`, `mods()` |
| `EV_MOUSE_UP` | left button released | `mouse_x()`, `mouse_y()` |
| `EV_MOUSE_RDOWN` | **right** button pressed | `mouse_x()`, `mouse_y()` |
| `EV_BUTTON_DOWN` | middle, back or forward pressed | `button()`, `mouse_x()`, `mouse_y()` |
| `EV_BUTTON_UP` | right, middle, back or forward released | `button()`, `mouse_x()`, `mouse_y()` |
| `EV_MOUSE_MOVE` | cursor moved (the hover source) | `mouse_x()`, `mouse_y()` |
| `EV_MOUSE_WHEEL` | wheel scrolled | `wheel()`, `wheel_x()` — see below |
| `EV_RESIZE` | window resized | `width()`, `height()` |
| `EV_TIMER` | `wait_timeout` elapsed with no input | — |
| `EV_CLOSE` | the user closed the window | exit your loop |
| `EV_VSYNC` | the display is about to scan out; present now | see `set_vsync` |

**Buttons.** Left is `EV_MOUSE_DOWN`/`EV_MOUSE_UP`, and a right **press** is
`EV_MOUSE_RDOWN`, as they always were. Every other press or release is
`EV_BUTTON_DOWN`/`EV_BUTTON_UP`, with `button()` one of `BUTTON_MIDDLE`,
`BUTTON_BACK` (the thumb button nearest you), `BUTTON_FORWARD`, or
`BUTTON_RIGHT` — which only ever appears on `EV_BUTTON_UP`, as the release of
an `EV_MOUSE_RDOWN`. A right press is never reported twice. X11 and Win32
deliver all of them; on Windows a press captures the mouse, so the release
arrives even when it happens outside the window.

### Accessors

Payload belongs to the **last delivered event**; read it before calling wait
again.

```js
s.key()          // int: ASCII code, or a KEY_* constant
s.text_ev()      // string: the text this keypress inserts ("" for e.g. arrows)
s.mouse_x()      // int
s.mouse_y()      // int
s.wheel()        // int: vertical scroll delta, + = down
s.wheel_x()      // int: horizontal scroll delta, + = right
s.button()       // int: BUTTON_* of the last EV_BUTTON_DOWN / EV_BUTTON_UP
s.mods()         // int: MOD_* bitmask at the time of the event
s.now_ms()       // int: monotonic ms — the animation/game clock, not wall time
s.scale()        // float: 1.0 = 96dpi, 2.0 = HiDPI
s.clipboard()    // string, UTF-8; "" when empty or unavailable
s.set_clipboard(t)
```

`text_ev()` is the one with a surprising name, and it is the one you want for
text entry: `key()` gives you a *code*, `text_ev()` gives you the *characters*
to insert, which is what handles multibyte input. A non-ASCII keystroke arrives
with `key() == 0` and the UTF-8 sequence in `text_ev()`.

`wheel()` is **negative for up, positive for down** — the sign follows the
*content*, not the finger. One notch is `±3`, not `±1`: the backend maps a
wheel click to three lines (X11 `Button4`/`Button5`, and Windows normalizes its
120-unit `WHEEL_DELTA` to the same). Treat it as a delta to accumulate, not as a
count of notches. On Windows a touchpad's fractional deltas accumulate until
they make a line, rather than each rounding to nothing.

`wheel_x()` is the horizontal wheel: a tilt wheel, a touchpad's sideways
swipe (X11 buttons 6/7, Windows `WM_MOUSEHWHEEL`), positive = right. A wheel
event carries one direction or the other, so the unused one is `0`.

### Pointer shape and the input method

```js
s.set_cursor(CURSOR_IBEAM)     // CURSOR_ARROW IBEAM HAND WAIT CROSS SIZE_WE SIZE_NS
                               // SIZE_NWSE SIZE_NESW MOVE HIDDEN
s.cursor()                     // reads it back
s.set_ime_pos(x, y, h)         // the caret: top-left and height, in surface pixels
```

`set_cursor` is shown on Win32 and X11; headless, framebuffer and Android only
remember it, which lets tests check it. `set_ime_pos` tells an input method
(Chinese, Japanese, Korean typing) where the caret is, so its candidate window
opens beside it; it does something on Win32 and is a no-op elsewhere. In
`vyto/ui` both are handled for you (§3).

### Key codes

Printable keys are plain ASCII — compare against `65` for `A`, or use
`KEY_SPACE` (which is just `32`, named for readability). Everything else is a
constant above `1000`:

```
KEY_ENTER 1000   KEY_BACKSPACE    KEY_ESC       KEY_UP     KEY_DOWN
KEY_LEFT         KEY_RIGHT        KEY_DELETE    KEY_TAB    KEY_HOME
KEY_END          KEY_PAGEUP       KEY_PAGEDOWN  KEY_INSERT
KEY_SHIFT        KEY_CTRL         KEY_ALT       KEY_SUPER
KEY_F1 1021 … KEY_F12 1032
```

Modifier keys arrive as their **own** `EV_KEY`/`EV_KEY_UP` events, which is
what held-key game input needs. For "was Ctrl held during *this* event", do not
track those — use the mask:

```js
if ((s.mods() & MOD_CTRL) != 0 && s.key() == 99) { copy(); }   // Ctrl+C
```

`MOD_SHIFT` = 1, `MOD_CTRL` = 2, `MOD_ALT` = 4, `MOD_SUPER` = 8.

## 3. Layer 1 — `vyto/ui` widgets

Override a virtual. **Return `true` when you consumed the event or changed
something that needs a redraw**; return `false` to let it keep travelling. That
return value is the whole dispatch protocol.

```js
class Key extends Widget {
    override fn on_key(k: int, ch: string): bool {
        if (k == KEY_ENTER) { this.commit(); return true; }
        if (ch.len > 0) { this.insert(ch); return true; }
        return false;                       // not ours — let it bubble
    }
}
```

### The virtuals

| Override | Fires when |
|---|---|
| `on_click(x, y)` | left button pressed **down** on this widget |
| `on_release(x, y)` | released over it, having held the press capture |
| `on_double_click(x, y)` | second press within `DOUBLE_CLICK_MS`, inside the slop |
| `on_long_press(x, y)` | press held past `LONG_PRESS_MS` without moving |
| `on_context(x, y)` | right button pressed |
| `on_button(button, down, x, y)` | any other button: the right **release**, middle, back, forward (`BUTTON_*`). Bubbles up the parent chain, so a page can take back/forward for its own navigation |
| `on_drag_start(x, y)` | a press first moves past `DRAG_SLOP` |
| `on_drag(dx, dy)` | every move while holding capture — **deltas**, not positions |
| `on_drag_end(x, y)` | release after a drag |
| `on_scroll(delta)` | wheel over this widget; +down, −up |
| `on_scroll_x(delta)` | horizontal wheel over this widget, or **Shift + wheel**; +right. The default scrolls horizontal overflow |
| `on_key(k, ch)` | key down while focused; `ch` is the insertable text |
| `on_key_up(k)` | key released while focused |
| `on_hover_enter()` / `on_hover_leave()` | cursor entered / left the bounds |
| `on_focus()` / `on_blur()` | gained / lost keyboard focus |
| `on_resize(w, h)` | the window resized |

All coordinates are **absolute** (window space), not widget-relative — compare
against `this.bounds`. `on_drag` is the exception: it takes deltas since the
last move.

Gesture thresholds are constants you can read: `DOUBLE_CLICK_MS` (400),
`LONG_PRESS_MS` (500), `DRAG_SLOP` (4 px).

`on_click` fires on press-*down*. If you want the click-completed semantics a
button has, use `on_release`, which only fires if the cursor is still inside
the widget.

Shift + a vertical wheel is first offered sideways (`on_scroll_x`); only if
nothing under the pointer takes it does it scroll vertically.

### Pointer shape and the caret

Two more hooks, neither of them an event:

```js
override fn cursor(): int { return CURSOR_HAND; }   // shown while hovered
```

`cursor()` answers the pointer shape for the widget under the pointer; the
window applies it on hover, and only a change reaches the backend. `TextField`
and `TextArea` answer `CURSOR_IBEAM`. Touch windows (`touch_mode`) skip it.

A text widget calls `this.ime_caret(x, y, h)` from `render()` while focused, so
an input method opens its candidate window at the caret. The window drops
repeats, so calling it every frame is free. `TextField` and `TextArea` already
do; a custom text widget should too.

### Waking on your own work

A window loop sleeps until an event arrives. Work that finishes somewhere else
— a worker process, a socket, a background service — has to be able to wake
it:

| Call | Use for |
|---|---|
| `win.add_poll_fd(fd, body)` | the work **is** a descriptor: a socket, a pipe, a worker's channel (`WorkerPool.workerFds()`). The loop sleeps on it, so an idle app stays asleep |
| `win.add_poll_source(body)` | work that is not a descriptor: a flag another thread sets, a file's mtime. The loop wakes about every 16 ms while it is registered |
| `win.add_surface_source(s, body)` | a second `Surface` on this loop (a customer screen, a kitchen monitor) whose input must arrive. `body` drains it (`poll()` until `EV_NONE`). Its own events wake the loop, so an idle app stays asleep: X11 waits on its connection, Win32 has them end the window's wait (`Surface.set_wakes_loop`). Headless, fbdev and Android poll |
| `win.remove_poll_source(id)` | both return an id; remove the source when the work is done |
| `win.after(ms, body)` | run `body` once, `ms` from now: a slideshow's next picture, a message that clears itself. Returns an id; re-arm from `body` to repeat |
| `win.cancel_after(id)` | drop a timer that has not fired |
| `win.last_input_ms` | when the user last keyed, clicked, touched, moved or scrolled, on `surf.now_ms()`'s clock. For an idle rule, check it from an `after` timer |

A pending `after` costs one wake when it is due, nothing before: the idle loop
sleeps exactly until the earliest timer instead of blocking in `wait()`, and
goes back to `wait()` once none is pending. Like a poll source, `body` repaints
what it changes itself.

An idle lock is one repeating `after` that compares `win.last_input_ms` with
`win.surf.now_ms()`: the loop stamps the field on every input event, so no
per-event hook and no extra wake is needed.

`body` runs once per pass of the loop while the source is registered. It does
**not** repaint: call `redraw()` or `invalidate()` when something visible
changed. Register on submit, remove on completion; a source left registered
forever turns `add_poll_source` into a 60 Hz wakeup.

```js
class Pending { id: int; }     // closures capture by value: keep the id in an object

let fd = pool.workerFds()[0];
let job = new Pending();
job.id = win.add_poll_fd(fd, () => {
    let r = pool.onReady(fd);
    if (r != null) { show(r); win.redraw(); win.remove_poll_source(job.id); }
});
```

The holder object matters: the closure is made before `add_poll_fd` returns
the id, and it captures values, so a plain `let id` would still read `0`
inside it.

`add_poll_fd` sleeps on the descriptor where the backend can
([`canWaitFds`](#waiting)): X11, and Win32 for sockets. Elsewhere it falls
back to the 16 ms poll, so it is always correct and sometimes cheaper.

A second window needs `add_surface_source`, not a timer. On Win32 every
window's messages arrive through one thread queue, but `wait()` returns only
for its own window, so a tap on the second one was dispatched into that
window's queue while the loop slept on. `Surface.set_wakes_loop(true)` makes
that surface's queued events end the other surfaces' waits on the thread,
with `EV_TIMER`, and the loop's next pass drains them. It is opt-in for a
reason: a display-only surface whose events nobody drains would end every
wait and spin the loop. `remove_poll_source` turns it off again, and so does
closing the surface. `tests/win/kiosk_demo.vt` is the shape, and
`run_tests_wine.sh` checks that the tap is seen before any other input could
have woken the loop.

For talking to a background service, `attachChannel(win, ch)` from
`vyto/desktop/channel/gui` does this for a `vyto/desktop/channel` `Channel`,
including re-registering after a reconnect. Measured under Wine: about 64
wakeups in 2 s with a channel attached and idle, against about 480 with 16 ms
polling.

### Focus and typing

A widget takes focus only if it sets `focusable = true` in `init`. Tab moves
focus (`focus_next` / `focus_prev`), and `Window.focus_widget(w)` sets it
directly. Two virtuals steer the traversal:

```js
virtual fn wants_tab(): bool    // false: Tab moves focus past this widget
virtual fn wants_text(): bool   // false: focusing this does not mean "type here"
```

Leave `wants_tab` false unless the widget *is* a set of fields the user walks
through (DataTable's filter row is one box per column) — a widget that swallows
Tab traps the keyboard.

`wants_text` is nothing on a desktop and everything on a phone: it is the only
signal that raises the soft keyboard, because a touch platform must be *told*.
Set it true for anything text-entry.

### Hit testing

`hit(px, py)` returns the deepest widget at a point and is what the dispatcher
walks. Override it to make a widget claim a larger or smaller area than its
bounds; `Rect.has(px, py)` does the standard test.

## 4. Scripted events — testing without a human

Set `VS_HEADLESS=1` and point `VS_EVENTS` at a script; the surface backend
replays it as real events. This is how every UI golden test runs:

```sh
VS_HEADLESS=1 VS_EVENTS=tests/ui/73_dtedit.events ./vytoc run tests/ui/73_dtedit.vt
```

One directive per line, `#` starts a comment, EOF acts as `close`:

```
type hello world     each character becomes a key event (UTF-8 aware)
key Enter            Enter Backspace Esc Up Down Left Right Delete Tab Home End
keyup Enter          same names, delivered as a release
click X Y            mouse down, then up, at X,Y
down X Y             down with no paired up — for drag-hold tests
up X Y               the matching release
rclick X Y           right press only; script its release as "button up right X Y"
button down|up B X Y one non-left button: B is right, middle, back or forward
                     ("button down right" is EV_MOUSE_RDOWN, as on real backends)
move X Y             cursor motion — the hover source
scroll N [X Y]       wheel; N is the delta (one real notch is ±3, +down)
hscroll N [X Y]      horizontal wheel; N is the delta, +right
win N                send everything that follows to window N (open order,
                     0-based); absent means window 0. Emits no event
resize W H
expose
tick                 a timer tick, for game-loop tests
mods ctrl+shift      modifier state for all following events ("none" clears)
clip some text       seed the clipboard — the paste-test hook
close
```

`mods`, `clip` and `win` emit no event of their own; they set state the
following directives read. `rclick` stays a lone press so that scripts
written before the right release existed replay exactly as they did. Each delivered event advances the synthetic clock 16 ms, so
`now_ms()` behaves like one frame per event.

## 5. Android — touch, Back, and the IME

Android delivers the **same event classes**. A finger is translated into the
mouse events above, so a widget written for the desktop works on a phone with
no touch-specific code. The translation lives in
`lib/vyto/surface/native/src/vsurf_android.c`, and the differences below are
the ones that change how you write a widget.

### Touch is the mouse

| Android `MotionEvent` | Vyto event |
|---|---|
| `ACTION_DOWN`, `ACTION_POINTER_DOWN` | `EV_MOUSE_DOWN` |
| `ACTION_UP`, `ACTION_POINTER_UP` | `EV_MOUSE_UP` |
| `ACTION_CANCEL` | `EV_MOUSE_UP` |
| `ACTION_MOVE` | `EV_MOUSE_MOVE` |

So `on_click`, `on_drag`, `on_long_press` and the rest fire from a finger
exactly as from a pointer, and the gesture thresholds (`DRAG_SLOP`,
`LONG_PRESS_MS`) are the same numbers.

Three consequences worth knowing:

**A cancel arrives as an up.** Vyto has no cancel concept, so the distinction
is lost. This is wrong in principle — a cancelled gesture should not fire a
click — but a widget stuck in the pressed state is the worse failure.

**Moves are coalesced.** Consecutive `EV_MOUSE_MOVE` events collapse into the
latest position, the same as the X11 arm does with `MotionNotify`. Each
delivered move drives a hit test and a repaint, so replaying every historical
sample would cost N layout passes for one frame of finger travel. Velocity for
drag-scroll and fling is measured as distance over elapsed time *between
delivered moves*, so coalescing preserves it — it would only break if you
accumulated velocity per event.

**A lifted finger synthesises a move to `(-1, -1)`.** There is no cursor left
hovering where a finger was, but the toolkit's hover state is maintained by
mouse-move and `on_mouse_up` deliberately clears the press and not the hover
(on a desktop the pointer really is still there). X11 sends `LeaveNotify` for
this; Android does not, so the platform arm queues the synthetic move *after*
the up — the widget still sees its release while hovered, then `(-1,-1)`
hit-tests to nothing and hover clears. Without it every hover-tinted control
stays lit after being tapped.

`AndroidWindow` also sets `touch_mode = true`, which reaches plain `vyto/ui`
widgets, and hides scrollbars.

**Single pointer only.** Pointer ids other than 0 are dropped. The event model
cannot express a second: an event is an `int` plus argument-less accessors, so
there is nowhere to put a pointer id. Multitouch needs the per-surface event
struct scoped to the multiwindow work.

### The Back key is Escape

There is no `KEY_BACK`. The system Back key is pushed into the queue as
`KEY_ESC` (down then up), and `Window.on_key_ev` gives `on_back()` first
refusal before Escape means anything else:

```js
override fn on_back(): bool { return this.pop_screen(); }   // AndroidWindow
```

`AndroidWindow` maintains a screen stack — `set_content` (base), `push_screen`,
`pop_screen` — and `on_back` pops it. Returning `false` at the base is what lets
the Activity finish, i.e. what makes Back exit the app.

The mechanism underneath is worth understanding, because it explains a setting
you will otherwise trip over. `Native.back()` must answer the UI thread
synchronously — "did the app consume that press?" — but only the Vyto thread
knows, and it is off in the event loop. So Vyto **publishes the answer in
advance**: `nav_changed()` writes the current depth (screens above the base,
plus one for an open overlay) whenever navigation changes, and the UI thread
reads that integer. Toasts are deliberately not counted; no platform pops a
snackbar with Back.

That published depth can be one frame stale — Back pressed within a frame of
the tap that changed it. Which is why `AndroidWindow` sets:

```js
this.close_on_esc = false;
```

A stale-high depth then synthesises an Escape that falls quietly on the floor
instead of unexpectedly quitting the app. Leave that alone.

### The soft keyboard follows focus

`wants_text()` is the entire mechanism. On a touch platform nothing else can
raise the IME — there is no physical keyboard to just start typing on — so
`AndroidWindow.focus_changed()` shows the keyboard when the newly focused
widget wants text and hides it otherwise:

```js
override fn focus_changed() {
    let w = this.focused_widget();
    let want = 0;
    if (w != null && w.wants_text()) { want = 1; }
    if (want == this.ime_on) { return; }
    this.ime_on = want;
    vta_ime_set(want as i32);
}
```

Hiding when focus moves to a non-text widget is deliberate: a tap on a list
behind the keyboard means "I am done typing", and that tap moves focus.

**A custom text widget that does not override `wants_text()` is decorative on a
device.** It will take focus, draw a caret, and never see a keystroke.

Committed IME text arrives as a key event with **keycode 0 and the text
payload** — the same channel XIM uses on the desktop, which is why `TextField`
already consumes it. This is the multibyte rule from §2 again: read `ch`, not
`k`.

### Insets, rotation and resize

There is no `EV_INSETS`; the event enum is a wire contract shared with three
other backends. An inset change is announced as **`EV_RESIZE`**, which is
already "re-run layout and redraw" — exactly what an inset change needs. Only a
real change pushes one, so the repeated inset callbacks Android issues during a
traversal do not each cost a relayout.

Layout code *reads* insets rather than being told: `vs_android_get_insets`
samples them during layout, which is when they matter. That is what `SafeArea`
in `vyto/mobile/android/ui` does, and why rotation needs no invalidation
protocol — every arrange re-reads.

This ordering was a real bug: `onApplyWindowInsets` fires on the UI thread
*after* the Vyto thread has run its first and only layout, so without the
`EV_RESIZE` a safe-area widget samples zeroes and nothing ever asks again. The
symptom was labels rendering behind the status bar while the insets were being
delivered perfectly correctly.

### Frame pacing

`EV_VSYNC` is Android's, driven by Choreographer — the only clock that is
actually the display's. At most one is ever queued: two would present the same
frame twice, and when the Vyto thread is behind, it is the *older* one that is
stale. Gating follows `animations.len > 0`, so an idle app blocks in `wait()`
with no periodic wakeup rather than burning a 60 Hz timer. Desktop backends
return false from `set_vsync` and present eagerly.

## 6. Traps

**Read payload before waiting again.** `key()`, `mouse_x()` and friends describe
the last delivered event. The next `wait()` overwrites them.

**`text_ev()`, not `key()`, for text.** `key()` is a code and is `0` for
multibyte input. Building a string from key codes breaks on the first accented
character.

**Returning `false` from a handler that changed something.** The return value is
what schedules the redraw. Change state, return `true`.

**A looping `Tween` repaints every frame.** Never use one as a passive timer and
never re-arm one from `render()`. For periodic work that is not animation, use
the timeout in your own loop.

**`Widget.ticker(ms, …)` fires its callback every frame** — `period_ms` is the
tween *duration*, not an interval. Misreading it produces a benchmark that
measures your own timer.

**A right click is two different events.** The press is `EV_MOUSE_RDOWN`
(`on_context`); the release is `EV_BUTTON_UP` with `BUTTON_RIGHT`
(`on_button`). Code that only handles the press keeps working, and a context
menu should open on the press, as it does today.

**`add_poll_source` is not a timer.** Left registered, it wakes the loop every
16 ms forever. For a descriptor use `add_poll_fd`; for something later, `after`;
for animation, a `Tween`.

**On Android, a custom text widget without `wants_text()` never sees a key.**
It takes focus and draws a caret, and the keyboard never comes up.

**Do not set `close_on_esc = true` on an `AndroidWindow`.** Escape is the wire
the system Back key rides on, and the depth the UI thread reads can be one
frame stale; the stale case is only harmless while a spurious Escape is a
no-op.

**Do not count on a touch cancel.** `ACTION_CANCEL` reaches you as an ordinary
`EV_MOUSE_UP`, so a cancelled gesture completes a click.

## 7. Where to look

| For | See |
|---|---|
| a raw event loop | `apps/snake/snake.vt`, `apps/chip8/chip8.vt` |
| widget event handling | `lib/vyto/ui/form.vt` (TextField, TextArea) |
| the dispatcher itself | `lib/vyto/ui/core.vt`, `Window.run` |
| the constants | `lib/vyto/surface/surface.vt` |
| scripted-event tests | `tests/ui/*.events` |
| raw hardware devices | `docs/hardware.md`, `examples/54_input.vt` |
| Windows and X11 event translation | `lib/vyto/surface/native/src/vsurf.c` |
| a GUI waking on a service's messages | `lib/vyto/desktop/channel/gui.vt`, `apps/pos_suite` |
| Android event translation | `lib/vyto/surface/native/src/vsurf_android.c` |
| Android window, Back, IME | `lib/vyto/mobile/android/ui.vt` (`AndroidWindow`) |
| the Back-depth publish | `lib/vyto/mobile/android/native/src/aback.c` |
