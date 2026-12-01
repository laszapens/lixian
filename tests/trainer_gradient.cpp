#define main lixian_trainer_main
#include "../tools/nnue/trainer.cpp"
#undef main

#include <iostream>

int main() {
    std::mt19937 rng(42);
    Net net;
    net.init(rng);
    std::fill(net.b1.begin(), net.b1.end(), 0.5f);
    std::fill(net.b2.begin(), net.b2.end(), 0.5f);
    int failures = 0;
    for (int turn = 0; turn < 2; ++turn) {
        Record r{};
        r.piece[0] = 1ULL << 12;
        r.piece[5] = 1ULL << 4;
        r.piece[9] = 1ULL << 56;
        r.piece[11] = 1ULL << 60;
        r.cp = 120;
        r.turn = int8_t(turn);
        Sample s;
        decode(r, s);
        Grads analytic;
        analytic.zero(net);
        trainOne(net, s, analytic);
        auto check = [&](float& parameter, float gradient, const char* label) {
            const float original = parameter, eps = 0.002f;
            Grads scratch;
            scratch.zero(net);
            parameter = original + eps;
            const float plus = trainOne(net, s, scratch);
            scratch.zero(net);
            parameter = original - eps;
            const float minus = trainOne(net, s, scratch);
            parameter = original;
            const float numeric = (plus - minus) / (2 * eps);
            const float error = std::abs(numeric - gradient);
            if (error > 0.00015f + 0.015f * std::abs(numeric)) {
                std::cerr << "FAIL turn=" << turn << " " << label
                          << " analytic=" << gradient << " numeric=" << numeric << '\n';
                ++failures;
            }
        };
        for (int abs = 0; abs < 2; ++abs) {
            for (int unit : {0, 7, L1 / 4, L1 / 2, L1 - 1}) {
                check(net.b1[abs * L1 + unit], analytic.db1[abs * L1 + unit], "b1");
                for (int k = 0; k < s.count[abs]; ++k) {
                    const size_t i = size_t(s.feat[abs][k]) * 2 * L1 + abs * L1 + unit;
                    check(net.w1[i], analytic.dw1[i], "w1");
                }
            }
        }
        check(net.w2[93], analytic.dw2[93], "w2");
        check(net.w3[7], analytic.dw3[7], "w3");
        check(net.b3, analytic.db3, "b3");
    }
    std::cout << "gradient_failures=" << failures << '\n';
    return failures ? 1 : 0;
}
