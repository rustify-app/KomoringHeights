# USI コマンド

このプロジェクトは全て **`user <subcommand>`** の形で USI に拡張コマンドを追加しています。ディスパッチは `user-search.cpp` の `user_test()` で行われます。

## コマンド一覧

| コマンド | 目的 |
|---|---|
| [`user tsume_solve`](#user-tsume_solve) | 現局面が詰むか判定（df-pn） |
| [`user tsume_compose`](#user-tsume_compose) | 逆算で詰将棋を創作（長手数・テーマ指定） |
| [`user tsume_compose_from`](#user-tsume_compose) | 既存の作品を種にして逆算を続ける（15 手以上向け） |
| [`user tsume_avoid`](#user-tsume_compose) | 以降の創作で、指定ファイルの作品と同じ収束を出にくくする |
| [`user tsume_generate`](#user-tsume_generate) | 詰将棋を生成 |
| [`user tsume_batch_generate`](#user-tsume_batch_generate) | 複数手数を一括生成 |
| [`user tsume_verify`](#user-tsume_verify) | 全探索で完全性検証 |
| `user tsume_answer` | df-pn で詰将棋ルールの解答・余詰検証（[詰将棋モード](tsume-mode.md)） |
| [`user tsume_extend`](#user-tsume_extend) | 現局面から近傍問題を派生生成 |
| [`user tsume_save`](#user-tsume_save--user-tsume_load) | 局面を検証して JSONL に保存 |
| [`user tsume_load`](#user-tsume_save--user-tsume_load) | JSONL を再検証 |

事前に `position sfen <SFEN>` などで局面をセットしてから呼び出します。

---

## `user tsume_solve`

現局面が詰むかを df-pn で判定します。ルールチェック（受方玉の存在、攻方手番など）も含みます。

**構文**: `user tsume_solve`

**出力例**:
```
info string [tsume_solve] 9手詰め
checkmate 3c5b 5a4b 3b3a
info string [tsume_solve] 詰まない
checkmate nomate
info string [tsume_solve] 千日手
info string [tsume_solve] 探索打切
checkmate timeout
```

---

## `user tsume_compose`

短い完全作（種）から**逆算**で2手ずつ伸ばし、指定手数の作品を作ります。検証は df-pn ベースの
`tsume_answer` と同じ判定（無駄合を除く詰将棋ルールで、余詰・早詰・駒余りなし）なので、全幅探索が
終わらない 11 手以上でも作れます。

**構文**:
```
user tsume_compose <手数> [件数] [出力ファイル] [テーマ] [1問あたり秒] [乱数seed]
```

| 引数 | デフォルト | 説明 |
|---|---|---|
| `手数` | 11 | 7 以上の**奇数** |
| `件数` | 1 | 作る作品数 |
| `出力ファイル` | `tsume_compose.sfen` | SFEN 1行1問。同名 `.jsonl` に検証・審美評価を追記 |
| `テーマ` | `any` | `any` / `sacrifice`（捨駒）/ `interposition`（合駒）/ `non-promotion`（限定不成）/ `discovered`（開き王手）/ `limited-drop`（限定打）/ `probe`（打診） |
| `1問あたり秒` | 手数で決まる（≤11手 300秒、≤17手 600秒、それ以上 1200秒）。0 で既定値 |
| `乱数seed` | ランダム | 同じ seed で同じ探索をたどる（df-pn の時間切れが絡むと完全には再現しない） |

**仕組み**:
1. **種**: 収束の型（頭金・吊るし桂・一間竜などのテンプレートを盤上のどこかに置いたもの）か乱数配置から、
   1〜5手の完全作を作る
2. **逆算**: 現在の完全作 P から、玉方の応手 d と攻方の王手 a を1組戻した局面 P' を作る
   - 玉方の駒を元の升へ戻す。元いた升に攻方の駒を置けば「その駒を玉方が取った」ことになり、**捨駒**が生まれる
   - 打ち合（**合駒**）を戻すこともできる
   - 攻方の駒を元の升へ戻す（**開き王手**・**不成**も含む）か、持駒へ戻す（打の王手）
3. P' から a, d で P に至ることを指し手生成で確かめ、P' が**ちょうど2手長い完全作**かを df-pn で調べる
4. P の作意が P' の作意の後半になっていれば構想が保たれている。崩れた候補も禁止せず確率 20% で残す
5. 目標手数に達したら不要駒を除き、審美ゲート（[審美方針](tsume-aesthetic-policy.md)）とテーマを満たすものだけ保存

候補の選び方は重み付きの抽選で、捨駒・合駒・開き王手・不成になる戻し方ほど選ばれやすく、テーマを指定すると
そのテーマの重みが上がります。変同のある候補は確率 25% に下げます。

探索は「潜り」とプールの組み合わせです。新しい種から深さ優先で潜り（各段で最大2通り）、途中でできた
完全作は全て手数ごとのプールに残します。60% は新しい種から、40% はプールの完全作から潜り直します（`tsume_compose_from` では種ファイルを伸ばすことを優先し、新しい種は 20%）
（深いもの・まだ試していないものほど選ばれやすい）。深い段で行き詰まっても、そこまでの手間が無駄になりません。
1問できるたびにプールは空にします（使い回すと、できた作品とほとんど同じ兄弟作品ばかりになるため）。
目標まで残り2段以内なのに玉方の応手が玉の移動ばかりの完全作は、プールから選ぶ確率を 0.3 倍に、
残り1段ならすぐ潜る確率を 50% に下げます（追い詰めは審美ゲートで落ちるため）。

**収束の重なりを減らす**: 作品ごとに最後の3手・5手の「形」（動かした駒の種類・打/取/成・受方玉から見た行き先。
平行移動と左右反転は同じ形とみなす）を数えます。出力ファイルにすでにある作品、`user tsume_avoid <ファイル>` で
渡した作品、その実行で作った作品と同じ形の候補は、種・途中の段・仕上げのそれぞれで確率を下げます。同じ形の作品が
n 問あれば 1/(1+2n) です（禁止はしない）。同じ収束に数手足しただけの兄弟作が並ぶのを防ぐためです。
`user tsume_avoid clear` で取り消せます。

JSONL には `"verifier":"dfpn"` と、どの種からどう戻したかの記録（`notes`）が入ります。

**かかる時間の目安**（4コア・他の負荷なし・Threads 1、2026-11 時点の実測）:

| 手数 | 目安 |
|---|---|
| 7 手 | 1問 1〜3 分 |
| 11 手 | 1問 4〜7 分が多い（3問を 704・728・846・1030 秒で作成）。ただし同じ条件でも 20 分で1問もできない実行がある |
| 13 手 | 1問 17 分で作れた例あり。30 分で作れないこともある |
| 15 手 | `tsume_compose_from` で 11〜13 手の作品 11 問を種にして、22 分で1問作れた |

実行ごとのばらつきが大きいので、時間上限を長めにするか、件数を多めにして並行に動かすのが確実です。

df-pn の時間制限は時間ベースなので、CPU が混んでいると部分問題が時間切れになり、作れる率が大きく下がります。

**長手数は既存の作品から伸ばす**: `tsume_compose_from` は SFEN ファイル（`tsume_compose` / `tsume_generate` の出力）の
作品を種にして逆算を続けます。15 手以上は、まず 11〜13 手を作ってからそれを種にすると現実的な時間で作れます。

```
user tsume_compose_from <種ファイル> <手数> [件数] [出力ファイル] [テーマ] [1問あたり秒] [乱数seed]
```

種は目標より短く手数の偶奇が同じものだけを使い、使う前に完全作か確かめ直します（種の 80% を種ファイルから、
残りは通常どおりテンプレートと乱数配置から取ります）。

**まとめて動かす**: `tools/tsume_compose.py` がエンジンを起動して創作し、作品ごとの KIF と一覧（`summary.md`）を書き出します。

```
python tools/tsume_compose.py source/KomoringHeights-by-gcc.exe --ply 13 --count 3 --theme sacrifice --out works
python tools/tsume_compose.py source/KomoringHeights-by-gcc.exe --ply 15 --seeds works/compose.sfen --out works15
python tools/tsume_compose.py source/KomoringHeights-by-gcc.exe --ply 11 --avoid works/compose.sfen --out works11  # 収束が重ならないように
python tools/tsume_compose.py --kif works/compose.sfen.jsonl --out works   # KIF だけ作り直す
```

---

## `user tsume_generate`

条件を満たす詰将棋を自動生成します。9 手までは乱数配置と全幅検証で作り、**11 手以上は `tsume_compose`
（テーマ `any`）に任せます**（全幅検証は 11 手以上で現実的な時間に終わらないため）。

**構文**:
```
user tsume_generate <target_moves> [count] [output_file]
```

| 引数 | デフォルト | 制約 |
|---|---|---|
| `target_moves` | 必須 | 7 以上の**奇数**（7, 9, 11, …） |
| `count` | 1 | 生成する問題数 |
| `output_file` | `tsume_output.sfen` | 出力パス（`.jsonl` は自動付与） |

**内部フロー**:
1. `output_file` があれば既存問題を読み込み（重複回避）
2. 70% 確率: **逆算法**（`ReverseGenerateNPlySfen`）
3. 30% 確率（9手専用）: **構造化シード**（`GenerateStructuredSeed9ply`）
4. フォールバック: ランダム候補（`GenerateCandidateSfen`）
5. df-pn 検証（手数ごとに時間制限）
6. `ExhaustiveVerifier` で完全性検証
7. 美的スコア計算
8. `.sfen` に SFEN 1 行、`.sfen.jsonl` に完全記録を追記

詳細は [生成アルゴリズム](flow.md) を参照。

---

## `user tsume_batch_generate`

複数の手数を一括生成します。

**構文**:
```
user tsume_batch_generate <start> <end> <step> [count_each] [output_file]
```

**例**:
```
user tsume_batch_generate 5 31 2 2 batch.sfen
# → 5, 7, 9, ..., 31 手詰めを各 2 題ずつ batch.sfen に出力
```

---

## `user tsume_verify`

現局面に対して全探索で完全性検証を実行します。

**構文**:
```
user tsume_verify [max_ply] [max_nodes] [known_move1 known_move2 ...]
```

- `max_ply`: 全探索の最大手数（既定値あり）
- `max_nodes`: 全探索のノード数上限
- `known_move*`: 既知の作意手順（USI 表記）を与えると検証が高速化

**出力**: JSON 形式で以下を返します（`.jsonl` レコードと同じスキーマ）:

- 詰み証明・反証・不明の判定
- 全ルート攻手の分類（作意 / 別解 / 短手数 / 詰まず）
- 変同数 (`hendouCount`): 同じ手数の別解の数
- 美的スコア 11 次元 + 技巧サマリ
- X 変数 X3〜X12

詳細は [JSON 出力仕様](json-format.md) を参照。

---

## `user tsume_extend`

現局面から**局所変形**によって近傍の問題を生成します。詰将棋作家の「原案から派生を試す」プロセスを機械化するイメージです。

**構文**:
```
user tsume_extend <count> <max_ply> <max_nodes> <jsonl_file>
```

**変形操作**（6 種類）:
1. 駒の移動
2. 駒の除去
3. 駒種の変更
4. 成/不成トグル
5. 受方玉の移動
6. 攻方駒の追加

**フィルタ**: 完全性 + 唯一解 + 美的合格のみを保存。親子関係（`parentId`, `parentSimilarity`, `extensionReason`）が JSON に記録されます。

---

## `user tsume_save` / `user tsume_load`

局面（または既存 JSONL）を全探索検証してファイルに保存・再検証します。ラウンドトリップテストや大規模データセット構築に使います。

**構文**:
```
user tsume_save <max_ply> <max_nodes> <jsonl_file> [known_move1 known_move2 ...]
user tsume_load <jsonl_file> [max_ply] [max_nodes]
```

`tsume_save` は現局面を検証して JSONL に追記、`tsume_load` は既存 JSONL の全レコードを再検証します。

---

## 生成時のパラメータ調整

生成の内部パラメータ（時間制限・シード比率など）は主に `tsume_generator.hpp` と `user-search.cpp` の定数で決まっています。代表的な値:

- `max_retries = 200`: 逆算 1 コールあたりの試行回数
- `cand_limit_per_step = 6`: 逆算 1 ステップあたりの候補上限
- `ComputeTimeLimitMs(ply)`: 手数に応じた df-pn 時間制限（500ms → 4s → 12s）
