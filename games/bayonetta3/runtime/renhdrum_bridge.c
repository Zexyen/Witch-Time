/* renhdrum_bridge.c: RenHDrum's bridge (issue 389) where the library exists: Windows and Linux, not Android nor Macs (game_hd_rumble.c) */
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#include "third_party/renhdrum/renhdrum_recomp_bridge.c"
#endif
