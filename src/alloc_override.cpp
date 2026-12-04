// The executables' operator new / delete, served by mimalloc (CMake option SKQE_MIMALLOC, on by default). One translation unit per exe:
// the header defines the replacement operators, and the linker takes them before the CRT's. Only C++ allocations go through it (malloc is
// untouched), so the static CRT stays as it is and no CRT DLL is imported. Without SKQE_MIMALLOC this file is not built.
#ifdef SKQE_MIMALLOC
#ifdef _MSC_VER
#pragma warning(disable : 4559)  // the header declares the operators with __declspec(restrict)
#endif
#include <mimalloc-new-delete.h>
#endif
