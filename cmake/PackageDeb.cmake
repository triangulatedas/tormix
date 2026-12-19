# Linux: Tormix as a .deb for Ubuntu (26.04 and newer), with CPack:
#   cmake -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
#   cmake --build build-linux
#   cd build-linux && cpack -G DEB        # tormix_0.7.2-327_amd64.deb
# The same files as the Arch package (installer/linux/PKGBUILD): the `tormix` component, so the
# dependencies' own install rules (headers, static libraries) stay out. The version is the
# latest tag vX.Y.Z and Tormix's build number (commits), as the app shows it ("0.7.2 (build
# 327)" is 0.7.2-327), read when cpack runs (cmake/PackageDebVersion.cmake), so a package made
# after new commits has their number without configuring again.
# yabridge (Windows plug-ins through Wine) is only suggested: apt doesn't install it with
# Tormix, as Recommends would, and with it Wine.

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME tormix)
set(CPACK_PACKAGE_VENDOR "Triangulated")
set(CPACK_PACKAGING_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
# Only Tormix's own files, in one package.
set(CPACK_COMPONENTS_ALL tormix)
set(CPACK_DEB_COMPONENT_INSTALL ON)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)

set(CPACK_DEBIAN_PACKAGE_NAME tormix)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)  # tormix_<version>_<arch>.deb
set(CPACK_DEBIAN_PACKAGE_SECTION sound)
set(CPACK_DEBIAN_PACKAGE_PRIORITY optional)
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/triangulatedas/tormix")
set(TORMIX_DEB_MAINTAINER "Triangulated <apt@trisec.no>" CACHE STRING "The .deb's Maintainer field")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${TORMIX_DEB_MAINTAINER}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Mix, route and play your studio hardware, without a DAW")
# The first line of the description is the summary above.
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION "Tormix is a mixer for audio interfaces (PreSonus Quantum, Focusrite Scarlett), MIDI
controllers and surfaces (X-Touch, KeyLab, MPC), MIDI sound modules and VST3 instruments,
with a recorder for MIDI and audio. Includes tormix-cli.")

# The libraries Tormix links, found by dpkg-shlibdeps (needs `dpkg-dev` and `file`). Besides those:
# - pipewire-jack: Tormix's audio goes through PipeWire's JACK library (the RUNPATH in the
#   top CMakeLists.txt finds it); without it Tormix falls back to plain ALSA.
# - what SDL loads itself when the window opens (Wayland, X11's extensions, libdecor, EGL).
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS
    "pipewire-jack, libwayland-client0, libwayland-cursor0, libwayland-egl1, libxkbcommon0, \
libdecor-0-0, libxext6, libxcursor1, libxfixes3, libxi6, libxrandr2, libxss1, libegl1")
set(CPACK_DEBIAN_PACKAGE_SUGGESTS "yabridge")

# Read when cpack runs: the version, and a check that the build installs into /usr.
set(TORMIX_SOURCE_DIR "${PROJECT_SOURCE_DIR}")
set(TORMIX_VERSION_FALLBACK "${PROJECT_VERSION}")
configure_file("${PROJECT_SOURCE_DIR}/cmake/PackageDebVersion.cmake"
               "${CMAKE_BINARY_DIR}/CPackProjectConfig.cmake" @ONLY)
set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_BINARY_DIR}/CPackProjectConfig.cmake")

include(CPack)
