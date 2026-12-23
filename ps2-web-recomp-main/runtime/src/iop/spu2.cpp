#include "spu2.hpp"

#include "hw.hpp"
#include "iop.hpp"
#include "kernel.hpp"

#include "ps2/state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

namespace ps2::iop::spu2 {

namespace {

constexpr std::uint32_t kRamWords = 1u << 20;
constexpr std::uint32_t kRamMask = kRamWords - 1;
constexpr std::uint64_t kCyclesPerSample = 768;
constexpr unsigned kBatch = 32;
constexpr unsigned kInputFrames = 512;
constexpr std::uint32_t kInputBase[2] = {0x2000u, 0x2400u};
constexpr unsigned kSpuLine = 9;
constexpr std::uint32_t kRingWords = 0x200;
static_assert(kRingWords % kBatch == 0, "a batch must not straddle the ring end");

enum Phase { kOff, kAttack, kDecay, kSustain, kRelease };

struct Envelope {
    int counter = 0;
    std::int32_t level = 0;

    void step(int rate, bool decrease, bool exponential) {
        const int shift = rate >> 2;
        int cycles = 1 << std::max(0, shift - 11);
        if (exponential && !decrease && level > 0x6000) cycles *= 4;
        if (++counter < cycles) return;
        counter = 0;
        int delta = (decrease ? -8 + (rate & 3) : 7 - (rate & 3)) << std::max(0, 11 - shift);
        if (exponential && decrease) delta = delta * level / 0x8000;
        level = std::clamp(level + delta, 0, 0x7FFF);
    }
};

// Hardware 512-entry 4-point Gaussian interpolation table (PS1 SPU / PS2 SPU2).
constexpr std::int16_t kGauss[512] = {
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
     0x000,  0x000,  0x000,  0x000,  0x000,  0x000,  0x000,  0x001,
     0x001,  0x001,  0x001,  0x002,  0x002,  0x002,  0x003,  0x003,
     0x003,  0x004,  0x004,  0x005,  0x005,  0x006,  0x007,  0x007,
     0x008,  0x009,  0x009,  0x00A,  0x00B,  0x00C,  0x00D,  0x00E,
     0x00F,  0x010,  0x011,  0x012,  0x013,  0x015,  0x016,  0x018,
     0x019,  0x01B,  0x01C,  0x01E,  0x020,  0x021,  0x023,  0x025,
     0x027,  0x029,  0x02C,  0x02E,  0x030,  0x033,  0x035,  0x038,
     0x03A,  0x03D,  0x040,  0x043,  0x046,  0x049,  0x04D,  0x050,
     0x054,  0x057,  0x05B,  0x05F,  0x063,  0x067,  0x06B,  0x06F,
     0x074,  0x078,  0x07D,  0x082,  0x087,  0x08C,  0x091,  0x096,
     0x09C,  0x0A1,  0x0A7,  0x0AD,  0x0B3,  0x0BA,  0x0C0,  0x0C7,
     0x0CD,  0x0D4,  0x0DB,  0x0E3,  0x0EA,  0x0F2,  0x0FA,  0x101,
     0x10A,  0x112,  0x11B,  0x123,  0x12C,  0x135,  0x13F,  0x148,
     0x152,  0x15C,  0x166,  0x171,  0x17B,  0x186,  0x191,  0x19C,
     0x1A8,  0x1B4,  0x1C0,  0x1CC,  0x1D9,  0x1E5,  0x1F2,  0x200,
     0x20D,  0x21B,  0x229,  0x237,  0x246,  0x255,  0x264,  0x273,
     0x283,  0x293,  0x2A3,  0x2B4,  0x2C4,  0x2D6,  0x2E7,  0x2F9,
     0x30B,  0x31D,  0x330,  0x343,  0x356,  0x36A,  0x37E,  0x392,
     0x3A7,  0x3BC,  0x3D1,  0x3E7,  0x3FC,  0x413,  0x42A,  0x441,
     0x458,  0x470,  0x488,  0x4A0,  0x4B9,  0x4D2,  0x4EC,  0x506,
     0x520,  0x53B,  0x556,  0x572,  0x58E,  0x5AA,  0x5C7,  0x5E4,
     0x601,  0x61F,  0x63E,  0x65C,  0x67C,  0x69B,  0x6BB,  0x6DC,
     0x6FD,  0x71E,  0x740,  0x762,  0x784,  0x7A7,  0x7CB,  0x7EF,
     0x813,  0x838,  0x85D,  0x883,  0x8A9,  0x8D0,  0x8F7,  0x91E,
     0x946,  0x96F,  0x998,  0x9C1,  0x9EB,  0xA16,  0xA40,  0xA6C,
     0xA98,  0xAC4,  0xAF1,  0xB1E,  0xB4C,  0xB7A,  0xBA9,  0xBD8,
     0xC07,  0xC38,  0xC68,  0xC99,  0xCCB,  0xCFD,  0xD30,  0xD63,
     0xD97,  0xDCB,  0xE00,  0xE35,  0xE6B,  0xEA1,  0xED7,  0xF0F,
     0xF46,  0xF7F,  0xFB7,  0xFF1,  0x102A, 0x1065, 0x109F, 0x10DB,
     0x1116, 0x1153, 0x118F, 0x11CD, 0x120B, 0x1249, 0x1288, 0x12C7,
     0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4,
     0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700,
     0x1747, 0x1790, 0x17D8, 0x1821, 0x186B, 0x18B5, 0x1900, 0x194B,
     0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3,
     0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37,
     0x1E89, 0x1EDC, 0x1F2F, 0x1F82, 0x1FD6, 0x202A, 0x207F, 0x20D4,
     0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389,
     0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653,
     0x26AD, 0x2708, 0x2763, 0x27BE, 0x281A, 0x2876, 0x28D2, 0x292E,
     0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18,
     0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D,
     0x2F6C, 0x2FCC, 0x302B, 0x308B, 0x30EA, 0x314A, 0x31AA, 0x3209,
     0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509,
     0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807,
     0x3867, 0x38C6, 0x3926, 0x3985, 0x39E4, 0x3A43, 0x3AA2, 0x3B00,
     0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF,
     0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0,
     0x412A, 0x4185, 0x41DF, 0x4239, 0x4292, 0x42EB, 0x4344, 0x439C,
     0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651,
     0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9,
     0x493A, 0x498A, 0x49D9, 0x4A29, 0x4A77, 0x4AC5, 0x4B13, 0x4B5F,
     0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0,
     0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7,
     0x5019, 0x505A, 0x509A, 0x50DA, 0x5118, 0x5156, 0x5194, 0x51D0,
     0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397,
     0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529,
     0x5558, 0x5585, 0x55B2, 0x55DE, 0x5609, 0x5632, 0x565B, 0x5684,
     0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3,
     0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886,
     0x589E, 0x58B5, 0x58CB, 0x58E0, 0x58F4, 0x5907, 0x5919, 0x592A,
     0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F,
     0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3,
};

struct Voice {
    std::uint16_t voll = 0, volr = 0, pitch = 0, adsr1 = 0, adsr2 = 0;
    Envelope vol[2];
    std::uint32_t ssa = 0, lsax = 0, next = 0, block[2] = {};
    bool lsax_written = false, key_on = false, end = false;
    Phase phase = kOff;
    Envelope env;
    std::int16_t prev[3] = {};
    std::int16_t buffer[56] = {};
    std::int32_t s1 = 0, s2 = 0;
    std::uint32_t position = 0;
};

struct Transfer {
    std::uint32_t madr = 0, bytes = 0;
    int channel = -1;
};

struct Reverb {
    std::uint32_t addr = 0;
    std::int32_t in_acc[2] = {};
    std::int32_t out[2] = {};
    bool phase = false;
};

struct Core {
    Voice voices[24];
    std::uint16_t attr = 0, admas = 0;
    std::uint32_t irqa = 0x800u, tsa = 0;
    std::uint16_t mvol[2] = {0x3FFF, 0x3FFF}, bvol[2] = {0x7FFF, 0x7FFF}, avol[2] = {0x7FFF, 0x7FFF}, evol[2] = {};
    std::uint16_t mvolx[2] = {0x3FFF, 0x3FFF};
    std::uint16_t rcoef[10] = {};
    bool irq = false;
    std::int16_t input[kInputFrames][2] = {};
    unsigned input_read = 0, input_count = 0;
    std::deque<Transfer> transfers;
    std::uint16_t regs[0x200] = {};
    Reverb rev;

