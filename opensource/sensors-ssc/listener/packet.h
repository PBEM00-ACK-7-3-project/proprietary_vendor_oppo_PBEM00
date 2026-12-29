// SPDX-License-Identifier: Apache-2.0
#ifndef PBEM00_PACKET_H
#define PBEM00_PACKET_H
#include "callback.h"

enum { REQ_MAX=4096, REPLY_MAX=20480 };
struct response {
    uint32_t used;
    unsigned char data[REPLY_MAX];
};
struct session {
    unsigned opens; // live apps_std references; reset on transport loss
    // Cumulative until process exit, including failed calls.
    unsigned calls, requests, reads, empty_reads, denials;
    uint64_t read_bytes;
    unsigned bad_param, unsupported, no_file, failed;
    unsigned m19, denied19, write19, mode19, relative19, no_file19;
};
int respond(struct session *s, uint32_t handle, uint32_t scalar, unsigned char *packet,
            size_t n, struct response *reply);
#endif
