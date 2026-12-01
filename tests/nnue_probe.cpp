#include "nnue.h"
#include "movegen.h"
#include <chrono>
#include <iostream>
#include <random>

int main(int argc, char** argv) {
    if(argc!=2) return 2;
    initBitboards();Zobrist::init();
    if(!NNUE::load(argv[1])) return 2;
    std::mt19937 rng(20261113);
    Position pos;pos.startpos();
    std::vector<Position> positions;
    std::vector<NNUE::Accumulator> accumulators;
    for(int sample=0;sample<4096;++sample) {
        NNUE::Accumulator acc;NNUE::refresh(pos,acc);
        positions.push_back(pos);accumulators.push_back(acc);
        std::cout<<NNUE::evaluate(pos,acc)<<'\n';
        MoveList all;generateAll(pos,all);std::vector<Move> legal;
        for(int i=0;i<all.size;++i)if(pos.moveIsLegal(all.moves[i]))legal.push_back(all.moves[i]);
        if(legal.empty()||pos.isDraw()||sample%200==199){pos.startpos();continue;}
        Undo undo;pos.makeMove(legal[rng()%legal.size()],undo);
    }
    int64_t checksum=0;
    const auto start=std::chrono::steady_clock::now();
    for(int loop=0;loop<100;++loop)
        for(size_t i=0;i<positions.size();++i) checksum+=NNUE::evaluate(positions[i],accumulators[i]);
    const double ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count()/(100*positions.size());
    std::cerr<<"eval_ns="<<ns<<" accumulator_bytes="<<sizeof(NNUE::Accumulator)<<" checksum="<<checksum<<'\n';
    return 0;
}
