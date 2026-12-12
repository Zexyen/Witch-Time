#!/usr/bin/env bash
# Builds and runs the standalone C unit tests in parallel, compiling shared runtime objects once.
# Usage: tests/run.sh [test_name...]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

CC="${CC:-clang}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
TMP="$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/wt-tests.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

FILTERS=("$@")
want() {
    if [ "${#FILTERS[@]}" -eq 0 ]; then return 0; fi
    local f
    for f in "${FILTERS[@]}"; do
        if [ "$f" = "$1" ] || [ "${f%_test}" = "${1%_test}" ]; then return 0; fi
    done
    return 1
}

# Build only the shared runtime objects needed by the selected tests, in parallel.
obj_pids=()
obj_names=()
build_obj() {
    local name="$1"; shift
    "$@" >"$TMP/obj_$name.log" 2>&1 &
    obj_pids+=("$!")
    obj_names+=("$name")
}

need_mx=0; need_tex=0; need_plat=0
for t in mx_loop_guard mx_prev mx_quad; do want "$t" && need_mx=1; done
for t in bc7_encode bc3_encode prompts; do want "$t" && need_tex=1; done
for t in plat_ww plat_selftest pcmenu_selftest kb_rebind; do want "$t" && need_plat=1; done

[ "$need_mx" = 1 ] && build_obj mx_translate "$CC" -O2 -Wall -I runtime -c runtime/mx_translate.c -o "$TMP/mx_translate.o"
[ "$need_tex" = 1 ] && build_obj tex_decode "$CC" -O2 -I runtime -c runtime/tex_decode.c -o "$TMP/tex_decode.o"
[ "$need_plat" = 1 ] && build_obj plat_posix "$CC" -O2 -Wall -I runtime -I runtime/posix -c runtime/plat_posix.c -o "$TMP/plat_posix.o"

for i in "${!obj_pids[@]}"; do
    if ! wait "${obj_pids[$i]}"; then
        echo "FAIL compile ${obj_names[$i]}.o:"
        cat "$TMP/obj_${obj_names[$i]}.log"
        exit 1
    fi
done

# Feature checks for optional tests.
has_embed=0
if printf 'static const unsigned char b[] = {\n#embed "tests/run.sh" limit(1)\n};\n' | "$CC" -Wno-c23-extensions -fsyntax-only -x c - >/dev/null 2>&1; then
    has_embed=1
fi
has_sdl3=0
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3 2>/dev/null; then
    has_sdl3=1
fi

test_pids=()
test_names=()
skipped=()

throttle() {
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do
        sleep 0.05
    done
}

run_test() {
    local name="$1" cmd="$2"
    want "$name" || return 0
    throttle
    (
        set -euo pipefail
        eval "$cmd"
    ) >"$TMP/$name.log" 2>&1 &
    test_pids+=("$!")
    test_names+=("$name")
}

skip_test() {
    local name="$1" why="$2"
    want "$name" || return 0
    skipped+=("$name ($why)")
}

# Start the slowest tests first so they overlap with the quick ones.
if [ "$has_embed" = 1 ]; then
    run_test pcmenu_selftest \
        '"$CC" -O2 -Wno-c23-extensions -D_GNU_SOURCE "-D__declspec(x)=" -I runtime/posix -I runtime -I runtime/gen tests/pcmenu_selftest.c runtime/gfx_options.c "$TMP/plat_posix.o" -lm -lpthread -o "$TMP/pcmenu_selftest" && mkdir -p "$TMP/pcmenu_out" && "$TMP/pcmenu_selftest" "$TMP/pcmenu_out"'
else
    skip_test pcmenu_selftest "compiler lacks #embed"
fi

run_test achievements \
    '"$CC" -O2 -Wall -I runtime -I runtime/third_party/rl_achievements/include -I runtime/third_party/rl_achievements/third_party/cjson -I runtime/third_party/rl_achievements/third_party/rcheevos/include -I runtime/third_party/rl_achievements/third_party/rcheevos/src -DRC_DISABLE_LUA "-D__declspec(x)=" -DWT_VERSION="\"v0.15.0\"" tests/achievements_test.c runtime/third_party/rl_achievements/src/rl_achievements.c runtime/third_party/rl_achievements/third_party/cjson/cJSON.c runtime/third_party/rl_achievements/third_party/rcheevos/src/runtime/*.c runtime/third_party/rl_achievements/third_party/rcheevos/src/util/*.c -lm -o "$TMP/achievements_test" && "$TMP/achievements_test"'

run_test plat_hash \
    '"$CC" -O2 -Wall -I runtime tests/plat_hash_test.c -lcrypto -o "$TMP/plat_hash_test" && "$TMP/plat_hash_test"'

if [ "$(uname -m)" = "x86_64" ]; then
    run_test soft_fmaf \
        '"$CC" -O1 -DSOFT_FMAF_TEST -x c runtime/soft_fmaf.h -o "$TMP/soft_fmaf_test" && "$TMP/soft_fmaf_test"'
else
    skip_test soft_fmaf "x86_64 only"
fi

run_test language \
    '"$CC" -O1 -w -I runtime -I runtime/posix tests/language_test.c -o "$TMP/language_test" && "$TMP/language_test"'

