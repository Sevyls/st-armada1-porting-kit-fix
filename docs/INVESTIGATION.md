# Technical investigation

Environment: MacBook Pro (M4 Pro), macOS 27 (Darwin 27.2), Porting Kit with a
Sikarugir wrapper, `wine-10.0 (Sikarugir)`, WoW64 (32-bit game in a 64-bit
prefix), Windows XP mode, Wine Mac driver (`winemac.drv`), wined3d on OpenGL.
Game: GOG Star Trek: Armada, build “1.2 RDNA fix”.

Addresses below are virtual addresses in `Armada.exe` (image base 0x400000)
and in GOG's `ddraw.dll` (“GOG.com DirectX 1-7 wrapper”, image base
0x18000000).

---

## 1. Crash at startup: `page fault on read access to 0x00000004`

```
Unhandled exception: page fault on read access to 0x00000004 in wow64 32-bit code (0x0058972f).
0x0058972f armada+0x18972f: movl 4(%eax), %ecx      ; EAX = 0
```

Same crash with Wine's builtin ddraw and with GOG's wrapper, so it is not a
renderer problem.

**Analysis**

- `0x5895f0` receives a pointer to the selected display mode (`{w, h, bpp}`)
  and dereferences it: that pointer is NULL.
- The pointer comes from `0x586fc0`, which searches the adapter's mode list
  for an exact `width × height × bpp` and returns NULL when nothing matches.
  The game asks for the mode stored in `ARMADA.PRF` (`1024 768 32`), then
  falls back to `640 × 480`. Nobody checks for NULL afterwards.
- The mode list is filled by the `EnumDisplayModes` callback at `0x58ab50`,
  which only keeps **640×480, 800×600, 1024×768, 1280×1024 and 1600×1200**
  (16/32 bpp, never 640×480×16).
- A Mac display (built-in Retina or a modern external one) exposes none of
  these 4:3 modes through Wine's Mac driver → empty list → NULL → crash.

Note: after the fix, *Options → Graphics Settings* listed 640×480, 800×600
and 1024×768 among the modes (see section 5). Why the original whitelist
found none of its modes at startup was not investigated further (possibly
different bit depths, or a different mode list for the display the game
started on).

**Fix (Armada.exe)**

- `0x58ab6f`: replace the whitelist with “width ≥ 640, height ≥ 480,
  width ≤ 2048” (bpp checks unchanged).
- `0x586fc0`: if no exact match exists, return the first mode of the list
  instead of NULL (`0x586fff`: `mov eax,[ecx]; mov eax,[eax+8]`; the empty-
  list path jumps to a new `xor eax,eax` at `0x58700a`).

### Things tried that did not help

- `HKCU\Software\Wine\Direct3D\VideoMemorySize = 512` (kept, harmless).
- dgVoodoo2 (D3D11 output): with wined3d/OpenGL no D3D11 device → no
  DirectDraw device at all (NULL device at `0x55b762`); with DXVK-macOS
  1.10.3 it crashed in dgVoodoo's `CreateSurface` for a mip-mapped texture.
- dxwrapper (elishacloud, Dd7to9 → D3D9, the known Windows 10 fix for
  Armada): starts, but renders worse (`could not copy emulated surface:
  D3DFMT_P8`).
- Wine's builtin ddraw: clicks work, but the menu animations are hidden
  behind the menu background (see section 2 for why).

---

## 2. Menu shows, clicks only produce the macOS alert sound

With GOG's `ddraw.dll` (loaded via `DllOverrides ddraw=native,builtin`) the
menu renders perfectly, but every click beeps.

### How Armada's menu works

The main menu and all sub-menus are **dialog boxes** (`DialogBoxParamA`, dialog
templates in the `RT_DIALOG` resources, popup style `0x82000440`) owned by the game window
(class `Armada`). The game window is disabled while a modal dialog is open
(standard Windows behaviour). The dialogs paint their background and
buttons with ordinary GDI calls (`WM_PAINT`/`BeginPaint`, `BitBlt`); GOG's
wrapper intercepts that drawing and composites it into the Direct3D picture
of the game window. The dialog windows themselves only receive input
(see also section 4).

