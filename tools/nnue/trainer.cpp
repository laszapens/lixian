// Lixian (离弦) - NNUE trainer.
//
// The feature transformer is indexed by absolute color; its two outputs are
// concatenated in side-to-move order. Backpropagation uses the inverse mapping.
// Labels are either search centipawns or precomputed residual centipawns. The
// residual format has a distinct magic so it cannot be loaded as a full eval.
// Training shuffles a bounded, deduplicated sample and selects checkpoints on
// held-out board/mirror groups. Legacy records do not contain game identifiers.
//
#include <omp.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include <unordered_set>
#include <limits>
#include <stdexcept>

namespace {

constexpr int INPUT_DIM = 768;
#ifndef LIXIAN_L1
#define LIXIAN_L1 256
#endif
#ifndef LIXIAN_L2
#define LIXIAN_L2 32
#endif
constexpr int L1 = LIXIAN_L1;
constexpr int L2 = LIXIAN_L2;
static_assert(L1 % 16 == 0 && L2 % 16 == 0, "SIMD dimensions must be multiples of 16");
constexpr int RECORD_SIZE = 120;
constexpr int MAX_ACTIVE = 32;

struct Record {
    uint64_t occ[2];
    uint64_t piece[12];
    int16_t cp;
    int8_t result;
    int8_t turn;  // 0 = white to move, 1 = black to move
    uint8_t pad[4];
};
static_assert(sizeof(Record) == RECORD_SIZE, "record layout mismatch");

struct Sample {
    int16_t feat[2][MAX_ACTIVE];
    int8_t count[2];
    float target;
    int phase;   // tapered-eval phase, mirrors the engine's 0..24
    int turn;    // 0 = white to move, 1 = black to move
};

float g_scale = 400.0f;

// The net is trained to regress q = cp / scale directly. A pure result-based
// sigmoid target was tried first and plateaued, because a 3-outcome signal is
// far too coarse to teach positional nuance.
inline float sigmoid(float cp) { return 1.0f / (1.0f + std::exp(-cp / g_scale)); }

inline int featureIndex(int persp, int piece, int sq) {
    const int rel = persp == 0 ? sq : (sq ^ 56);
    const int block = (piece / 6 == persp) ? (piece % 6) : (6 + piece % 6);
    return rel + 64 * block;
}

void decode(const Record& r, Sample& s) {
    // Absolute perspectives: 0 = WHITE, 1 = BLACK, exactly like the engine's
    // accumulators. The side-to-move ordering only matters when concatenating
    // for the forward pass.
    std::memset(s.feat, 0, sizeof(s.feat));
    s.count[0] = s.count[1] = 0;
    for (int piece = 0; piece < 12; ++piece) {
        uint64_t b = r.piece[piece];
        while (b) {
            const int sq = __builtin_ctzll(b);
            b &= b - 1;
            if (s.count[0] < MAX_ACTIVE)
                s.feat[0][s.count[0]++] = int16_t(featureIndex(0, piece, sq));
            if (s.count[1] < MAX_ACTIVE)
                s.feat[1][s.count[1]++] = int16_t(featureIndex(1, piece, sq));
        }
    }
    s.turn = (r.turn != 0) ? 1 : 0;
    // The search score is the teacher. A game result carries only one bit of
    // information per position and, at these weights, ended up contributing
    // more variance than the actual evaluation, which taught the net "who won"
    // instead of "what is good here" -- it happily hung pieces for material.
    const float qSearch = float(r.cp) / g_scale;
    s.target = qSearch;  // Stored results were material adjudications, not game outcomes.

    // Phase must match Eval/engine: 4*Q + 2*R + 1*B + 1*N, clamped to 0..24.
    const int q = __builtin_popcountll(r.piece[4] | r.piece[10]);
    const int rr = __builtin_popcountll(r.piece[3] | r.piece[9]);
    const int b = __builtin_popcountll(r.piece[2] | r.piece[8]);
    const int n = __builtin_popcountll(r.piece[1] | r.piece[7]);
    s.phase = std::min(24, 4 * q + 2 * rr + b + n);
}

struct Net {
    std::vector<float> w1;  // [INPUT_DIM][2*L1]
    std::vector<float> b1;  // [2*L1]
    std::vector<float> w2;  // [2*L1][L2]
    std::vector<float> b2;  // [L2]
    std::vector<float> w3;
    float b3 = 0;

