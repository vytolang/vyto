#!/bin/sh
# vyto/gfx and the apps built on it
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/gfx.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/gfx: blend2d Canvas -> blitPtr (gated on the prebuilt lib) ---
if [ -f lib/vyto/gfx/native/linux-x64/libblend2d.so ]; then
    gfx_bin=apps/gfxdemo/.vyto-cache/gfxdemo_test
    if ./vytoc build apps/gfxdemo/gfxdemo.vt -o "$gfx_bin" >/dev/null 2>&1; then
        got=$(VS_HEADLESS=1 VS_EVENTS=/dev/null "$gfx_bin" 2>&1)
        if echo "$got" | grep -q "gfx demo painted"; then
            echo "PASS gfx_canvas_blit"
        else
            echo "FAIL gfx_canvas_blit (got: $got)"
            fail=1
        fi
    else
        echo "FAIL gfx_canvas_blit (build failed)"
        fail=1
    fi
    # GfxPainter finds medium/bold siblings for both naming schemes. Inter's
    # "-Regular" scheme used to load one face and draw every weight as regular.
    got=$(VS_HEADLESS=1 ./vytoc run tests/fixtures/gfx_font_weights.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/gfx_font_weights.expected)" ]; then
        echo "PASS gfx_font_weights"
    else
        echo "FAIL gfx_font_weights"
        echo "--- expected ---"; cat tests/fixtures/gfx_font_weights.expected
        echo "--- got ---"; echo "$got"
        fail=1
    fi
    # A shadow's colour alpha is its opacity (it was ignored until 2026-11).
    got=$(VS_HEADLESS=1 ./vytoc run tests/fixtures/gfx_shadow_alpha.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/gfx_shadow_alpha.expected)" ]; then
        echo "PASS gfx_shadow_alpha"
    else
        echo "FAIL gfx_shadow_alpha"
        echo "--- expected ---"; cat tests/fixtures/gfx_shadow_alpha.expected
        echo "--- got ---"; echo "$got"
        fail=1
    fi
    # A shadow computed only inside the clip is pixel-identical to a whole one.
    got=$(VS_HEADLESS=1 ./vytoc run tests/fixtures/gfx_shadow_clip.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/gfx_shadow_clip.expected)" ]; then
        echo "PASS gfx_shadow_clip"
    else
        echo "FAIL gfx_shadow_clip"
        echo "--- expected ---"; cat tests/fixtures/gfx_shadow_clip.expected
        echo "--- got ---"; echo "$got"
        fail=1
    fi
    # vyto/ui rendered through GfxPainter (blend2d rich tier)
    uigfx_bin=apps/uigfx/.vyto-cache/uigfx_test
    if ./vytoc build apps/uigfx/uigfx.vt -o "$uigfx_bin" >/dev/null 2>&1; then
        printf 'close\n' > tests/tmp/uigfx.events
        got=$(VS_HEADLESS=1 VS_EVENTS=tests/tmp/uigfx.events "$uigfx_bin" 2>&1)
        if echo "$got" | grep -q "uigfx done"; then
            echo "PASS gfx_ui_painter"
        else
            echo "FAIL gfx_ui_painter (got: $got)"
            fail=1
        fi
    else
        echo "FAIL gfx_ui_painter (build failed)"
        fail=1
    fi
    # motion gallery: 13 animation tiles exercising transforms/paths/gradients/
    # anim on a raw Surface loop (scripted events end in close so it exits)
    motion_bin=apps/motiondemo/.vyto-cache/motiondemo_test
    if ./vytoc build apps/motiondemo/motiondemo.vt -o "$motion_bin" >/dev/null 2>&1; then
        got=$(VS_HEADLESS=1 VS_EVENTS=apps/motiondemo/motiondemo.events "$motion_bin" 2>&1)
        if echo "$got" | grep -q "motion gallery ready"; then
            echo "PASS motion_demo"
        else
            echo "FAIL motion_demo (got: $got)"
            fail=1
        fi
    else
        echo "FAIL motion_demo (build failed)"
        fail=1
    fi
    # VoltPhone: the iOS-skin shell over Icon/Avatar/Image. Nothing covered it
    # before, and it silently rotted out of compiling as Rect/Size went
    # sub-pixel. The scripted events tap into all three screens and back out
    # again, and VOLTPHONE_TRACE makes the app name each screen it shows — a
    # tap that misses leaves the app happily on the screen it was already
    # showing, which an exit-status check cannot tell from a working tap.
    iphone_bin=apps/iphone/.vyto-cache/iphone_test
    if ./vytoc build apps/iphone/iphone.vt -o "$iphone_bin" >/dev/null 2>&1; then
        got=$(VOLTPHONE_TRACE=1 VS_HEADLESS=1 VS_EVENTS=apps/iphone/iphone.events \
              "$iphone_bin" 2>&1)
        want="screen home
