#!/bin/bash
# Test arch/arm/src/common/nuvi_folders.c (/mnt/cfg and /mnt/media links) in the NuttX simulator, with FAT RAM disks.
#   run.sh OUTDIR       OUTDIR gets its own clones of nuttx and apps (~1 GB); a second run only rebuilds
# Tests the committed fs/ code plus uncommitted changes in fs/ and include/.
set -e
here=$(cd "$(dirname "$0")" && pwd); top=$(cd "$here/../.." && pwd); mkdir -p "$1"; out=$(cd "$1" && pwd)
for m in nuttx apps; do
  [ -d "$out/$m" ] || git clone -q -s "$top/$m" "$out/$m"
  git -C "$out/$m" fetch -q "$top/$m" HEAD; git -C "$out/$m" reset -q --hard FETCH_HEAD
  git -C "$top/$m" diff HEAD -- fs include | git -C "$out/$m" apply --allow-empty
done
app=$out/apps/examples/folderstest; mkdir -p "$app"
cp "$here"/app/* "$top"/nuttx/arch/arm/src/common/nuvi_folders.[ch] "$app/"
cd "$out/nuttx"
if [ ! -f .config ]; then
  tools/configure.sh -l sim:nsh > "$out/build.log" 2>&1
  # as on the units: launcher.config sets these
  grep -hE '^CONFIG_(NAME_MAX|PATH_MAX|FAT_)' boards/arm/common/nuvi/launcher.config >> .config
  cat >> .config <<'C'
# CONFIG_PSEUDOFS_FILE is not set
# CONFIG_PSEUDOFS_ATTRIBUTES is not set
# CONFIG_COVERAGE_TOOLCHAIN is not set
# CONFIG_COVERAGE_ALL is not set
# CONFIG_SYSTEM_GCOV is not set
# CONFIG_ETC_ROMFS is not set
# CONFIG_SYSTEM_NXINIT is not set
# CONFIG_TESTING_OSTEST is not set
CONFIG_FSUTILS_MKFATFS=y
CONFIG_BOARDCTL_MKRD=y
CONFIG_SIM_ASAN=y
CONFIG_INIT_ENTRYPOINT="folderstest_main"
C
  make olddefconfig >> "$out/build.log" 2>&1
fi
nice make -j2 > "$out/build.log" 2>&1 || { grep -E "error|\*\*\*" "$out/build.log" | cut -c1-200 | tail; exit 1; }
./nuttx
