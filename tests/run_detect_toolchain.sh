#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# Which Clang builtin headers apiary_detect_toolchain() hands apiary.
#
# They must be the ones for apiary's own libclang: the intrinsics headers call
# builtins by name, and another major's can name one it does not have. So the
# helper takes apiary's own when apiary reports them, borrows a Clang's only
# when it does not (warning when that Clang's major differs), and says so when
# it finds none. Where the compiler's whole search list is forwarded (macOS,
# Windows), its builtin directory keeps its place, ahead of the SDK headers
# that #include_next past it, but holds apiary's headers instead.
#
# The apiary and compiler here are stand-in scripts, so each case is exact and
# needs no particular toolchain installed.
#
# Invocation:
#     run_detect_toolchain.sh <source-dir> <cmake>

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <source-dir> <cmake>" >&2
    exit 64
fi

readonly SRC="$1"
readonly CMAKE="$2"
readonly FIXTURE="${SRC}/tests/fixtures/detect_toolchain"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
assert_contains() { grep -qE -- "$2" "$1" || { echo "--- $1 ---" >&2; cat "$1" >&2; fail "expected in $1: $2"; }; }
assert_absent()   { ! grep -qE -- "$2" "$1" || { echo "--- $1 ---" >&2; cat "$1" >&2; fail "forbidden in $1: $2"; }; }
# Paths hold regex operators (the + of c++), so results are matched literally.
assert_line()     { grep -qxF -- "-- $2" "$1" || { echo "--- $1 ---" >&2; cat "$1" >&2; fail "expected line in $1: $2"; }; }

# apiary's own builtin headers, and a Clang 21 whose builtin directory is also
# on its include search list, as Apple's and conda's are.
readonly OWN="${WORK}/apiary-prefix/lib/clang/23"
readonly CLANG21="${WORK}/clang21/lib/clang/21"
readonly LIBCXX="${WORK}/clang21/include/c++/v1"
mkdir -p "${OWN}/include" "${CLANG21}/include" "${LIBCXX}"
touch "${OWN}/include/stddef.h" "${CLANG21}/include/stddef.h"

# apiary --print-resource-dir: prints $1, and fails when it holds no headers.
fake_apiary() {
    cat > "$1" <<SH
#!/bin/sh
echo "$2"
[ -f "$2/include/stddef.h" ]
SH
    chmod +x "$1"
}
fake_apiary "${WORK}/apiary-own" "${OWN}"
fake_apiary "${WORK}/apiary-none" "${WORK}/apiary-prefix/lib/clang/none"

# A clang++ (or g++) that answers -print-resource-dir and the -E -v probe,
# whose search list ends in <sysroot>/usr/include when given -isysroot. It
# records each probe's arguments, one run per line, in $WORK/cxx-args.
fake_cxx() {
    cat > "$1" <<SH
#!/bin/sh
echo "\$*" >> "${WORK}/cxx-args"
sysroot=""
prev=""
for arg in "\$@"; do
    [ "\$prev" = "-isysroot" ] && sysroot="\$arg"
    prev="\$arg"
done
case "\$*" in
  *-print-resource-dir*) echo "${CLANG21}" ;;
  *) {
       printf '#include <...> search starts here:\n ${LIBCXX}\n ${CLANG21}/include\n'
       [ -n "\$sysroot" ] && printf ' %s/usr/include\n' "\$sysroot"
       printf 'End of search list.\n'
     } >&2 ;;
esac
SH
    chmod +x "$1"
}
mkdir -p "${WORK}/bin"
fake_cxx "${WORK}/bin/clang++"
fake_cxx "${WORK}/bin/g++"

configure() {
    local name="$1"; shift
    rm -f "${WORK}/cxx-args"
    # No conda env: the helper would otherwise look for its clang++. No SDKROOT
    # either, which conda's clang activation exports: CMake seeds
    # CMAKE_OSX_SYSROOT from it, and the probe then adds that SDK's headers.
    env -u CONDA_PREFIX -u SDKROOT "${CMAKE}" -S "${FIXTURE}" -B "${WORK}/build-${name}" \
        -DAPIARY_HELPERS="${SRC}/cmake/ApiaryHelpers.cmake" "$@" >"${WORK}/${name}.log" 2>&1 \
        || { cat "${WORK}/${name}.log" >&2; fail "${name}: configure failed"; }
}