    Core() {
        regs[0x188 >> 1] = 0xFFFF;
        regs[0x18A >> 1] = 0x00FF;
        regs[0x190 >> 1] = 0xFFFF;
        regs[0x192 >> 1] = 0x00FF;
        regs[0x198 >> 1] = 0x0FFC;
    }
};

std::vector<std::uint16_t> g_ram(kRamWords);
Core g_cores[2];
std::uint32_t g_statx_settling[2] = {};
bool g_block_end[2][24][2];

struct DcBlocker {
    float x1[2] = {}, y1[2] = {};
    void clear() { x1[0] = x1[1] = y1[0] = y1[1] = 0.0f; }
    std::int32_t step(int ch, std::int32_t in) {
        const float x = static_cast<float>(in);
        const float y = x - x1[ch] + 0.9985f * y1[ch];
        x1[ch] = x;
        y1[ch] = y;
        return static_cast<std::int32_t>(y);
    }
} g_dc;

std::int16_t soft_clip16(std::int32_t v) {
    constexpr std::int32_t kKnee = 28672;
    constexpr std::int32_t kHead = 32767 - kKnee;
    if (v > kKnee) {
        const std::int32_t ex = v - kKnee;
        return static_cast<std::int16_t>(kKnee + (ex * kHead) / (ex + kHead));
    }
    if (v < -kKnee) {
        const std::int32_t ex = -v - kKnee;
        return static_cast<std::int16_t>(-(kKnee + (ex * kHead) / (ex + kHead)));
    }
    return static_cast<std::int16_t>(v);
}

bool *block_end(const Voice &v) {
    const int c = &v >= g_cores[1].voices ? 1 : 0;
    return g_block_end[c][&v - g_cores[c].voices];
}
std::uint16_t g_spdif_out = 0, g_spdif_mode = 0, g_spdif_media = 0;
std::vector<std::int16_t> g_audio;
bool g_record = false;
std::function<void(const std::int16_t *, std::size_t)> g_sink;
std::uint64_t g_next_tick = 0;
bool g_tick_pending = false;

void check_irq(std::uint32_t address, std::uint32_t words) {
    for (Core &k : g_cores) {
        if (!(k.attr & 0x40u) || k.irq) continue;
        if (((k.irqa - address) & kRamMask) >= words) continue;
        k.irq = true;
        static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
        if (trace) std::fprintf(stderr, "[spu2] core %d irq at 0x%05X (access 0x%05X+%u) time %llu\n", static_cast<int>(&k - g_cores), k.irqa, address, words,
                                static_cast<unsigned long long>(kernel::now()));
        hw::raise_interrupt(kSpuLine);
    }
}

void decode_block(Voice &v, std::int16_t *out) {
    static const int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    const std::uint32_t at = v.next & kRamMask;
    const std::uint16_t header = g_ram[at];
    const int shift = header & 0xF, filter = std::min((header >> 4) & 0xF, 4);
    const unsigned flags = header >> 8;
    for (int i = 0; i < 28; ++i) {
        const std::uint16_t word = g_ram[(at + 1 + i / 4) & kRamMask];
        std::int32_t sample = static_cast<std::int16_t>(((word >> ((i & 3) * 4)) & 0xF) << 12) >> shift;
        sample += (v.s1 * kFilter[filter][0] + v.s2 * kFilter[filter][1] + 32) >> 6;
        sample = std::clamp(sample, -32768, 32767);
        v.s2 = v.s1;
        v.s1 = sample;
        out[i] = static_cast<std::int16_t>(sample);
    }
    v.block[out == v.buffer ? 0 : 1] = at;
    block_end(v)[out == v.buffer ? 0 : 1] = (flags & 1u) != 0;
    if ((flags & 4u) && !v.lsax_written) v.lsax = at;
    v.next = (at + 8) & kRamMask;
    if (flags & 1u) {
        v.next = v.lsax;
        if (!(flags & 2u)) {
            v.phase = kRelease;
            v.env.level = 0;
        }
    }
}

void key_on(Voice &v) {
    v.key_on = false;
    v.lsax_written = false;
    v.end = false;
    v.next = v.ssa;
    v.s1 = v.s2 = 0;
    v.prev[0] = v.prev[1] = v.prev[2] = 0;
    v.position = 0;
    v.phase = kAttack;
    v.env = Envelope{};
    decode_block(v, v.buffer);
    decode_block(v, v.buffer + 28);
    check_irq(v.block[0], 8);
}

void update_envelope(Voice &v) {
    Envelope &e = v.env;
    switch (v.phase) {
    case kAttack:
        e.step((v.adsr1 >> 8) & 0x7F, false, v.adsr1 & 0x8000u);
        if (e.level >= 0x7FFF) v.phase = kDecay;
        break;
    case kDecay:
        e.step(((v.adsr1 >> 4) & 0xF) << 2, true, true);
        if (e.level <= ((v.adsr1 & 0xF) + 1) * 0x800) v.phase = kSustain;
        break;
    case kSustain:
        e.step((v.adsr2 >> 6) & 0x7F, v.adsr2 & 0x4000u, v.adsr2 & 0x8000u);
        break;
    case kRelease:
        e.step((v.adsr2 & 0x1F) << 2, true, v.adsr2 & 0x20u);
        if (e.level <= 0) v.phase = kOff;
        break;
    default:
        break;
    }
}

std::int32_t volume(std::uint16_t reg, Envelope &e) {
    if (!(reg & 0x8000u)) return static_cast<std::int16_t>(reg << 1);
    e.step(reg & 0x7F, reg & 0x2000u, reg & 0x4000u);
    return e.level;
}

std::int16_t clamp16(std::int32_t v) { return static_cast<std::int16_t>(std::clamp(v, -32768, 32767)); }

std::int32_t sample_at(const Voice &v, int index) { return index < 0 ? v.prev[index + 3] : v.buffer[index]; }

void render_voice(Voice &v, std::int32_t (*dry)[2], std::int32_t (*wet)[2], bool dry_l, bool dry_r, bool wet_l, bool wet_r, std::int16_t *raw) {
    if (v.key_on) key_on(v);
    const std::uint32_t step = std::min<std::uint32_t>(v.pitch, 0x3FFFu);
    const bool sweep_l = v.voll & 0x8000u, sweep_r = v.volr & 0x8000u;
    const std::int32_t fixed_l = static_cast<std::int16_t>(v.voll << 1), fixed_r = static_cast<std::int16_t>(v.volr << 1);
    std::uint32_t position = v.position;
    for (unsigned n = 0; n < kBatch; ++n) {
        if (v.phase == kOff) break;
        const int index = static_cast<int>(position >> 12);
        const unsigned i = (position >> 4) & 0xFFu;
        std::int32_t sample = (kGauss[255 - i] * sample_at(v, index - 3)) >> 15;
        sample += (kGauss[511 - i] * sample_at(v, index - 2)) >> 15;
        sample += (kGauss[256 + i] * sample_at(v, index - 1)) >> 15;
        sample += (kGauss[i] * sample_at(v, index)) >> 15;
        sample = std::clamp(sample, -32768, 32767);
        position += step;
        while ((position >> 12) >= 28) {
            position -= 28u << 12;
            v.prev[0] = v.buffer[25];
            v.prev[1] = v.buffer[26];
            v.prev[2] = v.buffer[27];
            std::memmove(v.buffer, v.buffer + 28, 28 * sizeof(std::int16_t));
            v.end |= block_end(v)[0];
            v.block[0] = v.block[1];
            block_end(v)[0] = block_end(v)[1];
            v.position = position;
            check_irq(v.block[0], 8);
            decode_block(v, v.buffer + 28);
        }
        update_envelope(v);
        const std::int32_t out = sample * v.env.level >> 15;
        if (raw) raw[n] = clamp16(out);
        const std::int32_t vl = out * (sweep_l ? volume(v.voll, v.vol[0]) : fixed_l) >> 15;
        const std::int32_t vr = out * (sweep_r ? volume(v.volr, v.vol[1]) : fixed_r) >> 15;
        if (dry_l) dry[n][0] += vl;
        if (dry_r) dry[n][1] += vr;
        if (wet_l) wet[n][0] += vl;
        if (wet_r) wet[n][1] += vr;
    }
    v.position = position;
}

void feed_input(int core) {
    Core &k = g_cores[core];
    while (!k.transfers.empty() && k.input_count + 256 <= kInputFrames) {
        Transfer &t = k.transfers.front();
        const std::uint32_t chunk = std::min<std::uint32_t>(t.bytes, 1024);
        const std::uint32_t frames = std::max<std::uint32_t>(chunk / 4, 1);
        const std::uint8_t *src = ram_ptr(t.madr);
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::int16_t l, r;
            std::memcpy(&l, src + i * 2, 2);
            std::memcpy(&r, src + chunk / 2 + i * 2, 2);
            const unsigned slot = (k.input_read + k.input_count + i) % kInputFrames;
            k.input[slot][0] = l;
            k.input[slot][1] = r;
            g_ram[kInputBase[core] + slot] = static_cast<std::uint16_t>(l);
            g_ram[kInputBase[core] + 0x200 + slot] = static_cast<std::uint16_t>(r);
        }
        k.input_count += frames;
        t.madr += chunk;
        t.bytes -= chunk;
        if (!t.bytes) {
            const int channel = t.channel;
            k.transfers.pop_front();
            if (channel >= 0) kernel::schedule(kernel::now() + 32, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
        }
    }
}

void render_input(int core, std::int32_t &dry_l, std::int32_t &dry_r, std::int32_t &wet_l, std::int32_t &wet_r, std::uint16_t mmix, std::int16_t &raw_l, std::int16_t &raw_r) {
    Core &k = g_cores[core];
    if (!k.input_count) return;
    const unsigned slot = k.input_read;
    check_irq(kInputBase[core] + slot, 1);
    raw_l = k.input[slot][0];
    raw_r = k.input[slot][1];
    const std::int32_t l = k.input[slot][0] * static_cast<std::int16_t>(k.bvol[0]) >> 15;
    const std::int32_t r = k.input[slot][1] * static_cast<std::int16_t>(k.bvol[1]) >> 15;
    if (mmix & 0x0080u) dry_l += l;
    if (mmix & 0x0040u) dry_r += r;
    if (mmix & 0x0020u) wet_l += l;
    if (mmix & 0x0010u) wet_r += r;
    k.input_read = (k.input_read + 1) % kInputFrames;
    --k.input_count;
}

std::int32_t master(std::uint16_t reg) { return reg & 0x8000u ? 0x7FFF : static_cast<std::int16_t>(reg << 1); }

std::uint32_t voice_mask(const Core &k, std::uint32_t lo_off) {
    return static_cast<std::uint32_t>(k.regs[lo_off >> 1]) | (static_cast<std::uint32_t>(k.regs[(lo_off + 2) >> 1] & 0xFFu) << 16);
}

std::uint32_t rev_reg(const Core &k, std::uint32_t hi_off) {
    return (static_cast<std::uint32_t>(k.regs[hi_off >> 1] & 0xFu) << 16) | k.regs[(hi_off + 2) >> 1];
}

// PS2 SPU2 hardware 24 kHz reverb unit operating on circular SPU2 RAM [ESA..EEA].
void step_reverb(Core &k, std::int32_t in_l, std::int32_t in_r, std::int32_t &out_l, std::int32_t &out_r) {
    static const bool reverb_off = std::getenv("PS2_SPU2_NO_REVERB") != nullptr;
    const bool write_en = !reverb_off && (k.attr & 0x0080u) != 0;
    if (reverb_off || (!write_en && !k.evol[0] && !k.evol[1])) {
        out_l = out_r = 0;
        return;
    }
    const std::uint32_t esa = rev_reg(k, 0x2E0) & kRamMask;
    const std::uint32_t eea = ((static_cast<std::uint32_t>(k.regs[0x33C >> 1] & 0xFu) << 16) | 0xFFFFu) & kRamMask;
    if (eea <= esa + 16u) {
        out_l = out_r = 0;
        return;
    }
    const std::uint32_t size = eea - esa + 1u;
    k.rev.in_acc[0] += in_l;
    k.rev.in_acc[1] += in_r;
    k.rev.phase = !k.rev.phase;
    if (k.rev.phase) {
        const std::int32_t lin = clamp16(k.rev.in_acc[0] >> 1);
        const std::int32_t rin = clamp16(k.rev.in_acc[1] >> 1);
        k.rev.in_acc[0] = k.rev.in_acc[1] = 0;
        if (k.rev.addr >= size) k.rev.addr %= size;
        const auto wrap = [size](std::uint32_t v) -> std::uint32_t {
            if (v >= size) {
                v -= size;
                if (v >= size) v %= size;
            }
            return v;
        };
        const std::uint32_t base = k.rev.addr;
        const auto rd = [&](std::uint32_t off) -> std::int32_t {
            return static_cast<std::int16_t>(g_ram[(esa + wrap(base + off)) & kRamMask]);
        };
        const auto wr = [&](std::uint32_t off, std::int32_t val) {
            if (!write_en) return;
            g_ram[(esa + wrap(base + off)) & kRamMask] = static_cast<std::uint16_t>(clamp16(val));
        };
        const auto coef = [&](int idx) -> std::int32_t { return static_cast<std::int16_t>(k.rcoef[idx]); };
        const std::int32_t iir_alpha = coef(0), acc_a = coef(1), acc_b = coef(2), acc_c = coef(3), acc_d = coef(4);
        const std::int32_t iir_coef = coef(5), fb_alpha = coef(6), fb_x = coef(7), in_l_c = coef(8), in_r_c = coef(9);

        const std::uint32_t fb_src_a = wrap(rev_reg(k, 0x2E4)), fb_src_b = wrap(rev_reg(k, 0x2E8));
        const std::uint32_t iir_dest_a0 = rev_reg(k, 0x2EC), iir_dest_a1 = rev_reg(k, 0x2F0);
        const std::uint32_t acc_src_a0 = rev_reg(k, 0x2F4), acc_src_a1 = rev_reg(k, 0x2F8);
        const std::uint32_t acc_src_b0 = rev_reg(k, 0x2FC), acc_src_b1 = rev_reg(k, 0x300);
        const std::uint32_t iir_src_a0 = rev_reg(k, 0x304), iir_src_a1 = rev_reg(k, 0x308);
        const std::uint32_t iir_dest_b0 = rev_reg(k, 0x30C), iir_dest_b1 = rev_reg(k, 0x310);
        const std::uint32_t acc_src_c0 = rev_reg(k, 0x314), acc_src_c1 = rev_reg(k, 0x318);
        const std::uint32_t acc_src_d0 = rev_reg(k, 0x31C), acc_src_d1 = rev_reg(k, 0x320);
        const std::uint32_t iir_src_b1 = rev_reg(k, 0x324), iir_src_b0 = rev_reg(k, 0x328);
        const std::uint32_t mix_dest_a0 = rev_reg(k, 0x32C), mix_dest_a1 = rev_reg(k, 0x330);
        const std::uint32_t mix_dest_b0 = rev_reg(k, 0x334), mix_dest_b1 = rev_reg(k, 0x338);

        const std::int32_t iir_in_a0 = ((lin * in_l_c) >> 15) + ((rd(iir_src_a0) * iir_coef) >> 15);
        const std::int32_t iir_in_a1 = ((rin * in_r_c) >> 15) + ((rd(iir_src_a1) * iir_coef) >> 15);
        const std::int32_t iir_in_b0 = ((lin * in_l_c) >> 15) + ((rd(iir_src_b0) * iir_coef) >> 15);
        const std::int32_t iir_in_b1 = ((rin * in_r_c) >> 15) + ((rd(iir_src_b1) * iir_coef) >> 15);

        const std::int32_t iir_a0 = ((iir_in_a0 * iir_alpha) >> 15) + ((rd(iir_dest_a0 + size - 1u) * (0x7FFF - iir_alpha)) >> 15);
        const std::int32_t iir_a1 = ((iir_in_a1 * iir_alpha) >> 15) + ((rd(iir_dest_a1 + size - 1u) * (0x7FFF - iir_alpha)) >> 15);
        const std::int32_t iir_b0 = ((iir_in_b0 * iir_alpha) >> 15) + ((rd(iir_dest_b0 + size - 1u) * (0x7FFF - iir_alpha)) >> 15);
        const std::int32_t iir_b1 = ((iir_in_b1 * iir_alpha) >> 15) + ((rd(iir_dest_b1 + size - 1u) * (0x7FFF - iir_alpha)) >> 15);
        wr(iir_dest_a0, iir_a0);
        wr(iir_dest_a1, iir_a1);
        wr(iir_dest_b0, iir_b0);
        wr(iir_dest_b1, iir_b1);

        const std::int32_t acc0 = ((rd(acc_src_a0) * acc_a) >> 15) + ((rd(acc_src_b0) * acc_b) >> 15) +
                                  ((rd(acc_src_c0) * acc_c) >> 15) + ((rd(acc_src_d0) * acc_d) >> 15);
        const std::int32_t acc1 = ((rd(acc_src_a1) * acc_a) >> 15) + ((rd(acc_src_b1) * acc_b) >> 15) +
                                  ((rd(acc_src_c1) * acc_c) >> 15) + ((rd(acc_src_d1) * acc_d) >> 15);

        const std::int32_t fb_a0 = rd(mix_dest_a0 + size - fb_src_a);
        const std::int32_t fb_a1 = rd(mix_dest_a1 + size - fb_src_a);
        const std::int32_t mda0 = acc0 - ((fb_a0 * fb_alpha) >> 15);
        const std::int32_t mda1 = acc1 - ((fb_a1 * fb_alpha) >> 15);
        wr(mix_dest_a0, mda0);
        wr(mix_dest_a1, mda1);

        const std::int32_t fb_b0 = rd(mix_dest_b0 + size - fb_src_b);
        const std::int32_t fb_b1 = rd(mix_dest_b1 + size - fb_src_b);
        const std::int32_t mdb0 = ((fb_alpha * mda0) >> 15) + fb_a0 - ((fb_b0 * fb_x) >> 15);
        const std::int32_t mdb1 = ((fb_alpha * mda1) >> 15) + fb_a1 - ((fb_b1 * fb_x) >> 15);
        wr(mix_dest_b0, mdb0);
        wr(mix_dest_b1, mdb1);

        k.rev.out[0] = clamp16(((fb_x * mdb0) >> 15) + fb_b0);
        k.rev.out[1] = clamp16(((fb_x * mdb1) >> 15) + fb_b1);
        k.rev.addr = (base + 1u == size) ? 0u : (base + 1u);
    }
    out_l = (k.rev.out[0] * static_cast<std::int16_t>(k.evol[0])) >> 15;
    out_r = (k.rev.out[1] * static_cast<std::int16_t>(k.evol[1])) >> 15;
}

// Each core streams every sample into fixed rings in SPU RAM, per core c at c*0x800: input L/R (core 1's input is core 0's
// output), voice 1, voice 3; at 0x1000+c*0x800: dry L/R, wet L/R. Those writes trip IRQA, and some games (Burnout 3:
// IRQA 0x400) use that as their audio clock. One range check per ring per batch keeps it cheap.
void write_rings(int core, const std::int16_t (*rings)[kBatch]) {
    const auto pos = static_cast<std::uint32_t>(g_next_tick / (kBatch * kCyclesPerSample) % (kRingWords / kBatch) * kBatch);
    for (std::uint32_t r = 0; r < 8; ++r) {
        const std::uint32_t at = (r < 4 ? 0u : 0x1000u) + core * 0x800u + (r & 3u) * kRingWords + pos;
        for (unsigned n = 0; n < kBatch; ++n) g_ram[at + n] = static_cast<std::uint16_t>(rings[r][n]);
        check_irq(at, kBatch);
    }
}

void tick() {
    std::int16_t out[kBatch * 2];
    std::int32_t dry[2][kBatch][2] = {};
    std::int32_t wet_in[2][kBatch][2] = {};
    std::int32_t core_out[2][kBatch][2] = {};
    std::int16_t rings[2][8][kBatch] = {};
    static const bool count = std::getenv("PS2_SPU2_COUNT") != nullptr;
    static std::uint64_t ticks = 0, active = 0, phases[5] = {};
    static const char *const mute = std::getenv("PS2_SPU2_MUTE");
    static const bool mute_music = mute && std::strcmp(mute, "music") == 0, mute_voices = mute && std::strcmp(mute, "voices") == 0;
    static const bool levels = std::getenv("PS2_SPU2_LEVELS") != nullptr;
    static double voice_energy = 0, music_energy = 0;
    static std::uint64_t level_samples = 0;
    std::int32_t voices[2][kBatch][2] = {};
    for (int c = 0; c < 2; ++c) {
        Core &k = g_cores[c];
        const std::uint16_t mmix = k.regs[0x198 >> 1];
        const std::uint32_t vmixl = voice_mask(k, 0x188), vmixr = voice_mask(k, 0x190);
        const std::uint32_t vmixel = voice_mask(k, 0x18C), vmixer = voice_mask(k, 0x194);
        const bool vd_l = (mmix & 0x0800u) != 0, vd_r = (mmix & 0x0400u) != 0;
        const bool vw_l = (mmix & 0x0200u) != 0, vw_r = (mmix & 0x0100u) != 0;
        for (int i = 0; i < 24; ++i) {
            Voice &v = k.voices[i];
            if (!v.key_on && v.phase == kOff) continue;
            if (count) {
                ++active;
                ++phases[v.phase];
            }
            const std::uint32_t bit = 1u << i;
            render_voice(v, dry[c], wet_in[c], vd_l && (vmixl & bit), vd_r && (vmixr & bit), vw_l && (vmixel & bit), vw_r && (vmixer & bit),
                         i == 1 ? rings[c][2] : i == 3 ? rings[c][3] : nullptr);
        }
        std::memcpy(voices[c], dry[c], sizeof voices[c]);
        std::int16_t unused[2];
        for (unsigned n = 0; n < kBatch; ++n)
            render_input(c, dry[c][n][0], dry[c][n][1], wet_in[c][n][0], wet_in[c][n][1], mmix, c ? unused[0] : rings[0][0][n], c ? unused[1] : rings[0][1][n]);
        if (c == 1) {
            // Core 0's output feeds Core 1's external input scaled by AVOL and gated by MMIX bits 0..3.
            const std::int32_t avol_l = static_cast<std::int16_t>(k.avol[0]), avol_r = static_cast<std::int16_t>(k.avol[1]);
            for (unsigned n = 0; n < kBatch; ++n) {
                const std::int32_t ext_l = (core_out[0][n][0] * avol_l) >> 15;
                const std::int32_t ext_r = (core_out[0][n][1] * avol_r) >> 15;
                if (mmix & 0x0008u) dry[1][n][0] += ext_l;
                if (mmix & 0x0004u) dry[1][n][1] += ext_r;
                if (mmix & 0x0002u) wet_in[1][n][0] += ext_l;
                if (mmix & 0x0001u) wet_in[1][n][1] += ext_r;
            }
        }
        const bool unmuted = (k.attr & 0x4000u) != 0 || !(k.attr & 0x8000u);
        const std::int32_t mv_l = unmuted ? master(k.mvol[0]) : 0, mv_r = unmuted ? master(k.mvol[1]) : 0;
        k.mvolx[0] = static_cast<std::uint16_t>(mv_l >> 1);
        k.mvolx[1] = static_cast<std::uint16_t>(mv_r >> 1);
        for (unsigned n = 0; n < kBatch; ++n) {
            std::int32_t rev_l = 0, rev_r = 0;
            step_reverb(k, wet_in[c][n][0], wet_in[c][n][1], rev_l, rev_r);
            rings[c][4][n] = clamp16(dry[c][n][0]);
            rings[c][5][n] = clamp16(dry[c][n][1]);
            rings[c][6][n] = clamp16(rev_l);
            rings[c][7][n] = clamp16(rev_r);
            std::int32_t tot[2] = {dry[c][n][0] + rev_l, dry[c][n][1] + rev_r};
            for (int s = 0; s < 2; ++s) {
                const std::int32_t music = dry[c][n][s] - voices[c][n][s], scale = s ? mv_r : mv_l;
                if (levels) {
                    const double v = static_cast<double>(voices[c][n][s] * scale >> 15), m = static_cast<double>(music * scale >> 15);
                    voice_energy += v * v;
                    music_energy += m * m;
                }
                if (mute_music) tot[s] = voices[c][n][s] + (s ? rev_r : rev_l);
                else if (mute_voices) tot[s] = music;
            }
            core_out[c][n][0] = clamp16(tot[0] * mv_l >> 15);
            core_out[c][n][1] = clamp16(tot[1] * mv_r >> 15);
            if (!c) {
                rings[1][0][n] = static_cast<std::int16_t>(core_out[0][n][0]);
                rings[1][1][n] = static_cast<std::int16_t>(core_out[0][n][1]);
            }
        }
    }
    if (levels && (level_samples += kBatch) >= 48000u * 2u) {
        std::fprintf(stderr, "[spu2] levels: voices %.0f, music %.0f, mvol core0 %04X/%04X core1 %04X/%04X\n", std::sqrt(voice_energy / static_cast<double>(level_samples * 2)),
                     std::sqrt(music_energy / static_cast<double>(level_samples * 2)), g_cores[0].mvol[0], g_cores[0].mvol[1], g_cores[1].mvol[0], g_cores[1].mvol[1]);
        voice_energy = music_energy = 0;
        level_samples = 0;
    }
    const bool core1_active = (g_cores[1].attr & 0x8000u) != 0;
    for (unsigned n = 0; n < kBatch; ++n) {
        const std::int32_t l = core1_active ? core_out[1][n][0] : core_out[0][n][0];
        const std::int32_t r = core1_active ? core_out[1][n][1] : core_out[0][n][1];
        out[n * 2] = soft_clip16(g_dc.step(0, l));
        out[n * 2 + 1] = soft_clip16(g_dc.step(1, r));
    }
    write_rings(0, rings[0]);
    write_rings(1, rings[1]);
    if (count && ++ticks % 15000 == 0)
        std::fprintf(stderr, "[spu2] %.1f voices per batch (attack %.1f decay %.1f sustain %.1f release %.1f)\n", static_cast<double>(active) / ticks,
                     static_cast<double>(phases[1]) / ticks, static_cast<double>(phases[2]) / ticks, static_cast<double>(phases[3]) / ticks, static_cast<double>(phases[4]) / ticks);
    if (g_record) g_audio.insert(g_audio.end(), out, out + kBatch * 2);
    if (g_sink) g_sink(out, kBatch);
    feed_input(0);
    feed_input(1);
    g_next_tick += kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

void keep_ticking() {
    if (g_tick_pending) return;
    g_tick_pending = true;
    g_next_tick = kernel::now() + kBatch * kCyclesPerSample;
    kernel::schedule(g_next_tick, kernel::Job{kernel::kJobSpuTick});
}

std::uint32_t set_hi(std::uint32_t address, std::uint32_t v) { return ((v & 0xFu) << 16) | (address & 0xFFFFu); }
std::uint32_t set_lo(std::uint32_t address, std::uint32_t v) { return (address & 0xF0000u) | (v & 0xFFFFu); }

std::uint32_t read_voice(Core &k, std::uint32_t off) {
    if (off < 0x180u) {
        const Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0: return v.voll;
        case 0x2: return v.volr;
        case 0x4: return v.pitch;
        case 0x6: return v.adsr1;
        case 0x8: return v.adsr2;
        case 0xA: return static_cast<std::uint32_t>(v.env.level);
        case 0xC: return static_cast<std::uint32_t>(v.vol[0].level);
        default: return static_cast<std::uint32_t>(v.vol[1].level);
        }
    }
    const Voice &v = k.voices[(off - 0x1C0u) / 12];
    const std::uint32_t nax = (v.block[0] + 1 + (v.position >> 14)) & kRamMask;
    switch ((off - 0x1C0u) % 12) {
    case 0: return v.ssa >> 16;
    case 2: return v.ssa & 0xFFFFu;
    case 4: return v.lsax >> 16;
    case 6: return v.lsax & 0xFFFFu;
    case 8: return nax >> 16;
    default: return nax & 0xFFFFu;
    }
}

void write_voice(Core &k, std::uint32_t off, std::uint32_t value) {
    if (off < 0x180u) {
        Voice &v = k.voices[off >> 4];
        switch (off & 0xFu) {
        case 0x0:
            v.voll = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[0].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x2:
            v.volr = static_cast<std::uint16_t>(value);
            if (!(value & 0x8000u)) v.vol[1].level = static_cast<std::int16_t>(value << 1);
            break;
        case 0x4: v.pitch = static_cast<std::uint16_t>(value); break;
        case 0x6: v.adsr1 = static_cast<std::uint16_t>(value); break;
        case 0x8: v.adsr2 = static_cast<std::uint16_t>(value); break;
        case 0xA: v.env.level = static_cast<std::int16_t>(value); break;
        default: break;
        }
        return;
    }
    Voice &v = k.voices[(off - 0x1C0u) / 12];
    switch ((off - 0x1C0u) % 12) {
    case 0: v.ssa = set_hi(v.ssa, value); break;
    case 2: v.ssa = set_lo(v.ssa, value); break;
    case 4: v.lsax = set_hi(v.lsax, value); v.lsax_written = true; break;
    case 6: v.lsax = set_lo(v.lsax, value); v.lsax_written = true; break;
    case 8: v.next = set_hi(v.next, value); break;
    default: v.next = set_lo(v.next, value); break;
    }
}

void key(Core &k, std::uint32_t mask, bool on) {
    for (int i = 0; i < 24; ++i) {
        if (!(mask & (1u << i))) continue;
        Voice &v = k.voices[i];
        if (on) v.key_on = true;
        else if (v.key_on) v.key_on = false;
        else if (v.phase != kOff) v.phase = kRelease;
    }
}

std::uint32_t read_core(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) return read_voice(k, off);
    switch (off) {
    case 0x19A: return k.attr;
    case 0x19C: return k.irqa >> 16;
    case 0x19E: return k.irqa & 0xFFFFu;
    case 0x1A8: return k.tsa >> 16;
    case 0x1AA: return k.tsa & 0xFFFFu;
    case 0x1B0: return k.admas;
    case 0x340:
    case 0x342: {
        std::uint32_t endx = 0;
        for (int i = 0; i < 24; ++i)
            if (k.voices[i].end) endx |= 1u << i;
        return off == 0x340 ? endx & 0xFFFFu : endx >> 16;
    }
    case 0x344:
        if (g_statx_settling[core]) {
            --g_statx_settling[core];
            return 0;
        }
        return 0x80u;
    default: return k.regs[off >> 1];
    }
}

void write_core(int core, std::uint32_t off, std::uint32_t value) {
    Core &k = g_cores[core];
    static const bool trace = std::getenv("PS2_TRACE_SPU2") != nullptr;
    if (trace && off >= 0x180u && !(off >= 0x1C0u && off < 0x2E0u) && off != 0x1AC)
        std::fprintf(stderr, "[spu2] core %d reg 0x%03X = 0x%04X\n", core, off, value);
    if (off < 0x180u || (off >= 0x1C0u && off < 0x2E0u)) {
        write_voice(k, off, value);
        return;
    }
    k.regs[off >> 1] = static_cast<std::uint16_t>(value);
    switch (off) {
    case 0x19A:
        if ((value & 0x8000u) && !(k.attr & 0x8000u)) g_statx_settling[core] = 16;
        k.attr = static_cast<std::uint16_t>(value);
        if (!(value & 0x40u)) k.irq = false;
        break;
    case 0x19C: k.irqa = set_hi(k.irqa, value); break;
    case 0x19E: k.irqa = set_lo(k.irqa, value); break;
    case 0x1A0: key(k, value, true); break;
    case 0x1A2: key(k, value << 16, true); break;
    case 0x1A4: key(k, value, false); break;
    case 0x1A6: key(k, value << 16, false); break;
    case 0x1A8: k.tsa = set_hi(k.tsa, value); break;
    case 0x1AA: k.tsa = set_lo(k.tsa, value); break;
    case 0x1AC:
        check_irq(k.tsa, 1);
        g_ram[k.tsa] = static_cast<std::uint16_t>(value);
        k.tsa = (k.tsa + 1) & kRamMask;
        break;
    case 0x1B0:
        k.admas = static_cast<std::uint16_t>(value);
        if (!value) k.input_count = k.input_read = 0;
        break;
    case 0x340:
        for (int i = 0; i < 16; ++i) k.voices[i].end = false;
        break;
    case 0x342:
        for (int i = 16; i < 24; ++i) k.voices[i].end = false;
        break;
    default: break;
    }
}

std::uint16_t *master_reg(int core, std::uint32_t off) {
    Core &k = g_cores[core];
    switch (off) {
    case 0x0: return &k.mvol[0];
    case 0x2: return &k.mvol[1];
    case 0x4: return &k.evol[0];
    case 0x6: return &k.evol[1];
    case 0x8: return &k.avol[0];
    case 0xA: return &k.avol[1];
    case 0xC: return &k.bvol[0];
    case 0xE: return &k.bvol[1];
    case 0x10: return &k.mvolx[0];
    case 0x12: return &k.mvolx[1];
    default:
        if (off >= 0x14u && off < 0x28u) return &k.rcoef[(off - 0x14u) >> 1];
        return nullptr;
    }
}

std::uint32_t read_global(std::uint32_t off) {
    switch (off) {
    case 0x7C0: return g_spdif_out;
    case 0x7C2: return (g_cores[0].irq ? 4u : 0u) | (g_cores[1].irq ? 8u : 0u);
    case 0x7C6: return g_spdif_mode;
    case 0x7C8: return g_spdif_media;
    default: return 0;
    }
}

void write_global(std::uint32_t off, std::uint32_t value) {
    switch (off) {
    case 0x7C0: g_spdif_out = static_cast<std::uint16_t>(value); break;
    case 0x7C6: g_spdif_mode = static_cast<std::uint16_t>(value); break;
    case 0x7C8: g_spdif_media = static_cast<std::uint16_t>(value); break;
    default: break;
    }
}

}

