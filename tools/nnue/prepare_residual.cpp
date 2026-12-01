#include "../../src/position.h"
#include "../../src/eval.h"
#include "../../src/movegen.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>

struct Record {
    uint64_t occ[2], piece[12];
    int16_t cp;
    int8_t result, turn;
    uint8_t pad[4];
};
static_assert(sizeof(Record)==120, "record layout");

bool reconstruct(const Record& record, Position& pos) {
    if ((record.turn != 0 && record.turn != 1) || std::abs(int(record.cp)) > 2500) return false;
    if (__builtin_popcountll(record.piece[5])!=1 || __builtin_popcountll(record.piece[11])!=1) return false;
    std::array<char,64> squares{};
    const char* chars="PNBRQKpnbrqk";
    uint64_t colors[2]={};
    for (int pc=0;pc<12;++pc) {
        auto bits=record.piece[pc]; colors[pc/6] |= bits;
        while(bits) {
            const int sq=__builtin_ctzll(bits); bits &= bits-1;
            if(squares[sq]) return false;
            squares[sq]=chars[pc];
        }
    }
    if(colors[0]!=record.occ[0] || colors[1]!=record.occ[1]) return false;
    if ((record.piece[0]|record.piece[6]) & (BB::RANK_1 | (BB::RANK_1 << 56))) return false;
    std::string fen;
    for(int r=7;r>=0;--r) {
        int empty=0;
        for(int f=0;f<8;++f) {
            const char c=squares[r*8+f];
            if(!c) ++empty;
            else { if(empty){fen+=char('0'+empty);empty=0;} fen+=c; }
        }
        if(empty) fen+=char('0'+empty);
        if(r) fen+='/';
    }
    fen += record.turn ? " b - - 0 1" : " w - - 0 1";
    pos.setFen(fen);
    return pos.isValid() && !pos.inCheck(WHITE) && !pos.inCheck(BLACK);
}
int main(int argc,char** argv) {
    if(argc!=3) { std::fprintf(stderr,"usage: prepare_residual INPUT_DIRECTORY OUTPUT_DIRECTORY\n"); return 1; }
    initBitboards(); Zobrist::init(); Eval::aggression=140;
    uint64_t raw=0, kept=0, tactical=0, rejected=0;
    for(int shard=0;shard<1000;++shard) {
        char input[1024],output[1024];
        std::snprintf(input,sizeof(input),"%s/shard%03d.bin",argv[1],shard);
        std::snprintf(output,sizeof(output),"%s/shard%03d.bin",argv[2],shard);
        std::ifstream in(input,std::ios::binary|std::ios::ate); if(!in) continue;
        if(size_t(in.tellg())%sizeof(Record)) { std::fprintf(stderr,"partial record %s\n",input); return 2; }
        in.seekg(0); std::ofstream out(output,std::ios::binary);
        if(!out) return 2;
        Record record; Position pos;
        while(in.read(reinterpret_cast<char*>(&record),sizeof(record))) {
            ++raw;
            if(!reconstruct(record,pos)) {++rejected;continue;}
            MoveList captures; generateCaptures(pos,captures);
            bool unstable=false;
            for(int i=0;i<captures.size;++i) {
                const Move m=captures.moves[i];
                if((isPromotion(m)||pos.seeGE(m,0)) && pos.moveIsLegal(m)) {unstable=true;break;}
            }
            if(unstable) {++tactical;continue;}
            const int delta=int(record.cp)-Eval::evaluate(pos);
            // The residual cannot override several pieces of explicit material.
            record.cp=int16_t(clampInt(delta,-400,400)); record.result=0;
            out.write(reinterpret_cast<const char*>(&record),sizeof(record)); ++kept;
        }
        out.flush(); if(!out) return 2;
        std::printf("shard=%d raw=%llu kept=%llu tactical=%llu rejected=%llu\n",shard,
                    (unsigned long long)raw,(unsigned long long)kept,(unsigned long long)tactical,(unsigned long long)rejected);
        std::fflush(stdout);
    }
    return kept ? 0 : 1;
}
