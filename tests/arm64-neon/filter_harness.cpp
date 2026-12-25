// Standalone bit-exactness and benchmark harness for the 24-bit
// IntHalfbandFilterEO decimation chain (ARM64/NEON vs scalar reference).
//
// Compile with -DSDR_RX_SAMPLE_24BIT -DUSE_NEON -O3 -march=armv8-a -std=c++17.
// The reference implementation is the pre-optimisation header (old_*),
// instantiated with <qint64, qint64, 48, true> exactly as the old
// DownChannelizer did.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>

#include "dsp/dsptypes.h"
#include "dsp/inthalfbandfiltereo.h"

#define IntHalfbandFilterEO IntHalfbandFilterEOReference
#include "old_inthalfbandfiltereo.h"
#undef IntHalfbandFilterEO

using NewFilter = IntHalfbandFilterEO<qint32, qint64, 48, true>;
using RefFilter = IntHalfbandFilterEOReference<qint64, qint64, 48, true>;

static uint64_t hashSamples(const std::vector<Sample>& v)
{
    uint64_t h = 1469598103934665603ULL;
    for (const Sample& s : v) {
        uint32_t a = static_cast<uint32_t>(s.real());
        uint32_t b = static_cast<uint32_t>(s.imag());
        for (int i = 0; i < 4; ++i) {
            h ^= (a >> (8*i)) & 0xff; h *= 1099511628211ULL;
            h ^= (b >> (8*i)) & 0xff; h *= 1099511628211ULL;
        }
    }
    return h;
}

static void refWork(RefFilter& f, int mode, const Sample* in, size_t n, std::vector<Sample>& out)
{
    for (size_t i = 0; i < n; ++i) {
        Sample s = in[i];
        bool emit = false;
        if (mode == 0) emit = f.workDecimateCenter(&s);
        else if (mode == 1) emit = f.workDecimateLowerHalf(&s);
        else emit = f.workDecimateUpperHalf(&s);
        if (emit) out.push_back(s);
    }
}

static void newWorkPerSample(NewFilter& f, int mode, const Sample* in, size_t n, std::vector<Sample>& out)
{
    for (size_t i = 0; i < n; ++i) {
        Sample s = in[i];
        bool emit = false;
        if (mode == 0) emit = f.workDecimateCenter(&s);
        else if (mode == 1) emit = f.workDecimateLowerHalf(&s);
        else emit = f.workDecimateUpperHalf(&s);
        if (emit) out.push_back(s);
    }
}

static void newWorkBlock(NewFilter& f, int mode, const qint32* in, size_t n, std::vector<qint32>& out)
{
    // Upper bound: ceil(n/2) samples -> 2*ceil(n/2) ints.
    std::vector<qint32> tmp((n + 1)); // safe: 2*ceil(n/2) <= n+1 ints? no, sample count *2 = n+2; resize below
    tmp.resize(2 * ((n + 1) / 2));
    std::size_t got = f.decimateBlock(static_cast<NewFilter::DecimateMode>(mode), in, n, tmp.data());
    out.insert(out.end(), tmp.begin(), tmp.begin() + 2 * got);
}

static void blockify(const std::vector<Sample>& in, std::vector<qint32>& out)
{
    out.resize(in.size() * 2);
    for (size_t i = 0; i < in.size(); ++i) {
        out[2*i] = in[i].real();
        out[2*i+1] = in[i].imag();
    }
}