GOG's wrapper scales the 640×480 shell to the screen. To hide the real
dialog controls (it composites them itself), it hooks `MoveWindow`,
`GetWindowRect`, `ScreenToClient` etc. and **moves child controls 21000 px
(0x5208) to the right and widens the dialog by 21000 px**.

### Step 1 – window too wide for macOS

Trace (`WINEDEBUG=+win`):

```
NtUserMoveWindow 0x3005e 90,0 22171x878 1
```

macOS clamps such a window (seen as `set_raw_window_pos … 2704x878`).
Patch in `ddraw.dll`: all 14 occurrences of the immediate `0x5208` →
`0x1770` (6000). The dialog now gets a sane size – but clicks still beep.

### Step 2 – it is not z-order, capture or clipping

- `WS_EX_TOPMOST` on the dialog templates: no change (kept, harmless).
- No `SetCapture` involved (`macdrv_SetCapture` never traced).
- Cursor clipping: the game and Wine (fullscreen auto-clip) call
  `ClipCursor`; Wine's Mac driver by default implements it with
  `-[NSWindow setMouseConfinementRect:]` on one window.
  `UseConfinementCursorClipping=n` was set (kept), still no change.
- `CGWindowListCopyWindowInfo` (small Swift script, see below) while the
  menu was open:

  ```
  #0 owner=wine64 layer=27 alpha=1 bounds=375,0 8257x1693   <- dialog, front
  #1 owner=wine64 layer=27 alpha=1 bounds=0,0 3008x1692     <- game window
  ```

  The dialog is **in front** and on screen, yet Cocoa delivers the clicks to
  the game window (`macdrv_mouse_button win 0x50074 …`). Wine then hit-tests
  only inside that (disabled) window → `HTERROR` → `MessageBeep`.

### Step 3 – the real cause: never-drawn windows are transparent

In `dlls/winemac.drv/cocoa_window.m` every new `WineWindow` starts with
`setOpaque:NO` and a clear background; only after its content view has drawn
for the first time (`windowDidDrawContent` → `checkTransparency`) does it
become opaque. GOG's wrapper never lets the dialog paint, so the window stays
fully transparent forever – and macOS passes clicks through transparent
windows to the window below.

Experiments with an injected helper (opacity via
`SetLayeredWindowAttributes`, one paint via `GetDC`/`FillRect`):

| dialog opacity | result |
|---|---|
| never painted | clicks fall through (original problem) |
| 1/255 | clicks fall through |
| 8/255 | clicks fall through |
| **13/255** | **clicks work**, picture practically unchanged |
| 255/255 | clicks work, but the opaque dialog hides the menu (white) |

So macOS treats windows below ~5 % opacity as click-through.

**Fix: `armfix`** (see `armfix/armfix.c`), loaded via a proxy `STRLKUP.DLL`
that forwards the game's five imports to the renamed original
`strlkup0.dll`. A background thread checks every 250 ms for visible,
caption-less popup dialogs (`#32770`) whose owner chain leads to the `Armada`
window (sub-menus are owned by other dialogs, e.g. the mission selection),
makes them layered with alpha 13/255 and paints them black once.

---

## 3. Cmd+Tab: crash during loading, unrestorable 1×1 window

Switching away with Cmd+Tab minimized the game to a 1×1 window that could not
be restored. Doing it during a loading screen crashed the game:

```
Unhandled exception: page fault on read access to 0x7265776f in wow64 32-bit code (0x7265776f).
  1 0x00590408 in armada (+0x190408)
```

`0x590401` is `call [edx + ecx*4 + 0x80]` – an indirect call through a
render function table, indexed by a value taken from a render object. The
target `0x7265776f` is the ASCII text `"ower"` (part of a resource name), so
the object had already been freed or overwritten.

On deactivation the game receives `WM_ACTIVATEAPP(FALSE)`; Wine's wined3d
minimizes the fullscreen device window (as Windows does) and the game / GOG
wrapper release and later rebuild their Direct3D resources. Rebuilding while
a level is still loading corrupts the game's state; and under Wine on macOS
the minimized window can't be restored properly.