    void init(std::mt19937& rng) {
        // 1/sqrt(768) keeps the accumulator's variance near 1 after summing the
        // 32 active features, so the ReLU does not kill the signal.
        std::normal_distribution<float> n1(0.0f, 1.0f / std::sqrt(float(INPUT_DIM)));
        std::normal_distribution<float> n2(0.0f, 1.0f / std::sqrt(float(2 * L1)));
        std::normal_distribution<float> n3(0.0f, 1.0f / std::sqrt(float(L2)));
        w1.assign(size_t(INPUT_DIM) * 2 * L1, 0.0f);
        for (auto& w : w1) w = n1(rng);
        b1.assign(2 * L1, 0.0f);
        w2.assign(size_t(2 * L1) * L2, 0.0f);
        for (auto& w : w2) w = n2(rng);
        b2.assign(L2, 0.0f);
        w3.assign(L2, 0.0f);
        for (auto& w : w3) w = n3(rng);
        // Start centred so the first predictions sit at 0.
        float sm = 0;
        for (int j = 0; j < L2; ++j) sm += w3[j];
        for (int j = 0; j < L2; ++j) w3[j] -= sm / L2;
    }
};

inline float relu(float x) { return x > 0 ? x : 0; }

// Sparse accumulator build: O(active features * L1), not O(INPUT_DIM * L1).
void buildAcc(const Net& net, const Sample& s, float* a1) {
    // `a1` holds [side-to-move perspective, opponent perspective]; each half is
    // accumulated from its own absolute perspective.
    const int persp[2] = {s.turn, s.turn ^ 1};
    for (int p = 0; p < 2; ++p) {
        float* dst = a1 + p * L1;
        const int abs = persp[p];
        std::memcpy(dst, &net.b1[size_t(abs) * L1], sizeof(float) * L1);
        for (int k = 0; k < s.count[abs]; ++k) {
            const int f = s.feat[abs][k];
            const float* row = &net.w1[size_t(f) * 2 * L1 + abs * L1];
            for (int i = 0; i < L1; ++i) dst[i] += row[i];
        }
        // No clamp: the engine applies a plain ReLU to the accumulator, so
        // clamping here would train a different function than the one shipped.
    }
}

struct Grads {
    // w1 is sparse: per sample only ~32 of the 768 feature rows fire, so the
    // dense 3 MB buffer was pure overhead. Rows are written through a stamp
    // array so clearing stays O(1).
    std::vector<float> dw1;
    std::vector<uint32_t> stamp1;
    uint32_t stampGen = 1;
    std::vector<int> touched;
    std::vector<float> db1, dw2, db2, dw3;
    float db3 = 0;

    void zero(const Net& n) {
        if (dw1.size() != n.w1.size()) {
            dw1.assign(n.w1.size(), 0.0f);
            stamp1.assign(n.w1.size() / (2 * L1), 0);
            stampGen = 1;
        } else {
            for (int row : touched) {
                float* base = &dw1[size_t(row) * 2 * L1];
                std::memset(base, 0, sizeof(float) * 2 * L1);
                stamp1[size_t(row)] = 0;
            }
        }
        touched.clear();
        db1.assign(n.b1.size(), 0.0f);
        dw2.assign(n.w2.size(), 0.0f);
        db2.assign(n.b2.size(), 0.0f);
        dw3.assign(L2, 0.0f);
        db3 = 0;
    }

    inline float* row1(int feature) {
        if (stamp1[size_t(feature)] != stampGen) {
            stamp1[size_t(feature)] = stampGen;
            touched.push_back(feature);
        }
        return &dw1[size_t(feature) * 2 * L1];
    }

