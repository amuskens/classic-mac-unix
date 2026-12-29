# Expedition toolbar button design

![Button states and toolbar mockup](expedition-buttons-v1.png)

Generated with the built-in ImageGen tool on 29 December 2026, using
Expedition's brass-and-blue compass artwork as a style reference.

This is a design reference for Back, Forward, Reload, Stop, and Home,
including normal, pressed, disabled, and monochrome treatments. Reload and
Stop occupy the same toolbar position. The sheet includes an enlarged
toolbar and a small-scale preview.

The native implementation in `desktop/src/web_toolbar.h` redraws the
symbols on a 16×16 pixel grid, with 26×22 button faces. It uses the desktop's
indexed palette and a separate monochrome treatment. `desktop/src/web.c`
wires the buttons into navigation, loading, and press tracking. Four
uniform buttons leave more room for the address field in the existing
26-pixel toolbar. The generated sheet remains the design reference;
the application draws its small native sprites without loading a PNG.

## Native rendering

![Native toolbar button states](expedition-buttons-native.png)

Actual-size buttons, left to right: Back, Forward, Reload, Home, Stop.
Rows: raised, pressed, disabled, and monochrome. Reload and Stop share
one button in the browser.

## In the browser

![Expedition home page with the native toolbar](expedition-toolbar-home.png)

The Linux host render shows the actual browser view at 520×360. Back and
Forward are disabled on the initial home page; the address field starts
immediately after the four compact buttons.

The [loading view](expedition-toolbar-loading.png) shows the same Reload
button replaced by Stop while a request is pending.

## Validation

The `test_web` suite drives the same view and event handlers used by the
application. Its toolbar checks cover Back, Forward, Reload/Stop, Home,
disabled history buttons, dragging out and back in, release over another
button, cancellation, deactivation, address-field clicks, and partial
redraw consistency in color and monochrome.

On 29 December 2026, the Linux build succeeded and both suite runs passed
all toolbar and functional checks. Each run reported one failure in the
existing long-attribute parser timing check: 5.72 seconds initially and
2.13 seconds on rerun, against its 2-second limit. The screenshots above
come from these runs; the full suite is not recorded as green.

Run on Linux from the repository root:

```sh
make -C desktop obj/test_web
mkdir -p desktop/obj/shots
desktop/obj/test_web desktop/tests/web desktop/tests/pics desktop/obj/shots
```

## Generation prompt

Use case: ui-mockup. Create a polished, practical pixel-art UI button design sheet for Expedition, a small native web browser for a classic Macintosh-style Linux desktop. The attached compass image is a STYLE REFERENCE ONLY: Expedition's identity is a pocket compass with a brass rim, blue dial, red-and-white needle. Do not copy the whole reference sheet into the output. Design a coherent set of actual toolbar buttons that suit System 7 / early Platinum UI, compact enough for a 640x480 screen and a 26-pixel-high toolbar. This is a pixel-art design presentation, not a modern web app. Main content: a carefully aligned 5-column by 4-row matrix. Column titles verbatim: Back, Forward, Reload, Stop, Home. Row titles verbatim: Normal, Pressed, Disabled, Monochrome. Each cell contains ONE enlarged view of a small button, same dimensions and alignment, with one clearly readable simple icon: Back = solid left arrow; Forward = solid right arrow; Reload = clockwise curved arrow; Stop = red octagon with white stop square; Home = simple small house with blue roof and warm cream walls. Default button faces light warm gray with thin black pixel outlines, one-pixel white upper/left bevel and dark gray lower/right bevel. Pressed buttons visibly inset, icon shifted one logical pixel down/right; disabled buttons visibly desaturated gray with reduced contrast; monochrome row uses strictly black/white pixels and patterned dithering, never gray or color. Normal navigation icons deep blue with restrained light-blue highlights; warm brass accent only where useful. Prioritize readable silhouettes over decoration. All artwork looks hand placed on a low-resolution pixel grid, rendered enlarged with nearest-neighbor sharp square pixels, no smoothing. At bottom, show an enlarged but compact Expedition browser toolbar mockup with Back, Forward, Reload, Home buttons followed by a long white address field showing 'https://example.org'. Small caption explaining 'Reload changes to Stop while loading'. Also show a tiny native-scale toolbar strip below to demonstrate legibility. Header text exactly 'Expedition' and smaller subtitle 'Toolbar button design'. Quiet off-white board background, generous orderly spacing, professional restrained presentation, modest bitmap-style typography. Avoid gradients, glossy modern 3D, soft shadows, rounded pill buttons, mobile UI, elaborate illustrations, excessive compass ornamentation, duplicated symbols, extra invented browser features. The design must feel immediately usable alongside the reference compass. Single landscape design board, precise layout, clean visual hierarchy.