void reset() {
    kernel::register_job(kernel::kJobSpuTick, [](const kernel::Job &) { tick(); });
    std::fill(g_ram.begin(), g_ram.end(), 0);
    for (Core &k : g_cores) k = Core{};
    std::memset(g_block_end, 0, sizeof g_block_end);
    g_dc.clear();
    g_spdif_out = g_spdif_mode = g_spdif_media = 0;
    g_audio.clear();
    g_record = std::getenv("PS2_DUMP_AUDIO") != nullptr;
    g_next_tick = 0;
    g_tick_pending = false;
}

std::uint16_t *ram() { return g_ram.data(); }

std::uint32_t read(std::uint32_t a, unsigned size) {
    keep_ticking();
    const std::uint32_t off = a & 0x7FEu;
    std::uint32_t value = 0;
    if (off < 0x760u) value = read_core((off & 0x400u) ? 1 : 0, off & 0x3FEu);
    else if (off < 0x7B0u) {
        if (const std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) value = *reg;
    } else value = read_global(off);
    if (size == 4) value |= read(a + 2, 2) << 16;
    return value;
}

void write(std::uint32_t a, std::uint32_t v, unsigned size) {
    keep_ticking();
    if (size == 4) {
        write(a, v & 0xFFFFu, 2);
        write(a + 2, v >> 16, 2);
        return;
    }
    const std::uint32_t off = a & 0x7FEu;
    v &= 0xFFFFu;
    if (off < 0x760u) write_core((off & 0x400u) ? 1 : 0, off & 0x3FEu, v);
    else if (off < 0x7B0u) {
        if (std::uint16_t *reg = master_reg((off - 0x760u) / 0x28, (off - 0x760u) % 0x28)) *reg = static_cast<std::uint16_t>(v);
    } else write_global(off, v);
}