# ── apiary reports its own: used, over the compiler's ─────────────────────────
configure own -DFAKE_APIARY="${WORK}/apiary-own" -DFAKE_CXX="${WORK}/bin/clang++"
assert_line     "${WORK}/own.log" "RESULT resource-dir=${OWN}"
assert_absent   "${WORK}/own.log" "CMake Warning"
# Where the whole list is forwarded, Clang 21's builtin dir becomes apiary's,
# in the same place; elsewhere only the C++ library dirs are.
if [[ "$(uname -s)" == Darwin ]]; then
    assert_line "${WORK}/own.log" "RESULT flags=-resource-dir;${OWN};-isystem;${LIBCXX};-isystem;${OWN}/include"
else
    assert_line "${WORK}/own.log" "RESULT flags=-resource-dir;${OWN};-isystem;${LIBCXX}"
fi

# ── apiary has none: Clang 21's are borrowed, with a warning ─────────────────
configure borrow -DFAKE_APIARY="${WORK}/apiary-none" -DFAKE_CXX="${WORK}/bin/clang++"
assert_line     "${WORK}/borrow.log" "RESULT resource-dir=${CLANG21}"
assert_contains "${WORK}/borrow.log" "no Clang 23 builtin headers were found"
assert_contains "${WORK}/borrow.log" "borrows Clang 21's"
if [[ "$(uname -s)" == Darwin ]]; then
    assert_line "${WORK}/borrow.log" "RESULT flags=-resource-dir;${CLANG21};-isystem;${LIBCXX};-isystem;${CLANG21}/include"
else
    assert_line "${WORK}/borrow.log" "RESULT flags=-resource-dir;${CLANG21};-isystem;${LIBCXX}"
fi

# ── macOS: the probe uses the SDK the project builds against ────────────────
if [[ "$(uname -s)" == Darwin ]]; then
    mkdir -p "${WORK}/sdk/usr/include"
    configure sysroot -DFAKE_APIARY="${WORK}/apiary-own" -DFAKE_CXX="${WORK}/bin/clang++" \
        -DCMAKE_OSX_SYSROOT="${WORK}/sdk"
    assert_line "${WORK}/sysroot.log" \
        "RESULT flags=-resource-dir;${OWN};-isystem;${LIBCXX};-isystem;${OWN}/include;-isystem;${WORK}/sdk/usr/include"
fi

# ── Include dirs the project compiles with come from its flags ──────────────
# Not from $CONDA_PREFIX, the environment active in the shell, which need not
# be the project's: a conda compiler puts its own in CMAKE_CXX_FLAGS.
mkdir -p "${WORK}/shell-env/include" "${WORK}/flags-a" "${WORK}/flags-b"
CONDA_PREFIX="${WORK}/shell-env" env -u SDKROOT "${CMAKE}" -S "${FIXTURE}" -B "${WORK}/build-cxxflags" \
    -DAPIARY_HELPERS="${SRC}/cmake/ApiaryHelpers.cmake" \
    -DFAKE_APIARY="${WORK}/apiary-own" -DFAKE_CXX="${WORK}/bin/clang++" \
    "-DCMAKE_CXX_FLAGS=-O2 -isystem ${WORK}/flags-a -I${WORK}/flags-b" >"${WORK}/cxxflags.log" 2>&1 \
    || { cat "${WORK}/cxxflags.log" >&2; fail "cxxflags: configure failed"; }
if [[ "$(uname -s)" == Darwin ]]; then
    tail_flags=";-isystem;${OWN}/include"
else
    tail_flags=""
fi
assert_line "${WORK}/cxxflags.log" \
    "RESULT flags=-resource-dir;${OWN};-isystem;${WORK}/flags-a;-isystem;${WORK}/flags-b;-isystem;${LIBCXX}${tail_flags}"

# ── Neither apiary nor a Clang has any: said so ──────────────────────────────
configure none -DFAKE_APIARY="${WORK}/apiary-none" -DFAKE_CXX="${WORK}/bin/g++"
assert_line     "${WORK}/none.log" "RESULT resource-dir="
assert_contains "${WORK}/none.log" "no Clang builtin headers \(stddef.h, the intrinsics\) were found"

