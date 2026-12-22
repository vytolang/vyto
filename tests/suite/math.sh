#!/bin/sh
# vyto/geom, float semantics, vyto/math, vyto/geo, the Android manifest
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/math.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/geom: Vec2/Vec3/Vec4 value types (pure Vyto — always runs) ---
got=$(./vytoc run tests/fixtures/geom_vec.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geom_vec.expected)" ]; then
    echo "PASS geom_vec"
else
    echo "FAIL geom_vec"
    echo "--- expected ---"; cat tests/fixtures/geom_vec.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geom: Mat4 transforms, inverse, projections (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geom_mat.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geom_mat.expected)" ]; then
    echo "PASS geom_mat"
else
    echo "FAIL geom_mat"
    echo "--- expected ---"; cat tests/fixtures/geom_mat.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geom/quat: orientation, slerp, Mat4 cross-checks (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geom_quat.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geom_quat.expected)" ]; then
    echo "PASS geom_quat"
else
    echo "FAIL geom_quat"
    echo "--- expected ---"; cat tests/fixtures/geom_quat.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- float semantics: literals, comparison, rounding, transcendentals, the
#     inf/nan edges and str() round-tripping. 90 assertions, pure Vyto, and it
#     lives in apps/ only because that is where it was written — it is a
#     language test, not an app, so it runs here rather than with the app
#     builds. Sub-second, unlike the large apps make test deliberately skips. ---
got=$(./vytoc run apps/float_paranoia.vt 2>&1)
if [ "$got" = "$(cat apps/float_paranoia.expected)" ]; then
    echo "PASS float_paranoia"
else
    echo "FAIL float_paranoia"
    printf '%s\n' "$got" | grep '^FAIL' | head -20
    fail=1
fi

# --- vyto/math/stats: descriptive statistics over float[]/int[] (pure Vyto) ---
got=$(./vytoc run tests/fixtures/math_stats.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/math_stats.expected)" ]; then
    echo "PASS math_stats"
else
    echo "FAIL math_stats"
    echo "--- expected ---"; cat tests/fixtures/math_stats.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/math/algebra: general N×M matrices, arbitrary-length vectors
#     (pure Vyto) ---
got=$(./vytoc run tests/fixtures/math_algebra.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/math_algebra.expected)" ]; then
    echo "PASS math_algebra"
else
    echo "FAIL math_algebra"
    echo "--- expected ---"; cat tests/fixtures/math_algebra.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/math/algebra: inverting a singular matrix panics. Grep-style
#     rather than a golden, because a panic aborts the process and truncates
#     stdout — same pattern as the mmap_guards checks below. ---
if ./vytoc run tests/fixtures/math_algebra.vt -- singular 2>&1 | grep -q "Matrix.inverted: singular matrix"; then
    echo "PASS math_algebra_singular"
else
    echo "FAIL math_algebra_singular (expected a singular-matrix panic)"
    fail=1
fi

# --- vyto/geo: coords, datums, spherical measures, BBox (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geo_math.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geo_math.expected)" ]; then
    echo "PASS geo_math"
else
    echo "FAIL geo_math"
    echo "--- expected ---"; cat tests/fixtures/geo_math.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geo: ECEF, ENU basis, slerp, ray intersection (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geo_3d.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geo_3d.expected)" ]; then
    echo "PASS geo_3d"
else
    echo "FAIL geo_3d"
    echo "--- expected ---"; cat tests/fixtures/geo_3d.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geo: Geometry, area/length, point-in-polygon, simplify (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geo_shape.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geo_shape.expected)" ]; then
    echo "PASS geo_shape"
else
    echo "FAIL geo_shape"
    echo "--- expected ---"; cat tests/fixtures/geo_shape.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geo: projections and the slippy-map tile scheme (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geo_tiles.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geo_tiles.expected)" ]; then
    echo "PASS geo_tiles"
else
    echo "FAIL geo_tiles"
    echo "--- expected ---"; cat tests/fixtures/geo_tiles.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/geo: GeoJSON reader and encoded polyline codec (pure Vyto) ---
got=$(./vytoc run tests/fixtures/geo_format.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/geo_format.expected)" ]; then
    echo "PASS geo_format"
else
    echo "FAIL geo_format"
    echo "--- expected ---"; cat tests/fixtures/geo_format.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/mobile/android/manifest: the generated AndroidManifest.xml.
#     Pure Vyto with no shim behind it, so it runs in the toolchain-free suite —
#     which matters, because the only other thing that exercises this module is
#     build-apk.sh, and that needs an SDK. A wrong manifest is caught on a
#     device or not at all. ---
got=$(./vytoc run tests/fixtures/android_manifest.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/android_manifest.expected)" ]; then
    echo "PASS android_manifest"
else
    echo "FAIL android_manifest"
    echo "--- expected ---"; cat tests/fixtures/android_manifest.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

exit $fail
