#pragma once

// Profiling hooks for the hitreg/FPS sweep (20 Oct 2026).
//
// Empty in every normal build. CS_TRACY is defined only when the launcher was
// configured with -DCS_TRACY=ON, a build that is never shipped. In it these
// are Tracy zones, so the Tracy viewer (connect to 127.0.0.1; of the launcher
// and the game's profiling GC build, whichever starts first takes Tracy's
// default port 8086 and the other the next free one, 8087) shows what the
// launcher does while a match runs:
//
//   CS_ZONE("launcher.x.y")              a zone until the end of the scope
//   CS_ZONE_BEGIN(ctx, "launcher.x.y")   a zone that ends at CS_ZONE_END(ctx),
//   CS_ZONE_END(ctx)                     for a loop body whose end is a wait
//                                        (the pair must be on the same path:
//                                        no return/continue/break between)
//   CS_THREAD_NAME("name")               names the calling thread
//
// Zone names are listed in docs/PERF_SWEEP.md.

#if defined(CS_TRACY)

#include <tracy/Tracy.hpp>
#include <tracy/TracyC.h>

#define CS_ZONE(name) ZoneScopedN(name)
#define CS_ZONE_BEGIN(ctx, name) TracyCZoneN(ctx, name, 1)
#define CS_ZONE_END(ctx) TracyCZoneEnd(ctx)
#define CS_THREAD_NAME(name) tracy::SetThreadName(name)

#else

#define CS_ZONE(name) ((void)0)
#define CS_ZONE_BEGIN(ctx, name) ((void)0)
#define CS_ZONE_END(ctx) ((void)0)
#define CS_THREAD_NAME(name) ((void)0)

#endif
