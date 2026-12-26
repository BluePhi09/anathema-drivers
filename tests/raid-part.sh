#!/bin/bash
# raid-part.sh: a read that is spread over several drives (AnathemaRAID): what is reported when one piece fails or comes back short?
# Compiles the driver's own Request and part() with a few stand-ins. A short piece that is reported as good must never become good data.
# SPDX-License-Identifier: MIT
set -e; cd "$(dirname "$0")/.."; t=$(mktemp -d); trap 'rm -r "$t"' EXIT
f=${1:-AnathemaRAID/AnathemaRAID.cpp}
awk '/^struct AnathemaRAIDArray::Request/,/^};/ {print} /^void AnathemaRAIDArray::part\(/,/^}/ {print}' "$f" > "$t/part.inc"
[ "$(grep -c 'AnathemaRAIDArray::' "$t/part.inc")" = 2 ] || { echo "raid-part.sh: the driver's code has changed, nothing tested"; exit 1; }
cat > "$t/t.cpp" <<'C'
#include <cstdint>
#include <cstdio>
#include <initializer_list>
typedef int IOReturn; typedef uint64_t UInt64; typedef uint32_t UInt32; typedef int32_t SInt32; typedef int64_t SInt64;
enum { kIOReturnSuccess = 0, kIOReturnNoMedia = (int)0xe00002e4, kIOReturnUnderrun = (int)0xe00002e7 };
struct IOStorageCompletion { void *target; void (*action)(void *, void *, IOReturn, UInt64); void *parameter; };
static IOReturn gotStatus; static UInt64 gotBytes; static int calls;
static void complete(IOStorageCompletion *, IOReturn s, UInt64 n) { gotStatus = s; gotBytes = n; calls++; }
static bool OSCompareAndSwap(UInt32 a, UInt32 b, volatile UInt32 *p) { return __sync_bool_compare_and_swap(p, a, b); }
static void OSAddAtomic64(SInt64 n, volatile SInt64 *p) { __sync_fetch_and_add(p, n); }
static SInt32 OSDecrementAtomic(volatile SInt32 *p) { return __sync_fetch_and_sub(p, 1); }
#define IODelete(p, T, n) delete p
struct AnathemaRAIDArray { struct Request; static void part(void *, void *, IOReturn, UInt64); };
#include "part.inc"
struct Piece { UInt64 wanted; IOReturn status; UInt64 done; };
static int bad;
static void run(const char *what, Piece a, Piece b, Piece c, bool good)
{
	auto *r = new AnathemaRAIDArray::Request(); r->left = 4; r->error = 0; r->bytes = 0; calls = 0;
	for (Piece p : { c, a, b }) AnathemaRAIDArray::part(r, (void *)p.wanted, p.status, p.done);
	AnathemaRAIDArray::part(r, nullptr, kIOReturnSuccess, 0);
	const bool ok = calls == 1 && (good ? !gotStatus && gotBytes == a.wanted + b.wanted + c.wanted : gotStatus && !gotBytes);
	printf("%s: %s (status %x, %llu bytes)\n", ok ? "ok" : "FAIL", what, gotStatus, (unsigned long long)gotBytes); bad += !ok;
}
int main()
{
	const Piece g = { 65536, 0, 65536 };
	run("all pieces whole", g, g, g, true);
	run("a drive reports that it is gone", g, { 65536, kIOReturnNoMedia, 0 }, g, false);
	run("middle piece good but empty", g, { 65536, 0, 0 }, g, false);
	run("first piece good but half", { 65536, 0, 32768 }, g, g, false);
	run("all pieces good but empty", { 65536, 0, 0 }, { 65536, 0, 0 }, { 65536, 0, 0 }, false);
	return bad != 0;
}
C
${CXX:-c++} -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I"$t" -o "$t/t" "$t/t.cpp" && "$t/t"
