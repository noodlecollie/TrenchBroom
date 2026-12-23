set(LIBSQUISH_USE_OPENMP OFF)
set(LIBSQUISH_INSTALL_MISC OFF)

CPMAddPackage(
  NAME libsquish
  GIT_REPOSITORY "https://github.com/oblivioncth/libsquish"
  GIT_TAG 8208355f3b7e3a0c2a3380d19520ae8d47423529
)