    void addFrom(const Grads& o) {
        for (int row : o.touched) {
            float* dst = row1(row);
            const float* src = &o.dw1[size_t(row) * 2 * L1];
            for (int i = 0; i < 2 * L1; ++i) dst[i] += src[i];
        }
        for (size_t k = 0; k < db1.size(); ++k) db1[k] += o.db1[k];
        for (size_t k = 0; k < dw2.size(); ++k) dw2[k] += o.dw2[k];
        for (size_t k = 0; k < db2.size(); ++k) db2[k] += o.db2[k];
        for (int k = 0; k < L2; ++k) dw3[k] += o.dw3[k];
        db3 += o.db3;
    }
};

float trainOne(const Net& net, const Sample& s, Grads& g) {
    float a1[2 * L1];
    buildAcc(net, s, a1);
    for (int i = 0; i < 2 * L1; ++i) if (a1[i] < 0.0f) a1[i] = 0.0f;

    float h[L2];
    for (int j = 0; j < L2; ++j) {
        float acc = net.b2[j];
        for (int i = 0; i < 2 * L1; ++i) acc += net.w2[size_t(i) * L2 + j] * a1[i];
        h[j] = relu(acc);
    }

    float out = net.b3;
    for (int j = 0; j < L2; ++j) out += net.w3[j] * h[j];
    const float diff = out - s.target;
    const float dOut = 2.0f * diff;

    for (int j = 0; j < L2; ++j) g.dw3[j] += dOut * h[j];
    g.db3 += dOut;

    float dH[L2];
    for (int j = 0; j < L2; ++j)
        dH[j] = h[j] <= 0.0f ? 0.0f : dOut * net.w3[j];

    for (int i = 0; i < 2 * L1; ++i) {
        float dA = 0;
        for (int j = 0; j < L2; ++j) {
            g.dw2[size_t(i) * L2 + j] += dH[j] * a1[i];
            dA += dH[j] * net.w2[size_t(i) * L2 + j];
        }
        if (a1[i] <= 0.0f) continue;  // ReLU
        const int p = i / L1;
        const int unit = i % L1;
        const int abs = p == 0 ? s.turn : (s.turn ^ 1);
        g.db1[size_t(abs) * L1 + unit] += dA;
        for (int k = 0; k < s.count[abs]; ++k) {
            const int f = s.feat[abs][k];
            g.row1(f)[abs * L1 + unit] += dA;
        }
    }
    return diff * diff;
}

void writeNet(const Net& net, const std::string& path, float scale) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open checkpoint: " + path);
#if defined(LIXIAN_RESIDUAL)
    const char magic[8] = {'L', 'X', 'R', 'N', '2', '\0', '\0', '\0'};
#else
    const char magic[8] = {'L', 'X', 'N', 'N', '2', '\0', '\0', '\0'};
#endif
    f.write(magic, 8);
    const int32_t dims[3] = {INPUT_DIM, L1, L2};
    f.write(reinterpret_cast<const char*>(dims), sizeof(dims));
    auto writeArr = [&](const std::vector<float>& v) {
        f.write(reinterpret_cast<const char*>(v.data()),
                std::streamsize(v.size() * sizeof(float)));
    };
    writeArr(net.w1);
    writeArr(net.b1);
    // The engine stores w2 as [j][i]; the trainer keeps [i][j].
    std::vector<float> w2(net.w2.size());
    for (int j = 0; j < L2; ++j)
        for (int i = 0; i < 2 * L1; ++i) w2[size_t(j) * 2 * L1 + i] = net.w2[size_t(i) * L2 + j];
    writeArr(w2);
    writeArr(net.b2);
    writeArr(net.w3);
    const float tail[2] = {net.b3, scale};
    f.write(reinterpret_cast<const char*>(tail), sizeof(tail));
    f.flush();
    if (!f) throw std::runtime_error("checkpoint write failed: " + path);
}