screen settings
screen home
screen contacts
screen home
screen photos
screen home
voltphone closed"
        if [ "$got" = "$want" ]; then
            echo "PASS app_iphone_runs"
        else
            echo "FAIL app_iphone_runs (got: $got)"
            fail=1
        fi
    else
        echo "FAIL app_iphone_runs (build failed)"
        fail=1
    fi
    # --bundle: one self-contained exe, no libblend2d.so/libstdc++ alongside
    if [ -f lib/vyto/gfx/native/linux-x64/libblend2d.a ]; then
        bnd_bin=apps/uigfx/.vyto-cache/uigfx_bundled
        if ./vytoc build apps/uigfx/uigfx.vt --bundle -o "$bnd_bin" >/dev/null 2>&1 &&
           ! ldd "$bnd_bin" 2>/dev/null | grep -qiE "blend2d|stdc\+\+"; then
            echo "PASS gfx_bundle_static"
        else
            echo "FAIL gfx_bundle_static (blend2d/stdc++ still dynamic or build failed)"
            fail=1
        fi
    else
        echo "SKIP gfx_bundle_static (no libblend2d.a)"
    fi
    # gfx_image_load_bytes: in-memory decode (no curl/network) backing
    # Image/Avatar's http:// loading path — see vyto/gfx/painter.vt's
    # load_image_url and lib/vyto/net.
    got=$(./vytoc run tests/fixtures/gfx_load_bytes.vt 2>&1)
    if [ "$got" = "w=300 h=300" ]; then
        echo "PASS gfx_load_bytes"
    else
        echo "FAIL gfx_load_bytes (got: $got)"
        fail=1
    fi
    # vyto/media/image/decode: encode with stb, decode with blend2d, compare
    # every pixel. Gated here because decoding is the half that needs blend2d;
    # the encoder is covered by examples/111_image.vt, which runs everywhere.
    # This is also the only check on gfx_image_copy_pixels, which un-premultiplies
    # blend2d's PRGB32 — get that wrong and every translucent pixel darkens.
    got=$(./vytoc run tests/fixtures/image_decode.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/image_decode.expected)" ]; then
        echo "PASS image_decode"
    else
        echo "FAIL image_decode"
        echo "--- expected ---"; cat tests/fixtures/image_decode.expected
        echo "--- got ---"; printf '%s\n' "$got"
        fail=1
    fi
    # Canvas.resize must REUSE the parsed typefaces. Rebuilding the canvas
    # instead re-parses every TTF on every step of a drag-resize, which no
    # geometry golden can see — they assert what was drawn, never what it cost.
    got=$(./vytoc run tests/fixtures/gfx_resize_fonts.vt 2>&1)
    if [ "$got" = "ok" ]; then
        echo "PASS gfx_resize_fonts"
    else
        echo "FAIL gfx_resize_fonts (got: $got)"
        fail=1
    fi
else
    echo "SKIP gfx_canvas_blit (no libblend2d — run lib/vyto/gfx/native/build-blend2d.sh)"
    echo "SKIP image_decode (no libblend2d — the encoder half runs in 111_image)"
    echo "SKIP gfx_resize_fonts (no libblend2d)"
fi

exit $fail