void dma(int core, std::uint32_t madr, std::uint32_t words, bool to_spu, int channel) {
    keep_ticking();
    Core &k = g_cores[core];
    if (to_spu && (k.admas & (1u << core))) {
        k.transfers.push_back(Transfer{madr, words * 4, channel});
        feed_input(core);
        return;
    }
    const std::uint32_t halfwords = words * 2;
    if (to_spu) check_irq(k.tsa, halfwords);
    for (std::uint32_t i = 0; i < halfwords; ++i) {
        std::uint16_t *spu = &g_ram[(k.tsa + i) & kRamMask];
        std::uint8_t *iop = ram_ptr(madr + i * 2);
        if (to_spu) std::memcpy(spu, iop, 2);
        else std::memcpy(iop, spu, 2);
    }
    k.tsa = (k.tsa + halfwords) & kRamMask;
    if (channel >= 0) kernel::schedule(kernel::now() + 64 + words / 4, kernel::Job{kernel::kJobDmaDone, static_cast<std::uint32_t>(channel)});
}

void stop_dma(int core) { g_cores[core].transfers.clear(); }

void set_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { g_sink = std::move(sink); }

void dump_voices() {
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 24; ++i) {
            const Voice &v = g_cores[c].voices[i];
            if (v.phase == kOff && !v.end) continue;
            const std::uint16_t header = g_ram[v.block[0] & kRamMask];
            std::fprintf(stderr, "[spu2] core %d voice %d phase %d ssa 0x%05X lsax 0x%05X block 0x%05X flags %X next 0x%05X pitch 0x%04X env %d end %d\n", c, i,
                         static_cast<int>(v.phase), v.ssa, v.lsax, v.block[0], header >> 8, v.next, v.pitch, v.env.level, v.end ? 1 : 0);
        }
}