std::vector<std::string> listShards(const std::string& dir) {
    std::vector<std::string> out;
    for (int i = 0; i < 1000; ++i) {
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s/shard%03d.bin", dir.c_str(), i);
        std::ifstream f(buf, std::ios::binary);
        if (f) out.push_back(buf);
    }
    return out;
}

struct Adam {
    std::vector<float> m, v;
    void ensure(size_t n) {
        if (m.size() != n) {
            m.assign(n, 0.0f);
            v.assign(n, 0.0f);
        }
    }
    void step(float* w, const float* grad, size_t n, float lr, long t) {
        const float b1 = 0.9f, b2 = 0.999f, eps = 1e-8f;
        const float c1 = 1.0f - std::pow(b1, float(t));
        const float c2 = 1.0f - std::pow(b2, float(t));
        for (size_t k = 0; k < n; ++k) {
            const float gk = grad[k];
            m[k] = b1 * m[k] + (1 - b1) * gk;
            v[k] = b2 * v[k] + (1 - b2) * gk * gk;
            w[k] -= lr * (m[k] / c1) / (std::sqrt(v[k] / c2) + eps);
        }
    }
};

}  // namespace

uint64_t recordKey(const Record& r) {
    uint64_t h = 1469598103934665603ULL;
    for (uint64_t b : r.piece) {
        for (int i = 0; i < 8; ++i) { h ^= b & 255; h *= 1099511628211ULL; b >>= 8; }
    }
    h ^= uint64_t(r.turn);
    h *= 1099511628211ULL;
    h ^= h >> 33; h *= 0xff51afd7ed558ccdULL; h ^= h >> 33;
    uint64_t mirrored = 1469598103934665603ULL;
    for (int piece = 0; piece < 12; ++piece) {
        uint64_t b = __builtin_bswap64(r.piece[(piece + 6) % 12]);
        for (int i = 0; i < 8; ++i) { mirrored ^= b & 255; mirrored *= 1099511628211ULL; b >>= 8; }
    }
    mirrored ^= uint64_t(r.turn ^ 1); mirrored *= 1099511628211ULL;
    mirrored ^= mirrored >> 33; mirrored *= 0xff51afd7ed558ccdULL; mirrored ^= mirrored >> 33;
    return std::min(h, mirrored);
}

bool validRecord(const Record& r) {
    if ((r.turn != 0 && r.turn != 1) || std::abs(int(r.cp)) > 2500) return false;
    if (__builtin_popcountll(r.piece[5]) != 1 || __builtin_popcountll(r.piece[11]) != 1) return false;
    uint64_t occupied = 0, colors[2] = {};
    for (int i = 0; i < 12; ++i) {
        if (occupied & r.piece[i]) return false;
        occupied |= r.piece[i]; colors[i / 6] |= r.piece[i];
    }
    return __builtin_popcountll(occupied) <= 32 && colors[0] == r.occ[0] && colors[1] == r.occ[1];
}

float predict(const Net& net, const Sample& s) {
    float a[2 * L1]; buildAcc(net, s, a);
    for (float& v : a) v = relu(v);
    float h[L2]; std::copy(net.b2.begin(), net.b2.end(), h);
    for (int i = 0; i < 2 * L1; ++i)
        for (int j = 0; j < L2; ++j) h[j] += net.w2[size_t(i) * L2 + j] * a[i];
    float out = net.b3;
    for (int j = 0; j < L2; ++j) out += net.w3[j] * relu(h[j]);
    return out;
}

