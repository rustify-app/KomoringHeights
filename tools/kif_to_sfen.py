#!/usr/bin/env python3
"""詰将棋の KIF（局面図つき）を、エンジンが読む SFEN ファイルの行に変換する。

usage: kif_to_sfen.py KIF [KIF ...] [-o OUT]

出力（1問1行。`user tsume_rescore` などで読める）:
  sfen <SFEN> ; moves <USI ...> ; mate_in <手数>

- 先手を攻方とみなす。後手の持駒は書かない（エンジンが残り全部を玉方の持駒にする）
- 本手順だけを読む（「変化：」以降は読まない）
- 文字コードは Shift_JIS（cp932）か UTF-8
"""
import argparse
import re
import sys
from pathlib import Path

ZEN = {c: i + 1 for i, c in enumerate("１２３４５６７８９")}
ZEN.update({str(i): i for i in range(1, 10)})
KAN = {c: i + 1 for i, c in enumerate("一二三四五六七八九")}
BOARD = {"歩": "P", "香": "L", "桂": "N", "銀": "S", "金": "G", "角": "B", "飛": "R", "玉": "K", "王": "K",
         "と": "+P", "杏": "+L", "圭": "+N", "全": "+S", "馬": "+B", "龍": "+R", "竜": "+R"}
MOVE_PIECES = ["成香", "成桂", "成銀", "歩", "香", "桂", "銀", "金", "角", "飛", "玉", "王", "と", "杏", "圭", "全",
               "馬", "龍", "竜"]
HAND_PIECE = {"歩": "P", "香": "L", "桂": "N", "銀": "S", "金": "G", "角": "B", "飛": "R"}
KAN_NUM = {"一": 1, "二": 2, "三": 3, "四": 4, "五": 5, "六": 6, "七": 7, "八": 8, "九": 9, "十": 10}


def read_text(path):
    raw = Path(path).read_bytes()
    for enc in ("utf-8-sig", "cp932"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            pass
    return raw.decode("cp932", errors="replace")


def parse_count(s):
    if not s:
        return 1
    if s.isdigit():
        return int(s)
    n = 0
    if "十" in s:
        a, _, b = s.partition("十")
        n = (KAN_NUM.get(a, 1) if a else 1) * 10 + (KAN_NUM.get(b, 0) if b else 0)
        return n
    return KAN_NUM.get(s, 1)


def parse_hand(text):
    text = text.strip()
    if not text or text in ("なし", "残り全部") or "残り" in text:
        return {}
    hand = {}
    for tok in re.split(r"[\s　]+", text):
        if not tok:
            continue
        p = HAND_PIECE.get(tok[0])
        if p:
            hand[p] = hand.get(p, 0) + parse_count(tok[1:])
    return hand


def hand_sfen(black, white):
    out = ""
    for side, upper in ((black, True), (white, False)):
        for p in "RBGSNLP":
            n = side.get(p, 0)
            if n:
                out += (str(n) if n > 1 else "") + (p if upper else p.lower())
    return out or "-"


def convert(path):
    text = read_text(path)
    lines = text.splitlines()
    board = [["" for _ in range(9)] for _ in range(9)]
    black, white = {}, {}
    rank = 0
    moves = []
    in_moves = False
    for line in lines:
        if line.startswith("変化"):
            break
        if line.startswith("先手の持駒") or line.startswith("下手の持駒"):
            black = parse_hand(line.split("：", 1)[-1] if "：" in line else line.split(":", 1)[-1])
            continue
        if line.startswith("後手の持駒") or line.startswith("上手の持駒"):
            white = parse_hand(line.split("：", 1)[-1] if "：" in line else line.split(":", 1)[-1])
            continue
        m = re.match(r"^\|(.*)\|", line)
        if m and rank < 9:
            row = m.group(1)
            cells = [row[i:i + 2] for i in range(0, len(row), 2)]
            for f, cell in enumerate(cells[:9]):
                if len(cell) < 2 or cell[1] == "・":
                    continue
                p = BOARD.get(cell[1])
                if not p:
                    continue
                board[rank][f] = p.lower() if cell[0] == "v" else p
            rank += 1
            continue
        if line.startswith("手数"):
            in_moves = True
            continue
        mm = re.match(r"^\s*(\d+)\s+(.+)$", line)
        if mm and (in_moves or rank == 9):
            # 消費時間 "( 0:00/00:00:00)" を除き、「同　玉」の全角空白は残す
            mv = re.sub(r"\s*\(\s*\d+:\d+.*$", "", mm.group(2)).strip()
            if mv.startswith(("投了", "中断", "詰み", "まで", "持将棋", "千日手")):
                break
            moves.append(mv)
    if rank != 9:
        raise ValueError("局面図がない")
    # 局面を作り、指し手を USI に直す
    sfen_rows = []
    for r in range(9):
        row, empty = "", 0
        for f in range(9):
            c = board[r][f]
            if not c:
                empty += 1
                continue
            if empty:
                row += str(empty)
                empty = 0
            row += c
        if empty:
            row += str(empty)
        sfen_rows.append(row)
    sfen = "/".join(sfen_rows) + " b " + hand_sfen(black, white) + " 1"
    usi = []
    prev = None
    for i, mv in enumerate(moves):
        rest = mv
        if rest.startswith("同"):
            if prev is None:
                raise ValueError(f"同 の前の手がない: {mv}")
            dest = prev
            rest = rest[1:].lstrip("　 ")
        else:
            dest = (ZEN[rest[0]], KAN[rest[1]])
            rest = rest[2:]
        piece = next((p for p in MOVE_PIECES if rest.startswith(p)), None)
        if piece is None:
            raise ValueError(f"駒が読めない: {mv}")
        rest = rest[len(piece):]
        to = f"{dest[0]}{chr(ord('a') + dest[1] - 1)}"
        if rest.startswith("打") or "(" not in rest:
            usi.append(f"{HAND_PIECE[piece]}*{to}")
        else:
            src = re.search(r"\((\d)(\d)\)", rest)
            if not src:
                raise ValueError(f"移動元が読めない: {mv}")
            frm = f"{src.group(1)}{chr(ord('a') + int(src.group(2)) - 1)}"
            promote = rest.startswith("成")
            usi.append(f"{frm}{to}" + ("+" if promote else ""))
        prev = dest
    return sfen, usi


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("kif", nargs="+")
    ap.add_argument("-o", "--out")
    args = ap.parse_args()
    out = open(args.out, "w", encoding="utf-8") if args.out else sys.stdout
    ok = 0
    for path in args.kif:
        try:
            sfen, usi = convert(path)
        except (ValueError, KeyError, IndexError) as e:
            print(f"skip {path}: {e}", file=sys.stderr)
            continue
        out.write(f"sfen {sfen} ; moves {' '.join(usi)} ; mate_in {len(usi)} ; src {Path(path).name}\n")
        ok += 1
    print(f"{ok}/{len(args.kif)} converted", file=sys.stderr)


if __name__ == "__main__":
    main()