**Fix (armfix):** subclass the `Armada` window and hide `WM_ACTIVATEAPP(FALSE)`,
the matching `WM_ACTIVATEAPP(TRUE)` and `WM_ACTIVATE(WA_INACTIVE)` from
everything behind it (game, GOG wrapper, wined3d). armfix must be the
outermost window procedure, so it re-installs itself on top if another
component subclasses the window later; each installation uses its own slot
with its own “previous procedure”, so the chain can never loop.

The game then never notices the switch – but its fullscreen windows stayed in
front of all other apps (the patched “always on top” menu dialogs float even
while the game is inactive, which `WindowsFloatWhenInactive=none` turns off,
and the game window itself kept covering the screen). So on deactivation
armfix makes the game window and the menu dialogs fully transparent (alpha 0:
invisible and click-through for macOS) and restores them on re-activation.
Nothing is minimized or hidden from the game's point of view.

Only deactivation in favour of *another app* is hidden: `WM_ACTIVATE`
(`WA_INACTIVE`) caused by one of the game's own menu dialogs becoming active
is passed through, so the game sees the normal focus changes between its
menus.

---

## 4. Buttons of a covered menu drawn over a sub-menu

Sometimes, after opening a sub-menu (e.g. *Options → Game Settings*), the
buttons of the menu behind it – including the still highlighted *Game
Settings* button – were drawn on top of the sub-menu, while the sub-menu's
labels were missing. Only *Previous Menu* cleared it.

A sub-menu is a nested modal dialog; the menu that opened it stays open
(disabled) behind it. GOG's wrapper composites all GDI drawing of the menu
dialogs into one picture, **without regard to which window is in front**. If
the covered menu repaints something after the sub-menu has been drawn (for
example its pressed button returning to normal), it ends up on top. On real
Windows that repaint would be clipped by the sub-menu in front. Whether it
happens depends on the order in which the windows get their `WM_PAINT`,
which is why it occurred only sometimes.

**Fix (armfix):** a `WH_GETMESSAGE` hook on the game's thread watches
`WM_PAINT` of the menu dialogs and their buttons. When a covered (disabled)
menu paints *after* the front (enabled) menu has painted, armfix redraws the
front menu once (`RedrawWindow(RDW_INVALIDATE | RDW_NOERASE)`), about
0.1–0.35 s later.

A first version simply redrew every new front menu a few times. That fixed
the overlap but made the menus flicker: a screen recording showed the panel
going empty and the buttons reappearing one by one on every redraw. Redrawing
only when the overlap actually happened avoids that.

---

## 5. Display Mode list runs off the screen

The fix for section 1 accepts every mode from 640×480 up to 2048 px width. A
Mac offers many of them (640×480, 800×600, 840×525, 960×540, 1024×576,
1024×768, 1152×648, 1152×864, 1280×720, 1280×800, …), each in 16 and 32 bit.
In *Options → Graphics Settings* the game lists all of them, 16-bit first, in
a drop-down that was designed for the original 9 entries: it runs off the
bottom of the screen and can't scroll, so higher resolutions and all 32-bit
modes were unreachable.

The list is filled at `0x543165`: for every mode in the adapter's list it
calls the bpp check `0x586d30` and adds `"%dx%dx%d"` with `CB_ADDSTRING`. The
current mode is selected, and the chosen entry applied, by comparing the
**text**, not the list index.

**Fix (Armada.exe):** the call at `0x543175` goes to `0x58ab97` (unused
bytes left over from the section 1 patch), which jumps to a new check in the
zero padding after `.text` (VA `0x5c9140`; the section's VirtualSize is
raised from `0x1c813d` to `0x1c8200` so the loader maps it). It lets only
32-bit modes with a 4:3, 5:4, 16:9 or 16:10 shape through and then continues
with the original check. The game's internal mode list is unchanged, so the
startup fallback from section 1 still works.

The first version accepted only 4:3 and 5:4 (the shapes of the original five
modes). On a widescreen-only display such as an Apple Studio Display
(2560×1440, Wine lists only 16:9 modes) the list was then empty, and
pressing OK saved `640 480 8`, i.e. 8-bit colour (section 6).

