CPMAddPackage(
  URI "gh:craftablescience/sourcepp#v2026.11.1"
  OPTIONS
    "SOURCEPP_LIBS_START_ENABLED ON"
    "SOURCEPP_BUILD_WIN7_COMPAT OFF"
  PATCHES "patches/sourcepp-use-renamed-minizip-ng.patch"
)
