#!/usr/bin/env bash
# build.sh: build the N0120-Claude Epsilon 25.2.0 userland for both slots.
#
#   ./build.sh            -> out/userland-A.dfu, out/userland-B.dfu
#   BIG_TEXT=0 ./build.sh -> same, without the bigger text
#
# Needs git, make, gcc/g++, pkg-config, libfreetype6-dev, libpng-dev,
# libjpeg-dev, arm-none-eabi-gcc and python3 (a venv with lz4, pypng,
# stringcase, parse, pyelftools, rich is made in .venv here).
set -euo pipefail
cd "$(dirname "$0")"
HERE=$PWD
COMMIT=d49cc1d1f   # "build: version 25.2.0" on numworks/epsilon version-25

if [ ! -d epsilon ]; then
  git clone --filter=blob:none -b version-25 https://github.com/numworks/epsilon.git epsilon
fi
git -C epsilon checkout -q "$COMMIT"
git -C epsilon checkout -q -- .
git -C epsilon clean -fdq   # files a previous run's patch added
git -C epsilon apply "$HERE/epsilon-25.2.0-n0120-claude.patch"
# The Notes formula sheet, from notes/notes.txt.
python3 notes/gen_notes.py notes/notes.txt \
  epsilon/shared/kandinsky/fonts/code_points.h \
  epsilon/epsilon/apps/n0120_notes_data.cpp
FONT=()
if [ "${BIG_TEXT:-1}" = 0 ]; then
  sed -i 's/#define N0120_BIG_TEXT 1/#define N0120_BIG_TEXT 0/' \
    epsilon/shared/kandinsky/include/kandinsky/font.h
  FONT=("N0120_SMALL_FONT=12 7 14 SmallFont" "N0120_LARGE_FONT=16 10 18 LargeFont")
fi

if [ ! -x .venv/bin/python ]; then
  python3 -m venv .venv
  .venv/bin/pip install -q setuptools lz4 parse pyelftools pypng rich stringcase
fi
export PATH="$HERE/.venv/bin:$PATH" PYTHON="$HERE/.venv/bin/python"

mkdir -p out
# The rasterized fonts don't depend on the font size setting, so make them
# again every time.
rm -rf epsilon/epsilon/output/release/n0120/shared/kandinsky \
       epsilon/epsilon/output/release/n0120/kandinsky*.a
for slot in A B; do
  make -C epsilon/epsilon -j"$(nproc)" TARGET=n0120 EMBED_EXTRA_DATA=1 \
    "${FONT[@]}" "userland.onboarding.allow3rdparty.$slot.dfu"
  cp "epsilon/epsilon/output/release/n0120/userland.onboarding.allow3rdparty.$slot.dfu" \
    "out/userland-$slot.dfu"
done
sha256sum out/userland-A.dfu out/userland-B.dfu