```
mov   ecx, [esp+4]         ; mode {w, h, bpp}
cmp   byte [ecx+8], 32
jne   reject
imul  eax, [ecx], 3
imul  edx, [ecx+4], 4
cmp   eax, edx             ; 3w = 4h  (4:3)
je    ok
imul  eax, [ecx], 4
imul  edx, [ecx+4], 5
cmp   eax, edx             ; 4w = 5h  (5:4)
je    ok
imul  eax, [ecx], 9
imul  edx, [ecx+4], 16
cmp   eax, edx             ; 9w = 16h (16:9)
je    ok
imul  eax, [ecx], 10
imul  edx, [ecx+4], 16
cmp   eax, edx             ; 10w = 16h (16:10)
je    ok
reject: xor al, al
        ret 4
ok:     mov ecx, ebx       ; this
        jmp 0x586d30       ; original bpp check
```

---

## 6. 8-bit colour: banding and a garbled band at the cursor

Symptom: banding and wrong colours everywhere, and a full-width band of
garbled pixels at the height of the mouse pointer.

The game was running in an 8-bit palettised (P8) mode. When it sets up the
display driver it checks the driver's DirectDraw caps for the 3D flag
(`DDCAPS_3D`); GOG's wrapper doesn't report it under Wine, so the game took
the branch for drivers without 3D support and only offered 8-bit modes. Its
cursor thread, which draws the pointer straight onto the primary surface
about every 16 ms, then produced the garbled band.

**Fix (Armada.exe):** NOP the `je` at VA `0x58b11f` (`74 07` → `90 90`). The
game then lists 16- and 32-bit modes. Because GOG's default `ARMADA.PRF`
asks for `640 480 8`, the patch tool sets an 8-bit display line to
`1920 1080 32` (any other setting is kept); a mode the display doesn't offer
falls back to the first available one (section 1).

An unreleased test build switched the cursor thread's on-screen drawing off
(`0x475dbb`, `0x583165`) to get rid of the band; that only treated the
symptom, and the game runs with the thread on.

---

## 7. In-mission mouse

In a mission the game polls the mouse about 54 times a second on its own
thread (`0x477430`): `GetCursorPos`, movement = distance from the window
centre, `SetCursorPos` back to the centre. A poll whose point is outside the
window is ignored completely.

Under Wine on macOS the real pointer position changes only every 100–200 ms
(Wine returns a cached position until the window thread processes queued
macOS events, and the game's window thread is its render thread). Most
polls therefore saw no movement and the next a big jump, often outside the
window: slow, jerky scrolling and lost movement.

**Fix (armfix):** it hooks `GetCursorPos`/`SetCursorPos` in the game's import
table (after GOG's ddraw.dll has replaced them with its own, armfix chains
to the wrapper):

- `GetCursorPos` returns the centre plus the movement the game hasn't used
  yet, scaled by window width / 640 and `mouse=` (percent, `armfix.txt`),
  clamped to 60 % of the half window, so no movement is lost.
- `SetCursorPos` only really moves the pointer when it has drifted more than
  3/8 of the window height from the centre.
- On the window thread armfix calls `GetQueueStatus` regularly so Wine
  processes queued macOS pointer events sooner.

**macOS pointer reappearing.** After a stall of the window thread macOS
sometimes showed its own pointer over the game and it stayed. Wine's Mac
driver tracks whether it has hidden the pointer; a plain `SetCursor` /
`ShowCursor` from the game doesn't reach the driver while the show count is
negative (wineserver merges the queued cursor changes). armfix therefore, when
the game is in front and the cursor is hidden, briefly sets a transparent
cursor and raises the show count, and on the next frame restores both – so
the driver unhides and hides again and macOS hides its pointer. It does this
after a gap of more than 400 ms on the window thread and every 2 s.

---

## 8. Mouse wheel zoom and camera limits

The game has no wheel input; the camera zooms while keypad + or − is held
(`zoom_factor_plus/minus` in `Input.map`; key repeat is ignored, a key is
"held" between `WM_KEYDOWN` and `WM_KEYUP`). armfix turns each
`WM_MOUSEWHEEL` notch into holding the matching key for `wheel=` ms
(default 150; 0 off, negative reverses).

The zoom range comes from `RTS_CFG.h` (game folder): `OVERVIEW_MAX_HEIGHT`
(read into `0x608454`) and `OVERVIEW_MIN_HEIGHT` (`0x608458`); the clamp is
in `0x479480`. The original maximum of 700 zooms out little on a widescreen
display (1100 was too far: small objects disappear); with the minimum of 10
the camera can dip under the playfield, after which a drag-select box got
stuck and the 2D interface stopped responding. The patch tool sets 850 and
150.

---

## 9. Unit portrait shows only a dot

The selected unit's portrait (`WireframeIcon`, draw `0x48fb50`) is five
40×40 sprites `<race><unit>w1`…`w5` (`Sprites/gui_global.spr`, section
“Ship Wireframes”, e.g. `Textures/RGB/FWconst.tga`), one per subsystem,
drawn on top of each other in the same rectangle and tinted by subsystem
health. Each cell is mostly dark blue background with alpha 0. Only the last
part (w5, a few pixels) was visible: every part's background covered the
parts before it.

How the game makes that background transparent: these sprites use the
`interface` material, whose flag (material `+0x18` bit 0) means “create the
texture in the screen's pixel format” (device `+0x9c`, written at `0x5817a1`
and `0x584ad0`; 16-bit 565 here, no alpha). The loader (`0x59f379`) turns the
TGA alpha into a DirectDraw colour key; `SetTexture` (`0x582370`) switches
`COLORKEYENABLE` on, and the material's blend setter (`0x582480`) enables
the alpha test (`ALPHAREF 0x80`, `GREATEREQUAL`) with ONE/ZERO blending.

