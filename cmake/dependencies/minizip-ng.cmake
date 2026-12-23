set(MZ_COMPAT OFF)
set(MZ_LZMA ON)
set(MZ_ZSTD ON)
set(MZ_FETCH_LIBS ON)
set(MZ_FORCE_FETCH_LIBS ON)
set(MZ_PKCRYPT OFF)
set(MZ_WZAES OFF)
set(MZ_OPENSSL OFF)
set(SKIP_INSTALL_ALL ON)

CPMAddPackage(
  NAME minizip-ng
  GIT_REPOSITORY "https://github.com/craftablescience/minizip-ng"
  GIT_TAG 2235fcc1d77e0f660b3101e2a30f81f82dfdc7f3
  # Patched because the names clash with some features of miniz.
  # Generally some very poor naming choices by this library...
  PATCHES "patches/minizip-ng-rename-mz-zip.patch"
)
