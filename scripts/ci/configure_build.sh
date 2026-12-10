#!/bin/bash
# MobileGL - scripts/ci/configure_build.sh
# Copyright (c) 2025-2026 MobileGL-Dev
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

# The configure lines of the two Linux library builds, in one place, so build-linux and
# Configure the Linux build and its test targets.
set -euo pipefail

variant="${1:?usage: configure_build.sh primary <build dir>}"
build_dir="${2:?usage: configure_build.sh primary <build dir>}"
shift 2

# ENABLE_PCH is glslang's option, on by default. ccache cannot cache a compile that uses a
# precompiled header, so with it on every glslang translation unit is compiled again in every
# run.
common=(
  -S . -B "${build_dir}" -G Ninja
  -DCMAKE_C_COMPILER="${MOBILEGL_CI_CC}"
  -DCMAKE_CXX_COMPILER="${MOBILEGL_CI_CXX}"
  -DCMAKE_C_COMPILER_LAUNCHER=ccache
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
  -DENABLE_PCH=OFF
)

case "${variant}" in
  primary)
    flags=(
      -DCMAKE_BUILD_TYPE="${CI_BUILD_TYPE:-Release}"
      -DMOBILEGL_LOG_ACTIVE_LEVEL=MOBILEGL_LOG_LEVEL_INFO
      -DMOBILEGL_BUILD_TEST=ON
      -DMOBILEGL_BUILD_BENCHMARK=ON
      -DMOBILEGL_BUILD_INTEGRATION_TEST=ON
      -DMOBILEGL_BUILD_TRACE_REPLAY=OFF
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
      -DBENCHMARK_DOWNLOAD_DEPENDENCIES=ON
      -DBENCHMARK_ENABLE_TESTING=OFF
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    )
    ;;
  *)
    echo "configure_build.sh: unknown variant '${variant}' (expected primary)" >&2
    exit 2
    ;;
esac

# The command line goes to the job log, so the log shows which options a build was made with.
printf 'configure_build.sh:'
printf ' %q' cmake "${common[@]}" "${flags[@]}" "$@"
echo
cmake "${common[@]}" "${flags[@]}" "$@"
