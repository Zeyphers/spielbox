#include "instance.h"

#include <stdlib.h>
#include "string_compat.h"
#include "math_compat.h"

#include "stb_ds.h"
#include "utils.h"
#include "int_rvalue_hashmap.h"

Instance* Instance_create(uint32_t instanceId, int32_t objectIndex, GMLReal x, GMLReal y) {
    Instance* inst = (Instance *)safeCalloc(1, sizeof(Instance));
    inst->instanceId = instanceId;
    inst->objectIndex = objectIndex;
    inst->refCount = 0;
    inst->pinned = false;
    inst->structRegistryIndex = -1;
    inst->constructorCodeIndex = -1;
    inst->staticParent = nullptr;
    inst->x = (float) x;
    inst->y = (float) y;
    inst->xprevious = (float) x;
    inst->yprevious = (float) y;
    inst->xstart = (float) x;
    inst->ystart = (float) y;
    inst->maskIndex = -1;
    inst->persistent = false;
    inst->solid = false;
    inst->active = true;
    inst->visible = true;
    inst->destroyed = false;
    inst->outsideRoom = false;
    inst->spatialGridDirty = false;
    inst->spriteIndex = -1;
    inst->imageSpeed = 1.0f;
    inst->imageIndex = 0.0f;
    inst->imageXscale = 1.0f;
    inst->imageYscale = 1.0f;
    inst->imageAngle = 0.0f;
    inst->imageAlpha = 1.0f;
    inst->imageBlend = 0xFFFFFF;
    inst->depth = 0;
    inst->layer = -1;
    inst->speed = 0.0f;
    inst->direction = 0.0f;
    inst->speedStale = false;
    inst->hspeed = 0.0f;
    inst->vspeed = 0.0f;
    inst->friction = 0.0f;
    inst->gravity = 0.0f;
    inst->gravityDirection = 270.0f;
    inst->pathIndex = -1;
    inst->pathScale = 1.0f;
    inst->timelineIndex = -1;
    inst->timelinePosition = 0.0f;
    inst->timelineSpeed = 1.0f;
    inst->timelineLoop = false;
    inst->timelineRunning = true;

    // Initialize alarms to -1 (inactive)
    repeat(GML_ALARM_COUNT, i) {
        inst->alarm[i] = -1;
    }

    return inst;
}

void Instance_structIncRef(Instance* inst) {
    if (inst == nullptr) return;
    if (inst->pinned) return;
    inst->refCount++;
}

void Instance_structDecRef(Instance* inst) {
    if (inst == nullptr) return;
    if (inst->pinned) return;
    require(inst->refCount > 0);
    inst->refCount--;
    // Never free here. The runner-side sweep reaps structs whose refCount has dropped to 1. (that is: when only the structInstances holds it)
}

uint32_t Instance_getInstanceId(Instance* inst) {
    return inst != nullptr ? inst->instanceId : 0;
}

void Instance_freeContents(Instance* instance) {
    if (instance == nullptr) return;

    // Free owned strings and decRef owned arrays in selfVars hashmap, then release the entries buffer.
    IntRValueHashMap_freeAllValues(&instance->selfVars);
    arrfree(instance->collisionCells);
    instance->collisionCells = nullptr;
}

void Instance_free(Instance* instance) {
    if (instance == nullptr) return;

    Instance_freeContents(instance);
    free(instance);
}

void Instance_copyFields(Instance* source, Instance* destination) {
    destination->x = source->x;
    destination->y = source->y;
    destination->xprevious = source->xprevious;
    destination->yprevious = source->yprevious;
    destination->xstart = source->xstart;
    destination->ystart = source->ystart;
    destination->persistent = source->persistent;
    destination->solid = source->solid;
    destination->active = source->active;
    destination->visible = source->visible;
    destination->outsideRoom = source->outsideRoom;
    destination->maskIndex = source->maskIndex;
    destination->spriteIndex = source->spriteIndex;
    destination->imageSpeed = source->imageSpeed;
    destination->imageIndex = source->imageIndex;
    destination->imageXscale = source->imageXscale;
    destination->imageYscale = source->imageYscale;
    destination->imageAngle = source->imageAngle;
    destination->imageAlpha = source->imageAlpha;
    destination->imageBlend = source->imageBlend;
    destination->depth = source->depth;
    destination->layer = source->layer;
    destination->speed = source->speed;
    destination->direction = source->direction;
    destination->speedStale = source->speedStale;
    destination->hspeed = source->hspeed;
    destination->vspeed = source->vspeed;
    destination->friction = source->friction;
    destination->gravity = source->gravity;
    destination->gravityDirection = source->gravityDirection;
    destination->pathIndex = source->pathIndex;
    destination->pathPosition = source->pathPosition;
    destination->pathPositionPrevious = source->pathPositionPrevious;
    destination->pathSpeed = source->pathSpeed;
    destination->pathScale = source->pathScale;
    destination->pathOrientation = source->pathOrientation;
    destination->pathEndAction = source->pathEndAction;
    destination->pathXStart = source->pathXStart;
    destination->pathYStart = source->pathYStart;
    repeat(GML_ALARM_COUNT, i) {
        destination->alarm[i] = source->alarm[i];
    }
    destination->activeAlarmMask = source->activeAlarmMask;
    destination->timelineIndex = source->timelineIndex;
    destination->timelinePosition = source->timelinePosition;
    destination->timelineSpeed = source->timelineSpeed;
    destination->timelineLoop = source->timelineLoop;
    destination->timelineRunning = source->timelineRunning;

    // Deep-copy self variables (Instance_setSelfVar handles string duplication + array incRef)
    {
    repeat(source->selfVars.capacity, i) {
        IntRValueEntry* entry = &source->selfVars.entries[i];
        if (entry->key != INT_RVALUE_HASHMAP_EMPTY_KEY) {
            Instance_setSelfVar(destination, entry->key, entry->value);
        }
    }
    }
}

