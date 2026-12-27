#!/usr/bin/env bash
# Download, verify and build a pinned static Boost into a prefix (CI helper).
#
# Usage: build_boost.sh <prefix> <toolset> [cxxflags] [linkflags]
#   toolset: gcc | clang | msvc
# Only the libraries this project links are built:
# program_options, filesystem, system (headers are installed too).
set -euo pipefail

BOOST_VERSION="1.83.0"
BOOST_ARCHIVE="boost_${BOOST_VERSION//./_}.tar.gz"
BOOST_URL="https://archives.boost.io/release/${BOOST_VERSION}/source/${BOOST_ARCHIVE}"
BOOST_SHA256="c0685b68dd44cc46574cce86c4e17c0f611b15e195be9848dfd0769a0a207628"

prefix="${1:?prefix required}"
toolset="${2:?toolset required}"
cxxflags="${3:-}"
linkflags="${4:-}"

work="$(mktemp -d)"
cd "$work"

curl --fail --silent --show-error --location --retry 3 -o "$BOOST_ARCHIVE" "$BOOST_URL"
actual="$(openssl dgst -sha256 -r "$BOOST_ARCHIVE" | cut -d' ' -f1)"
if [ "$actual" != "$BOOST_SHA256" ]; then
    echo "Boost archive checksum mismatch: $actual" >&2
    exit 1
fi
tar -xzf "$BOOST_ARCHIVE"
cd "boost_${BOOST_VERSION//./_}"

if [ "$toolset" = "msvc" ]; then
    MSYS2_ARG_CONV_EXCL='*' cmd.exe /c bootstrap.bat
    b2="./b2.exe"
    # Default (versioned) layout keeps MSVC auto-link names consistent.
    extra=(address-model=64 runtime-link=shared)
else
    ./bootstrap.sh --with-toolset="$toolset"
    b2="./b2"
    # -fPIC: the project builds with CMAKE_POSITION_INDEPENDENT_CODE ON.
    extra=("cxxflags=-fPIC ${cxxflags}")
fi

if [ -n "$linkflags" ]; then
    extra+=("linkflags=${linkflags}")
fi

"$b2" -j2 --prefix="$prefix" \
    --with-program_options --with-filesystem --with-system \
    toolset="$toolset" variant=release link=static threading=multi \
    "${extra[@]}" install
