#pragma once

#include <mods/api.h>
#include <mods/service.hpp>

#include <cstdint>

#define CRESTS_OWNER_BILLBOARD_SERVICE_ID "dev.remiafterdark.crests.owner_billboard"
#define CRESTS_OWNER_BILLBOARD_SERVICE_MAJOR 1u
#define CRESTS_OWNER_BILLBOARD_SERVICE_MINOR 0u

using CrestsOwnerBillboardDrawFn =
    void (*)(uint8_t playerId, float x, float y, float z, void* userData);

struct CrestsOwnerBillboardService {
    ServiceHeader header;
    ModResult (*set_local_enabled)(ModContext* ctx, bool enabled);
    ModResult (*set_draw_callback)(
        ModContext* ctx, CrestsOwnerBillboardDrawFn callback, void* userData);
};

MOD_DECLARE_SERVICE(
    CrestsOwnerBillboardService,
    svc_crests_owner_billboard,
    CRESTS_OWNER_BILLBOARD_SERVICE_ID,
    CRESTS_OWNER_BILLBOARD_SERVICE_MAJOR,
    CRESTS_OWNER_BILLBOARD_SERVICE_MINOR
);
