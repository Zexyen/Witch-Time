/* [witchtime] Android: the game library of the app itself (libgame.so, soname game.so), with game_shim_eh.c. It holds
 * nothing of the game: what wt_tables.c, gen/sdkdata.c and the lifted code give a PC's game library is storage here,
 * filled when the game starts from the table file the phone made of the player's dump (game_tbl.c, in the runtime).
 * main and the sdk run in place (native.c), so there is no lifted function. */
/* the headers declare these read-only, as the runtime sees them: here they are the storage it reads */
#define dyn_syms dyn_syms_as_read
#define dyn_sym_count dyn_sym_count_as_read
#define sdk_data sdk_data_as_read
#define sdk_data_count sdk_data_count_as_read
#include "runtime.h"
#include "hostrt.h"
#include "native.h"
#undef dyn_syms
#undef dyn_sym_count
#undef sdk_data
#undef sdk_data_count

unsigned long long
    wt_layout_FILE_IMAGE,
    wt_layout_IMAGE_SIZE,
    wt_layout_GUEST_RO_END,
    wt_layout_RELA,
    wt_layout_RELASZ,
    wt_layout_JMPREL,
    wt_layout_PLTRELSZ,
    wt_layout_MAIN_SYMTAB,
    wt_layout_MAIN_STRTAB,
    wt_layout_INIT_ARRAY_OFF,
    wt_layout_INIT_ARRAY_SIZE,
    wt_layout_DT_INIT_OFF,
    wt_layout_SDK_IMAGE_SPAN,
    wt_layout_NNINIT_STARTUP_OFF,
    wt_layout_NN_MAIN_OFF,
    wt_layout_GAME_ALIGNED_ALLOC_OFF,
    wt_layout_GAME_FREE_OFF,
    wt_layout_GAME_OPDELETE_OFF,
    wt_sdka_chip_descriptor,
    wt_sdka_format_count,
    wt_sdka_format_table,
    wt_sdka_nvnTextureBuilderGetRawStorageClass,
    wt_sdka_nvnTextureBuilderGetSparseTileLayout,
    wt_sdka_nvnTextureBuilderGetStorageAlignment,
    wt_sdka_nvnTextureBuilderGetStorageClass,
    wt_sdka_nvnTextureBuilderGetStorageSize,
    wt_sdka_nvnTextureGetRawStorageClass,
    wt_sdka_nvnTextureGetSparseTileLayout,
    wt_sdka_nvnTextureGetStorageClass,
    wt_sdka_nvnTextureGetStorageSize,
    wt_sdka_texture_layout,
    wt_sdka_vt_hal_gm200,
    wt_sdka_vt_nvgpu_device;
int wt_nvn_devinfo_count;
const int *wt_nvn_devinfo_sdk;
SdkData sdk_data[64];
int sdk_data_count;
DynSym dyn_syms[4096];
int dyn_sym_count;
WtNatPatch wt_native_patch[2048];
int wt_native_patch_count;
unsigned long long wt_native_text;

const FnEntry fn_table[1] = { { 0, 0 } };
const int fn_table_count = 0;
typedef struct { uint64_t lp; void (*fn)(Ctx *, uint64_t); } NroResume;
const NroResume resume_table_main[1] = { { 0, 0 } };
const int resume_count_main = 0;
typedef struct { uint64_t addr; void (*fn)(Ctx *); const char *name; } SdkFn;
const SdkFn sdk_fns[1] = { { 0, 0, 0 } };
const int sdk_fn_count = 0;
const char *const sdk_host_names[1] = { 0 };
const int sdk_host_name_count = 0;

/* #253: the switches of code mods (lifter/eh.rs mod_switches.c on a PC): none here, main runs in place */
const int game_mod_count = 0;
const char *const game_mod_keys[1] = {0};
const unsigned char game_mod_default[1] = {0};
volatile unsigned char game_mod_on[1];
const int game_mod_patched = 0;
const char *const game_mod_names[1] = {0};
