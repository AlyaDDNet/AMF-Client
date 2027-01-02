#!/usr/bin/env bash

# Canonical CMake configuration used by the stable/candidate live E2E builds.
# Keep this file in the build-cache key so a flag change cannot reuse stale objects.
configure_amf_e2e_build() {
	local source_dir="$1"
	local build_dir="$2"

	cmake -S "$source_dir" -B "$build_dir" -G Ninja \
		-DCMAKE_BUILD_TYPE=Debug \
		-DHEADLESS_CLIENT=OFF \
		-DVULKAN=OFF \
		-DDOWNLOAD_GTEST=OFF \
		-DDEV=ON \
		-DCMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG="$build_dir" \
		-DCMAKE_C_FLAGS='--coverage -fprofile-update=atomic' \
		-DCMAKE_CXX_FLAGS='--coverage -fprofile-update=atomic -DAMF_REGRESSION_TRACE=1' \
		-DCMAKE_EXE_LINKER_FLAGS=--coverage
}