int main(int argc, char** argv) {
    try {
        std::string dataDir = "data", outPath = "weights/nnue.bin";
        int epochs = 8, batch = 512, threads = 8, patience = 3;
        float lr = 0.001f;
        size_t maxSamples = 500000, valLimit = 50000;
        unsigned seed = 20261113;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (i + 1 >= argc) throw std::runtime_error("missing option value: " + a);
            const std::string v = argv[++i];
            if (a == "--data") dataDir = v;
            else if (a == "--out") outPath = v;
            else if (a == "--epochs") epochs = std::stoi(v);
            else if (a == "--batch") batch = std::stoi(v);
            else if (a == "--lr") lr = std::stof(v);
            else if (a == "--threads") threads = std::stoi(v);
            else if (a == "--max-samples") maxSamples = std::stoull(v);
            else if (a == "--validation-samples") valLimit = std::stoull(v);
            else if (a == "--seed") seed = unsigned(std::stoul(v));
            else if (a == "--patience") patience = std::stoi(v);
            else if (a == "--scale") g_scale = std::stof(v);
            else throw std::runtime_error("unknown option: " + a);
        }
        if (epochs < 1 || batch < 1 || threads < 1 || maxSamples < 1 || valLimit < 1 ||
            lr <= 0 || g_scale <= 0 || !std::isfinite(lr) || !std::isfinite(g_scale))
            throw std::runtime_error("invalid training parameters");
        omp_set_num_threads(threads);
        std::mt19937 rng(seed);
        const auto files = listShards(dataDir);
        if (files.empty()) throw std::runtime_error("no shards found");
        std::vector<Record> train, validation;
        train.reserve(maxSamples); validation.reserve(valLimit);
        std::unordered_set<uint64_t> unique;
        size_t raw = 0, invalid = 0, duplicate = 0, trainSeen = 0, valSeen = 0;
        auto sampleInto = [&](std::vector<Record>& dst, size_t capacity, size_t& seen, const Record& r) {
            ++seen;
            if (dst.size() < capacity) dst.push_back(r);
            else {
                std::uniform_int_distribution<size_t> choose(0, seen - 1);
                const size_t slot = choose(rng);
                if (slot < capacity) dst[slot] = r;
            }
        };
        for (const auto& file : files) {
            std::ifstream f(file, std::ios::binary | std::ios::ate);
            const auto bytes = f.tellg();
            if (bytes < 0 || size_t(bytes) % RECORD_SIZE) throw std::runtime_error("partial record: " + file);
            f.seekg(0); Record r;
            while (f.read(reinterpret_cast<char*>(&r), RECORD_SIZE)) {
                ++raw;
                if (!validRecord(r)) { ++invalid; continue; }
                const uint64_t key = recordKey(r);
                if (!unique.insert(key).second) { ++duplicate; continue; }
                // Identical boards always enter the same split, across all shards.
                if (key % 10 == 0) sampleInto(validation, valLimit, valSeen, r);
                else sampleInto(train, maxSamples, trainSeen, r);
            }
        }
        unique.clear(); unique.rehash(0);
        if (train.empty() || validation.empty()) throw std::runtime_error("empty training or validation split");
        std::printf("raw=%zu invalid=%zu duplicate=%zu train=%zu validation=%zu seed=%u threads=%d\n",
                    raw, invalid, duplicate, train.size(), validation.size(), seed, threads);
        std::fflush(stdout);
        Net net; net.init(rng);
        Adam aW1, aB1, aW2, aB2, aW3, aB3;
        aW1.ensure(net.w1.size()); aB1.ensure(net.b1.size()); aW2.ensure(net.w2.size());
        aB2.ensure(net.b2.size()); aW3.ensure(L2); aB3.ensure(1);
        std::vector<Grads> locals(static_cast<size_t>(threads));
        Grads g;
        std::vector<Sample> samples(static_cast<size_t>(batch)), valSamples(validation.size());
        for (size_t i = 0; i < validation.size(); ++i) decode(validation[i], valSamples[i]);
        std::vector<size_t> order(train.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        long step = 0;
        double best = std::numeric_limits<double>::infinity();
        int stale = 0;
        const double start = omp_get_wtime();
        for (int epoch = 1; epoch <= epochs; ++epoch) {
            std::shuffle(order.begin(), order.end(), rng);
            double epochLoss = 0;
            size_t seen = 0;
            for (size_t offset = 0; offset < order.size(); offset += size_t(batch)) {
                const int n = int(std::min(size_t(batch), order.size() - offset));
                for (int i = 0; i < n; ++i) {
                    auto& sample = samples[size_t(i)];
                    decode(train[order[offset + size_t(i)]], sample);
                    if (rng() & 1) {
                        sample.turn ^= 1;
                        std::swap(sample.count[0], sample.count[1]);
                        for (int k = 0; k < MAX_ACTIVE; ++k) std::swap(sample.feat[0][k], sample.feat[1][k]);
                    }
                }
                for (auto& lg : locals) lg.zero(net);
                double lossSum = 0;
                #pragma omp parallel reduction(+:lossSum)
                {
                    Grads& lg = locals[size_t(omp_get_thread_num())];
                    #pragma omp for schedule(static)
                    for (int i = 0; i < n; ++i) lossSum += trainOne(net, samples[size_t(i)], lg);
                }
                g.zero(net);
                for (const auto& lg : locals) g.addFrom(lg);
                const float inv = 1.0f / float(n);
                for (int row : g.touched) {
                    float* base = &g.dw1[size_t(row) * 2 * L1];
                    for (int i = 0; i < 2 * L1; ++i) base[i] *= inv;
                }
                for (auto& x : g.db1) x *= inv;
                for (auto& x : g.dw2) x *= inv;
                for (auto& x : g.db2) x *= inv;
                for (auto& x : g.dw3) x *= inv;
                g.db3 *= inv;
                if (!std::isfinite(lossSum)) throw std::runtime_error("non-finite training loss");
                ++step;
                const float lrNow = lr / (1.0f + float(step) / 10000.0f);
                aW1.step(net.w1.data(), g.dw1.data(), net.w1.size(), lrNow, step);
                aB1.step(net.b1.data(), g.db1.data(), net.b1.size(), lrNow, step);
                aW2.step(net.w2.data(), g.dw2.data(), net.w2.size(), lrNow, step);
                aB2.step(net.b2.data(), g.db2.data(), net.b2.size(), lrNow, step);
                aW3.step(net.w3.data(), g.dw3.data(), L2, lrNow, step);
                aB3.step(&net.b3, &g.db3, 1, lrNow, step);
                epochLoss += lossSum; seen += size_t(n);
                if (step % 100 == 0) {
                    std::printf("step %ld epoch %d loss %.6f samples %zu elapsed %.1f\n", step, epoch, lossSum/n, seen, omp_get_wtime()-start);
                    std::fflush(stdout);
                }
            }
            double valLoss = 0, whiteLoss = 0, blackLoss = 0, zeroLoss = 0;
            long whites = 0, blacks = 0;
            #pragma omp parallel for reduction(+:valLoss,whiteLoss,blackLoss,zeroLoss,whites,blacks) schedule(static)
            for (long i = 0; i < long(valSamples.size()); ++i) {
                const auto& v = valSamples[size_t(i)];
                const double diff = predict(net, v) - v.target;
                const double err = diff * diff;
                valLoss += err; zeroLoss += double(v.target) * v.target;
                if (v.turn) { blackLoss += err; ++blacks; } else { whiteLoss += err; ++whites; }
            }
            valLoss /= valSamples.size();
            if (!std::isfinite(valLoss)) throw std::runtime_error("non-finite validation loss");
            std::printf("epoch %d train_mse %.6f validation_mse %.6f white_mse %.6f black_mse %.6f zero_mse %.6f samples %zu elapsed %.1f\n",
                        epoch, epochLoss/seen, valLoss, whiteLoss/std::max(1L,whites), blackLoss/std::max(1L,blacks),
                        zeroLoss/valSamples.size(), seen, omp_get_wtime()-start);
            if (valLoss < best) {
                best = valLoss; stale = 0;
                writeNet(net, outPath + ".tmp", g_scale);
                if (std::rename((outPath + ".tmp").c_str(), outPath.c_str()) != 0)
                    throw std::runtime_error("checkpoint rename failed");
                std::printf("best_checkpoint %s validation_mse %.6f\n", outPath.c_str(), best);
            } else ++stale;
            std::fflush(stdout);
            if (patience > 0 && stale >= patience) { std::puts("early_stop"); break; }
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "trainer error: %s\n", e.what());
        return 1;
    }
}
