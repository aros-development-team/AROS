/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#ifndef LIBRARY_RECORD_FIXTURE_H
#define LIBRARY_RECORD_FIXTURE_H

#include "library_record_type.inc"

struct LibraryRecordFixture;
static LibraryRecordFixture *library_allocation_owner;
static unsigned live_library_tables;

struct LibraryRecordFixture
{
#include "library_record_members.inc"
    bool fail_library_allocation = false;

    LibraryRecordFixture() = default;
    LibraryRecordFixture(const LibraryRecordFixture &) = delete;
    LibraryRecordFixture &operator=(const LibraryRecordFixture &) = delete;
    ~LibraryRecordFixture();

    void simulate_full_table(unsigned count = 16);
};

static void *AllocVec(ULONG size, ULONG)
{
    if (library_allocation_owner && library_allocation_owner->fail_library_allocation)
        return nullptr;
    void *result = std::malloc(size);
    if (result)
        ++live_library_tables;
    return result;
}

static void FreeVec(void *p)
{
    if (p)
    {
        --live_library_tables;
        std::free(p);
    }
}

inline LibraryRecordFixture::~LibraryRecordFixture()
{
#ifdef HOST_GROWING_M68KLIBS
    FreeVec(m68klibs);
#endif
    if (library_allocation_owner == this)
        library_allocation_owner = nullptr;
}

/* Preserve the fixed-table fixtures' refusal scenarios by injecting allocation
   failure once they have filled the initial block or reserved its last slot. */
inline void LibraryRecordFixture::simulate_full_table(unsigned count)
{
#ifdef HOST_GROWING_M68KLIBS
    cap_m68klibs = 16;
    m68klibs = static_cast<M68KLibraryRecord *>(AllocVec(cap_m68klibs * sizeof(*m68klibs), 0));
    if (!m68klibs)
        std::abort();
    std::memset(m68klibs, 0, cap_m68klibs * sizeof(*m68klibs));
#endif
    num_m68klibs = count;
    library_allocation_owner = this;
    fail_library_allocation = true;
}

#endif