static bool testChain(int stages, const std::vector<int>& modes, const std::vector<Sample>& input,
                      const std::vector<size_t>& chunks, std::string& err)
{
    RefFilter ref[7];
    NewFilter neu[7];
    std::vector<Sample> refOut, workOut;
    std::vector<qint32> cur;
    blockify(input, cur);

    // Need separate per-sample path for each filter too; compare block pipeline
    // against old reference on the same chunk sequence.
    size_t pos = 0;
    size_t chunkIdx = 0;
    while (pos < input.size()) {
        size_t n = std::min(chunks[chunkIdx++ % chunks.size()], input.size() - pos);
        std::vector<Sample> block(input.begin() + pos, input.begin() + pos + n);
        // reference chain per sample
        for (const Sample& s0 : block) {
            Sample s = s0;
            bool alive = true;
            for (int st = 0; st < stages; ++st) {
                bool emit;
                if (modes[st] == 0) emit = ref[st].workDecimateCenter(&s);
                else if (modes[st] == 1) emit = ref[st].workDecimateLowerHalf(&s);
                else emit = ref[st].workDecimateUpperHalf(&s);
                if (!emit) { alive = false; break; }
            }
            if (alive) refOut.push_back(s);
        }
        // new block chain
        std::vector<qint32> stageIn;
        blockify(block, stageIn);
        std::vector<qint32> stageOut;
        for (int st = 0; st < stages; ++st) {
            std::vector<qint32> tmp;
            newWorkBlock(neu[st], modes[st], stageIn.data(), stageIn.size()/2, tmp);
            stageIn.swap(tmp);
            if (stageIn.empty()) break;
        }
        // collapse to samples
        for (size_t i = 0; i + 1 < stageIn.size(); i += 2) {
            workOut.push_back(Sample(stageIn[i], stageIn[i+1]));
        }
        pos += n;
    }

    if (refOut.size() != workOut.size()) {
        err = "chain size mismatch stages=" + std::to_string(stages) + " ref=" + std::to_string(refOut.size()) +
              " new=" + std::to_string(workOut.size());
        return false;
    }
    for (size_t i = 0; i < refOut.size(); ++i) {
        if (refOut[i].real() != workOut[i].real() || refOut[i].imag() != workOut[i].imag()) {
            err = "chain sample mismatch stages=" + std::to_string(stages) + " at " + std::to_string(i) +
                  " ref=" + std::to_string(refOut[i].real()) + "," + std::to_string(refOut[i].imag()) +
                  " new=" + std::to_string(workOut[i].real()) + "," + std::to_string(workOut[i].imag());
            return false;
        }
    }
    return true;
}

static bool testSingleModes(const std::vector<Sample>& input, std::string& err)
{
    // Per-mode: old reference per-sample vs new per-sample vs new block, with multiple parities/chunkings.
    for (int mode = 0; mode < 3; ++mode) {
        for (int pre = 0; pre < 2; ++pre) {
            if (pre) {
                // consume one sample to start on odd state/parity
                RefFilter r0; NewFilter n0;
                Sample s = input[0]; r0.workDecimateCenter(&s); n0.workDecimateCenter(&s);
            }
            RefFilter rf;
            NewFilter nf, nb;
            // Advance parity if requested
            if (pre) {
                for (int k = 0; k < 1; ++k) {
                    Sample z(1, 2);
                    if (mode == 0) { rf.workDecimateCenter(&z); nf.workDecimateCenter(&z); nb.workDecimateCenter(&z); }
                    else if (mode == 1) { rf.workDecimateLowerHalf(&z); nf.workDecimateLowerHalf(&z); nb.workDecimateLowerHalf(&z); }
                    else { rf.workDecimateUpperHalf(&z); nf.workDecimateUpperHalf(&z); nb.workDecimateUpperHalf(&z); }
                }
            }
            std::vector<Sample> ro, po;
            std::vector<qint32> bo;
            refWork(rf, mode, input.data(), input.size(), ro);
            newWorkPerSample(nf, mode, input.data(), input.size(), po);
            std::vector<qint32> in32; blockify(input, in32);
            newWorkBlock(nb, mode, in32.data(), input.size(), bo);
            std::vector<Sample> boS;
            for (size_t i = 0; i + 1 < bo.size(); i += 2) boS.push_back(Sample(bo[i], bo[i+1]));
            if (ro.size() != po.size() || ro.size() != boS.size()) {
                err = "mode size mismatch mode=" + std::to_string(mode) + " pre=" + std::to_string(pre) +
                      " ref=" + std::to_string(ro.size()) + " per=" + std::to_string(po.size()) +
                      " block=" + std::to_string(boS.size());
                return false;
            }
            for (size_t i = 0; i < ro.size(); ++i) {
                if (ro[i].real() != po[i].real() || ro[i].imag() != po[i].imag() ||
                    ro[i].real() != boS[i].real() || ro[i].imag() != boS[i].imag()) {
                    err = "mode mismatch mode=" + std::to_string(mode) + " pre=" + std::to_string(pre) +
                          " at " + std::to_string(i);
                    return false;
                }
            }
        }
    }
    return true;
}