// Rounds v to the nearest integer when within 0.0001 of it, matching the
// double comparison for every float without software double maths on the
// player. A value whose fraction bits put it at least 900 / 2^23 (1.07e-4)
// from any integer is returned at once; otherwise the difference's bits are
// tested, 0x38D1B718 being the smallest float above 0.0001.
static inline float snapNearInteger(float v) {
    union { float f; uint32_t u; } b = { v };
    uint32_t mag = b.u & 0x7FFFFFFFu;
    int32_t e = (int32_t) (mag >> 23) - 127;

    if (e < 0) {
        if (mag >= 0x38E00000u && mag < 0x3F7FF800u) return v;
    } else if (e < 23) {
        uint32_t f = (mag & (0x7FFFFFu >> e)) << e;
        if (f >= 900u && f <= 0x800000u - 900u) return v;
    }
    float r = (float) GMLReal_round(v);
    union { float f; uint32_t u; } d = { v - r };
    return (d.u & 0x7FFFFFFFu) < 0x38D1B718u ? r : v;
}

// Compute speed and direction from hspeed/vspeed (HTML5: Compute_Speed1)
void Instance_computeSpeedFromComponents(Instance* inst) {
    inst->speedStale = false;
    // Direction
    if (inst->hspeed == 0.0f) {
        if (inst->vspeed > 0.0f) {
            inst->direction = 270.0f;
        } else if (inst->vspeed < 0.0f) {
            inst->direction = 90.0f;
        }
        // If both are 0, direction stays unchanged
    } else {
#ifdef USE_FLOAT_REALS
        /* One double multiply rounds to the divide's float for every
         * atan2f result, and 360.0f - dd to the double subtraction's
         * (both checked exhaustively). */
        GMLReal dd = clampFloat((double) GMLReal_atan2(inst->vspeed, inst->hspeed) * (180.0 / M_PI));
        if (dd <= 0.0f) {
            inst->direction = (float) -dd;
        } else {
            inst->direction = 360.0f - dd;
        }
#else
        GMLReal dd = clampFloat(180.0 * GMLReal_atan2(inst->vspeed, inst->hspeed) / M_PI);
        if (dd <= 0.0) {
            inst->direction = (float) -dd;
        } else {
            inst->direction = (float) (360.0 - dd);
        }
#endif
    }

    // Round direction if very close to integer
    inst->direction = snapNearInteger(inst->direction);
    /* fmod leaves (0, 360) as it is; it turns -0 into +0. */
    if (!(inst->direction > 0.0f && inst->direction < 360.0f))
        inst->direction = (float) GMLReal_fmod((GMLReal) inst->direction, 360.0);

    // Speed
    inst->speed = (float) GMLReal_sqrt(inst->hspeed * inst->hspeed + inst->vspeed * inst->vspeed);
    inst->speed = snapNearInteger(inst->speed);
}

// Compute hspeed/vspeed from speed and direction (HTML5: Compute_Speed2)
void Instance_computeComponentsFromSpeed(Instance* inst) {
    if (!inst->dirTrigValid || inst->dirTrigKey != inst->direction) {
        float rad = (float) (inst->direction * (M_PI / 180.0));
        float s, c;

        ut_sincosf(rad, &s, &c);
        inst->dirCos = clampFloat(c);
        inst->dirSin = clampFloat(s);
        inst->dirTrigKey = inst->direction;
        inst->dirTrigValid = true;
    }
    inst->hspeed = (float) (inst->speed * inst->dirCos);
    inst->vspeed = (float) (-inst->speed * inst->dirSin);

    // Round if very close to integer
    inst->hspeed = snapNearInteger(inst->hspeed);
    inst->vspeed = snapNearInteger(inst->vspeed);
}
