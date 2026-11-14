#!/usr/bin/env python3
"""KomoringHeights の逆算創作（`user tsume_compose`）を動かし、作品を KIF と一覧表にまとめる。

usage:
  tsume_compose.py ENGINE --ply 11 [--count 3] [--theme any] [--seconds 600] [--seed N]
                   [--seeds SFEN_FILE] [--avoid SFEN_FILE ...] [--out DIR] [--hash MB] [--threads N]
  tsume_compose.py --kif JSONL [--out DIR]     # 既存の JSONL（生成結果）を KIF に変換するだけ

出力（DIR、既定 tsume_out/）:
  compose.sfen        1行1問の SFEN と作意（エンジンが追記）
  compose.sfen.jsonl  検証結果と審美評価の JSON（エンジンが追記）
  <id>.kif            局面図と作意の KIF（Shift_JIS）
  summary.md          作品の一覧（手数・技巧・審美点・SFEN）

テーマ: any / sacrifice / interposition / non-promotion / discovered / limited-drop / probe
外部ライブラリは使わない（KIF の書き出しもこのファイルで行う）。
"""
import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

ZEN = "０１２３４５６７８９"
KAN = "〇一二三四五六七八九"
# 盤面図の駒名（1文字）と、指し手の駒名
BOARD_NAME = {"P": "歩", "L": "香", "N": "桂", "S": "銀", "G": "金", "B": "角", "R": "飛", "K": "玉",
              "+P": "と", "+L": "杏", "+N": "圭", "+S": "全", "+B": "馬", "+R": "龍"}
MOVE_NAME = dict(BOARD_NAME, **{"+L": "成香", "+N": "成桂", "+S": "成銀"})
HAND_ORDER = "RBGSNLP"
FULL_SET = {"P": 18, "L": 4, "N": 4, "S": 4, "G": 4, "B": 2, "R": 2}


def parse_sfen(sfen):
    """SFEN → (board[rank][file_index], 先手持駒 dict, 後手持駒 dict)。file_index 0 が 9 筋。"""
    board_text, _turn, hands = sfen.split()[:3]
    board = []
    for row in board_text.split("/"):
        cells, promo = [], False
        for c in row:
            if c.isdigit():
                cells += [""] * int(c)
            elif c == "+":
                promo = True
            else:
                cells.append(("+" if promo else "") + c)
                promo = False
        board.append(cells)
    black, white, n = {}, {}, 0
    for c in hands:
        if c == "-":
            continue
        if c.isdigit():
            n = n * 10 + int(c)
            continue
        side = black if c.isupper() else white
        side[c.upper()] = side.get(c.upper(), 0) + (n or 1)
        n = 0
    return board, black, white


def kanji_count(n):
    return "" if n == 1 else ("十" + (KAN[n - 10] if n > 10 else "") if n >= 10 else KAN[n])


def hand_text(hand):
    parts = [BOARD_NAME[p] + kanji_count(hand[p]) for p in HAND_ORDER if hand.get(p)]
    return "　".join(parts) if parts else "なし"


def square_xy(sq):
    """USI の升（例 7g）→ (rank, file_index)"""
    return ord(sq[1]) - ord("a"), 9 - int(sq[0])


def promotable(piece, from_rank, to_rank):
    if piece.startswith("+") or piece.upper() in ("G", "K"):
        return False
    black = piece.isupper()
    zone = (lambda r: r <= 2) if black else (lambda r: r >= 6)
    return zone(from_rank) or zone(to_rank)


def to_kif(record):
    """生成結果の JSON 1件 → KIF テキスト"""
    sfen = record["sfen"]
    moves = record["usi"].split()
    board, black, white = parse_sfen(sfen)
    lines = [
        "#KIF version=2.0 encoding=Shift_JIS",
        f"表題：KomoringHeights 作 {record['matePly']}手詰 {record['id']}",
        "作者：KomoringHeights tsume_compose",
        f"備考：{', '.join(record.get('techniques', []))} / 審美点 {record['scores']['aestheticScore']:.1f}",
        "後手の持駒：残り全部",
        "  ９ ８ ７ ６ ５ ４ ３ ２ １",
        "+---------------------------+",
    ]
    for r in range(9):
        row = ""
        for f in range(9):
            c = board[r][f]
            if not c:
                row += " ・"
            else:
                row += ("v" if c[-1].islower() else " ") + BOARD_NAME[c.upper()]
        lines.append(f"|{row}|{KAN[r + 1]}")
    lines += ["+---------------------------+", f"先手の持駒：{hand_text(black)}",
              "手数----指手---------消費時間--"]
    prev_to = None
    for i, mv in enumerate(moves):
        if mv[1] == "*":
            piece = mv[0]
            tr, tf = square_xy(mv[2:4])
            text = f"{ZEN[9 - tf]}{KAN[tr + 1]}{MOVE_NAME[piece]}打"
            board[tr][tf] = piece if i % 2 == 0 else piece.lower()
            hand = black if i % 2 == 0 else white
            hand[piece] = hand.get(piece, 1) - 1
        else:
            fr, ff = square_xy(mv[0:2])
            tr, tf = square_xy(mv[2:4])
            piece = board[fr][ff]
            promote = mv.endswith("+")
            dest = "同　" if prev_to == (tr, tf) else f"{ZEN[9 - tf]}{KAN[tr + 1]}"
            suffix = "成" if promote else ("不成" if promotable(piece, fr, tr) else "")
            text = f"{dest}{MOVE_NAME[piece.upper()]}{suffix}({9 - ff}{fr + 1})"
            captured = board[tr][tf]
            if captured:
                hand = black if i % 2 == 0 else white
                key = captured.lstrip("+").upper()
                hand[key] = hand.get(key, 0) + 1
            board[fr][ff] = ""
            board[tr][tf] = ("+" + piece if promote else piece)
        prev_to = (tr, tf)
        lines.append(f"{i + 1:>4} {text:<12}( 0:00/00:00:00)")
    lines.append(f"まで{len(moves)}手で詰み")
    return "\r\n".join(lines) + "\r\n"