int main()
{
    const size_t N = 200000;
    std::vector<Sample> input(N);
    uint64_t state = 0x123456789abcdefULL;
    auto rnd = [&]() -> qint32 {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return static_cast<qint32>(state);
    };
    for (size_t i = 0; i < N; ++i) {
        // mix of full-range random, extreme, zeros and constant values
        if (i % 97 == 0) input[i] = Sample(rnd() % 8388609, rnd() % 8388609);
        else if (i % 97 == 1) input[i] = Sample(-8388608, 8388608);
        else if (i % 97 == 2) input[i] = Sample(8388608, -8388608);
        else if (i % 97 == 3) input[i] = Sample(0, 0);
        else if (i % 97 == 4) input[i] = Sample(rnd() % 8388609, 0);
        else input[i] = Sample((rnd() % 16777217) - 8388608, (rnd() % 16777217) - 8388608);
    }

    std::string err;

    // 1. single-stage, all modes, both parities, per-sample and block
    if (!testSingleModes(input, err)) { std::fprintf(stderr, "FAIL: %s\n", err.c_str()); return 1; }

    // 2. chains 1..7 with all mode patterns (rotating), arbitrary chunk boundaries
    std::vector<size_t> chunks = {1, 2, 3, 7, 64, 1024, 4096};
    for (int stages = 1; stages <= 7; ++stages) {
        for (int pattern = 0; pattern < 6; ++pattern) {
            std::vector<int> modes;
            for (int st = 0; st < stages; ++st) {
                if (pattern == 0) modes.push_back(0);
                else if (pattern == 1) modes.push_back(1);
                else if (pattern == 2) modes.push_back(2);
                else modes.push_back((st * (pattern - 1) + pattern) % 3);
            }
            if (!testChain(stages, modes, input, chunks, err)) {
                std::fprintf(stderr, "FAIL: %s\n", err.c_str()); return 1;
            }
        }
    }

    // 3. benchmark: kernel cost per baseband input sample (single stage and 7-stage chain)
    const size_t NB = 100000;
    std::vector<qint32> benchIn;
    blockify(std::vector<Sample>(input.begin(), input.begin() + NB), benchIn);

    auto benchNew = [&](int stages, bool block, double& nsPerBaseband, double& nsPerFinalOut) {
        std::vector<int> modes;
        for (int i = 0; i < stages; ++i) modes.push_back(i % 3);
        NewFilter filters[7];
        std::vector<qint32> bufs[2];
        std::vector<Sample> sampleBuf;
        const int reps = 50;
        volatile qint32 sink = 0;
        size_t finalOutCount = 0;

        auto runOnce = [&]() {
            const qint32* curIn = benchIn.data();
            size_t inCount = NB;
            for (int st = 0; st < stages; ++st) {
                std::vector<qint32>& out = bufs[st & 1];
                size_t outCount = 0;
                if (block) {
                    out.resize(2 * ((inCount + 1) / 2));
                    outCount = filters[st].decimateBlock(static_cast<NewFilter::DecimateMode>(modes[st]),
                                                         curIn, inCount, out.data());
                } else {
                    sampleBuf.resize(inCount);
                    for (size_t i = 0; i < inCount; ++i) sampleBuf[i] = Sample(curIn[2*i], curIn[2*i+1]);
                    out.resize(2 * ((inCount + 1) / 2));
                    for (size_t i = 0; i < inCount; ++i) {
                        Sample s = sampleBuf[i];
                        bool emit = (modes[st] == 0) ? filters[st].workDecimateCenter(&s)
                                  : (modes[st] == 1) ? filters[st].workDecimateLowerHalf(&s)
                                                     : filters[st].workDecimateUpperHalf(&s);
                        if (emit) {
                            out[2*outCount] = s.real();
                            out[2*outCount + 1] = s.imag();
                            ++outCount;
                        }
                    }
                }
                if (outCount > 0) sink ^= out[0];
                curIn = out.data();
                inCount = outCount;
                finalOutCount = outCount;
                if (inCount == 0) break;
            }
        };

        for (int w = 0; w < 20; ++w) runOnce(); // warm-up: ramp CPU and caches
        auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r) runOnce();
        auto t1 = std::chrono::steady_clock::now();
        double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
        nsPerBaseband = ns / (NB * reps);
        nsPerFinalOut = ns / (reps * std::max<size_t>(1, finalOutCount));
        (void) sink;
    };

    double ns1b = 0, ns1o = 0, ns7b = 0, ns7o = 0, ns7s = 0, ns7so = 0;
    benchNew(1, true, ns1b, ns1o);
    benchNew(7, true, ns7b, ns7o);
    benchNew(7, false, ns7s, ns7so);

    std::printf("PASS filter bit-exact (modes, parities, 1..7 chains, random chunks)\n");
    std::printf("BENCH new block 1-stage: %.1f ns/baseband-sample %.1f ns/output-sample\n", ns1b, ns1o);
    std::printf("BENCH new block 7-stage: %.1f ns/baseband-sample %.1f ns/final-output-sample\n", ns7b, ns7o);
    std::printf("BENCH new per-sample 7-stage: %.1f ns/baseband-sample\n", ns7s);
    return 0;
}
