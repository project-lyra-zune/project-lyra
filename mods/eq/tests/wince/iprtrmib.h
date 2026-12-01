#ifndef TEST_IPRTRMIB_H
#define TEST_IPRTRMIB_H

#include "windows.h"

typedef struct {
    WCHAR wszName[256];
    DWORD dwInOctets, dwOutOctets;
} MIB_IFROW;
typedef struct {
    DWORD dwNumEntries;
    MIB_IFROW table[1];
} MIB_IFTABLE, *PMIB_IFTABLE;

#endif
