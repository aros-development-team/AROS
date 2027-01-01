SET(AROS 1)
SET(AMIGA 1)

# AROS has no dynamic loader: there is no libdl to link against, and cmake
# would otherwise hand every target the -ldl its generic unix defaults ask
# for. Shared libraries do not exist either.
SET(CMAKE_DL_LIBS "")
SET(CMAKE_SHARED_LIBRARY_SUPPORTED FALSE)
SET_PROPERTY(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
