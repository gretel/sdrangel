// Bit-exactness harness for PlutoSDR int16 -> Sample decimation/conversion.
// Compile against the old and new trees and compare the printed hash.

#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>

#include "dsp/decimators.h"

static uint64_t hashOut(const SampleVector& v, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        uint32_t a = static_cast<uint32_t>(v[i].real());
        uint32_t b = static_cast<uint32_t>(v[i].imag());
        for (int k = 0; k < 4; ++k) {
            h ^= (a >> (8*k)) & 0xff; h *= 1099511628211ULL;
            h ^= (b >> (8*k)) & 0xff; h *= 1099511628211ULL;
        }
    }
    return h;
}

template<bool IQOrder>
static uint64_t runOne(const std::vector<qint16>& in, int log2, int mode)
{
    SampleVector out(in.size());
    SampleVector::iterator it = out.begin();
    size_t len = in.size();
    Decimators<qint32, qint16, 24, 12, IQOrder> d;
    switch (log2) {
        case 0: d.decimate1(&it, in.data(), (qint32)len); break;
        case 1:
            if (mode == 0) d.decimate2_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate2_sup(&it, in.data(), (qint32)len);
            else if (mode == 2) d.decimate2_cen(&it, in.data(), (qint32)len);
            else d.decimate2_u(&it, in.data(), (qint32)len);
            break;
        case 2:
            if (mode == 0) d.decimate4_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate4_sup(&it, in.data(), (qint32)len);
            else d.decimate4_cen(&it, in.data(), (qint32)len);
            break;
        case 3:
            if (mode == 0) d.decimate8_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate8_sup(&it, in.data(), (qint32)len);
            else d.decimate8_cen(&it, in.data(), (qint32)len);
            break;
        case 4:
            if (mode == 0) d.decimate16_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate16_sup(&it, in.data(), (qint32)len);
            else d.decimate16_cen(&it, in.data(), (qint32)len);
            break;
        case 5:
            if (mode == 0) d.decimate32_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate32_sup(&it, in.data(), (qint32)len);
            else d.decimate32_cen(&it, in.data(), (qint32)len);
            break;
        default:
            if (mode == 0) d.decimate64_inf(&it, in.data(), (qint32)len);
            else if (mode == 1) d.decimate64_sup(&it, in.data(), (qint32)len);
            else d.decimate64_cen(&it, in.data(), (qint32)len);
            break;
    }
    size_t count = static_cast<size_t>(it - out.begin());
    uint64_t h = hashOut(out, count);
    h ^= (uint64_t)count * 0x9e3779b97f4a7c15ULL;
    return h;
}

int main()
{
    std::vector<qint16> in(32768);
    uint64_t s = 0x243f6a8885a308d3ULL;
    auto rnd = [&]() -> qint16 {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return static_cast<qint16>(s);
    };
    for (size_t i = 0; i < in.size(); ++i) {
        if (i % 53 == 0) in[i] = -32768;
        else if (i % 53 == 1) in[i] = 32767;
        else if (i % 53 == 2) in[i] = 0;
        else in[i] = rnd();
    }

    uint64_t total = 1469598103934665603ULL;
    auto mix = [&](uint64_t h, int tag) {
        total ^= h ^ (uint64_t)tag * 0x100000001b3ULL;
        total *= 1099511628211ULL;
    };

    // decimate1 coverage: IQ/QI, varied even lengths incl. non-multiple-of-8 tails
    for (size_t len : {0u, 2u, 4u, 6u, 8u, 10u, 14u, 16u, 30u, 32u, 34u, 32766u, 32768u}) {
        std::vector<qint16> part(in.begin(), in.begin() + len);
        mix(runOne<true>(part, 0, 0), 100 + (int)len);
        mix(runOne<false>(part, 0, 0), 200 + (int)len);
    }

    for (int log2 = 1; log2 <= 6; ++log2) {
        for (int mode = 0; mode < 4; ++mode) {
            if (log2 >= 2 && mode == 3) continue;
            if (log2 <= 2 || true) {
                mix(runOne<true>(in, log2, mode), 1000 + log2 * 10 + mode);
                mix(runOne<false>(in, log2, mode), 2000 + log2 * 10 + mode);
            }
        }
    }

    std::printf("decimators hash %016llx\n", (unsigned long long)total);
    return 0;
}
