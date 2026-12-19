/*
 * Blacksmith/forge/src/bs_forge_audio_contracts.c
 * Selective-archive Forge-to-Bellows direct A -> B audio doorway resolver.
 *
 * Kept strictly in its own archive member inside libbs_forge.a so Core-only and
 * Spine-only targets linking libbs_forge.a + libbs_bellows.a without
 * -framework AudioToolbox pull zero CoreAudio symbols, while Shopkeep resolves
 * direct Bellows pointers once at boot (zero forwarding wrappers, zero globals).
 */
#include "bs_forge_audio_contract.h"
#include "bs_forge_services_contract.h"
#include "bs_bellows_mem_ops.h"

int bs_forge_audio_resolve_v1(bs_forge_audio_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    out->size           = (uint32_t)sizeof(*out);
    out->abi_version    = BS_FORGE_AUDIO_CONTRACT_ABI_V1;
    out->create_stream  = bs_audio_stream_create;
    out->destroy_stream = bs_audio_stream_destroy;
    out->push_frames    = bs_audio_stream_push;
    out->pull_f32       = bs_audio_stream_pull_f32;
    out->flush          = bs_audio_stream_flush;
    out->set_paused     = bs_audio_stream_set_paused;
    out->set_volume     = bs_audio_stream_set_volume;
    out->queued_frames  = bs_audio_stream_queued_frames;
    out->free_frames    = bs_audio_stream_free_frames;
    out->get_stats      = bs_audio_stream_get_stats;
    return BS_FORGE_OK;
}
