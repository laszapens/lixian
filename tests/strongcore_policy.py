import importlib.util
from pathlib import Path
import chess
import chess.engine

path=Path(__file__).resolve().parents[1]/'strongcore/lixian_strong.py'
spec=importlib.util.spec_from_file_location('lixian_strong',path)
module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
b=chess.Board()
def line(move,cp,depth=15,rank=1):
    return {'pv':[chess.Move.from_uci(move)],'score':chess.engine.PovScore(chess.engine.Cp(cp),b.turn),'depth':depth,'multipv':rank}
main=line('e2e4',100)
other=line('d2d4',95,rank=2)
module.attack_preference=lambda board,move:1000 if move.uci()=='d2d4' else 0
assert module.choose_line(b,[main,other],100,20) is main
assert module.choose_line(b,[main,other],140,0) is main
assert module.choose_line(b,[main,other],140,20) is other
assert module.choose_line(b,[main,line('d2d4',70,rank=2)],140,20) is main
assert module.choose_line(b,[main,line('d2d4',100,depth=14,rank=2)],140,20) is main
mate=dict(main,score=chess.engine.PovScore(chess.engine.Mate(2),b.turn))
assert module.choose_line(b,[mate,other],220,40) is mate
assert module.choose_line(b,[main,dict(other,lowerbound=True)],140,20) is main
print('PASS bounded style tolerance, mate preservation, neutral mode, and complete-depth selection')