run_test tex_pack \
    '"$CC" -O2 -Wall -I runtime tests/tex_pack_test.c runtime/tex_pack.c -o "$TMP/tex_pack_test" && mkdir -p "$TMP/tex_pack_wd" && (cd "$TMP/tex_pack_wd" && "$TMP/tex_pack_test")'

run_test bc7_encode \
    '"$CC" -O2 -I runtime tests/bc7_encode_test.c "$TMP/tex_decode.o" -lm -o "$TMP/bc7_encode_test" && "$TMP/bc7_encode_test"'

run_test bc3_encode \
    '"$CC" -O2 -I runtime tests/bc3_encode_test.c "$TMP/tex_decode.o" -lm -o "$TMP/bc3_encode_test" && "$TMP/bc3_encode_test"'

run_test prompts \
    '"$CC" -O2 -I runtime tests/prompts_test.c runtime/prompts.c "$TMP/tex_decode.o" -lm -o "$TMP/prompts_test" && "$TMP/prompts_test"'

run_test mx_loop_guard \
    '"$CC" -O2 -Wall -I runtime tests/mx_loop_guard_test.c "$TMP/mx_translate.o" -o "$TMP/mx_loop_guard_test" && "$TMP/mx_loop_guard_test" && "$TMP/mx_loop_guard_test" old'

run_test mx_prev \
    '"$CC" -O2 -Wall -I runtime tests/mx_prev_test.c "$TMP/mx_translate.o" -o "$TMP/mx_prev_test" && "$TMP/mx_prev_test"'

run_test mx_quad \
    '"$CC" -O2 -Wall -I runtime tests/mx_quad_test.c "$TMP/mx_translate.o" -o "$TMP/mx_quad_test" && "$TMP/mx_quad_test"'

run_test mv_match \
    '"$CC" -O2 -Wall -I runtime tests/mv_match_test.c -o "$TMP/mv_match_test" && "$TMP/mv_match_test"'

run_test plat_ww \
    '"$CC" -O2 -Wall -I runtime -I runtime/posix tests/plat_ww_test.c "$TMP/plat_posix.o" -lm -ldl -pthread -o "$TMP/plat_ww_test" && "$TMP/plat_ww_test"'

run_test plat_selftest \
    '"$CC" -O2 -D_GNU_SOURCE -I runtime/posix -I runtime tests/plat_selftest.c "$TMP/plat_posix.o" -lm -ldl -pthread -o "$TMP/plat_selftest" && "$TMP/plat_selftest"'

run_test scene_step \
    '"$CC" -O2 -Wall -I runtime tests/scene_step_test.c -o "$TMP/scene_step_test" && "$TMP/scene_step_test"'

run_test rebind \
    '"$CC" -O2 -Wall -I runtime tests/rebind_test.c -o "$TMP/rebind_test" && "$TMP/rebind_test"'

run_test mouse_spin \
    '"$CC" -O2 -Wall -I runtime tests/mouse_spin_test.c -lm -o "$TMP/mouse_spin_test" && "$TMP/mouse_spin_test"'

run_test debug_cmd \
    '"$CC" -O2 -Wall -I runtime tests/debug_cmd_test.c -o "$TMP/debug_cmd_test" && "$TMP/debug_cmd_test"'

run_test training_mod \
    '"$CC" -O2 -Wall -I runtime tests/training_mod_test.c -o "$TMP/training_mod_test" && "$TMP/training_mod_test"'

run_test mods_ini \
    '"$CC" -O2 -Wall -I runtime tests/mods_ini_test.c -o "$TMP/mods_ini_test" && "$TMP/mods_ini_test"'

run_test quad_walk \
    '"$CC" -O2 -Wall -I runtime tests/quad_walk_test.c -o "$TMP/quad_walk_test" && "$TMP/quad_walk_test"'

run_test rs_pyramid \
    '"$CC" -O2 -Wall -I runtime tests/rs_pyramid_test.c -o "$TMP/rs_pyramid_test" && "$TMP/rs_pyramid_test"'

run_test fsr_dither \
    '"$CC" -O2 -Wall -I runtime tests/fsr_dither_test.c -o "$TMP/fsr_dither_test" && "$TMP/fsr_dither_test"'

run_test presence \
    '"$CC" -O2 -Wall -I runtime -I runtime/posix "-D__declspec(x)=" tests/presence_test.c -lpthread -o "$TMP/presence_test" && "$TMP/presence_test"'

if [ "$has_sdl3" = 1 ]; then
    run_test kb_rebind \
        '"$CC" -O2 -Wall -Wextra -D_GNU_SOURCE "-D__declspec(x)=" -I runtime/posix -I runtime tests/kb_rebind_test.c runtime/nnpad_sdl.c "$TMP/plat_posix.o" $(pkg-config --cflags --libs sdl3) -lm -lpthread -o "$TMP/kb_rebind_test" && "$TMP/kb_rebind_test"'
else
    skip_test kb_rebind "SDL3 not found"
fi

passed=0
failed=0
for i in "${!test_pids[@]}"; do
    name="${test_names[$i]}"
    if wait "${test_pids[$i]}"; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAIL $name:"
        cat "$TMP/$name.log"
    fi
done

for s in "${skipped[@]}"; do
    echo "SKIP $s"
done

echo "C tests: $passed passed, $failed failed, ${#skipped[@]} skipped"
if [ "$failed" -ne 0 ] || [ $((passed + ${#skipped[@]})) -eq 0 ]; then
    exit 1
fi
