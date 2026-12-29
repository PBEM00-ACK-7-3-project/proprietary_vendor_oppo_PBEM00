// SPDX-License-Identifier: Apache-2.0
#ifndef PBEM00_SNS_RO_H
#define PBEM00_SNS_RO_H

#include <stddef.h>

// Local adapter, not a wire ABI. Load once before use, never during dispatch.
// Missing entries stay unavailable. No function below load performs host I/O.
// String lengths include exactly one final NUL. Errors are negative errno.
// Wire callers validate lengths first; open accepts absolute names only
// (no environment search), size provides file stat, read provides fread and
// entry provides directory iteration. Keep per-session handles, offsets, EOF
// and close in the caller. Never accept peer-supplied catalog IDs.
// Registry groups plus version, two config paths and five board selectors.
enum { SNS_RO_GROUP_COUNT = 191, SNS_RO_CATALOG_COUNT = SNS_RO_GROUP_COUNT + 8 };
int sns_ro_load(void); // number of admitted files, not a readiness indication
int sns_ro_open(const char *path, size_t path_bytes, const char *mode, size_t mode_bytes);
int sns_ro_size(int id); // positive catalog ID from open, never an OS fd
enum { SNS_RO_LIMIT = 16384 }; // maximum file and read size
// On success returns bytes read and clears the rest of the output span.
int sns_ro_read(int id, size_t offset, void *dst, size_t capacity);
// 1 = leaf, 0 = EOF, negative = unavailable. Only two virtual directories.
int sns_ro_entry(const char *dir, size_t dir_bytes, size_t ordinal, const char **leaf);

#endif
