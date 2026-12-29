// SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
// FastRPC interface notices: see LICENSE.fastrpc and NOTICE.
#ifndef PBEM00_CALLBACK_H
#define PBEM00_CALLBACK_H
#include <stddef.h>
#include <stdint.h>

// Fixed-width, little-endian FastRPC values. Buffer storage belongs to the caller.
struct span { unsigned char *p; size_t n; };
struct call {
    uint32_t method;
    size_t ni, no;
    struct span in[8], out[4];
    // Local diagnostics only. Never retain or log peer strings or data.
    enum { NORMAL, WRITE_MODE, OTHER_MODE, RELATIVE_NAME } rejected_open;
    size_t read_bytes;
};
// Public HexagonRPC AEE results. Missing virtual files behave like failed opens.
enum { RPC_OK=0, RPC_FAILED=1, RPC_UNSUPPORTED=20, RPC_BAD_PARAM=14, RPC_NO_FILE=39 };
int stdio_ro(struct call *c);
void stdio_reset(void);
#endif
