#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

// mu-link IPC contract — the shared-memory layout the mu-link server and every connected
// mu client agree on. This is the single source of truth for both sides. It lives in
// mu-core (not mu-link) because the CLIENT half ships inside every product's standalone
// via MuLinkClient; the mu-link server includes the very same header. Plugin-agnostic:
// pure POD + atomics, no product symbols, so it satisfies the mu-core boundary rule.
//
// Design (docs/mu-link/design-mulink.md): the server owns the one hardware audio device
// and runs the one callback. Each block it publishes a TransportBlock; each client renders
// ahead into its own SPSC AudioRing. The hardware word clock is the master clock, so sync
// is sample-accurate with no drift.
namespace mu_link
{

// Bump whenever the shared-memory layout changes incompatibly. A client whose version
// doesn't match the server's refuses to attach (and falls back to its own audio device)
// rather than reading a mismatched struct.
inline constexpr std::uint32_t kProtocolVersion = 5;   // v5: a live slot's `active` holds its owner's attach token (not 1); the server drains free slots' rings
                                                       // v4: transport carries the output latency; client slots carry a requested depth and an underrun counter
                                                       // v3: client publishes its current preset name

inline constexpr int kMaxClients     = 8;     // family is ≤8 products in practice
inline constexpr int kMaxChannels    = 2;     // stereo per client for now (see design §"channel layout")
inline constexpr int kMaxNameChars   = 32;    // client display name in the registry

// Base names for the named shared-memory regions (Win32 CreateFileMapping). The
// transport block and the client registry are global, one ring region per client.
inline constexpr const char* kTransportMapName = "Local\\mu_link_transport_v1";
inline constexpr const char* kRegistryMapName  = "Local\\mu_link_registry_v1";
inline constexpr const char* kRingMapPrefix    = "Local\\mu_link_ring_v1_";  // + clientId

// Appended to every map name. Empty in the products and mu-link itself; a test process
// sets its own suffix so it can never open, or be opened by, a live mu-link bus.
inline std::string& mapNameSuffix()
{
    static std::string suffix;
    return suffix;
}

inline std::string transportMapName() { return std::string(kTransportMapName) + mapNameSuffix(); }
inline std::string registryMapName()  { return std::string(kRegistryMapName)  + mapNameSuffix(); }

// The named mapping for client `clientId`'s audio ring. Server and client derive the
// same name from the registry-assigned id, so the client never has to be told it.
inline std::string ringMapName(std::uint32_t clientId)
{
    return std::string(kRingMapPrefix) + std::to_string(clientId) + mapNameSuffix();
}

// Default per-client ring geometry. The capacity is several audio blocks deep so the
// async double-buffered producer can run ahead of the server's consume without ever
// underrunning under normal scheduling (design §3.2). Sizing the shared region only
// needs these + AudioRingView::bytesFor().
inline constexpr int kRingCapacityFrames = 8192;   // ≈ 170 ms @ 48 kHz; ample run-ahead

// How far ahead a client keeps its ring filled unless the server asks for another depth (frames, ≈ 85 ms
// @ 48 kHz). Measured: 1024 fails a 30 ms render stall, 2048 a 60 ms one, 4096 survives both.
inline constexpr int kDefaultClientDepthFrames = 4096;

// Master transport, published by the server once per audio block and read by every
// client. Fields are individually atomic; `generation` is the seqlock guard — the
// server bumps it to odd before writing and to even after, so a reader takes a snapshot
// only between two equal even reads (see writeTransport / readTransport below).
struct TransportBlock
{
    std::atomic<std::uint64_t> generation  { 0 };   // seqlock: even = stable, odd = writing
    std::atomic<std::uint64_t> samplePos   { 0 };   // absolute frames since transport start
    std::atomic<double>        ppqPosition { 0.0 }; // accumulated quarter notes (tempo-change safe)
    std::atomic<double>        tempoBpm    { 120.0 };
    std::atomic<std::uint32_t> sampleRate  { 0 };
    std::atomic<std::uint32_t> playing     { 0 };   // 0 = stopped, 1 = playing
    std::atomic<std::uint32_t> blockSize   { 0 };   // frames the server consumes per callback
    std::atomic<std::uint32_t> outputLatencyFrames { 0 };   // the hardware device's output latency (0 = unknown)
};

// A consistent copy of the transport for a client to render against.
struct TransportSnapshot
{
    std::uint64_t samplePos   = 0;
    double        ppqPosition = 0.0;   // musical position; carried, not re-derived from samples
    double        tempoBpm    = 120.0;
    std::uint32_t sampleRate  = 0;
    std::uint32_t playing     = 0;
    std::uint32_t blockSize   = 0;
    std::uint32_t outputLatencyFrames = 0;   // device output latency: audio is heard this long after the callback
};

// Server side: publish a snapshot under the seqlock. Bump to odd (write in progress),
// store the fields, bump to even (stable). The two release stores bracket the payload
// so a reader can never observe a half-updated block.
inline void writeTransport(TransportBlock& t, const TransportSnapshot& s) noexcept
{
    const std::uint64_t g = t.generation.load(std::memory_order_relaxed);
    t.generation.store(g + 1, std::memory_order_release);          // odd: writing
    std::atomic_thread_fence(std::memory_order_release);
    t.samplePos  .store(s.samplePos,   std::memory_order_relaxed);
    t.ppqPosition.store(s.ppqPosition, std::memory_order_relaxed);
    t.tempoBpm   .store(s.tempoBpm,    std::memory_order_relaxed);
    t.sampleRate .store(s.sampleRate,  std::memory_order_relaxed);
    t.playing    .store(s.playing,     std::memory_order_relaxed);
    t.blockSize  .store(s.blockSize,   std::memory_order_relaxed);
    t.outputLatencyFrames.store(s.outputLatencyFrames, std::memory_order_relaxed);
    t.generation.store(g + 2, std::memory_order_release);          // even: stable
}

// Client side: take a torn-free snapshot. Spin while a write is in progress (odd) or the
// generation moved under us. Lock-free and wait-free in practice (the writer holds the
// odd state for only a handful of relaxed stores).
//
// The spin is BOUNDED: if the writer never reaches a stable even generation within
// kMaxSpins (the mu-link server crashed mid-write, leaving generation odd forever) we fail
// safe to a stopped snapshot rather than hang the caller's render thread. The bridge's
// generation-stall watchdog then detaches the client back to its own device.
// tryReadTransport reports the failure instead, so a caller with a buffer in hand can wait for the next
// pass rather than act on a stopped transport at beat 0.
inline bool tryReadTransport(const TransportBlock& t, TransportSnapshot& out) noexcept
{
    constexpr int kMaxSpins = 4096;   // ample: the writer holds odd for ~5 relaxed stores
    for (int spin = 0; spin < kMaxSpins; ++spin)
    {
        const std::uint64_t g1 = t.generation.load(std::memory_order_acquire);
        if ((g1 & 1u) != 0u)
            continue;                                              // mid-write, retry
        TransportSnapshot s;
        s.samplePos   = t.samplePos  .load(std::memory_order_relaxed);
        s.ppqPosition = t.ppqPosition.load(std::memory_order_relaxed);
        s.tempoBpm    = t.tempoBpm   .load(std::memory_order_relaxed);
        s.sampleRate  = t.sampleRate .load(std::memory_order_relaxed);
        s.playing     = t.playing    .load(std::memory_order_relaxed);
        s.blockSize   = t.blockSize  .load(std::memory_order_relaxed);
        s.outputLatencyFrames = t.outputLatencyFrames.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (t.generation.load(std::memory_order_acquire) == g1)
        {
            out = s;                                              // stable across the read
            return true;
        }
    }
    return false;   // writer stuck (pre-empted, or the server died mid-write)
}

inline TransportSnapshot readTransport(const TransportBlock& t) noexcept
{
    TransportSnapshot s;
    return tryReadTransport(t, s) ? s : TransportSnapshot{};   // fail safe to stopped
}

// One row of the client registry — how a client announces itself to the server and
// how the server reports liveness back. `heartbeat` is bumped by the owning side so
// the server can reap a client that died without detaching.
struct ClientSlot
{
    // 0 = free slot; otherwise the owner's attach token (never 0, unique per attach — see
    // ClientRegistry::nextAttachToken). Anything non-zero means "claimed", so readers that only
    // ask live-or-free need no change; the token lets a client tell its own claim from a later
    // tenant's after the server reaped the slot.
    std::atomic<std::uint32_t> active     { 0 };
    std::atomic<std::uint32_t> clientId   { 0 };   // unique per attach
    std::atomic<std::uint32_t> numChannels{ 0 };
    std::atomic<std::uint64_t> heartbeat  { 0 };   // liveness counter
    char                       name[kMaxNameChars] { };

