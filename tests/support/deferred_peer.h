#pragma once
#include <cstdint>

using GloinDrive = int32_t (*)(const void *, const uint64_t *, const uint64_t *, uint32_t *);
extern "C" int32_t test_deferred_peer(GloinDrive drive);
