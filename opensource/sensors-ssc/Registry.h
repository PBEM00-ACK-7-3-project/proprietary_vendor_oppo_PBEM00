// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "Ssc.h"

namespace pbem00::sensors::registry {

enum class Scope { Defaults, Board, All };
// Stable process exit codes for Registry readiness failures.
enum Result {
    Ready = 0, LookupFailed = 2, AttributeFailed = 3, ReadFailed = 4, GroupMismatch = 5,
    Empty = 6, Unavailable = 7, WrongType = 8, AttributeTimeout = 9,
};

Result check(ssc::Endpoint ep, Scope scope, bool verbose);

namespace detail {
Result attributeResult(ssc::Uid uid, int rc, bool available, wire::View type);
int itemCount(wire::View payload, wire::View group);
}  // namespace detail
}  // namespace pbem00::sensors::registry