    // Server → client targeted program change (scene switching). Clients share MIDI
    // channels, so mu-link targets each one by SLOT, not channel: it writes pcProgram +
    // pcChannel, then bumps pcEpoch. The client polls pcEpoch and, on a new value, injects
    // MidiMessage::programChange(pcChannel, pcProgram) into its standalone MIDI stream →
    // the existing scanMidiProgramChanges → preset hot-swap. Server writes / client reads.
    std::atomic<std::uint32_t> pcEpoch    { 0 };   // bumped by the server on each targeted send
    std::atomic<std::uint32_t> pcProgram  { 0 };   // program number 0-127
    std::atomic<std::uint32_t> pcChannel  { 9 };   // MIDI channel 1-16 (9 = Ch-9 full-preset table)

    // Client → server display string: the client's current full-preset name (filename without
    // extension), set by the client on each preset load. Display-only — mu-link's UI reads it
    // on its message-thread timer; a rare torn read just shows a stale frame, never unsafe.
    char                       presetName[kMaxNameChars] { };

    // Server → client: how far ahead (frames) the client should keep its ring filled; 0 = the
    // client's own default. The client reads it each fill pass and clamps it to what its ring allows.
    std::atomic<std::uint32_t> requestedDepthFrames { 0 };

    // Server → client/UI: cumulative frames this client's ring was short by (underruns). Reset when
    // the slot is claimed. A rising count means the depth is too low for this machine.
    std::atomic<std::uint64_t> underrunFrames { 0 };
};

// The shared layout is read by other processes: a cross-process atomic must be lock-free, the 64-bit
// counter naturally aligned, and the transport block must not change size without a version bump.
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "shared 64-bit atomics must be lock-free");
static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "shared 32-bit atomics must be lock-free");
static_assert(sizeof(TransportBlock) == 48, "TransportBlock layout changed: bump kProtocolVersion");
static_assert(offsetof(ClientSlot, underrunFrames) % 8 == 0, "underrunFrames must be 8-byte aligned");

struct ClientRegistry
{
    std::atomic<std::uint32_t> protocolVersion { kProtocolVersion };
    std::atomic<std::uint32_t> nextAttachToken { 1 };   // handed out (fetch_add) to each claim; 0 is skipped because it means "free"
    ClientSlot                 slots[kMaxClients];
};

static_assert(offsetof(ClientRegistry, slots) % 8 == 0, "ClientRegistry::slots must stay 8-byte aligned: bump kProtocolVersion if the layout changes");

// Server side: target a program change at one client slot (scene switching). Write the
// payload first, then bump the epoch (release) so the client's acquire-load of pcEpoch
// observes a consistent (program, channel). program is clamped to 0-127, channel to 1-16.
inline void sendProgramChange(ClientSlot& s, int program, int channel) noexcept
{
    s.pcProgram.store((std::uint32_t) (program < 0 ? 0 : program > 127 ? 127 : program), std::memory_order_relaxed);
    s.pcChannel.store((std::uint32_t) (channel < 1 ? 1 : channel > 16 ? 16 : channel),   std::memory_order_relaxed);
    s.pcEpoch.fetch_add(1, std::memory_order_release);
}

} // namespace mu_link
