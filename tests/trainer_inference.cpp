#define main lixian_trainer_main
#include "../tools/nnue/trainer.cpp"
#undef main
#include "../src/nnue.h"
#include "../src/movegen.h"
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    initBitboards(); Zobrist::init();
    std::mt19937 rng(1234);
    Net net; net.init(rng);
    writeNet(net,argv[1],g_scale);
    if (!NNUE::load(argv[1])) return 2;
    Position pos; pos.startpos();
    int maxError=0, compared=0;
    for (int ply=0;ply<256;++ply) {
        Record record{};
        for (int pc=0;pc<12;++pc) record.piece[pc]=pos.pieces(Color(pc/6),PieceType(pc%6));
        record.occ[0]=pos.byColor[0]; record.occ[1]=pos.byColor[1]; record.turn=int8_t(pos.side);
        Sample s; decode(record,s);
        NNUE::Accumulator accumulator; NNUE::refresh(pos,accumulator);
        const int expected=int(std::lround(predict(net,s)*g_scale));
        const int actual=NNUE::evaluate(pos,accumulator);
        maxError=std::max(maxError,std::abs(expected-actual));
        ++compared;
        MoveList all;generateAll(pos,all);std::vector<Move> legal;
        for(int i=0;i<all.size;++i)if(pos.moveIsLegal(all.moves[i]))legal.push_back(all.moves[i]);
        if(legal.empty() || pos.isDraw()){pos.startpos();continue;}
        Undo u;pos.makeMove(legal[rng()%legal.size()],u);
    }
    std::cout<<"trainer_engine_positions="<<compared<<" max_cp_error="<<maxError<<'\n';
    return maxError>1 ? 1 : 0;
}
