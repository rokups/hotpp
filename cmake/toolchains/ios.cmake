# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# Cross toolchain: iOS device, on a macOS host with Xcode. The build is AOT-only (HOT_AOT_ONLY_PLATFORM).
# Not tested on the target. No Xcode exists on the Linux development host.
set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_OSX_ARCHITECTURES arm64)
# libc++ std::filesystem needs iOS 13 (object_cache.cpp, command_line.cpp).
set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0 CACHE STRING "")