void dump_audio(const char *path) {
    std::FILE *f = std::fopen(path, "wb");
    if (!f) return;
    const std::uint32_t bytes = static_cast<std::uint32_t>(g_audio.size() * 2);
    const std::uint32_t header[] = {0x46464952u, 36 + bytes, 0x45564157u, 0x20746D66u, 16,         0x00020001u,
                                    48000,       48000 * 4,  0x00100004u, 0x61746164u, bytes};
    std::fwrite(header, 4, sizeof header / 4, f);
    std::fwrite(g_audio.data(), 2, g_audio.size(), f);
    std::fclose(f);
}

}

namespace ps2::iop::spu2 {

void state(ps2::state::Stream &s) {
    s.tag("spu2");
    s.vec(g_ram);
    for (Core &k : g_cores) {
        s.pod(k.voices);
        if (s.loading()) {
            for (const Voice &v : k.voices)
                for (int i = 0; i < 2; ++i) block_end(v)[i] = (g_ram[v.block[i] & kRamMask] >> 8) & 1u;
            g_dc.clear();
        }
        s.pod(k.attr);
        s.pod(k.admas);
        s.pod(k.irqa);
        s.pod(k.tsa);
        s.pod(k.mvol);
        s.pod(k.bvol);
        s.pod(k.avol);
        s.pod(k.evol);
        s.pod(k.mvolx);
        s.pod(k.rcoef);
        s.pod(k.irq);
        s.pod(k.input);
        s.pod(k.input_read);
        s.pod(k.input_count);
        s.deque(k.transfers, [&s](Transfer &t) {
            s.pod(t.madr);
            s.pod(t.bytes);
            s.pod(t.channel);
        });
        s.pod(k.regs);
        s.pod(k.rev);
    }
    s.pod(g_spdif_out);
    s.pod(g_spdif_mode);
    s.pod(g_spdif_media);
    s.pod(g_next_tick);
    s.pod(g_tick_pending);
}

}
