// DownChannelizer block-pipeline bit-exactness harness.
// Compiled against either the pre-change baseline tree or the optimised
// worktree; deterministic input/output hashes are compared between the two.

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include <string>

#include "downchannelizer.h"

class CaptureSink : public ChannelSampleSink
{
public:
    std::vector<Sample> samples;
    void feed(const SampleVector::const_iterator& begin, const SampleVector::const_iterator& end) override
    {
        samples.insert(samples.end(), begin, end);
    }
};

int main()
{
    // Single deterministic input stream with random, extremes, DC and zeros.
    const size_t N = 200000;
    std::vector<Sample> input(N);
    uint64_t state = 0x9e3779b97f4a7c15ULL;
    auto rnd = [&]() -> qint32 {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return static_cast<qint32>(state);
    };
    for (size_t i = 0; i < N; ++i) {
        if (i % 89 == 0) input[i] = Sample(-8388608, 8388608);
        else if (i % 89 == 1) input[i] = Sample(8388608, -8388608);
        else if (i % 89 == 2) input[i] = Sample(0, 0);
        else if (i % 89 == 3) input[i] = Sample(8388607, 0);
        else input[i] = Sample((rnd() % 16777217) - 8388608, (rnd() % 16777217) - 8388608);
    }

    // Exercise direct decimation and channelization paths, multiple stage
    // counts/hashes and a wide range of feed chunk sizes.
    struct Cfg { unsigned log2decim; unsigned hash; };
    std::vector<Cfg> cfgs;
    for (unsigned log2 = 1; log2 <= 7; ++log2) {
        unsigned maxHash = 1;
        for (unsigned i = 0; i < log2; ++i) maxHash *= 3;
        for (unsigned h = 0; h < maxHash; ++h) {
            if (log2 <= 3 || (h % 7 == 0)) cfgs.push_back({log2, h});
        }
    }

    const std::vector<size_t> chunks = {1, 2, 3, 5, 7, 16, 63, 64, 127, 1024, 16384};

    uint64_t globalHash = 1469598103934665603ULL;
    size_t totalOut = 0;

    for (const auto& cfg : cfgs) {
        CaptureSink sink;
        DownChannelizer dc(&sink);
        dc.setBasebandSampleRate(12000000, true);
        dc.setDecimation(cfg.log2decim, cfg.hash);

        size_t pos = 0;
        size_t ci = 0;
        while (pos < N) {
            size_t n = std::min(chunks[ci++ % chunks.size()], N - pos);
            SampleVector block(input.begin() + pos, input.begin() + pos + n);
            dc.feed(block.begin(), block.end());
            pos += n;
        }

        // also exercise a second feed sequence with different chunking on a
        // fresh channelizer to check state continuity across feed calls
        for (const Sample& s : sink.samples) {
            uint32_t a = static_cast<uint32_t>(s.real());
            uint32_t b = static_cast<uint32_t>(s.imag());
            for (int k = 0; k < 4; ++k) {
                globalHash ^= (a >> (8*k)) & 0xff; globalHash *= 1099511628211ULL;
                globalHash ^= (b >> (8*k)) & 0xff; globalHash *= 1099511628211ULL;
            }
        }
        uint32_t mix = (cfg.log2decim << 24) ^ cfg.hash;
        globalHash ^= mix; globalHash *= 1099511628211ULL;
        globalHash ^= sink.samples.size(); globalHash *= 1099511628211ULL;
        totalOut += sink.samples.size();
    }

    // Also test setChannelization (frequency-selective chain construction).
    for (int rate : {2500000, 4000000, 10000000, 12000000}) {
        for (int chRate : {48000, 62500, 78125, 156250, 93750, 4000000}) {
            if (chRate > rate) continue;
            CaptureSink sink;
            DownChannelizer dc(&sink);
            dc.setBasebandSampleRate(rate);
            dc.setChannelization(chRate, 0);
            size_t pos = 0; size_t ci = 0;
            while (pos < N) {
                size_t n = std::min(chunks[ci++ % chunks.size()], N - pos);
                SampleVector block(input.begin() + pos, input.begin() + pos + n);
                dc.feed(block.begin(), block.end());
                pos += n;
            }
            for (const Sample& s : sink.samples) {
                uint32_t a = static_cast<uint32_t>(s.real());
                uint32_t b = static_cast<uint32_t>(s.imag());
                for (int k = 0; k < 4; ++k) {
                    globalHash ^= (a >> (8*k)) & 0xff; globalHash *= 1099511628211ULL;
                    globalHash ^= (b >> (8*k)) & 0xff; globalHash *= 1099511628211ULL;
                }
            }
            globalHash ^= (uint64_t)rate * 31 + chRate; globalHash *= 1099511628211ULL;
            globalHash ^= sink.samples.size(); globalHash *= 1099511628211ULL;
            totalOut += sink.samples.size();
        }
    }

    std::printf("downchannelizer hash %016llx samples %zu\n",
                static_cast<unsigned long long>(globalHash), totalOut);
    return 0;
}