def write_outputs(jsonl, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    records = [json.loads(line) for line in jsonl.read_text(encoding="utf-8").splitlines() if line.strip()]
    rows = ["| id | 手数 | 技巧 | 審美点 | 形の減点 | 駒取り | 検証 | SFEN |", "|---|---|---|---|---|---|---|---|"]
    for rec in records:
        (out_dir / f"{rec['id']}.kif").write_bytes(to_kif(rec).encode("cp932"))
        rows.append(f"| {rec['id']} | {rec['matePly']} | {', '.join(rec.get('techniques', []))} | "
                    f"{rec['scores']['aestheticScore']:.1f} | {rec['scores'].get('formPenalty', 0):.0f} | "
                    f"{rec.get('aestheticMetrics', {}).get('capturesByAttacker', '')} | "
                    f"{rec.get('verifier', 'exhaustive')} | `{rec['sfen']}` |")
    (out_dir / "summary.md").write_text("# 生成した詰将棋\n\n" + "\n".join(rows) + "\n", encoding="utf-8")
    print(f"{len(records)} works -> {out_dir}")


def run_engine(args, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    sfen_file = out_dir / "compose.sfen"
    head = f"user tsume_compose_from {Path(args.seeds).as_posix()}" if args.seeds else "user tsume_compose"
    cmd = f"{head} {args.ply} {args.count} {sfen_file.as_posix()} {args.theme}"
    if args.seconds or args.seed is not None:
        cmd += f" {args.seconds}"  # 0 はエンジン側で手数に応じた既定値になる
    if args.seed is not None:
        cmd += f" {args.seed}"
    proc = subprocess.Popen([args.engine], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace", bufsize=1)
    avoid = "".join(f"user tsume_avoid {Path(f).as_posix()}\n" for f in args.avoid)
    proc.stdin.write(f"usi\nsetoption name USI_Hash value {args.hash}\nsetoption name Threads value {args.threads}\n"
                     f"isready\n{avoid}{cmd}\n")
    proc.stdin.flush()
    start = time.time()
    for line in proc.stdout:
        line = line.rstrip()
        if "[tsume_compose]" in line and ("known works" in line or" found " in line or " done " in line or "->" in line or "seed" in line
                                          or "(invalid " in line or " no " in line or "開始" in line):
            print(f"{time.time() - start:7.0f}s {line.replace('info string ', '')}", flush=True)
        if "[tsume_compose] done" in line or "(invalid " in line:
            break
    try:
        proc.stdin.write("quit\n")
        proc.stdin.flush()
        proc.wait(timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        proc.kill()
    return Path(str(sfen_file) + ".jsonl")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("engine", nargs="?", help="KomoringHeights の実行ファイル")
    ap.add_argument("--ply", type=int, default=11, help="手数（7 以上の奇数）")
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--theme", default="any")
    ap.add_argument("--seconds", type=int, default=0, help="1問あたりの時間上限（0: 手数に応じた既定値）")
    ap.add_argument("--seed", type=int)
    ap.add_argument("--seeds", help="この SFEN ファイルの作品を種にして伸ばす（15 手以上向け）")
    ap.add_argument("--avoid", nargs="+", default=[],
                    help="これらの SFEN ファイルの作品と同じ収束（最後の3・5手の形）を出にくくする（作品集を作るとき用）")
    ap.add_argument("--hash", type=int, default=256, help="USI_Hash [MB]（創作中は内部で 32MB に下げる）")
    ap.add_argument("--threads", type=int, default=1)
    ap.add_argument("--out", default="tsume_out")
    ap.add_argument("--kif", help="エンジンを動かさず、この JSONL を KIF に変換する")
    args = ap.parse_args()
    out_dir = Path(args.out)
    if args.kif:
        write_outputs(Path(args.kif), out_dir)
        return
    if not args.engine:
        ap.error("ENGINE か --kif を指定してください")
    if args.ply < 7 or args.ply % 2 == 0:
        ap.error("--ply は 7 以上の奇数です")
    jsonl = run_engine(args, out_dir)
    if not jsonl.exists():
        print("作品はできませんでした", file=sys.stderr)
        sys.exit(1)
    write_outputs(jsonl, out_dir)


if __name__ == "__main__":
    main()