Through GOG's ddraw → Direct3D 9 wrapper and Wine's wined3d neither the
colour key nor the alpha test has any effect. Measured in the game: with
32-bit textures the render state during the portrait draw was alpha test on,
ref 0x80, func GE, and the locked texture had the correct alpha (0 for the
background, 255 for the lines) – yet the background was still drawn.

**Fix (armfix):**

1. Store A8R8G8B8 instead of the screen format at `0x5817a1`/`0x584ad0`, so
   these textures keep the TGA alpha.
2. Hook the blend setter `0x582480(src, dst, alphatest)`: when the alpha test
   is on with ONE/ZERO, use SRCALPHA/INVSRCALPHA. Alpha blending does work
   through the wrapper, and the art's alpha is either 0 or 255, so the result
   is the intended cut-out.

Neither change helps on its own.

---

## Diagnostic helpers used

- Porting Kit wrapper: `Info.plist` → `Debug Mode` = true,
  `WINEDEBUG` = `-plugplay,+win,+cursor` (or `+macdrv`), log in
  `Contents/SharedSupport/Logs/LastRunWine.log`.
- The game's own log: `GOG Games/Star Trek Armada/Logs/logfile.txt`.
- Window list from macOS (run from Terminal, start the game right after):

  ```swift
  import CoreGraphics
  let list = (CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]]) ?? []
  for w in list where ((w[kCGWindowOwnerName as String] as? String) ?? "").lowercased().contains("wine") {
      print(w[kCGWindowNumber as String]!, w[kCGWindowLayer as String]!,
            w[kCGWindowAlpha as String]!, w[kCGWindowBounds as String]!)
  }
  ```

## Open issues

- LAN multiplayer (TCP/IP) is untested under Wine/macOS; Internet
  multiplayer can't work (WON servers offline since 2004).
- No windowed mode (the game's `-window` switch mixes up window layers and
  input under Wine on macOS).
- 32-bit Wine prefixes and Windows versions other than XP 64-bit are untested.
- armfix finds new menus by polling every 250 ms, so a new sub-menu could take
  up to 250 ms to become clickable; in practice this was not noticeable.
- With Sikarugir's wined3d the game sometimes stalls for seconds in large
  battles; a wined3d built from Wine 11.23 didn't (see CONFIGURATION.md,
  *Developer's test machine*). Not shipped.
- Under the Vulkan renderer with Sikarugir's wined3d the COMM/MENU buttons
  sometimes disappeared (not seen with the 11.23 build); a few black
  rectangles show in the viewscreen panel.