# A configure that must fail, with its log kept for the assertions.
configure_fails() {
    local name="$1"; shift
    if env -u CONDA_PREFIX -u SDKROOT "${CMAKE}" -S "${FIXTURE}" -B "${WORK}/build-${name}" \
        -DAPIARY_HELPERS="${SRC}/cmake/ApiaryHelpers.cmake" "$@" >"${WORK}/${name}.log" 2>&1; then
        cat "${WORK}/${name}.log" >&2
        fail "${name}: configure succeeded"
    fi
}

own=(-DFAKE_APIARY="${WORK}/apiary-own" -DFAKE_CXX="${WORK}/bin/clang++")

# ── A binding set without MODULE is refused ─────────────────────────────────
configure_fails nomodule "${own[@]}" -DADD_BINDINGS_WITHOUT_MODULE=ON
assert_contains "${WORK}/nomodule.log" "apiary_add_bindings\(probe\): MODULE is required"

# ── MAX_DEFS_PER_TU is refused, naming NUM_TU ───────────────────────────────
configure_fails maxdefs "${own[@]}" -DADD_BINDINGS_WITH_MAX_DEFS=ON
assert_contains "${WORK}/maxdefs.log" "MAX_DEFS_PER_TU was removed in Apiary"

# ── The probe runs in the standard given, else the project's, else none ─────
configure std_probe_given "${own[@]}"
assert_contains "${WORK}/cxx-args" "-std=c\+\+20 -E"
configure std_probe_cache "${own[@]}" -DDETECT_WITHOUT_STANDARD=ON -DCMAKE_CXX_STANDARD=23
assert_contains "${WORK}/cxx-args" "-std=c\+\+23 -E"
configure std_probe_none "${own[@]}" -DDETECT_WITHOUT_STANDARD=ON
assert_contains "${WORK}/cxx-args" "-E -x c\+\+ -v"
assert_absent   "${WORK}/cxx-args" "-std="

# ── The headers are parsed in the standard their targets are built in ──────
# The -std on the line of the build file that runs apiary for <name>.
std_of() {
    local line
    line="$(grep -rh -- "--output;[^;]*/$2_nanobind.cpp" "${WORK}/build-$1" | head -1)"
    [[ -n "${line}" ]] || fail "$1: no apiary command for $2 in the build files"
    grep -oE -- '-std=c\+\+[0-9]+' <<<"${line}" || echo none
}
assert_std() {
    local got
    got="$(std_of "$1" "$2")"
    [[ "${got}" == "$3" ]] || fail "$1: $2 parsed with ${got}, expected $3"
}
configure std_bind "${own[@]}" -DBINDINGS_STANDARD=ON
assert_std std_bind std_from_dependency -std=c++23
assert_std std_bind std_highest         -std=c++23
assert_std std_bind std_from_property   -std=c++17
assert_std std_bind std_explicit        -std=c++14
assert_std std_bind std_from_cache      none
configure std_bind_cache "${own[@]}" -DBINDINGS_STANDARD=ON -DCMAKE_CXX_STANDARD=20
assert_std std_bind_cache std_from_cache -std=c++20
# CMAKE_CXX_STANDARD seeds a target's CXX_STANDARD only where the target does
# not set one, so the dependency's C++23 still wins.
assert_std std_bind_cache std_from_dependency -std=c++23

# ── The stable ABI is refused on a free-threaded Python ─────────────────────
configure_fails abi_ft "${own[@]}" -DSTABLE_ABI_SOABI=cpython-314t-darwin
assert_contains "${WORK}/abi_ft.log" "APIARY_STABLE_ABI cannot be honored on a"
configure_fails abi_ft_win "${own[@]}" -DSTABLE_ABI_SOABI=cp314t-win_amd64
configure abi_gil "${own[@]}" -DSTABLE_ABI_SOABI=cpython-314-darwin
assert_contains "${WORK}/abi_gil.log" "RESULT stable-abi accepted"

echo "ok: apiary_detect_toolchain picks apiary's own builtin headers, and warns when it cannot"
echo "ok: apiary_add_bindings requires MODULE, refuses MAX_DEFS_PER_TU, and parses in the build's C++ standard"
