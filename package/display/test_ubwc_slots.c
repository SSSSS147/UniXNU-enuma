// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit test for enuma #52 UBWC companion pairing / unpair / idempotent re-pair
// semantics mirroring gEnumaUbwcEntries & enumaUbwcStore in profiles/enuma/binding_display.py.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_ENTRIES 64u

struct FakeDesc {
    int refcount;
    uint32_t id;
};

struct UbwcEntry {
    uint64_t physical;
    struct FakeDesc *compDesc;
    uint32_t totalBytes, pixelOffset, pixelPitch, flagPitch, users;
};

static struct UbwcEntry gEntries[MAX_ENTRIES];

static bool ubwc_covers(uint32_t total, uint32_t off, uint32_t pitch, uint32_t fpitch) {
    return total >= 4096u && off > 0u && off < total &&
           pitch >= 64u && !(pitch & 63u) &&
           fpitch >= 64u && !(fpitch & 63u);
}

static bool ubwc_store(uint64_t physical, struct FakeDesc *compDesc,
                       uint32_t total, uint32_t off, uint32_t pitch, uint32_t fpitch,
                       bool idempotent) {
    if (!physical || (physical & 4095u) || !ubwc_covers(total, off, pitch, fpitch))
        return false;
    bool ok = false, addedComp = false, matched = false;
    struct FakeDesc *oldComp = NULL, *staleComp = NULL;
    int emptyIdx = -1;
    for (unsigned i = 0; i < MAX_ENTRIES; ++i) {
        struct UbwcEntry *e = &gEntries[i];
        if (!e->physical) { if (emptyIdx < 0) emptyIdx = (int)i; continue; }
        if (e->physical != physical) {
            if (compDesc && e->compDesc == compDesc) {
                if (!idempotent) { matched = true; break; }
                staleComp = e->compDesc;
                memset(e, 0, sizeof(*e));
                if (emptyIdx < 0) emptyIdx = (int)i;
            }
            continue;
        }
        matched = true;
        if (e->compDesc == compDesc && e->totalBytes == total &&
            e->pixelOffset == off && e->pixelPitch == pitch && e->flagPitch == fpitch) {
            if (idempotent) {
                ok = true;
            } else if (e->users != UINT32_MAX) {
                ++e->users;
                ok = true;
            }
        } else if (compDesc || !e->compDesc) {
            oldComp = e->compDesc;
            *e = (struct UbwcEntry){physical, compDesc, total, off, pitch, fpitch, 1u};
            addedComp = (compDesc != NULL);
            ok = true;
        }
        break;
    }
    if (!matched && emptyIdx >= 0) {
        gEntries[emptyIdx] = (struct UbwcEntry){physical, compDesc, total, off, pitch, fpitch, 1u};
        addedComp = (compDesc != NULL);
        ok = true;
    }
    if (addedComp && compDesc) compDesc->refcount++;
    if (staleComp) staleComp->refcount--;
    if (oldComp) oldComp->refcount--;
    return ok;
}

static void ubwc_unpair(uint64_t pa) {
    struct FakeDesc *comp = NULL;
    for (unsigned i = 0; i < MAX_ENTRIES; ++i) {
        if (gEntries[i].physical == pa) {
            comp = gEntries[i].compDesc;
            memset(&gEntries[i], 0, sizeof(gEntries[i]));
            break;
        }
    }
    if (comp) comp->refcount--;
}

static const struct UbwcEntry *ubwc_find(uint64_t pa) {
    for (unsigned i = 0; i < MAX_ENTRIES; ++i) {
        if (gEntries[i].physical == pa) return &gEntries[i];
    }
    return NULL;
}

int main(void) {
    memset(gEntries, 0, sizeof(gEntries));
    const uint32_t kOff = 0x14000u;
    const uint32_t kPitch = 6400u;
    const uint32_t kFpitch = 256u;
    const uint32_t kTotal = 0x01000000u;

    struct FakeDesc c0 = {1, 0}, c1 = {1, 1}, c2 = {1, 2};
    const uint64_t pa0 = 0xca000000ULL, pa1 = 0xcc000000ULL, pa2 = 0xce000000ULL;
    const uint64_t pa3 = 0xd0000000ULL;

    // 1. Pair (pa0, c0)
    assert(ubwc_store(pa0, &c0, kTotal, kOff, kPitch, kFpitch, false));
    const struct UbwcEntry *e = ubwc_find(pa0);
    assert(e && e->compDesc == &c0 && e->pixelOffset == kOff && e->users == 1u);
    assert(c0.refcount == 2);

    // 2. UBWU(pa0) clears entry while comp metadata stays "UBWC"
    ubwc_unpair(pa0);
    assert(ubwc_find(pa0) == NULL);
    assert(c0.refcount == 1);

    // 3. Re-pair (pa0, c0, already_paired=true) restores entry with users=1
    assert(ubwc_store(pa0, &c0, kTotal, kOff, kPitch, kFpitch, true));
    e = ubwc_find(pa0);
    assert(e && e->compDesc == &c0 && e->pixelOffset == kOff && e->users == 1u);
    assert(c0.refcount == 2);

    // 4. Redundant idempotent re-pair does NOT bump users or leak refcount
    assert(ubwc_store(pa0, &c0, kTotal, kOff, kPitch, kFpitch, true));
    e = ubwc_find(pa0);
    assert(e && e->users == 1u);
    assert(c0.refcount == 2);

    // 5. Re-pair c0 to new pa3 with already_paired=true clears stale pa0 and keeps refcount balanced
    assert(ubwc_store(pa3, &c0, kTotal, kOff, kPitch, kFpitch, true));
    assert(ubwc_find(pa0) == NULL);
    e = ubwc_find(pa3);
    assert(e && e->compDesc == &c0 && e->pixelOffset == kOff && e->users == 1u);
    assert(c0.refcount == 2);

    // Non-idempotent conflict still fails closed
    assert(!ubwc_store(pa0, &c0, kTotal, kOff, kPitch, kFpitch, false));
    assert(ubwc_find(pa3) != NULL && ubwc_find(pa0) == NULL);

    // 6. Simulate 5x lock/unlock cycles across 3 scanout surfaces
    ubwc_unpair(pa3);
    assert(ubwc_store(pa0, &c0, kTotal, kOff, kPitch, kFpitch, false));
    assert(ubwc_store(pa1, &c1, kTotal, kOff, kPitch, kFpitch, false));
    assert(ubwc_store(pa2, &c2, kTotal, kOff, kPitch, kFpitch, false));
    const uint64_t pas[3] = {pa0, pa1, pa2};
    struct FakeDesc *cs[3] = {&c0, &c1, &c2};
    for (int cycle = 0; cycle < 5; ++cycle) {
        ubwc_unpair(pas[cycle % 3]);
        assert(ubwc_store(pas[cycle % 3], cs[cycle % 3], kTotal, kOff, kPitch, kFpitch, true));
        for (int s = 0; s < 3; ++s) {
            const struct UbwcEntry *es = ubwc_find(pas[s]);
            assert(es && es->compDesc == cs[s] && es->pixelOffset == kOff && es->users == 1u);
        }
    }
    assert(c0.refcount == 2 && c1.refcount == 2 && c2.refcount == 2);

    printf("test_ubwc_slots: PASS (5 lock/unlock cycles, refcounts balanced)\n");
    return 0;
}
