#include "nnue.h"
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    initBitboards(); Zobrist::init();
    if (!NNUE::load(argv[1])) return 2;
    Position pos;pos.startpos();
    NNUE::Accumulator acc;NNUE::refresh(pos,acc);
    const int original = NNUE::evaluate(pos,acc);
    std::ifstream input(argv[1],std::ios::binary);
    const std::vector<char> valid((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
    int failures=0;
    for(int test=0;test<4;++test) {
        auto data=valid;
        if(test==0) data.resize(data.size()/2);
        if(test==1) data[0]='?';
        if(test==2) {
            const float nan=std::numeric_limits<float>::quiet_NaN();
            std::memcpy(data.data()+20,&nan,sizeof(nan));
        }
        if(test==3) data.push_back('x');
        std::ofstream output(argv[2],std::ios::binary);output.write(data.data(),data.size());output.close();
        const bool accepted=NNUE::load(argv[2]);
        NNUE::refresh(pos,acc);
        const bool preserved=NNUE::available() && NNUE::evaluate(pos,acc)==original;
        if(accepted || !preserved) ++failures;
    }
    std::remove(argv[2]);
    std::cout<<"malformed_network_failures="<<failures<<'\n';
    return failures ? 1 : 0;
}
