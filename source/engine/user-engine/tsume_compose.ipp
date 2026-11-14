// tsume_compose.ipp — 逆算による詰将棋の創作（user tsume_compose）
//
// user-search.cpp の無名名前空間の中から #include される実装ファイル。df-pn の呼び出し
// （RunDfpn / RunAnswer）と g_option などの状態を user-search.cpp と共有するため、独立した
// 翻訳単位にはしていない。
//
// 方針
//   短い完全作（種）から、攻方の王手 a と玉方の応手 d を1組ずつ「戻して」手数を2手ずつ伸ばす。
//     1. 玉方の手を戻す: 玉方の駒を元の升へ戻す。元いた升に攻方の駒を置けば「玉方がその駒を取った」
//        ことになり、捨駒が自然に生まれる。打ち合（合駒）を戻すこともできる。
//     2. 攻方の手を戻す: 攻方の駒を元の升へ戻すか、持駒へ戻す（打の王手）。
//   戻した局面 P' から a, d で元の局面 P に至ることを指し手生成で確かめてから、P' が P より2手長い
//   完全作か（無駄合を除く詰将棋ルールで、余詰・早詰・駒余りなし）を tsume_answer の判定で調べる。
//   P の作意は P' の作意の後半になるので、種の収束（構想）が保たれる。
//
//   検証は df-pn ベース（RunAnswer）なので、全幅探索では終わらない長手数でも使える。
//   候補の選び方は「禁止」ではなく重み付きの抽選にする（CLAUDE.md の禁止禁止の原則）。

namespace compose {

using namespace komori;

/// SfenBoard の (段, 列) を Square に変換する。列 0 が 9 筋。
inline Square ArraySquare(int r, int f) { return static_cast<Square>((8 - f) * 9 + r); }

/// SfenBoard の升の文字列を駒に変換する
inline Piece CellPiece(const std::string& cell) {
  if (cell.empty()) return NO_PIECE;
  const char c = cell.back();
  const Color color = std::isupper(static_cast<unsigned char>(c)) ? BLACK : WHITE;
  PieceType pt = NO_PIECE_TYPE;
  switch (std::toupper(static_cast<unsigned char>(c))) {
    case 'P': pt = PAWN; break;
    case 'L': pt = LANCE; break;
    case 'N': pt = KNIGHT; break;
    case 'S': pt = SILVER; break;
    case 'G': pt = GOLD; break;
    case 'B': pt = BISHOP; break;
    case 'R': pt = ROOK; break;
    case 'K': pt = KING; break;
    default: return NO_PIECE;
  }
  if (cell.size() == 2) pt = static_cast<PieceType>(pt + PIECE_PROMOTE);
  return make_piece(color, pt);
}

/// 駒種（大文字1字）→ 持駒の添字（PAWN..GOLD）
inline int HandIndex(char upper) {
  switch (upper) {
    case 'P': return PAWN;
    case 'L': return LANCE;
    case 'N': return KNIGHT;
    case 'S': return SILVER;
    case 'B': return BISHOP;
    case 'R': return ROOK;
    case 'G': return GOLD;
    default: return 0;
  }
}
constexpr char kHandChar[8] = {'?', 'P', 'L', 'N', 'S', 'B', 'R', 'G'};
constexpr int kPieceMax[8] = {0, 18, 4, 4, 4, 2, 2, 4};

/// 行き所のない駒
inline bool DeadPiece(const std::string& cell, int r) {
  if (cell.size() != 1) return false;
  switch (cell[0]) {
    case 'P': case 'L': return r == 0;
    case 'N': return r <= 1;
    case 'p': case 'l': return r == 8;
    case 'n': return r >= 7;
    default: return false;
  }
}

/// 盤面と攻方の持駒（玉方の持駒は完全駒集合の残り）
struct Diagram {
  detail::SfenBoard board;
  std::array<int, 8> hand{};  ///< 攻方の持駒（PieceType の添字）

  static Diagram Parse(const std::string& sfen) {
    Diagram d;
    std::istringstream in(sfen);
    std::string board, turn, hands;
    in >> board >> turn >> hands;
    detail::ParseSfenBoard(board, d.board);
    int n = 0;
    for (char c : hands) {
      if (std::isdigit(static_cast<unsigned char>(c))) { n = n * 10 + (c - '0'); continue; }
      if (std::isupper(static_cast<unsigned char>(c))) d.hand[HandIndex(c)] += n ? n : 1;
      n = 0;
    }
    return d;
  }

  /// 玉方の持駒を省いた SFEN（攻方手番）
  std::string Sparse() const {
    std::string h;
    for (int pt : {ROOK, BISHOP, GOLD, SILVER, KNIGHT, LANCE, PAWN}) {
      if (hand[pt] > 1) h += std::to_string(hand[pt]);
      if (hand[pt] > 0) h += kHandChar[pt];
    }
    return detail::BuildSfenBoard(board) + " b " + (h.empty() ? "-" : h) + " 1";
  }

  /// 駒数が完全駒集合に収まり、行き所のない駒がない
  bool Plausible() const {
    std::array<int, 8> used = hand;
    int kings = 0;
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f) {
        const auto& c = board[r][f];
        if (c.empty()) continue;
        if (DeadPiece(c, r)) return false;
        const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c.back())));
        if (u == 'K') {
          if (c.back() == 'K') return false;  // 攻方玉は置かない（単玉）
          ++kings;
          continue;
        }
        ++used[HandIndex(u)];
      }
    if (kings != 1) return false;
    for (int pt = static_cast<int>(PAWN); pt <= static_cast<int>(GOLD); ++pt)
      if (used[pt] > kPieceMax[pt]) return false;
    return true;
  }

  Bitboard Occupied() const {
    Bitboard occ(ZERO);
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f)
        if (!board[r][f].empty()) occ |= Bitboard(ArraySquare(r, f));
    return occ;
  }
};

/// 成駒を元の駒に戻した升の文字列
inline std::string Unpromoted(const std::string& cell) { return cell.size() == 2 ? cell.substr(1) : cell; }

/// 玉方の手を戻した局面 Q（玉方の手番で、王手がかかっている）
struct RetroQ {
  Diagram q;
  double weight{1.0};
  std::string kind;  ///< 人間向けの説明（ログ用）
};

/// 戻し手の候補。数が多いので盤面は持たず、Q からの差分（攻方の手を戻す分）だけを持つ。
struct RetroEdit {
  std::uint32_t q{0};            ///< RetroSet::qs の添字
  std::int8_t tr{0}, tf{0};      ///< 攻方の手の行き先（Q での位置）
  std::int8_t fr{-1}, ff{-1};    ///< 攻方の手の元の升（打なら -1）
  std::string moved;             ///< 元の升に置く駒（打なら空）
  std::string left;              ///< 行き先に残る駒（攻方が取った玉方の駒。取っていなければ空）
  std::int8_t hand_pt{0};        ///< 攻方の持駒を増減する駒種（0 なら増減なし）
  std::int8_t hand_delta{0};
  double weight{1.0};
  std::string kind;              ///< 攻方の手の説明（ログ用。Q の説明の後ろにつなぐ）
};

struct RetroSet {
  std::vector<RetroQ> qs;
  std::vector<RetroEdit> edits;

  /// P'（戻した局面）
  Diagram Before(const RetroEdit& e) const {
    Diagram d = qs[e.q].q;
    d.board[e.tr][e.tf] = e.left;
    if (e.fr >= 0) d.board[e.fr][e.ff] = e.moved;
    if (e.hand_pt) d.hand[e.hand_pt] += e.hand_delta;
    return d;
  }
  std::string Kind(const RetroEdit& e) const { return qs[e.q].kind + " / " + e.kind; }
};

/// 作るときの方針（テーマ）
/// kThemed: 理由を確かめた主題（限定打・遠打・限定不成・打診・合駒・開き王手）のどれか
enum class Theme { kAny, kSacrifice, kInterposition, kNonPromotion, kDiscovered, kLimitedDrop, kProbe, kThemed };

inline bool ParseTheme(const std::string& s, Theme& t) {
  if (s == "any") t = Theme::kAny;
  else if (s == "sacrifice") t = Theme::kSacrifice;
  else if (s == "interposition") t = Theme::kInterposition;
  else if (s == "non-promotion") t = Theme::kNonPromotion;
  else if (s == "discovered") t = Theme::kDiscovered;
  else if (s == "limited-drop") t = Theme::kLimitedDrop;
  else if (s == "probe") t = Theme::kProbe;
  else if (s == "themed") t = Theme::kThemed;
  else return false;
  return true;
}

inline const char* ThemeName(Theme t) {
  switch (t) {
    case Theme::kSacrifice: return "sacrifice";
    case Theme::kInterposition: return "interposition";
    case Theme::kNonPromotion: return "non-promotion";
    case Theme::kDiscovered: return "discovered";
    case Theme::kLimitedDrop: return "limited-drop";
    case Theme::kProbe: return "probe";
    case Theme::kThemed: return "themed";
    default: return "any";
  }
}

inline bool HasTheme(const tsume::TechniqueSummary& t, Theme theme) {
  switch (theme) {
    case Theme::kSacrifice: return t.sacrifices > 0;
    case Theme::kInterposition: return t.interpositions > 0;
    case Theme::kNonPromotion: return t.limited_non_promotions > 0;
    case Theme::kDiscovered: return t.discovered_checks > 0 || t.double_checks > 0;
    case Theme::kLimitedDrop: return t.limited_drops > 0;
    case Theme::kProbe: return t.probes > 0;
    case Theme::kThemed:
      return t.limited_drops > 0 || t.limited_non_promotions > 0 || t.probes > 0 || t.interpositions > 0 ||
             t.discovered_checks > 0 || t.double_checks > 0;
    default: return true;
  }
}

/// 作意にテーマが現れていそうか（df-pn を使わない静的な判定。限定打・限定不成・打診はその候補になる手で代用）
inline bool LineHasThemeHint(const std::string& sfen, const std::vector<Move>& line, Theme theme) {
  if (theme == Theme::kAny) return true;
  Position pos;
  StateListPtr st(new StateList(1));
  pos.set(sfen, &st->back(), Threads.main());
  const auto t = tsume::AnalyzeTechniques(pos, line);
  switch (theme) {
    case Theme::kSacrifice:
    case Theme::kInterposition:
    case Theme::kDiscovered:
      return HasTheme(t, theme);
    case Theme::kNonPromotion:
      return t.non_promotions > 0;
    case Theme::kLimitedDrop:
      for (std::size_t i = 0; i < line.size(); i += 2)
        if (is_drop(line[i])) {
          const PieceType pt = move_dropped_piece(line[i]);
          if (pt == LANCE || pt == BISHOP || pt == ROOK) return true;
        }
      return false;
    case Theme::kProbe:
      return t.drops > 0 && t.sacrifices > 0;
    default:
      return true;
  }
}

/// 作意に玉以外の駒による玉方の応手があるか（審美ゲートの条件）
/// 作意（USI）の玉方の応手に、玉の移動以外（合駒・駒取りなど）があるか
inline bool AnswerHasNonKingDefence(const std::string& sfen, const std::vector<std::string>& answer);

inline tsume::MateProbe MakeProbe(std::uint64_t ms);

/// 途中の段（短い完全作）の掲載作らしさの典型度。技巧の集計で測る（df-pn は合駒が限定合かを調べるときだけ使う）
/// log_solve >= 0 なら解く読みの量（log10 局面数）も特徴に入れる。rating があれば詰パラ解答者の予想評価
/// （同じ手数の掲載作の中での百分位）も入れる
inline double StageTypicality(const std::string& sfen, const std::vector<std::string>& answer,
                              double log_solve = -1, double* rating = nullptr, int* unlimited = nullptr) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  std::vector<Move> line;
  {
    Position walk;
    StateListPtr wl(new StateList(1));
    walk.set(sfen, &wl->back(), Threads.main());
    for (const auto& u : answer) {
      const Move m = USI::to_move(walk, u);
      if (m == MOVE_NONE) return -3.0;
      line.push_back(m);
      wl->emplace_back();
      walk.do_move(m, wl->back());
    }
  }
  auto t = tsume::AnalyzeTechniques(pos, line);
  // 合駒があれば限定合か調べる（非限定合は減点。調べないと非限定合まで加点して、その段ばかり伸ばしてしまう）
  if (t.interpositions > 0)
    tsume::AnalyzeSemanticThemes(pos, line, MakeProbe(std::clamp<std::uint64_t>(120 + 40 * line.size(), 250, 1200)), t);
  auto f = tsume::MakePublicationFeatures(pos, t);
  f.log_solve = log_solve;
  if (rating) *rating = tsume::PredictRating(pos, t, static_cast<int>(answer.size()), log_solve).percentile;
  if (unlimited) *unlimited = t.unlimited_interpositions;
  return tsume::PublicationTypicality(f);
}

inline bool AnswerHasNonKingDefence(const std::string& sfen, const std::vector<std::string>& answer) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  for (std::size_t i = 0; i < answer.size(); ++i) {
    const Move m = USI::to_move(pos, answer[i]);
    if (m == MOVE_NONE) return true;  // 判定できないものは下げない
    if (i % 2 == 1 && (is_drop(m) || type_of(pos.moved_piece_before(m)) != KING)) return true;
    sl->emplace_back();
    pos.do_move(m, sl->back());
  }
  return false;
}

inline bool LineHasNonKingDefence(const std::string& sfen, const std::vector<Move>& line) {
  Position pos;
  StateListPtr st(new StateList(1));
  pos.set(sfen, &st->back(), Threads.main());
  return tsume::AnalyzeTechniques(pos, line).non_king_defences > 0;
}

/**
 * @brief P から1組（攻方の王手・玉方の応手）戻した局面の候補を列挙する
 *
 * ここでは盤面の上で駒の利きだけを見て候補を作る。指し手として成り立つか（P' から a, d で P に
 * 至るか）は ConfirmRetro で指し手生成を使って確かめる。
 */
inline RetroSet EnumerateRetro(const Diagram& p, Theme theme) {
  RetroSet out;
  const double sacrifice_boost = theme == Theme::kSacrifice ? 3.0 : 1.0;
  const double interpose_boost = theme == Theme::kInterposition ? 4.0 : 1.0;
  const double drop_boost = theme == Theme::kLimitedDrop ? 3.0 : 1.0;
  const double nonpromo_boost = theme == Theme::kNonPromotion ? 4.0 : 1.0;
  const double discover_boost = theme == Theme::kDiscovered ? 4.0 : 1.0;

  // 1. 玉方の手を戻した局面 Q
  std::vector<RetroQ> qs;
  static const std::vector<std::string> kCaptured = {"P", "L", "N", "S", "G", "B", "R", "+P", "+S", "+B", "+R"};
  const Bitboard occ_p = p.Occupied();
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      const std::string x = p.board[r][f];
      if (x.empty() || !std::islower(static_cast<unsigned char>(x.back()))) continue;
      const Square s = ArraySquare(r, f);
      // 打ち合を戻す
      if (x != "k" && x.size() == 1) {
        Diagram q = p;
        q.board[r][f].clear();
        // 合駒・中合は解答者の評価を最も上げる要素の一つ（玉以外の応手 +0.14、中合 +0.13）だが、候補が
        // 「玉が取る捨駒」の 100 分の 1 ほどしかないので、重みを大きくして試される割合を上げる
        qs.push_back({q, 8.0 * interpose_boost, std::string("undo-interposition ") + x});
      }
      // 駒を元の升へ戻す（取った駒があれば元の升に戻す）
      const Bitboard occ = occ_p & ~Bitboard(s);
      for (int r0 = 0; r0 < 9; ++r0)
        for (int f0 = 0; f0 < 9; ++f0) {
          if (!p.board[r0][f0].empty()) continue;
          std::vector<std::string> origins{x};
          if (x.size() == 2) origins.push_back(Unpromoted(x));
          for (const auto& x0 : origins) {
            if (DeadPiece(x0, r0)) continue;
            if (!effects_from(CellPiece(x0), ArraySquare(r0, f0), occ).test(s)) continue;
            Diagram q = p;
            q.board[r][f].clear();
            q.board[r0][f0] = x0;
            const bool king = x == "k";
            // 玉以外の駒の移動（移動合など）は評価を上げるので重く、玉の移動は軽くする
            qs.push_back({q, king ? 0.8 : 3.0, std::string(king ? "undo-king-move" : "undo-move ") + (king ? "" : x)});
            // 取った駒を戻す（捨駒）
            for (const auto& c : kCaptured) {
              if (DeadPiece(c, r)) continue;
              Diagram qc = q;
              qc.board[r][f] = c;
              const bool major = c.back() == 'B' || c.back() == 'R';
              // 成駒を捨駒として戻すと初形に成駒が残りやすい（初形の成駒は嫌われる）ので軽くする
              // 玉が取る捨駒は追い詰めになりやすい（玉の移動ばかりの手順は評価が低い）ので、玉以外の駒が取る方を重くする
              const double w = (major ? 3.0 : 2.0) * sacrifice_boost * (c.size() == 2 ? 0.25 : 1.0) * (king ? 0.5 : 2.0);
              qs.push_back({qc, w, std::string("sacrifice ") + c + (king ? " (king takes)" : "")});
            }
          }
        }
    }

  // Q で玉に王手がかかっていなければ、攻方の王手を戻しようがないので捨てる
  for (auto& qe : qs) {
    Position probe;
    StateListPtr st(new StateList(1));
    std::string sfen = qe.q.Sparse();
    sfen.replace(sfen.find(" b "), 3, " w ");
    probe.set(sfen, &st->back(), Threads.main());
    if (probe.in_check()) out.qs.push_back(std::move(qe));
  }

  // 2. 攻方の手を戻す
  for (std::uint32_t qi = 0; qi < out.qs.size(); ++qi) {
    const RetroQ& qe = out.qs[qi];
    const Diagram& q = qe.q;
    int qkr = -1, qkf = -1;
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f)
        if (q.board[r][f] == "k") { qkr = r; qkf = f; }
    const Bitboard occ_q = q.Occupied();
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f) {
        const std::string y = q.board[r][f];
        if (y.empty() || !std::isupper(static_cast<unsigned char>(y.back()))) continue;
        const Square t = ArraySquare(r, f);
        const bool gives_direct_check = effects_from(CellPiece(y), t, occ_q).test(ArraySquare(qkr, qkf));
        RetroEdit base;
        base.q = qi;
        base.tr = static_cast<std::int8_t>(r);
        base.tf = static_cast<std::int8_t>(f);
        // 打の王手を戻す
        if (y.size() == 1 && gives_direct_check) {
          RetroEdit e = base;
          e.hand_pt = static_cast<std::int8_t>(HandIndex(y[0]));
          e.hand_delta = 1;
          const bool ranged = y == "L" || y == "B" || y == "R";
          e.weight = qe.weight * 1.3 * (ranged ? drop_boost : 1.0);
          e.kind = "undo-drop " + y;
          out.edits.push_back(std::move(e));
        }
        // 駒を元の升へ戻す
        const Bitboard occ = occ_q & ~Bitboard(t);
        for (int r0 = 0; r0 < 9; ++r0)
          for (int f0 = 0; f0 < 9; ++f0) {
            if (!q.board[r0][f0].empty()) continue;
            std::vector<std::string> origins{y};
            if (y.size() == 2) origins.push_back(Unpromoted(y));
            for (const auto& y0 : origins) {
              if (DeadPiece(y0, r0)) continue;
              if (!effects_from(CellPiece(y0), ArraySquare(r0, f0), occ).test(t)) continue;
              RetroEdit e = base;
              e.fr = static_cast<std::int8_t>(r0);
              e.ff = static_cast<std::int8_t>(f0);
              e.moved = y0;
              e.weight = qe.weight;
              e.kind = "undo-move " + y0;
              // 成駒は「成る手」として戻す方を優先する（戻した局面に成駒を残さない）
              // （成る手は解答者の評価を下げるので、優先しすぎない）
              if (y.size() == 2) e.weight *= y0 == y ? 0.7 : 1.0;
              // 開き王手（動いた駒以外が王手している）
              if (!gives_direct_check) {
                e.weight *= 2.0 * discover_boost;
                e.kind += " (discovered)";
              }
              // 成れるのに成らない手
              const bool promotable = y0 == y && y.size() == 1 && y != "G" && (r <= 2 || r0 <= 2);
              if (promotable) {
                e.weight *= 1.5 * nonpromo_boost;
                e.kind += " (non-promotion)";
              }
              // 攻方が玉方の駒を取った手を戻す（攻方の持駒から1枚、取られた駒として盤に戻す）
              for (int pt = static_cast<int>(PAWN); pt <= static_cast<int>(GOLD); ++pt) {
                if (q.hand[pt] <= 0) continue;
                const std::string captured(1, static_cast<char>(std::tolower(kHandChar[pt])));
                if (DeadPiece(captured, r)) continue;
                RetroEdit c = e;
                c.left = captured;
                c.hand_pt = static_cast<std::int8_t>(pt);
                c.hand_delta = -1;
                c.weight = e.weight * 0.1;  // 攻方の駒取りは嫌われるので軽くする
                c.kind = e.kind + " capturing " + kHandChar[pt];
                out.edits.push_back(std::move(c));
              }
              out.edits.push_back(std::move(e));
            }
          }
      }
  }
  return out;
}

/// P' から王手 a と応手 d で P（target_key）に至るか。至るなら完全駒集合を補った P' の SFEN を返す。
inline std::optional<std::string> ConfirmRetro(const Diagram& before, Key target_key) {
  if (!before.Plausible()) return std::nullopt;
  const std::string sfen = detail::CompleteDefenderReserve(before.Sparse(), false);
  Position pos;
  StateListPtr st(new StateList(1));
  pos.set(sfen, &st->back(), Threads.main());
  if (!ValidateTsumePosition(pos).empty()) return std::nullopt;
  for (const auto& a : MoveList<LEGAL_ALL>(pos)) {
    if (!pos.gives_check(a.move)) continue;
    StateInfo s1;
    pos.do_move(a.move, s1);
    bool hit = false;
    for (const auto& d : MoveList<LEGAL_ALL>(pos)) {
      StateInfo s2;
      pos.do_move(d.move, s2);
      hit = pos.key() == target_key;
      pos.undo_move(d.move);
      if (hit) break;
    }
    pos.undo_move(a.move);
    if (hit) return sfen;
  }
  return std::nullopt;
}

/// 生成中は df-pn を静かに・小さい置換表で動かし、終わったら元に戻す
struct QuietDfpnScope {
  komori::EngineOption saved;
  bool saved_silent;
  explicit QuietDfpnScope(std::uint64_t hash_mb) : saved{g_option}, saved_silent{g_tsume_gen_silent} {
    komori::EngineOption q = g_option;
    q.silent = true;
    q.pv_interval = std::numeric_limits<std::uint64_t>::max() / 2;
    q.post_search_level = komori::PostSearchLevel::kMinLength;
    q.root_is_and_node_if_checked = true;
    q.hash_mb = hash_mb;
    g_option = q;
    InitSearchers(q);
    g_tsume_gen_silent = true;
  }
  ~QuietDfpnScope() {
    komori::g_futile_interposition = false;
    g_tsume_gen_silent = saved_silent;
    g_option = saved;
    // 通常の探索器だけ元の大きさに戻す（他は tsume_answer が使うときに作り直す）
    komori::EngineOption small = saved;
    small.hash_mb = std::min(saved.hash_mb, kRetrySearcherHashMb);
    InitSearchers(small);
    g_searchers[0].Init(saved, static_cast<std::uint32_t>(Threads.size()));
  }
};

/// 無駄合を応手に数えない df-pn で、max_len 手以内に詰むなら手数を返す（詰まない・判定できないなら -1）
inline int ProbeMate(const std::string& sfen, int max_len, std::uint64_t ms, std::vector<Move>* pv = nullptr,
                     bool retry_unknown = false) {
  const bool saved = komori::g_futile_interposition;
  const int saved_len = komori::g_futile_probe_len;
  komori::g_futile_interposition = true;
  komori::g_futile_probe_len = std::max(1, max_len);
  // 無駄合判定の手数上限が変わると置換表の不詰が使い回せないので消す
  g_searchers[0].Clear();
  auto d = RunDfpn(sfen, ms, max_len);
  // retry_unknown なら、時間内に判定できなかったとき時間を4倍にして1回だけやり直す（tsume_answer の部分問題と同じ扱い。
  // 不要駒の除去だけで使う。逆算の段で使うと1回の展開が数倍遅くなり、かえって伸びなくなった）
  if (retry_unknown && d.state == komori::NodeState::kUnknown) d = RunDfpn(sfen, ms * 4, max_len);
  komori::g_futile_interposition = saved;
  komori::g_futile_probe_len = saved_len;
  if (d.state != komori::NodeState::kProven) return -1;
  if (pv) *pv = d.moves;
  return d.len;
}

inline tsume::MateProbe MakeProbe(std::uint64_t ms) {
  return [ms](Position& p, int max_len, Move* first, std::vector<Move>* out_pv) {
    std::vector<Move> pv;
    const int len = ProbeMate(p.sfen(), max_len, ms, &pv);
    if (len >= 0 && first && !pv.empty()) *first = pv.front();
    if (len >= 0 && out_pv) *out_pv = pv;
    return len;
  };
}

/// 逆算の途中の完全作
/// 収束が重ならないようにする既存の作品集（`user tsume_avoid <ファイル>` で足す）
inline std::vector<std::string>& AvoidFiles() {
  static std::vector<std::string> files;
  return files;
}

struct Stage {
  std::string sfen;                  ///< 完全駒集合の SFEN
  std::vector<std::string> answer;   ///< 作意（USI）
  std::vector<std::string> history;  ///< 種と戻し手の記録
  std::string ending_sig;            ///< 収束の形を最後に調べたときの形（同じ形で何度も確率を下げないため）
  int ending_n{-1};                  ///< そのとき同じ収束の作品が何問あったか
  /// 掲載作らしさの典型度（tsume::PublicationTypicality。0 が最も典型的、小さいほど掲載作から外れる）
  double typicality{0};
  /// 詰パラ解答者の予想評価（tsume::PredictRating。同じ手数の掲載作の中での百分位、50 が中央）
  double rating{50};
};

struct Context {
  int target{11};
  Theme theme{Theme::kAny};
  std::mt19937 rng;
  /// 部分問題1つあたりの df-pn 時間[ms]。手数が長いほど部分問題も重いので手数で決める
  static std::uint64_t NodeMs(int ply) { return static_cast<std::uint64_t>(std::clamp(120 + 40 * ply, 250, 1200)); }
  std::chrono::steady_clock::time_point deadline;
  int confirm_per_step{4000};   ///< 1段で指し手生成による確認をする戻し手の上限
  int probe_per_step{80};       ///< 1段で df-pn の手数確認をする上限
  int verify_per_step{16};      ///< 1段で完全性（余詰など）を調べる上限
  int branch_per_step{2};       ///< 1段で深く掘る子の数
  int fresh_seed_percent{60};   ///< 新しい種から潜る割合（残りはプールの完全作から潜り直す）
  bool random_seeds_only{false};  ///< 種を乱数配置だけから作る（tsume_seeds 用）
  /// 作った作品（出力ファイル・避けるファイルの作品も含む）の収束の形ごとの数。同じ収束の作品ばかりにならないように使う
  std::map<std::string, int> endings;
  std::uint64_t ending_rejects{0};
  /// 戻し手の種類（玉方の手の戻し方）ごとの {候補, 手数確認, 完全性確認, 採用} の数
  std::map<std::string, std::array<std::uint64_t, 4>> kind_stats;
  std::unordered_set<std::string>* seen{nullptr};
  /// 種にする既存の作品（tsume_compose_from）。目標より短く、手数の偶奇が同じものだけ
  std::vector<TsumeGeneratedProblem> seed_pool;
  // 統計
  std::uint64_t confirmed{0}, probed{0}, verified{0}, accepted_steps{0}, final_rejects{0};
  std::uint64_t random_seed_tries{0}, random_seed_mates{0}, random_seed_perfect{0}, over_budget{0};

  bool TimeUp() const { return std::chrono::steady_clock::now() >= deadline; }
  bool Chance(int percent) { return static_cast<int>(rng() % 100) < percent; }
};

/// 作意の最後の k 手の形。各手を「駒種・打/取/成・受方玉から見た行き先」で表す。平行移動と左右反転では
/// 同じ形になるので、盤上の位置をずらしただけの収束も同じものとして数えられる。
inline std::string EndingSig(const std::string& sfen, const std::vector<std::string>& answer, int k) {
  const int n = static_cast<int>(answer.size());
  if (k > n) return "";
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  std::string sig[2];
  for (int i = 0; i < n; ++i) {
    const Move m = USI::to_move(pos, answer[i]);
    if (m == MOVE_NONE) return "";
    if (i >= n - k) {
      const Square ksq = pos.king_square(WHITE);
      const Square to = to_sq(m);
      const int dx = static_cast<int>(file_of(to)) - static_cast<int>(file_of(ksq));
      const int dy = static_cast<int>(rank_of(to)) - static_cast<int>(rank_of(ksq));
      std::ostringstream t;
      t << static_cast<int>(type_of(pos.moved_piece_before(m))) << (is_drop(m) ? "d" : "")
        << (!is_drop(m) && pos.piece_on(to) != NO_PIECE ? "x" : "") << (is_promote(m) ? "+" : "");
      for (int side = 0; side < 2; ++side)
        sig[side] += t.str() + "@" + std::to_string(side ? -dx : dx) + "," + std::to_string(dy) + " ";
    }
    sl->emplace_back();
    pos.do_move(m, sl->back());
  }
  return std::to_string(k) + ":" + std::min(sig[0], sig[1]);
}

/// 収束の形を数える長さ（5手。3手以下の形は似たものが多すぎて、種のほとんどが既出扱いになる）
inline constexpr int kEndingPlies[] = {5};

inline void RecordEnding(Context& ctx, const std::string& sfen, const std::vector<std::string>& answer) {
  for (int k : kEndingPlies) {
    const std::string sig = EndingSig(sfen, answer, k);
    if (!sig.empty()) ++ctx.endings[sig];
  }
}

/// 既にある作品と同じ収束なら確率を下げる（同じ収束の作品が n 問あれば 1/(1+2n)）。禁止はしない。
/// 同じ形・同じ数で一度通ったものは調べ直さない（親から引き継いだ収束で何度も下げないため）。
inline bool PassEnding(Stage& st, Context& ctx) {
  const int len = static_cast<int>(st.answer.size());
  const int k = 5;
  if (len < k || ctx.endings.empty()) return true;
  const std::string sig = EndingSig(st.sfen, st.answer, k);
  if (sig.empty()) return true;
  const auto it = ctx.endings.find(sig);
  const int n = it == ctx.endings.end() ? 0 : it->second;
  if (st.ending_sig == sig && st.ending_n == n) return true;
  st.ending_sig = sig;
  st.ending_n = n;
  if (n == 0 || ctx.Chance(100 / (1 + 2 * n))) return true;
  ++ctx.ending_rejects;
  return false;
}

inline std::vector<std::string> ToUsi(const std::vector<Move>& moves) {
  std::vector<std::string> out;
  for (Move m : moves) out.push_back(USI::move(m));
  return out;
}

/// sfen が ply 手ちょうどの完全作か（詰将棋ルール。余詰・早詰・駒余りなし）。
/// alt_check_plies >= 0 なら余詰はその手数までしか調べない（後半が検証済みの作意と同じときだけ使う）。
inline bool VerifyStage(const std::string& sfen, int ply, Context& ctx, AnswerSummary& sum, int alt_check_plies = -1,
                        bool stop_at_first = false) {
  ++ctx.verified;
  AnswerParams ap;
  ap.node_ms = Context::NodeMs(ply);
  ap.raw_ms = ap.node_ms * 10;
  ap.max_len = ply;
  ap.check_alternatives = true;
  ap.alt_check_plies = alt_check_plies;
  ap.stop_at_first_alternative = stop_at_first;
  // 1局面の検証に時間をかけすぎない（同手数の応手が多い局面は解答の組み立てが爆発することがある）
  ap.budget_ms = ap.node_ms * 60;
  RunAnswer(sfen, ap, &sum);
  if (sum.over_budget) ++ctx.over_budget;
  return sum.valid && sum.perfect && sum.answer_ok && static_cast<int>(sum.answer.size()) == ply;
}

// 収束の型（構想テンプレート）。玉を上辺に置いた短い詰みで、盤上の位置は PlaceTemplate でずらす。
// どれも1〜3手で詰む完全作であることを確かめてある（実行時にも確かめてから種に使う）。
inline const std::vector<std::pair<const char*, const char*>>& Templates() {
  static const std::vector<std::pair<const char*, const char*>> kTemplates = {
      {"head-gold", "4k4/9/4P4/9/9/9/9/9/9 b G 1"},                // 頭金
      {"side-gold-silver", "3k5/9/2SP5/9/9/9/9/9/9 b G 1"},        // 銀の利きの金打ち
      {"gold-silver-rook-file", "4k4/9/4S4/9/9/9/4R4/9/9 b G 1"},  // 飛車の筋に銀（開き王手の形）
      {"knight-hang", "7gk/7bp/9/9/9/9/9/9/9 b N 1"},              // 吊るし桂
      // 以下は tsume_seeds で乱数配置から集め、金打ち以外で終わり初形に成駒のないものを選んだ
      {"rook-drop-knight", "k1l6/g8/N2g5/9/9/9/9/9/9 b R 1"},      // 飛打ち（桂の支え）
      {"lance-drop", "kn1n5/9/GR7/s8/9/9/9/9/9 b L 1"},            // 香打ち
      {"distant-bishop", "k8/l8/1L7/s8/9/9/9/9/9 b B 1"},          // 角の遠打
      {"silver-drop", "k8/9/1S7/9/9/9/9/9/9 b S 1"},               // 銀打ち
      {"silver-drop-pawn", "3k5/2p6/4Gl3/9/9/9/9/9/9 b S 1"},      // 銀打ち（玉方の歩で退路なし）
      {"rook-drop-far", "9/9/9/n8/9/1G7/k8/9/Sg7 b R 1"},          // 飛打ち（横から）
      {"rook-sacrifice-promote", "2k6/9/2G6/9/9/9/9/9/9 b R 1"},   // 飛打ちから成って詰め（3手）
      {"pawn-sacrifice", "k2B5/9/1G7/9/9/9/9/9/9 b P 1"},          // 歩の捨駒から角成（3手）
      {"rook-promote-lance", "s8/k8/3p5/G8/2R6/9/9/9/9 b L 1"},    // 飛成から香打ち（3手）
      {"gold-move-lance", "k8/9/1G7/l8/9/9/1L7/9/9 b - 1"},        // 金の移動で詰め（香の利き）
      {"gold-move-rook", "1k7/9/2G6/L8/2R6/9/9/9/9 b - 1"},        // 金の移動で詰め（飛の利き）
      {"knight-promote", "1k7/9/1G7/2N6/9/9/9/9/9 b - 1"},         // 桂成で詰め
  };
  return kTemplates;
}

/// テンプレートを盤上のどこかへ置く（左右反転・横移動・少しの下移動）
inline std::optional<std::string> PlaceTemplate(const std::string& sparse, std::mt19937& rng) {
  std::istringstream in(sparse);
  std::string board_text, turn, hands, move_no;
  in >> board_text >> turn >> hands >> move_no;
  detail::SfenBoard b;
  detail::ParseSfenBoard(board_text, b);
  if (rng() % 2) b = detail::TransformBoard(b, true, 0, 0);
  int min_f = 9, max_f = -1, max_r = -1;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f)
      if (!b[r][f].empty()) {
        min_f = std::min(min_f, f);
        max_f = std::max(max_f, f);
        max_r = std::max(max_r, r);
      }
  if (max_f < 0) return std::nullopt;
  // 横は盤内に収まる範囲で一様、縦は 70% で上辺のまま
  const int lo = -min_f, hi = 8 - max_f;
  const int dx = lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1));
  const int dy = (rng() % 10 < 7) ? 0 : static_cast<int>(rng() % 2) + 1;
  if (max_r + dy > 8) return std::nullopt;
  detail::SfenBoard out;
  for (auto& row : out) row.fill("");
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f)
      if (!b[r][f].empty()) out[r + dy][f + dx] = b[r][f];
  return detail::BuildSfenBoard(out) + " " + turn + " " + hands + " " + move_no;
}

/// 重みつきで添字を1つ選ぶ
template <std::size_t N>
inline int PickWeighted(const std::array<double, N>& w, std::mt19937& rng) {
  double total = 0;
  for (double x : w) total += x;
  double u = std::uniform_real_distribution<double>(0.0, total)(rng);
  for (std::size_t i = 0; i < N; ++i) {
    if (u < w[i]) return static_cast<int>(i);
    u -= w[i];
  }
  return static_cast<int>(N - 1);
}

/**
 * @brief 盤の中ほどに玉を置いた乱数配置（攻方手番、玉方の持駒は省く）
 *
 * 詰パラ掲載作（7〜13手、127問）は詰み上がりの玉が4〜5段目に多く、1段目は1割に満たない。
 * 上辺の収束の型だけから作ると、ほぼ全部が1段目の隅・端の詰みになるので、玉の段・筋を掲載作の
 * 詰み上がりの分布に合わせて選び、玉の周りに玉方の駒（掲載作の初形で平均4〜5枚）を置く。
 */
inline std::string MidboardSeedSfen(std::mt19937& rng) {
  // 掲載作の詰み上がりの玉の段（1〜9段目）と、端からの距離（0〜4）の分布
  static constexpr std::array<double, 9> kRank = {10, 10, 18, 29, 30, 14, 7, 4, 5};
  static constexpr std::array<double, 5> kEdge = {27, 11, 47, 22, 20};
  Diagram d;
  for (auto& row : d.board) row.fill("");
  const int kr = PickWeighted(kRank, rng);
  const int edge = PickWeighted(kEdge, rng);
  const int kf = (edge == 4 || rng() % 2) ? edge : 8 - edge;
  d.board[kr][kf] = "k";
  auto place = [&](const std::string& piece, int spread) {
    for (int t = 0; t < 30; ++t) {
      const int r = kr + static_cast<int>(rng() % (2 * spread + 1)) - spread;
      const int f = kf + static_cast<int>(rng() % (2 * spread + 1)) - spread;
      if (r < 0 || r > 8 || f < 0 || f > 8 || !d.board[r][f].empty() || DeadPiece(piece, r)) continue;
      if (piece == "P" || piece == "p") {
        bool nifu = false;
        for (int rr = 0; rr < 9; ++rr) nifu |= d.board[rr][f] == piece;
        if (nifu) continue;
      }
      d.board[r][f] = piece;
      return;
    }
  };
  // 玉方: 歩・金・銀・桂・香・と・角・飛（玉の近く）
  static const std::array<const char*, 8> kDef = {"p", "g", "s", "n", "l", "+p", "b", "r"};
  static constexpr std::array<double, 8> kDefW = {4, 2, 2, 1.5, 1.2, 0.8, 0.5, 0.5};
  const int n_def = 2 + static_cast<int>(rng() % 4);
  for (int i = 0; i < n_def; ++i) place(kDef[PickWeighted(kDefW, rng)], 2);
  // 攻方の盤上の駒（少し離れてもよい）
  static const std::array<const char*, 10> kAtt = {"G", "S", "B", "R", "N", "L", "P", "+R", "+B", "+P"};
  static constexpr std::array<double, 10> kAttW = {2, 2, 1.5, 1.5, 1.2, 1, 1, 0.6, 0.6, 0.4};
  const int n_att = 2 + static_cast<int>(rng() % 3);
  for (int i = 0; i < n_att; ++i) place(kAtt[PickWeighted(kAttW, rng)], 3);
  // 攻方の持駒（1〜2枚）
  static constexpr std::array<double, 8> kHandW = {0, 1, 0.8, 1, 1.5, 1.2, 1.2, 2};  // PieceType 添字
  const int n_hand = 1 + static_cast<int>(rng() % 2);
  for (int i = 0; i < n_hand; ++i) ++d.hand[PickWeighted(kHandW, rng)];
  return d.Sparse();
}

/// 種（短い完全作）を作る。テンプレートか乱数配置から、1〜5手の完全作を探す。
inline std::optional<Stage> MakeSeed(Context& ctx) {
  // 既存の作品を種にする（80%）。完全作のままか確かめ直してから使う
  for (int tries = 0; tries < 8 && !ctx.seed_pool.empty() && ctx.Chance(80) && !ctx.TimeUp(); ++tries) {
    const auto& prob = ctx.seed_pool[ctx.rng() % ctx.seed_pool.size()];
    const int ply = prob.mate_in;
    AnswerSummary sum;
    if (!VerifyStage(prob.sfen, ply, ctx, sum)) continue;
    Stage seed{prob.sfen, ToUsi(sum.answer), {"seed from file " + std::to_string(ply) + "ply"}};
    seed.typicality = StageTypicality(seed.sfen, seed.answer, -1, &seed.rating);
    if (!PassEnding(seed, ctx)) continue;
    sync_cout << "info string [tsume_compose] seed " << ply << "ply (file): " << prob.sfen << sync_endl;
    return seed;
  }
  const int max_seed_ply = std::min(5, ctx.target - 2);
  // 種の出どころは 1 回ごとに決める（テンプレート 70%、乱数配置 30%）。テンプレートはほぼ必ず種になるので、
  // 試行ごとに決めると乱数配置の種がほとんどできない。乱数配置で 300 回できなければテンプレートに切り替える。
  // 中段玉の配置 50%、上辺のテンプレート 35%、従来の乱数配置 15%
  const int source_roll = static_cast<int>(ctx.rng() % 100);
  const bool want_midboard = !ctx.random_seeds_only && source_roll < 50;
  const bool want_random = ctx.random_seeds_only || source_roll >= 85;
  for (int attempt = 0; attempt < 4000 && !ctx.TimeUp(); ++attempt) {
    std::string sparse, label;
    if (want_midboard && attempt < 1500) {
      sparse = MidboardSeedSfen(ctx.rng);
      label = "midboard";
    } else if (!want_random || (attempt >= 300 && !ctx.random_seeds_only)) {
      // 乱数配置は駒が少ないと短い詰みがほとんどできないので、7手用の配置（攻方3枚・玉方3枚まで）を使う
      const auto& t = Templates()[ctx.rng() % Templates().size()];
      auto placed = PlaceTemplate(t.second, ctx.rng);
      if (!placed) continue;
      sparse = *placed;
      label = std::string("template ") + t.first;
    } else {
      sparse = detail::GenerateCandidateSfen(ctx.rng, 7);
      label = "random";
    }
    const bool midboard = label == "midboard";
    const bool random = label == "random";
    Diagram d = Diagram::Parse(sparse);
    if (!d.Plausible()) continue;
    std::string sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
    {
      Position pos;
      StateListPtr st(new StateList(1));
      pos.set(sfen, &st->back(), Threads.main());
      if (!ValidateTsumePosition(pos).empty()) continue;
    }
    if (random) ++ctx.random_seed_tries;
    std::vector<Move> pv;
    int len = ProbeMate(sfen, max_seed_ply, Context::NodeMs(max_seed_ply), &pv);
    if (len < 1 || (ctx.target - len) % 2 != 0) continue;
    if (random || midboard) {
      if (random) ++ctx.random_seed_mates;
      // 乱数配置は攻方の持駒が余りやすいので、詰み手順で打った駒だけを持駒に残す（残りは玉方の持駒へ）
      std::array<int, 8> dropped{};
      for (std::size_t i = 0; i < pv.size(); i += 2)
        if (is_drop(pv[i])) ++dropped[move_dropped_piece(pv[i])];
      bool trimmed = false;
      for (int pt = static_cast<int>(PAWN); pt <= static_cast<int>(GOLD); ++pt)
        if (d.hand[pt] > dropped[pt]) {
          d.hand[pt] = dropped[pt];
          trimmed = true;
        }
      if (trimmed) {
        sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
        len = ProbeMate(sfen, max_seed_ply, Context::NodeMs(max_seed_ply));
        if (len < 1 || (ctx.target - len) % 2 != 0) continue;
      }
    }
    AnswerSummary sum;
    if (!VerifyStage(sfen, len, ctx, sum)) continue;
    if (random) ++ctx.random_seed_perfect;
    if (!sum.hendou.empty() && !ctx.Chance(25)) continue;  // 変同のある種は確率を下げる
    Stage seed{sfen, ToUsi(sum.answer), {label + " " + std::to_string(len) + "ply"}};
    seed.typicality = StageTypicality(seed.sfen, seed.answer, -1, &seed.rating);
    if (!PassEnding(seed, ctx)) continue;
    sync_cout << "info string [tsume_compose] seed " << len << "ply (" << label << "): " << sfen << " answer "
              << komori::ToString(sum.answer) << sync_endl;
    return seed;
  }
  return std::nullopt;
}

/// 作意 answer で一度も動かず取られもしない盤上の駒（玉を除く）の升 {段, 筋の添字}
inline std::vector<std::pair<int, int>> UntouchedCells(const std::string& sfen, const std::vector<std::string>& answer) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  std::array<int, SQ_NB> origin;
  origin.fill(-1);
  std::array<bool, SQ_NB> touched{};
  for (int sq = 0; sq < SQ_NB; ++sq) {
    const Piece p = pos.piece_on(static_cast<Square>(sq));
    if (p != NO_PIECE && type_of(p) != KING) origin[sq] = sq;
  }
  for (const auto& u : answer) {
    const Move m = USI::to_move(pos, u);
    if (m == MOVE_NONE) return {};
    const Square to = to_sq(m);
    if (origin[to] >= 0) touched[origin[to]] = true;
    if (is_drop(m)) {
      origin[to] = -1;
    } else {
      const Square fr = from_sq(m);
      if (origin[fr] >= 0) touched[origin[fr]] = true;
      origin[to] = origin[fr];
      origin[fr] = -1;
    }
    sl->emplace_back();
    pos.do_move(m, sl->back());
  }
  const Diagram d = Diagram::Parse(sfen);
  std::vector<std::pair<int, int>> out;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      const auto& c = d.board[r][f];
      if (!c.empty() && c != "k" && c != "K" && !touched[ArraySquare(r, f)]) out.emplace_back(r, f);
    }
  return out;
}

/// 盤上の不要駒（飾り駒）を除く。1枚ずつ、次に作意で動かない駒の2枚組で除き、同じ手数の完全作のままなら消す
/// pairs=false なら2枚組は調べない（改良の探索中は速さのため。保存する前に pairs=true で除き直す）
inline Stage StripUnnecessary(const Stage& st, Context& ctx, bool pairs = true) {
  Stage cur = st;
  const int ply = static_cast<int>(st.answer.size());
  // cells の駒をまとめて除いても同じ手数の完全作なら cur を更新して true
  const auto try_remove = [&](const Diagram& d, const std::vector<std::pair<int, int>>& cells) {
    Diagram reduced = d;
    std::string names;
    for (const auto& [r, f] : cells) {
      names += d.board[r][f] + ' ' + std::to_string(9 - f) + static_cast<char>('a' + r) + ' ';
      reduced.board[r][f].clear();
    }
    if (!reduced.Plausible()) return false;
    const std::string sfen = detail::CompleteDefenderReserve(reduced.Sparse(), false);
    Position pos;
    StateListPtr sl(new StateList(1));
    pos.set(sfen, &sl->back(), Threads.main());
    if (!ValidateTsumePosition(pos).empty()) return false;
    if (ProbeMate(sfen, ply, Context::NodeMs(ply), nullptr, true) != ply) return false;
    AnswerSummary sum;
    if (!VerifyStage(sfen, ply, ctx, sum, -1, true)) return false;
    sync_cout << "info string [tsume_compose] unnecessary piece removed: " << names << sync_endl;
    cur.sfen = sfen;
    cur.answer = ToUsi(sum.answer);
    cur.history.push_back("remove unnecessary " + names);
    return true;
  };
  bool changed = true;
  while (changed && !ctx.TimeUp()) {
    changed = false;
    const Diagram d = Diagram::Parse(cur.sfen);
    for (int r = 0; r < 9 && !changed; ++r)
      for (int f = 0; f < 9 && !changed; ++f) {
        const auto& c = d.board[r][f];
        if (c.empty() || c == "k") continue;
        changed = try_remove(d, {{r, f}});
      }
    if (changed || !pairs) continue;
    // 飾り駒の組: 1枚ずつでは除けない（片方が余詰を作り、もう片方がそれを消している）が、
    // 2枚まとめて除くと同じ作品になる駒。作意で動かず取られもしない駒の組だけを調べる
    const auto idle = UntouchedCells(cur.sfen, cur.answer);
    for (std::size_t i = 0; i < idle.size() && !changed && !ctx.TimeUp(); ++i)
      for (std::size_t j = i + 1; j < idle.size() && !changed && !ctx.TimeUp(); ++j)
        changed = try_remove(d, {idle[i], idle[j]});
  }
  return cur;
}

/// 盤上の駒をそのまま右（1筋側）へ寄せる。詰将棋は右に寄せて置くのが慣例なので、
/// 寄せても同じ手数の完全作のままなら一番右に寄せた形を返す（盤端で玉の逃げ道が変わる場合は寄せない）
inline Stage ShiftRight(const Stage& st, Context& ctx) {
  const Diagram d = Diagram::Parse(st.sfen);
  const int ply = static_cast<int>(st.answer.size());
  int max_f = -1;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f)
      if (!d.board[r][f].empty()) max_f = std::max(max_f, f);
  for (int dx = 8 - max_f; dx >= 1 && !ctx.TimeUp(); --dx) {
    Diagram moved = d;
    for (auto& row : moved.board) row.fill("");
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f + dx < 9; ++f) moved.board[r][f + dx] = d.board[r][f];
    const std::string sfen = detail::CompleteDefenderReserve(moved.Sparse(), false);
    Position pos;
    StateListPtr sl(new StateList(1));
    pos.set(sfen, &sl->back(), Threads.main());
    if (!ValidateTsumePosition(pos).empty()) continue;
    if (ProbeMate(sfen, ply, Context::NodeMs(ply), nullptr, true) != ply) continue;
    AnswerSummary sum;
    if (!VerifyStage(sfen, ply, ctx, sum)) continue;
    sync_cout << "info string [tsume_compose] shifted right by " << dx << sync_endl;
    Stage out = st;
    out.sfen = sfen;
    out.answer = ToUsi(sum.answer);
    out.history.push_back("shift right " + std::to_string(dx));
    return out;
  }
  return st;
}

/**
 * @brief 遊び駒（作意で一度も動かず取られもしない盤上の駒のうち、除いても ply 手以内に詰むもの）を数える
 *
 * 不要駒（除いても同じ手数の完全作のまま）とは違い、除くと余詰・早詰が生じるので完全作には必要だが、
 * 詰み筋そのものには働いていない駒。余詰消しのためだけの駒は作品の価値を下げる。
 * which には「駒 升」を空白区切りで入れる。
 */
inline int CountIdlePieces(const std::string& sfen, const std::vector<std::string>& answer, std::uint64_t ms,
                           std::string* which = nullptr) {
  const int ply = static_cast<int>(answer.size());
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  std::array<int, SQ_NB> origin;
  origin.fill(-1);
  std::array<bool, SQ_NB> touched{};
  for (int sq = 0; sq < SQ_NB; ++sq) {
    const Piece p = pos.piece_on(static_cast<Square>(sq));
    if (p != NO_PIECE && type_of(p) != KING) origin[sq] = sq;
  }
  for (const auto& u : answer) {
    const Move m = USI::to_move(pos, u);
    if (m == MOVE_NONE) return -1;
    const Square to = to_sq(m);
    if (origin[to] >= 0) touched[origin[to]] = true;  // 取られた
    if (is_drop(m)) {
      origin[to] = -1;
    } else {
      const Square fr = from_sq(m);
      if (origin[fr] >= 0) touched[origin[fr]] = true;
      origin[to] = origin[fr];
      origin[fr] = -1;
    }
    sl->emplace_back();
    pos.do_move(m, sl->back());
  }
  const Diagram d = Diagram::Parse(sfen);
  int idle = 0;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      const auto& c = d.board[r][f];
      if (c.empty() || c == "k" || c == "K" || touched[ArraySquare(r, f)]) continue;  // 双玉の攻方玉は数えない
      Diagram reduced = d;
      reduced.board[r][f].clear();
      if (!reduced.Plausible()) continue;
      const std::string s2 = detail::CompleteDefenderReserve(reduced.Sparse(), false);
      Position rp;
      StateListPtr rl(new StateList(1));
      rp.set(s2, &rl->back(), Threads.main());
      if (!ValidateTsumePosition(rp).empty()) continue;
      const int len = ProbeMate(s2, ply, ms, nullptr, true);
      if (len < 1 || len > ply) continue;
      ++idle;
      if (which) *which += c + ' ' + std::to_string(9 - f) + static_cast<char>('a' + r) + ' ';
    }
  return idle;
}

/// 解く読みの量（空の置換表から df-pn で解いた局面数）を入れて、掲載作らしさ・予想評価・審美ゲートの合否を付け直す
inline void ApplySolveEffort(tsume::WorkRecord& r, const Position& pos, std::uint64_t nodes) {
  auto f = tsume::MakePublicationFeatures(pos, r.techniques);
  f.log_solve = std::log10(static_cast<double>(nodes) + 1.0);
  auto& s = r.scores;
  s.publication_typicality = tsume::PublicationTypicality(f);
  s.publication_score = tsume::PublicationScore(s.publication_typicality, true);
  const auto rating = tsume::PredictRating(pos, r.techniques, r.verification.mate_ply, f.log_solve);
  s.rating_avg = rating.avg;
  s.rating_percentile = rating.percentile;
  s.aestheticScore = s.rating_percentile;
  if (r.verification.hendou_count > 0)
    s.aestheticScore = std::max(0.0, s.aestheticScore - std::min(60.0, r.verification.hendou_count * 20.0));
  if (r.techniques.chasing_mate) s.aestheticScore = std::min(s.aestheticScore, 20.0);
  auto& reasons = r.aesthetic_reasons;
  reasons.erase(std::remove_if(reasons.begin(), reasons.end(),
                               [](const std::string& x) { return x.rfind("publication score", 0) == 0; }),
                reasons.end());
  const bool other = std::any_of(reasons.begin(), reasons.end(),
                                 [](const std::string& x) { return x.rfind("hendou", 0) != 0; });
  if (s.publication_score < 10.0) reasons.push_back("publication score below 10");
  r.aesthetic_pass = !other && s.publication_score >= 10.0;
}

/// 解く読みの量を測る時間の上限（ms）。局面数は Threads=1 でないと測るたびに大きく変わる（4スレッドでは同じ局面が
/// 2467〜265455 局面になり、予想評価が 18〜50 点に揺れた）。1スレッドでも時間切れになると機械の速さで変わるので、
/// ほぼ全ての作品が時間内に解ける長さにする
constexpr std::uint64_t kSolveEffortMs = 4000;

/// 目標手数に達した局面を作品として仕上げる。審美ゲートとテーマを満たせば true。
inline bool Finalize(const Stage& reached, Context& ctx, TsumeGeneratedProblem& out) {
  Stage st = ShiftRight(StripUnnecessary(reached, ctx), ctx);
  const int ply = static_cast<int>(st.answer.size());
  if (!PassEnding(st, ctx)) return false;
  AnswerSummary sum;
  if (!VerifyStage(st.sfen, ply, ctx, sum)) return false;

  const std::string normalized = tsume::detail::NormalizeSfenHandText(st.sfen);
  if (ctx.seen && (ctx.seen->count(normalized) || ctx.seen->count(MirrorSfen(normalized)))) {
    sync_cout << "info string [tsume_compose] duplicate " << normalized << sync_endl;
    return false;
  }

  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(st.sfen, &sl->back(), Threads.main());
  tsume::VerifyResult v;
  v.proof = tsume::Proof::kMate;
  v.mate_ply = ply;
  v.complete = true;
  v.unique = true;
  v.principal = sum.answer;
  v.nodes = sum.dfpn_calls;
  v.hendou_count = static_cast<int>(sum.hendou.size());
  for (const auto& h : sum.hendou)
    for (const auto& l : h.lines) {
      tsume::Line line;
      line.moves = h.prefix;
      line.moves.insert(line.moves.end(), l.moves.begin(), l.moves.end());
      line.mate_ply = static_cast<int>(line.moves.size());
      v.longest_lines.push_back(std::move(line));
    }
  v.reasons.push_back(
      "verified by the df-pn rule search (tsume_answer): no alternative, shorter mate, surplus or unresolved "
      "branch; futile interpositions are excluded from the defence");
  tsume::VerifyOptions opts;
  opts.max_ply = ply;
  opts.max_nodes = 0;
  const auto probe = MakeProbe(Context::NodeMs(ply));
  auto record = tsume::MakeRecord(pos, normalized, opts, std::move(v), "", &probe);
  record.verifier = "dfpn";
  std::string idle_which;
  record.techniques.idle_pieces = CountIdlePieces(st.sfen, st.answer, Context::NodeMs(ply), &idle_which);
  if (record.techniques.idle_pieces > 0)
    sync_cout << "info string [tsume_compose] idle pieces " << record.techniques.idle_pieces << ": " << idle_which
              << sync_endl;
  ApplySolveEffort(record, pos, MeasureEffort(st.sfen, kSolveEffortMs).nodes);
  std::ostringstream notes;
  notes << "tsume_compose theme=" << ThemeName(ctx.theme) << ": ";
  for (std::size_t i = 0; i < st.history.size(); ++i) notes << (i ? " | " : "") << st.history[i];
  record.notes = notes.str();

  const bool theme_ok = HasTheme(record.techniques, ctx.theme);
  if (!record.aesthetic_pass || !theme_ok) {
    ++ctx.final_rejects;
    std::ostringstream why;
    why << "score=" << record.scores.aestheticScore;
    if (!theme_ok) why << " theme " << ThemeName(ctx.theme) << " not found;";
    for (const auto& r : record.aesthetic_reasons) why << ' ' << r << ';';
    sync_cout << "info string [tsume_compose] rejected " << st.sfen << ' ' << why.str() << sync_endl;
    return false;
  }
  if (ctx.seen) {
    ctx.seen->insert(normalized);
    ctx.seen->insert(MirrorSfen(normalized));
  }
  out.sfen = st.sfen;
  out.mate_in = ply;
  out.solution = st.answer;
  out.record_json = tsume::ToJson(record, pos);
  return true;
}

/// 完全作 st から逆算で2手長い完全作を作る（最大 max_children 個）。戻し手は重み付きの抽選順に試す。
inline std::vector<Stage> ExpandStage(const Stage& st, Context& ctx, int max_children,
                                      const std::unordered_set<std::string>* exclude = nullptr) {
  std::vector<Stage> out;
  const int ply = static_cast<int>(st.answer.size());
  const Diagram p = Diagram::Parse(st.sfen);
  Key target_key;
  {
    Position target;
    StateListPtr sl(new StateList(1));
    target.set(st.sfen, &sl->back(), Threads.main());
    target_key = target.key();
  }
  const RetroSet retro = EnumerateRetro(p, ctx.theme);
  const auto& edits = retro.edits;
  // 重み付きの無作為な順（Efraimidis–Spirakis: u^(1/w) の大きい順）
  std::uniform_real_distribution<double> unif(1e-12, 1.0);
  std::vector<std::pair<double, std::size_t>> order;
  order.reserve(edits.size());
  for (std::size_t i = 0; i < edits.size(); ++i)
    order.emplace_back(std::log(unif(ctx.rng)) / std::max(1e-6, edits[i].weight), i);
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

  // 深い段ほどそこまで来るのに時間がかかっているので、試す数を増やす
  const int scale = 1 + ply / 6;
  const auto expand_start = std::chrono::steady_clock::now();
  int confirmed = 0, probed = 0, verified = 0;
  std::unordered_set<std::string> tried;
  for (const auto& entry : order) {
    if (confirmed >= ctx.confirm_per_step * scale || probed >= ctx.probe_per_step * scale ||
        verified >= ctx.verify_per_step * scale || static_cast<int>(out.size()) >= max_children || ctx.TimeUp())
      break;
    const RetroEdit& e = edits[entry.second];
    // 攻方の駒取りは重みを 0.1 にしても採用された戻し手の半分近くを占めた（駒を取る手は詰みやすく確認を通りやすい）。
    // 掲載作の7手では攻方の駒取りは50手に1回ほどで、解答者の評価も下げるので、試す前に 25% に減らす
    if (!e.left.empty() && !ctx.Chance(25)) continue;
    const std::string& qk = retro.qs[e.q].kind;
    auto& ks = ctx.kind_stats[qk.substr(0, qk.find(' ')) + (qk.find("king takes") != std::string::npos ? "-king" : "")];
    ++ks[0];
    ++confirmed;
    ++ctx.confirmed;
    const auto sfen = ConfirmRetro(retro.Before(e), target_key);
    if (!sfen || !tried.insert(*sfen).second) continue;
    if (exclude && exclude->count(*sfen)) continue;  // 既に作った完全作
    if (ctx.seen && ctx.seen->count(tsume::detail::NormalizeSfenHandText(*sfen))) continue;
    ++probed;
    ++ctx.probed;
    ++ks[1];
    // 無駄合を除いた手数がちょうど2手伸びたか（短ければ早詰、長ければ別の逃れ）
    if (ProbeMate(*sfen, ply + 2, Context::NodeMs(ply + 2)) != ply + 2) continue;
    ++verified;
    ++ks[2];
    // 余詰はまず新しい初手だけ調べる。作意の後半が元の作意と同じなら、後半は検証済み（同じ局面・同じ残り手数）
    AnswerSummary sum;
    if (!VerifyStage(*sfen, ply + 2, ctx, sum, 1)) continue;
    auto answer = ToUsi(sum.answer);
    // 構想の保存: 新しい作意の後半が元の作意と同じか。違えば確率を下げ、残すなら全手順の余詰を調べ直す
    const bool keeps_line = std::equal(st.answer.begin(), st.answer.end(), answer.end() - ply);
    if (!keeps_line) {
      if (!ctx.Chance(20)) continue;
      if (!VerifyStage(*sfen, ply + 2, ctx, sum)) continue;
      answer = ToUsi(sum.answer);
    }
    if (!sum.hendou.empty() && !ctx.Chance(25)) continue;  // 変同は確率を下げる
    // 目標手数に達したのに玉方の応手が玉の移動ばかりの手順は審美ゲートで落ちるので、仕上げ（不要駒除去）の前に
    // 確率を下げる（途中の段で下げると、後の段で玉以外の応手が加わる手順まで捨ててしまう）
    if (ply + 2 == ctx.target && !LineHasNonKingDefence(*sfen, sum.answer) && !ctx.Chance(30)) continue;
    // テーマ指定があるのに、残り1段でもまだテーマが現れていない手順は確率を下げる
    if (ctx.theme != Theme::kAny && ply + 4 >= ctx.target && !LineHasThemeHint(*sfen, sum.answer, ctx.theme) &&
        !ctx.Chance(30))
      continue;
    Stage next{*sfen, answer, st.history};
    next.ending_sig = st.ending_sig;
    next.ending_n = st.ending_n;
    next.typicality = StageTypicality(*sfen, answer, -1, &next.rating);
    if (!PassEnding(next, ctx)) continue;  // 既にある作品と同じ収束は確率を下げる
    next.history.push_back(retro.Kind(e) + (keeps_line ? "" : " (line changed)"));
    ++ctx.accepted_steps;
    ++ks[3];
    sync_cout << "info string [tsume_compose] " << ply << "->" << ply + 2 << "ply " << retro.Kind(e)
              << " typ=" << next.typicality << " rating=" << next.rating << ": " << *sfen
              << " answer " << komori::ToString(sum.answer) << sync_endl;
    out.push_back(std::move(next));
  }
  if (ply >= 9) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                          expand_start).count();
    sync_cout << "info string [tsume_compose] expand " << ply << "ply: edits=" << edits.size()
              << " confirmed=" << confirmed << " probed=" << probed << " verified=" << verified
              << " children=" << out.size() << " " << ms << "ms" << sync_endl;
  }
  return out;
}

/// 完全作 st から「飛び駒の王手 → 合駒 → その飛び駒で取る → 玉方の応手」の4手をまとめて戻し、4手長い完全作を作る。
/// 合駒・中合は解答者の評価を上げる要素だが、1組ずつの逆算では合駒が盤にある段がまず現れない（合駒を戻す候補は
/// 全体の 1/100 ほどで、採用はほぼ 0 だった）ので、合駒が生まれる形を直接作る。
/// 攻方が駒を取った戻し手のうち、取った駒が飛・角・香（成駒を含む）で、その元の升から玉までの直線上で取ったものを
/// 使う。取られた駒を合駒（玉方の打）とみなして消し、元の升への王手（打または移動）を戻す。
inline std::vector<Stage> ExpandInterposition(const Stage& st, Context& ctx, int max_children,
                                              const std::unordered_set<std::string>* exclude = nullptr) {
  std::vector<Stage> out;
  const int ply = static_cast<int>(st.answer.size());
  if (ply + 4 > ctx.target) return out;
  const Diagram p = Diagram::Parse(st.sfen);
  Key target_key;
  {
    Position target;
    StateListPtr sl(new StateList(1));
    target.set(st.sfen, &sl->back(), Threads.main());
    target_key = target.key();
  }
  const RetroSet retro = EnumerateRetro(p, ctx.theme);

  // 候補 P''（合駒の前の王手を戻した局面）と、途中の P'（合駒を取る前の局面）
  struct Cand {
    Diagram mid, before;
    double weight;
    std::string kind;
  };
  std::vector<Cand> cands;
  for (const auto& e : retro.edits) {
    if (e.left.empty() || e.fr < 0) continue;
    const std::string& y = e.moved;
    if (y != "R" && y != "B" && y != "L" && y != "+R" && y != "+B") continue;
    const Diagram mid = retro.Before(e);  // P'：Y は元の升、取られる駒（合駒）は e.tr, e.tf
    int kr = -1, kf = -1;
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f)
        if (mid.board[r][f] == "k") { kr = r; kf = f; }
    if (kr < 0) continue;
    // 合駒を消した局面で、Y が元の升から合駒の升を通って玉に王手している
    Diagram q2 = mid;
    q2.board[e.tr][e.tf].clear();
    const Square ksq = ArraySquare(kr, kf);
    if (!effects_from(CellPiece(y), ArraySquare(e.fr, e.ff), q2.Occupied()).test(ksq)) continue;
    // 合駒の升は Y と玉の間（Y の元の升から合駒の升を見た先に玉がある）
    const int dr = e.tr - e.fr, df = e.tf - e.ff, kdr = kr - e.fr, kdf = kf - e.ff;
    if (dr * kdf != df * kdr || dr * kdr + df * kdf <= 0 || dr * dr + df * df >= kdr * kdr + kdf * kdf) continue;
    const bool adjacent = std::max(std::abs(kr - e.tr), std::abs(kf - e.tf)) == 1;
    // 合駒の駒は玉方が選べる。予定の駒より安い駒をその升に打てると、その駒の合で逃れて（取った駒を後で打つ手順が
    // 成り立たず）詰まないことが多い（計測では合駒の4手戻しの候補の 9 割が「詰まない」で落ちた）。予定の駒が
    // その升に打てる一番安い駒でなければ確率を下げる。他の駒の合でも同じ手数なら非限定合（減点）なので、後で調べる
    const char cu = static_cast<char>(std::toupper(static_cast<unsigned char>(e.left[0])));
    bool cheapest = true;
    {
      std::array<int, 8> used = q2.hand;
      bool pawn_on_file = false;
      for (int r = 0; r < 9; ++r)
        for (int f = 0; f < 9; ++f) {
          const auto& x = q2.board[r][f];
          if (x.empty() || x.back() == 'k' || x.back() == 'K') continue;
          ++used[HandIndex(static_cast<char>(std::toupper(static_cast<unsigned char>(x.back()))))];
          if (x == "p" && f == e.tf) pawn_on_file = true;
        }
      for (char pc : {'P', 'L', 'N', 'S', 'G', 'B', 'R'}) {
        if (pc == cu) break;
        const int pt = HandIndex(pc);
        if (used[pt] >= kPieceMax[pt]) continue;  // 玉方の持駒にない
        if (DeadPiece(std::string(1, static_cast<char>(std::tolower(pc))), e.tr)) continue;
        if (pc == 'P' && pawn_on_file) continue;  // 二歩
        cheapest = false;
        break;
      }
    }
    // 玉から離れた合駒（中合）は特に評価が高いので重くする
    const double w0 = (adjacent ? 1.0 : 2.0) * (cheapest ? 1.0 : 0.05);
    const std::string what = std::string("interpose ") + e.left + (adjacent ? "" : " (middle)") + (cheapest ? "" : " (not cheapest)") + " / capture by " + y;
    // 王手を戻す: 打（成駒でなければ）
    if (y.size() == 1) {
      Diagram b = q2;
      b.board[e.fr][e.ff].clear();
      b.hand[HandIndex(y[0])] += 1;
      cands.push_back({mid, b, w0 * 1.5, "drop " + y + " / " + what});
    }
    // 王手を戻す: 移動
    const Bitboard occ = q2.Occupied() & ~Bitboard(ArraySquare(e.fr, e.ff));
    std::vector<std::string> origins{y};
    if (y.size() == 2) origins.push_back(Unpromoted(y));
    for (int r0 = 0; r0 < 9; ++r0)
      for (int f0 = 0; f0 < 9; ++f0) {
        if (!q2.board[r0][f0].empty()) continue;
        for (const auto& y0 : origins) {
          if (DeadPiece(y0, r0)) continue;
          if (!effects_from(CellPiece(y0), ArraySquare(r0, f0), occ).test(ArraySquare(e.fr, e.ff))) continue;
          Diagram b = q2;
          b.board[e.fr][e.ff].clear();
          b.board[r0][f0] = y0;
          cands.push_back({mid, b, w0 * (y0 == y ? 1.0 : 0.5), "move " + y0 + " / " + what});
        }
      }
  }

  std::uniform_real_distribution<double> unif(1e-12, 1.0);
  std::vector<std::pair<double, std::size_t>> order;
  for (std::size_t i = 0; i < cands.size(); ++i)
    order.emplace_back(std::log(unif(ctx.rng)) / cands[i].weight, i);
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

  const int scale = 1 + ply / 6;
  int confirmed = 0, probed = 0, verified = 0;
  auto& ks = ctx.kind_stats["interpose-capture"];
  std::unordered_set<std::string> tried;
  std::unordered_map<std::string, std::optional<Key>> mid_keys;  // P' の確認結果（同じ P' を何度も調べない）
  for (const auto& entry : order) {
    if (confirmed >= ctx.confirm_per_step * scale || probed >= ctx.probe_per_step * scale / 2 ||
        verified >= ctx.verify_per_step * scale / 2 || static_cast<int>(out.size()) >= max_children || ctx.TimeUp())
      break;
    const Cand& c = cands[entry.second];
    ++ks[0];
    ++confirmed;
    ++ctx.confirmed;
    // P' から王手・応手で P に至るか
    const std::string mid_sparse = c.mid.Sparse();
    auto it = mid_keys.find(mid_sparse);
    if (it == mid_keys.end()) {
      std::optional<Key> k;
      if (const auto mid_sfen = ConfirmRetro(c.mid, target_key)) {
        Position mp;
        StateListPtr sl(new StateList(1));
        mp.set(*mid_sfen, &sl->back(), Threads.main());
        k = mp.key();
      }
      it = mid_keys.emplace(mid_sparse, k).first;
    }
    if (!it->second) continue;
    // P'' から王手・合駒で P' に至るか
    const auto sfen = ConfirmRetro(c.before, *it->second);
    if (!sfen || !tried.insert(*sfen).second) continue;
    if (exclude && exclude->count(*sfen)) continue;
    if (ctx.seen && ctx.seen->count(tsume::detail::NormalizeSfenHandText(*sfen))) continue;
    ++probed;
    ++ctx.probed;
    ++ks[1];
    {
      const int len = ProbeMate(*sfen, ply + 4, Context::NodeMs(ply + 4));
      // 失敗の内訳（詰まない・判定できない / 短い）
      ++ctx.kind_stats[len < 0 ? "interpose-capture:nomate" : len < ply + 4 ? "interpose-capture:short" : "interpose-capture:ok"][0];
      if (len != ply + 4) {
        if (ctx.Chance(5))
          sync_cout << "info string [tsume_compose] interpose-fail len=" << len << " " << c.kind << ": " << *sfen
                    << " from " << st.sfen << sync_endl;
        continue;
      }
    }
    ++verified;
    ++ks[2];
    // 余詰は新しい3手（攻方の2手）だけ調べる。後半が元の作意と同じでなければ全手順を調べ直す
    AnswerSummary sum;
    if (!VerifyStage(*sfen, ply + 4, ctx, sum, 3)) continue;
    auto answer = ToUsi(sum.answer);
    const bool keeps_line = std::equal(st.answer.begin(), st.answer.end(), answer.end() - ply);
    if (!keeps_line) {
      if (!ctx.Chance(20)) continue;
      if (!VerifyStage(*sfen, ply + 4, ctx, sum)) continue;
      answer = ToUsi(sum.answer);
    }
    // 作意の2手目が合駒（打）になっていなければ、この戻し方の意味がない（無駄合として省かれたなど）
    if (answer.size() < 2 || answer[1].find('*') == std::string::npos) continue;
    if (!sum.hendou.empty() && !ctx.Chance(25)) continue;
    Stage next{*sfen, answer, st.history};
    next.ending_sig = st.ending_sig;
    next.ending_n = st.ending_n;
    int unlimited = 0;
    next.typicality = StageTypicality(*sfen, answer, -1, &next.rating, &unlimited);
    // 非限定合（他の駒の合でも同じ手数で詰む）は減点される形なので、確率を 10% に下げる
    ++ctx.kind_stats[unlimited ? "interpose-capture:unlimited" : "interpose-capture:limited"][0];
    if (unlimited > 0 && !ctx.Chance(10)) continue;
    if (!PassEnding(next, ctx)) continue;
    next.history.push_back(c.kind + (keeps_line ? "" : " (line changed)"));
    ++ctx.accepted_steps;
    ++ks[3];
    sync_cout << "info string [tsume_compose] " << ply << "->" << ply + 4 << "ply " << c.kind
              << " typ=" << next.typicality << " rating=" << next.rating << ": " << *sfen << " answer "
              << komori::ToString(sum.answer) << sync_endl;
    out.push_back(std::move(next));
  }
  return out;
}

/// 逆算の途中の完全作の集まり。手数ごとに持ち、深いものと、まだあまり伸ばそうとしていないものを優先して伸ばす。
/// 深さ優先で1本の手順だけを掘ると、深い段で行き詰まったときにそこまでの手間が無駄になるので、
/// 途中の完全作を全て残しておき、何度でも別の伸ばし方を試せるようにする。
struct StagePool {
  struct Entry {
    Stage stage;
    int tries{0};  ///< 伸ばそうとした回数
    bool non_king{true};  ///< 玉方の応手に玉の移動以外があるか
  };
  static constexpr std::size_t kPerPly = 40;  ///< 1つの手数に残す数
  std::map<int, std::vector<Entry>> by_ply;
  std::unordered_set<std::string> known;      ///< 同じ局面を二重に入れない

  std::size_t Size() const {
    std::size_t n = 0;
    for (const auto& [_, v] : by_ply) n += v.size();
    return n;
  }

  void Add(Stage st, std::mt19937& rng) {
    if (!known.insert(st.sfen).second) return;
    auto& level = by_ply[static_cast<int>(st.answer.size())];
    const bool non_king = AnswerHasNonKingDefence(st.sfen, st.answer);
    if (level.size() < kPerPly) {
      level.push_back({std::move(st), 0, non_king});
      return;
    }
    // いっぱいなら、最も多く試して伸びなかったものと入れ替える（同数なら無作為）
    std::size_t worst = rng() % level.size();
    for (std::size_t i = 0; i < level.size(); ++i)
      if (level[i].tries > level[worst].tries) worst = i;
    level[worst] = {std::move(st), 0, non_king};
  }

  /// 伸ばす完全作を選ぶ。重みは (手数+1)^2 / (1+試した回数)^1.5（深いものほど、試していないものほど選ばれやすい）。
  /// 目標まで残り2段以内なのに玉方の応手が玉の移動ばかりのものは 0.3 倍（追い詰めは審美ゲートで落ちやすい）
  Entry* Pick(int target, std::mt19937& rng) {
    std::vector<std::pair<double, Entry*>> cand;
    double total = 0;
    for (auto& [ply, level] : by_ply) {
      if (ply >= target) continue;
      for (auto& e : level) {
        double w = (ply + 1.0) * (ply + 1.0) / std::pow(1.0 + e.tries, 1.5);
        if (!e.non_king && ply + 4 >= target) w *= 0.3;
        // 掲載作らしい形（中段玉・玉方の駒・攻方の持駒・駒を取らない手順）ほど選ばれやすく
        w *= std::exp(2.5 * e.stage.typicality);
        // 解答者の評価が高そうな手順（玉以外の応手・中合・駒の多い配置・中段の詰め上がり）ほど選ばれやすく（e^-1.5〜e^1.5）
        w *= std::exp(3.0 * (e.stage.rating / 100.0 - 0.5));
        cand.emplace_back(w, &e);
        total += w;
      }
    }
    if (cand.empty()) return nullptr;
    double r = std::uniform_real_distribution<double>(0.0, total)(rng);
    for (auto& [w, e] : cand) {
      if ((r -= w) <= 0) return e;
    }
    return cand.back().second;
  }

  std::string Summary() const {
    std::ostringstream o;
    for (const auto& [ply, v] : by_ply) o << ply << "ply:" << v.size() << ' ';
    return o.str();
  }
};

/// st から深さ優先で伸ばす（各段で最大 branch_per_step 通り）。途中の完全作はプールに残す。
inline bool Dive(const Stage& st, StagePool& pool, Context& ctx, TsumeGeneratedProblem& out) {
  const int ply = static_cast<int>(st.answer.size());
  if (ply >= ctx.target) return ply == ctx.target && Finalize(st, ctx, out);
  // 子は1回の展開でまとめて作る（分岐ごとに展開し直すと、同じ失敗候補を何度も調べ直すことになる）
  // 最後の段は1つ多く作り、解答者の予想評価が高いものから仕上げる
  const bool last = ply + 2 == ctx.target;
  auto kids = ExpandStage(st, ctx, ctx.branch_per_step + (last ? 1 : 0), &pool.known);
  // 合駒を含む4手をまとめて戻す（4手伸ばせる段の半分で試す）
  if (ply + 4 <= ctx.target && ctx.Chance(50)) {
    auto more = ExpandInterposition(st, ctx, 1, &pool.known);
    for (auto& k : more) kids.push_back(std::move(k));
  }
  for (const auto& child : kids)
    if (static_cast<int>(child.answer.size()) < ctx.target) pool.Add(child, ctx.rng);
  std::stable_sort(kids.begin(), kids.end(), [](const Stage& a, const Stage& b) { return a.rating > b.rating; });
  for (const auto& child : kids) {
    if (ctx.TimeUp()) break;
    // 掲載作から大きく外れた形なら、すぐには潜らない（60%）。プールには残る
    if (child.typicality < -1.0 && !ctx.Chance(40)) continue;
    // 残り1段で玉方の応手が玉の移動ばかりなら、すぐには潜らない（50%）。プールには残る
    if (static_cast<int>(child.answer.size()) + 2 == ctx.target && !AnswerHasNonKingDefence(child.sfen, child.answer) &&
        !ctx.Chance(50))
      continue;
    if (Dive(child, pool, ctx, out)) return true;
  }
  return false;
}

/// 目標手数の作品が1つできるか時間切れになるまで探す。新しい種から潜るか（60%）、
/// プールに残した途中の完全作（深いもの・まだ試していないものほど選ばれやすい）から潜り直す（40%）。
inline bool SearchPool(StagePool& pool, Context& ctx, TsumeGeneratedProblem& out, int& seeds) {
  while (!ctx.TimeUp()) {
    StagePool::Entry* entry = pool.Size() > 0 && !ctx.Chance(ctx.fresh_seed_percent) ? pool.Pick(ctx.target, ctx.rng) : nullptr;
    Stage start;
    if (entry) {
      ++entry->tries;
      start = entry->stage;  // Add で入れ替わることがあるので写しておく
    } else {
      auto seed = MakeSeed(ctx);
      if (!seed) {
        if (pool.Size() == 0) return false;
        continue;
      }
      ++seeds;
      start = std::move(*seed);
      pool.Add(start, ctx.rng);
    }
    if (Dive(start, pool, ctx, out)) return true;
  }
  return false;
}

/// 逆算で target 手の作品を count 問作り、output_file（SFEN）と output_file.jsonl に保存する。作った数を返す。
int ComposeProblems(int target, int count, const std::string& output_file, compose::Theme theme,
                    int seconds_per_problem, std::uint32_t seed,
                    const std::vector<TsumeGeneratedProblem>& seed_pool = {}) {
  compose::QuietDfpnScope scope(32);
  compose::Context ctx;
  ctx.target = target;
  ctx.theme = theme;
  ctx.rng.seed(seed);
  std::unordered_set<std::string> seen;
  std::vector<std::string> known_files{output_file};
  known_files.insert(known_files.end(), compose::AvoidFiles().begin(), compose::AvoidFiles().end());
  int known_works = 0;
  for (const auto& f : known_files)
    for (const auto& p : LoadTsumeProblems(f)) {
      const std::string sfen = detail::CompleteDefenderReserve(p.sfen, false);
      const std::string n = tsume::detail::NormalizeSfenHandText(sfen);
      seen.insert(n);
      seen.insert(MirrorSfen(n));
      compose::RecordEnding(ctx, sfen, p.solution);
      ++known_works;
    }
  if (known_works > 0)
    sync_cout << "info string [tsume_compose] known works: " << known_works << " (same endings are made less likely)"
              << sync_endl;
  ctx.seen = &seen;
  StagePool pool;
  std::vector<Stage> file_stages;  // 種ファイルの完全作（1問できるたびにプールを空にした後、入れ直す）
  ctx.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds_per_problem);
  int usable = 0;
  for (const auto& p : seed_pool) {
    if (p.mate_in < 1 || p.mate_in >= target || (target - p.mate_in) % 2 != 0) continue;
    // 種の局面をそのまま作品として出さないよう、既知の局面として扱う
    const std::string sfen = detail::CompleteDefenderReserve(p.sfen, false);
    const std::string n = tsume::detail::NormalizeSfenHandText(sfen);
    seen.insert(n);
    seen.insert(MirrorSfen(n));
    AnswerSummary sum;
    if (!VerifyStage(sfen, p.mate_in, ctx, sum)) continue;
    file_stages.push_back(Stage{sfen, ToUsi(sum.answer), {"seed from file " + std::to_string(p.mate_in) + "ply"}});
    pool.Add(file_stages.back(), ctx.rng);
    ++usable;
  }
  // 種ファイルがあるときは、それを伸ばすことに時間を使う
  if (usable > 0) ctx.fresh_seed_percent = 20;
  if (!seed_pool.empty())
    sync_cout << "info string [tsume_compose] seeds from file: " << usable << '/' << seed_pool.size() << " usable"
              << sync_endl;

  int made = 0, budgets = 0;
  // 戻し手の種類ごとの統計（1問ごとに累計を出す）
  const auto print_kinds = [&ctx] {
    for (const auto& [k, v] : ctx.kind_stats)
      sync_cout << "info string [tsume_compose] kind " << k << ": tried=" << v[0] << " probed=" << v[1]
                << " verified=" << v[2] << " accepted=" << v[3] << sync_endl;
  };
  while (made < count && budgets < count * 2) {
    if (budgets > 0) print_kinds();
    ++budgets;
    ctx.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds_per_problem);
    int seeds = 0;
    TsumeGeneratedProblem prob;
    if (SearchPool(pool, ctx, prob, seeds)) {
      ++made;
      std::ostringstream line;
      for (const auto& m : prob.solution) line << ' ' << m;
      sync_cout << "info string [tsume_compose] found " << made << '/' << count << ' ' << target
                << "ply: " << prob.sfen << " answer" << line.str() << sync_endl;
      if (!output_file.empty()) SaveTsumeProblems({prob}, output_file);
      compose::RecordEnding(ctx, prob.sfen, prob.solution);
      // 同じプールから続けると、できた作品とほとんど同じ兄弟作品ばかりになるので空にする
      pool = StagePool{};
      for (const auto& st : file_stages) pool.Add(st, ctx.rng);
    } else {
      sync_cout << "info string [tsume_compose] no " << target << "ply work within " << seconds_per_problem
                << "s (" << seeds << " new seeds, pool " << pool.Summary() << ")" << sync_endl;
    }
  }
  print_kinds();
  sync_cout << "info string [tsume_compose] done " << made << '/' << count << " pool " << pool.Summary()
            << "confirmed=" << ctx.confirmed << " probed=" << ctx.probed << " verified=" << ctx.verified
            << " steps=" << ctx.accepted_steps << " finalRejects=" << ctx.final_rejects
            << " randomSeeds=" << ctx.random_seed_perfect << '/' << ctx.random_seed_mates << '/'
            << ctx.random_seed_tries << " overBudget=" << ctx.over_budget << " endingRejects=" << ctx.ending_rejects << sync_endl;
  return made;
}

/// 乱数配置から短い完全作（1〜max_ply 手）を集めて file に追記する。収束テンプレートの候補探し用。
/// 最終手が金打ちのもの・初形に成駒があるものは除く（テンプレートが金打ちと成駒に偏っているため）。
/// 作意（USI）の技巧を、df-pn で理由を確かめる解析まで含めて調べる
inline tsume::TechniqueSummary AnalyzeAnswer(const std::string& sfen, const std::vector<std::string>& answer,
                                             std::uint64_t ms) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  std::vector<Move> line;
  {
    Position walk;
    StateListPtr wl(new StateList(1));
    walk.set(sfen, &wl->back(), Threads.main());
    for (const auto& u : answer) {
      const Move m = USI::to_move(walk, u);
      if (m == MOVE_NONE) return {};
      line.push_back(m);
      wl->emplace_back();
      walk.do_move(m, wl->back());
    }
  }
  auto t = tsume::AnalyzeTechniques(pos, line);
  tsume::AnalyzeSemanticThemes(pos, line, MakeProbe(ms), t);
  return t;
}

inline void CollectSeeds(int count, int max_ply, const std::string& file, std::uint32_t seed, int seconds,
                         Theme theme = Theme::kAny) {
  QuietDfpnScope scope(32);
  Context ctx;
  ctx.target = max_ply + 2 + (max_ply % 2 == 0 ? 1 : 0);  // 種の手数が max_ply 以下の奇数になるように
  ctx.random_seeds_only = true;
  ctx.rng.seed(seed);
  ctx.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  std::ofstream out(file, std::ios::app);
  int got = 0;
  std::unordered_set<std::string> seen;
  while (got < count && !ctx.TimeUp()) {
    auto st = MakeSeed(ctx);
    if (!st) break;
    const std::string& last = st->answer.back();
    const std::string board = st->sfen.substr(0, st->sfen.find(' '));
    if (last.rfind("G*", 0) == 0 || board.find('+') != std::string::npos) continue;
    if (!seen.insert(tsume::detail::NormalizeSfenHandText(st->sfen)).second) continue;
    // 主題を指定したら、理由を確かめた主題を含む種だけを残す（狙いを核にして伸ばすため）
    if (theme != Theme::kAny) {
      const auto t = AnalyzeAnswer(st->sfen, st->answer, Context::NodeMs(static_cast<int>(st->answer.size()) + 2));
      if (!HasTheme(t, theme)) continue;
      std::ostringstream names;
      for (const auto& n : t.names) names << n << ',';
      sync_cout << "info string [tsume_seeds] theme " << names.str() << sync_endl;
    }
    out << "sfen " << st->sfen << " ; moves";
    for (const auto& m : st->answer) out << ' ' << m;
    out << " ; mate_in " << st->answer.size() << '\n';
    out.flush();
    ++got;
    sync_cout << "info string [tsume_seeds] " << got << '/' << count << ' ' << st->sfen << sync_endl;
  }
  sync_cout << "info string [tsume_seeds] done " << got << '/' << count << sync_endl;
}

/**
 * @brief 掲載作の初形に近い密度の乱数配置（攻方手番、玉方の持駒は省く）
 *
 * 詰パラ掲載作（7〜11手、162問）の初形は攻方の盤上の駒が平均 4.6 枚、玉方が 4.6 枚、攻方の持駒が 2 枚前後で、
 * 玉は 4〜6 段目に多い。逆算で伸ばすと駒が少なく玉が上辺に寄った形になりやすいので、
 * 初めから掲載作と同じくらいの駒を置いて、詰むものを解いてから評価で選ぶ。
 */
inline std::string DenseSfen(std::mt19937& rng) {
  static constexpr std::array<double, 9> kRank = {3, 9, 17, 28, 38, 20, 14, 7, 4};
  static constexpr std::array<double, 5> kEdge = {10, 15, 25, 25, 25};
  Diagram d;
  for (auto& row : d.board) row.fill("");
  const int kr = PickWeighted(kRank, rng);
  const int edge = PickWeighted(kEdge, rng);
  const int kf = (edge == 4 || rng() % 2) ? edge : 8 - edge;
  d.board[kr][kf] = "k";
  auto place = [&](const std::string& piece, int spread) {
    for (int t = 0; t < 40; ++t) {
      const int r = kr + static_cast<int>(rng() % (2 * spread + 1)) - spread;
      const int f = kf + static_cast<int>(rng() % (2 * spread + 1)) - spread;
      if (r < 0 || r > 8 || f < 0 || f > 8 || !d.board[r][f].empty() || DeadPiece(piece, r)) continue;
      if (piece == "P" || piece == "p") {
        bool nifu = false;
        for (int rr = 0; rr < 9; ++rr) nifu |= d.board[rr][f] == piece;
        if (nifu) continue;
      }
      d.board[r][f] = piece;
      return;
    }
  };
  static const std::array<const char*, 12> kDef = {"p", "g", "s", "n", "l", "+p", "b", "r", "+b", "+r", "+s", "+n"};
  static constexpr std::array<double, 12> kDefW = {4, 2, 2, 1.5, 1.5, 1, 0.8, 0.8, 0.3, 0.3, 0.2, 0.2};
  const int n_def = 3 + static_cast<int>(rng() % 4);  // 3〜6
  for (int i = 0; i < n_def; ++i) place(kDef[PickWeighted(kDefW, rng)], rng() % 3 == 0 ? 2 : 1);
  static const std::array<const char*, 11> kAtt = {"G", "S", "B", "R", "N", "L", "P", "+R", "+B", "+P", "+S"};
  static constexpr std::array<double, 11> kAttW = {1.5, 1.5, 1.5, 1.5, 1.2, 1, 1.2, 0.7, 0.7, 0.5, 0.2};
  const int n_att = 3 + static_cast<int>(rng() % 4);  // 3〜6
  for (int i = 0; i < n_att; ++i) place(kAtt[PickWeighted(kAttW, rng)], 2 + static_cast<int>(rng() % 3));
  static constexpr std::array<double, 8> kHandW = {0, 1, 0.8, 1, 1.5, 1.2, 1.5, 1.5};
  const int n_hand = 1 + static_cast<int>(rng() % 3);  // 1〜3
  for (int i = 0; i < n_hand; ++i) ++d.hand[PickWeighted(kHandW, rng)];
  return d.Sparse();
}

/// 局面に小さな変更を1つ加える（玉方の駒を足す・駒を除く・駒を1升動かす）。余詰や早詰を消す局所探索に使う
inline std::optional<Diagram> MutateDiagram(const Diagram& src, std::mt19937& rng) {
  Diagram d = src;
  int kr = -1, kf = -1;
  std::vector<std::pair<int, int>> pieces;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      if (d.board[r][f] == "k") {
        kr = r;
        kf = f;
      } else if (!d.board[r][f].empty()) {
        pieces.emplace_back(r, f);
      }
    }
  if (kr < 0) return std::nullopt;
  const int kind = static_cast<int>(rng() % 10);
  if (kind < 4) {  // 玉方の駒を玉の近くに足す
    static const std::array<const char*, 6> kDef = {"p", "g", "s", "n", "l", "+p"};
    static constexpr std::array<double, 6> kW = {4, 2, 2, 1.5, 1.5, 1};
    const std::string piece = kDef[PickWeighted(kW, rng)];
    const int r = kr + static_cast<int>(rng() % 5) - 2, f = kf + static_cast<int>(rng() % 5) - 2;
    if (r < 0 || r > 8 || f < 0 || f > 8 || !d.board[r][f].empty() || DeadPiece(piece, r)) return std::nullopt;
    d.board[r][f] = piece;
  } else if (kind < 7) {  // 駒を1枚除く（攻方の持駒も含む）
    if (pieces.empty() || rng() % 4 == 0) {
      std::vector<int> hs;
      for (int pt = PAWN; pt <= GOLD; ++pt)
        if (d.hand[pt] > 0) hs.push_back(pt);
      if (hs.empty()) return std::nullopt;
      --d.hand[hs[rng() % hs.size()]];
    } else {
      const auto [r, f] = pieces[rng() % pieces.size()];
      d.board[r][f].clear();
    }
  } else {  // 駒を隣の升へ動かす
    if (pieces.empty()) return std::nullopt;
    const auto [r, f] = pieces[rng() % pieces.size()];
    const int nr = r + static_cast<int>(rng() % 3) - 1, nf = f + static_cast<int>(rng() % 3) - 1;
    if (nr < 0 || nr > 8 || nf < 0 || nf > 8 || !d.board[nr][nf].empty()) return std::nullopt;
    if (DeadPiece(d.board[r][f], nr)) return std::nullopt;
    d.board[nr][nf] = d.board[r][f];
    d.board[r][f].clear();
  }
  if (!d.Plausible()) return std::nullopt;
  for (int f = 0; f < 9; ++f) {  // 二歩
    int bp = 0, wp = 0;
    for (int r = 0; r < 9; ++r) {
      bp += d.board[r][f] == "P";
      wp += d.board[r][f] == "p";
    }
    if (bp > 1 || wp > 1) return std::nullopt;
  }
  return d;
}

/**
 * @brief 密な乱数配置から min_ply〜max_ply 手の完全作を探し、審美評価を付けて file に保存する
 *
 * 1. DenseSfen で掲載作の初形くらいの駒を置き、max_ply 手以内に詰むか df-pn で調べる。
 * 2. 詰む手数が min_ply 以上なら完全作か調べる。完全作でなければ（余詰・駒余りなど）、
 *    MutateDiagram で少しずつ変えて完全作になるものを探す（局所探索、最大 repair 回）。
 * 3. 完全作は Finalize（不要駒の除去・審美ゲート）にかけ、通ったものを保存する。
 */
inline int DenseSearch(int count, const std::string& file, int seconds, std::uint32_t seed, int min_ply, int max_ply,
                       int repair) {
  QuietDfpnScope scope(32);
  Context ctx;
  ctx.target = max_ply;
  ctx.rng.seed(seed);
  ctx.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  std::unordered_set<std::string> seen, tried;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string n = tsume::detail::NormalizeSfenHandText(detail::CompleteDefenderReserve(p.sfen, false));
    seen.insert(n);
    seen.insert(MirrorSfen(n));
  }
  ctx.seen = &seen;
  std::uint64_t positions = 0, mates = 0, long_mates = 0, perfect = 0, repaired = 0, quick_nomate = 0, slow_probes = 0;
  std::map<int, std::uint64_t> len_hist;
  int made = 0;
  const std::uint64_t probe_ms = Context::NodeMs(max_ply);
  const auto valid = [](const std::string& sfen) {
    Position pos;
    StateListPtr sl(new StateList(1));
    pos.set(sfen, &sl->back(), Threads.main());
    return ValidateTsumePosition(pos).empty();
  };
  const auto stats = [&](const char* tag) {
    std::ostringstream h;
    for (const auto& [k, v] : len_hist) h << k << ':' << v << ' ';
    sync_cout << "info string [tsume_dense] " << tag << " made=" << made << '/' << count << " positions=" << positions
              << " mates=" << mates << " long=" << long_mates << " perfect=" << perfect << " repaired=" << repaired
              << " quickNomate=" << quick_nomate << " slowProbes=" << slow_probes << " len " << h.str() << sync_endl;
  };
  // 完全作なら Finalize にかける。完全作だったら true
  const auto try_final = [&](const std::string& sfen, int len, const std::string& label) {
    AnswerSummary sum;
    if (!VerifyStage(sfen, len, ctx, sum)) return false;
    if (!sum.hendou.empty() && !ctx.Chance(25)) return false;
    ++perfect;
    Stage st{sfen, ToUsi(sum.answer), {label}};
    TsumeGeneratedProblem prob;
    if (!Finalize(st, ctx, prob)) return true;
    ++made;
    std::ostringstream line;
    for (const auto& m : prob.solution) line << ' ' << m;
    sync_cout << "info string [tsume_dense] found " << made << '/' << count << ' ' << prob.mate_in
              << "ply: " << prob.sfen << " answer" << line.str() << sync_endl;
    if (!file.empty()) SaveTsumeProblems({prob}, file);
    return true;
  };
  auto last_report = std::chrono::steady_clock::now();
  while (made < count && !ctx.TimeUp()) {
    if (std::chrono::steady_clock::now() - last_report > std::chrono::seconds(60)) {
      last_report = std::chrono::steady_clock::now();
      stats("stats");
    }
    Diagram d = Diagram::Parse(DenseSfen(ctx.rng));
    if (!d.Plausible()) continue;
    std::string sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
    if (!valid(sfen)) continue;
    ++positions;
    // 短い時間で先に調べる。不詰と分かれば捨て、判定できなければ 30% だけ時間をかけ直す
    // （乱数配置のほとんどは詰まないので、全部に長い時間をかけると1分に十数局面しか調べられない）
    std::vector<Move> pv;
    int len = -1;
    {
      const bool saved = komori::g_futile_interposition;
      const int saved_len = komori::g_futile_probe_len;
      komori::g_futile_interposition = true;
      komori::g_futile_probe_len = max_ply;
      g_searchers[0].Clear();
      const auto q = RunDfpn(sfen, 100, max_ply);
      komori::g_futile_interposition = saved;
      komori::g_futile_probe_len = saved_len;
      if (q.state == komori::NodeState::kProven) {
        len = q.len;
        pv = q.moves;
      } else if (q.state == komori::NodeState::kDisproven) {
        ++quick_nomate;
        continue;
      } else {
        if (!ctx.Chance(30)) continue;
        ++slow_probes;
        len = ProbeMate(sfen, max_ply, probe_ms, &pv);
      }
    }
    if (len < 0) continue;
    ++mates;
    ++len_hist[len];
    if (len < min_ply) continue;
    ++long_mates;
    // 詰み手順で打たない持駒は玉方へ回す（駒余りの元なので）
    {
      std::array<int, 8> dropped{};
      for (std::size_t i = 0; i < pv.size(); i += 2)
        if (is_drop(pv[i])) ++dropped[move_dropped_piece(pv[i])];
      bool trimmed = false;
      for (int pt = static_cast<int>(PAWN); pt <= static_cast<int>(GOLD); ++pt)
        if (d.hand[pt] > dropped[pt]) {
          d.hand[pt] = dropped[pt];
          trimmed = true;
        }
      if (trimmed) {
        sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
        if (ProbeMate(sfen, max_ply, probe_ms) != len) continue;
      }
    }
    if (!tried.insert(tsume::detail::NormalizeSfenHandText(sfen)).second) continue;
    if (try_final(sfen, len, "dense " + std::to_string(len) + "ply")) continue;
    // 完全作でない。小さな変更で完全作にならないか探す（min_ply 手以上の詰みを保つものだけ辿る）
    Diagram cur = d;
    for (int k = 0; k < repair && !ctx.TimeUp(); ++k) {
      auto m = MutateDiagram(cur, ctx.rng);
      if (!m) continue;
      const std::string s2 = detail::CompleteDefenderReserve(m->Sparse(), false);
      if (!valid(s2)) continue;
      if (!tried.insert(tsume::detail::NormalizeSfenHandText(s2)).second) continue;
      const int l2 = ProbeMate(s2, max_ply, probe_ms);
      if (l2 < min_ply) continue;
      cur = *m;
      if (try_final(s2, l2, "dense " + std::to_string(len) + "ply repaired " + std::to_string(k + 1))) {
        ++repaired;
        break;
      }
    }
  }
  stats("done");
  return made;
}

/// 完全作を評価した結果
struct Evaluated {
  Stage st;
  double score{-1};    ///< 審美点（予想評価の百分位、変同・追い詰めの減点込み）
  bool pass{false};    ///< 審美ゲートを通ったか
  std::string json;
  std::string why;     ///< 通らなかった理由
  int sacrifices{0};
  std::string sig;     ///< 作意の形（EndingSig を全手数で。平行移動・左右反転で同じ）
  /// 改良の探索で比べる値。審美点のままだが、捨駒が掲載作の同じ手数の下位4分の1より少ない（平凡な手順）なら半分にする。
  /// 予想評価は掲載作どうしの差から学んだもので、掲載作はほぼ全て捨駒があるため捨駒の重みが小さく、
  /// 捨駒のない平凡な手順を見分けられない（236問: 7手は中央値2・0枚は5問、9〜11手は2枚未満が3問）
  double objective{-1};
};

/// 完全作 in の不要駒を除いてから評価する（Finalize と同じ評価。保存・重複の扱いはしない）。完全作でなければ nullopt
/// full=false なら飾り駒の2枚組と右寄せを省く（改良の探索中の速い評価）
inline std::optional<Evaluated> EvaluateStage(const Stage& in, Context& ctx, bool full = true) {
  Stage st = full ? ShiftRight(StripUnnecessary(in, ctx), ctx) : StripUnnecessary(in, ctx, false);
  const int ply = static_cast<int>(st.answer.size());
  AnswerSummary sum;
  if (!VerifyStage(st.sfen, ply, ctx, sum)) return std::nullopt;
  st.answer = ToUsi(sum.answer);
  const std::string normalized = tsume::detail::NormalizeSfenHandText(st.sfen);
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(st.sfen, &sl->back(), Threads.main());
  tsume::VerifyResult v;
  v.proof = tsume::Proof::kMate;
  v.mate_ply = ply;
  v.complete = true;
  v.unique = true;
  v.principal = sum.answer;
  v.nodes = sum.dfpn_calls;
  v.hendou_count = static_cast<int>(sum.hendou.size());
  tsume::VerifyOptions opts;
  opts.max_ply = ply;
  opts.max_nodes = 0;
  const auto probe = MakeProbe(Context::NodeMs(ply));
  auto record = tsume::MakeRecord(pos, normalized, opts, std::move(v), "", &probe);
  record.verifier = "dfpn";
  ApplySolveEffort(record, pos, MeasureEffort(st.sfen, kSolveEffortMs).nodes);
  std::ostringstream notes;
  notes << "tsume_improve: ";
  for (std::size_t i = 0; i < st.history.size(); ++i) notes << (i ? " | " : "") << st.history[i];
  record.notes = notes.str();
  Evaluated e;
  e.score = record.scores.aestheticScore;
  e.sacrifices = record.techniques.sacrifices;
  e.sig = EndingSig(st.sfen, st.answer, ply);
  const int few = ply <= 7 ? 1 : 2;
  e.objective = e.sacrifices < few ? e.score * 0.5 : e.score;
  e.pass = record.aesthetic_pass;
  for (const auto& r : record.aesthetic_reasons) e.why += r + "; ";
  e.json = tsume::ToJson(record, pos);
  e.st = std::move(st);
  return e;
}

/// 未検証の詰み手順 pv で予想評価（百分位）を安く見積もる。合駒が限定合かは調べない（非限定合の減点がないので甘め）
inline double QuickEstimate(const std::string& sfen, const std::vector<Move>& pv, int len) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  const auto t = tsume::AnalyzeTechniques(pos, pv);
  const double log_solve = std::log10(static_cast<double>(MeasureEffort(sfen, kSolveEffortMs).nodes) + 1.0);
  return tsume::PredictRating(pos, t, len, log_solve).percentile;
}

/// 改良用の変更。MutateDiagram（玉方の駒を足す・駒を除く・駒を動かす）に加えて、
/// 駒の種類を変える・攻方の駒を足す・攻方の持駒を足す
inline std::optional<Diagram> MutateForImprove(const Diagram& src, std::mt19937& rng) {
  // 1割: 盤全体を1升ずつ中央へずらす。盤端が壁の役をしていた形は余詰が出るので、続く変更（玉方の駒を足すなど）で
  // 壁を駒に置き換えることになる。掲載作で評価の高い作は中段で詰み（玉の最終位置が端から2升）、駒が多い
  if (rng() % 10 == 0) {
    int kr = -1, kf = -1;
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f)
        if (src.board[r][f] == "k") kr = r, kf = f;
    if (kr < 0) return std::nullopt;
    const int dr = kr < 4 ? 1 : kr > 4 ? -1 : 0, df = kf < 4 ? 1 : kf > 4 ? -1 : 0;
    if (dr == 0 && df == 0) return std::nullopt;
    const bool vert = dr != 0 && (df == 0 || rng() % 2);
    const int sr = vert ? dr : 0, sf = vert ? 0 : df;
    Diagram d = src;
    for (auto& row : d.board) row.fill("");
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f) {
        if (src.board[r][f].empty()) continue;
        const int nr = r + sr, nf = f + sf;
        if (nr < 0 || nr > 8 || nf < 0 || nf > 8 || DeadPiece(src.board[r][f], nr)) return std::nullopt;
        d.board[nr][nf] = src.board[r][f];
      }
    if (!d.Plausible()) return std::nullopt;
    return d;
  }
  // 1割: 玉を通る筋・段・斜めの2〜5升先に飛・角・香を置く。遠くからの王手は合駒（中合・限定合）を生み、
  // 掲載作で評価の高い作は玉以外の応手（合駒）が多い
  if (rng() % 10 == 0) {
    int kr = -1, kf = -1;
    for (int r = 0; r < 9; ++r)
      for (int f = 0; f < 9; ++f)
        if (src.board[r][f] == "k") kr = r, kf = f;
    if (kr < 0) return std::nullopt;
    static constexpr int kDir[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    const auto& dir = kDir[rng() % 8];
    const bool diag = dir[0] && dir[1];
    const int dist = 2 + static_cast<int>(rng() % 4);
    const int r = kr + dir[0] * dist, f = kf + dir[1] * dist;
    if (r < 0 || r > 8 || f < 0 || f > 8 || !src.board[r][f].empty()) return std::nullopt;
    std::string t = diag ? (rng() % 3 ? "B" : "+B") : (rng() % 3 ? "R" : "+R");
    if (!diag && dir[0] == 1 && dir[1] == 0 && rng() % 2) t = "L";  // 玉の下（攻方の香は上へ利く）
    Diagram d = src;
    d.board[r][f] = t;
    if (!d.Plausible()) return std::nullopt;
    return d;
  }
  const int kind = static_cast<int>(rng() % 10);
  if (kind < 5) return MutateDiagram(src, rng);
  Diagram d = src;
  int kr = -1, kf = -1;
  std::vector<std::pair<int, int>> pieces;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      if (d.board[r][f] == "k") {
        kr = r;
        kf = f;
      } else if (!d.board[r][f].empty()) {
        pieces.emplace_back(r, f);
      }
    }
  if (kr < 0) return std::nullopt;
  static const std::array<const char*, 12> kTypes = {"P", "L", "N", "S", "G", "B", "R", "+P", "+B", "+R", "+L", "+S"};
  static constexpr std::array<double, 12> kW = {3, 1.5, 1.5, 2, 2, 1.2, 1.2, 0.8, 0.6, 0.6, 0.2, 0.2};
  if (kind < 7) {  // 駒の種類を変える（持ち主はそのまま）
    if (pieces.empty()) return std::nullopt;
    const auto [r, f] = pieces[rng() % pieces.size()];
    const bool black = std::isupper(static_cast<unsigned char>(d.board[r][f].back()));
    std::string t = kTypes[PickWeighted(kW, rng)];
    if (!black)
      for (auto& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (t == d.board[r][f] || DeadPiece(t, r)) return std::nullopt;
    d.board[r][f] = t;
  } else if (kind < 9) {  // 攻方の駒を足す
    const std::string t = kTypes[PickWeighted(kW, rng)];
    const int spread = 2 + static_cast<int>(rng() % 3);
    const int r = kr + static_cast<int>(rng() % (2 * spread + 1)) - spread;
    const int f = kf + static_cast<int>(rng() % (2 * spread + 1)) - spread;
    if (r < 0 || r > 8 || f < 0 || f > 8 || !d.board[r][f].empty() || DeadPiece(t, r)) return std::nullopt;
    d.board[r][f] = t;
  } else {  // 攻方の持駒を足す
    static constexpr std::array<double, 8> kHandW = {0, 1, 0.8, 1, 1.5, 1.2, 1.5, 1.5};
    ++d.hand[PickWeighted(kHandW, rng)];
  }
  if (!d.Plausible()) return std::nullopt;
  for (int f = 0; f < 9; ++f) {  // 二歩
    int bp = 0, wp = 0;
    for (int r = 0; r < 9; ++r) {
      bp += d.board[r][f] == "P";
      wp += d.board[r][f] == "p";
    }
    if (bp > 1 || wp > 1) return std::nullopt;
  }
  return d;
}

/**
 * @brief 完全作を少しずつ変えて、予想評価（審美点）の高い完全作を探す（`user tsume_improve`）
 *
 * 乱数配置や逆算でできた作品は掲載作の下位数%の評価にとどまる。作ってから選ぶのではなく、
 * 評価そのものを目的にした局所探索をする。
 * 1. 種ファイルの完全作（min_ply〜max_ply 手）を評価して集団に入れる（上位 pop_size 局）。
 * 2. 集団から親を選び（上位ほど選ばれやすい）、MutateForImprove で 1〜3 回変える。
 * 3. min_ply〜max_ply 手で詰み、完全作で、審美ゲートを通るなら評価し、集団の最下位より良ければ入れ替える。
 *    評価が下がる子も、焼きなましの確率（温度は時間とともに下げる）で受け入れる。
 * 4. 審美点が save_score 以上になった作品を file に保存する。
 */
inline int ImproveSearch(const std::string& seed_file, const std::string& file, int seconds, std::uint32_t seed,
                         int min_ply, int max_ply, double save_score) {
  QuietDfpnScope scope(32);
  Context ctx;
  ctx.target = max_ply;
  ctx.rng.seed(seed);
  const auto start = std::chrono::steady_clock::now();
  ctx.deadline = start + std::chrono::seconds(seconds);
  std::unordered_set<std::string> seen, tried;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string n = tsume::detail::NormalizeSfenHandText(detail::CompleteDefenderReserve(p.sfen, false));
    seen.insert(n);
    seen.insert(MirrorSfen(n));
  }
  tsume::SkipMisdirection() = true;
  struct RestoreMisdirection {
    ~RestoreMisdirection() { tsume::SkipMisdirection() = false; }
  } restore_misdirection;
  constexpr std::size_t kPop = 12;
  std::vector<Evaluated> pop;
  // 集団には同じ局面（左右反転も含む）を1つしか入れない。別々の変更から不要駒の除去で同じ局面に戻ることが多く、
  // 入れたままにすると集団が1つの形の写しで埋まって伸びなくなった
  // 作意の形（駒種と玉から見た行き先の並び）が同じものも1つにする。駒を1枚足し替えただけの写しで集団が埋まった
  const auto same = [](const Evaluated& a, const Evaluated& b) {
    if (!a.sig.empty() && a.sig == b.sig) return true;
    const std::string na = tsume::detail::NormalizeSfenHandText(a.st.sfen);
    const std::string nb = tsume::detail::NormalizeSfenHandText(b.st.sfen);
    return na == nb || na == MirrorSfen(nb);
  };
  const auto insert = [&](Evaluated e) {
    for (auto& x : pop)
      if (same(x, e)) {
        if (e.objective > x.objective) x = std::move(e);
        std::sort(pop.begin(), pop.end(), [](const Evaluated& a, const Evaluated& b) { return a.objective > b.objective; });
        return;
      }
    pop.push_back(std::move(e));
    std::sort(pop.begin(), pop.end(), [](const Evaluated& a, const Evaluated& b) { return a.objective > b.objective; });
    if (pop.size() > kPop) pop.pop_back();
  };
  int saved = 0;
  const auto maybe_save = [&](const Evaluated& quick) {
    if (!quick.pass || quick.score < save_score) return;
    // 速い評価で保存点を超えたら、飾り駒の2枚組と右寄せまでして評価し直す（保存する記録には紛れも入れる）
    tsume::SkipMisdirection() = false;
    auto full = EvaluateStage(quick.st, ctx, true);
    tsume::SkipMisdirection() = true;
    if (!full || !full->pass || full->score < save_score) {
      sync_cout << "info string [tsume_improve] full evaluation dropped " << quick.score << " -> "
                << (full ? full->score : -1) << ' ' << quick.st.sfen << sync_endl;
      return;
    }
    const Evaluated& e = *full;
    const std::string n = tsume::detail::NormalizeSfenHandText(e.st.sfen);
    if (seen.count(n)) return;
    seen.insert(n);
    seen.insert(MirrorSfen(n));
    TsumeGeneratedProblem prob;
    prob.sfen = e.st.sfen;
    prob.mate_in = static_cast<int>(e.st.answer.size());
    prob.solution = e.st.answer;
    prob.record_json = e.json;
    if (!file.empty()) SaveTsumeProblems({prob}, file);
    ++saved;
    std::ostringstream line;
    for (const auto& m : prob.solution) line << ' ' << m;
    sync_cout << "info string [tsume_improve] saved " << saved << " score=" << e.score << ' ' << prob.mate_in
              << "ply: " << prob.sfen << " answer" << line.str() << sync_endl;
  };
  // 種
  for (const auto& p : LoadTsumeProblems(seed_file)) {
    if (ctx.TimeUp()) break;
    if (p.mate_in < min_ply || p.mate_in > max_ply) continue;
    const std::string sfen = detail::CompleteDefenderReserve(p.sfen, false);
    if (!tried.insert(tsume::detail::NormalizeSfenHandText(sfen)).second) continue;
    auto e = EvaluateStage(Stage{sfen, p.solution, {"seed"}}, ctx, false);
    if (!e) continue;
    sync_cout << "info string [tsume_improve] seed score=" << e->score << " pass=" << e->pass << ' ' << e->st.sfen
              << sync_endl;
    if (e->pass) insert(std::move(*e));
  }
  if (pop.empty()) {
    sync_cout << "info string [tsume_improve] done: no usable seed" << sync_endl;
    return 0;
  }
  std::uint64_t children = 0, mates = 0, sound = 0, passed = 0, improved = 0, filtered = 0;
  double sec_probe = 0, sec_est = 0, sec_verify = 0, sec_eval = 0;
  auto last_report = std::chrono::steady_clock::now();
  while (!ctx.TimeUp()) {
    if (std::chrono::steady_clock::now() - last_report > std::chrono::seconds(120)) {
      last_report = std::chrono::steady_clock::now();
      std::ostringstream s;
      for (const auto& e : pop) s << static_cast<int>(e.score) << ' ';
      sync_cout << "info string [tsume_improve] stats children=" << children << " mates=" << mates
                << " filtered=" << filtered << " sound=" << sound << " passed=" << passed << " improved=" << improved
                << " saved=" << saved << " sec probe/est/verify/eval=" << static_cast<int>(sec_probe) << '/'
                << static_cast<int>(sec_est) << '/' << static_cast<int>(sec_verify) << '/' << static_cast<int>(sec_eval)
                << " pop " << s.str() << sync_endl;
    }
    // 親: 上位ほど選ばれやすい（順位 i の重み 1/(i+2)）
    std::vector<double> w;
    for (std::size_t i = 0; i < pop.size(); ++i) w.push_back(1.0 / (static_cast<double>(i) + 2.0));
    const std::size_t pi = std::discrete_distribution<std::size_t>(w.begin(), w.end())(ctx.rng);
    const Evaluated& parent = pop[pi];
    Diagram d = Diagram::Parse(parent.st.sfen);
    const int steps = 1 + static_cast<int>(ctx.rng() % 4);
    bool ok = true;
    for (int k = 0; k < steps && ok; ++k) {
      auto m = MutateForImprove(d, ctx.rng);
      if (m) d = *m;
      else ok = false;
    }
    if (!ok) continue;
    const std::string sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
    {
      Position pos;
      StateListPtr sl(new StateList(1));
      pos.set(sfen, &sl->back(), Threads.main());
      if (!ValidateTsumePosition(pos).empty()) continue;
    }
    if (!tried.insert(tsume::detail::NormalizeSfenHandText(sfen)).second) continue;
    ++children;
    std::vector<Move> pv;
    auto t0 = std::chrono::steady_clock::now();
    const auto lap = [&](double& acc) {
      const auto now = std::chrono::steady_clock::now();
      acc += std::chrono::duration<double>(now - t0).count();
      t0 = now;
    };
    const int len = ProbeMate(sfen, max_ply, Context::NodeMs(max_ply), &pv);
    lap(sec_probe);
    if (len < min_ply) continue;
    ++mates;
    // 焼きなまし: 温度は 15 点から時間とともに 2 点まで下げる
    const double frac = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / seconds;
    const double temp = 15.0 * (1.0 - frac) + 2.0 * frac;
    const double worst = pop.size() < kPop ? -1e9 : pop.back().objective;
    // 安い見積り（未検証の詰み手順の技巧＋解く読みの量で予想評価）が親より温度以上低ければ、多くは完全性を調べずに捨てる。
    // 完全作の大半は親より低く、検証と評価（不要駒の除去・右寄せ）が1手あたりの時間のほとんどを占めていた
    {
      const double est = QuickEstimate(sfen, pv, len);
      lap(sec_est);
      if (est < std::max(worst, parent.objective - temp / 3) && !ctx.Chance(10)) {
        ++filtered;
        continue;
      }
    }
    AnswerSummary sum;
    const bool ok_verify = VerifyStage(sfen, len, ctx, sum, -1, true);
    lap(sec_verify);
    if (!ok_verify) continue;
    if (!sum.hendou.empty() && !ctx.Chance(25)) continue;
    ++sound;
    Stage st{sfen, ToUsi(sum.answer), parent.st.history};
    st.history.push_back("mutate from score " + std::to_string(static_cast<int>(parent.score)));
    auto e = EvaluateStage(st, ctx, false);
    lap(sec_eval);
    if (!e || !e->pass) continue;
    ++passed;
    const bool better = e->objective > worst;
    const bool anneal = !better && std::uniform_real_distribution<double>(0, 1)(ctx.rng) <
                                       std::exp((e->objective - parent.objective) / temp) * 0.3;
    if (!better && !anneal) continue;
    if (e->score > parent.score) ++improved;
    sync_cout << "info string [tsume_improve] child score " << parent.score << " -> " << e->score
              << " sacrifices=" << e->sacrifices << ' ' << e->st.answer.size() << "ply " << e->st.sfen << sync_endl;
    maybe_save(*e);
    if (better || std::any_of(pop.begin(), pop.end(), [&](const Evaluated& x) { return same(x, *e); })) {
      insert(std::move(*e));
    } else {
      pop.back() = std::move(*e);  // 焼きなましで受け入れた子は最下位と入れ替える
      std::sort(pop.begin(), pop.end(), [](const Evaluated& a, const Evaluated& b) { return a.objective > b.objective; });
    }
  }
  // 最後の集団を file.pop に書く（次の実行の種にできる形式）
  if (!file.empty()) {
    std::ofstream po(file + ".pop", std::ios::app);
    for (const auto& e : pop) {
      po << "sfen " << e.st.sfen << " ; moves";
      for (const auto& m : e.st.answer) po << ' ' << m;
      po << " ; mate_in " << e.st.answer.size() << " ; score " << e.score << "\n";
    }
  }
  std::ostringstream s;
  for (const auto& e : pop) s << e.score << ':' << e.st.sfen << " | ";
  sync_cout << "info string [tsume_improve] done children=" << children << " mates=" << mates << " sound=" << sound
            << " passed=" << passed << " improved=" << improved << " saved=" << saved << " pop " << s.str()
            << sync_endl;
  return saved;
}

/// 詰将棋として有効な局面か（玉の数・二歩・行き所のない駒など）
inline bool ValidTsumeSfen(const std::string& sfen) {
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  return ValidateTsumePosition(pos).empty();
}

/// 二歩がなければ true
inline bool NoNifu(const Diagram& d) {
  for (int f = 0; f < 9; ++f) {
    int bp = 0, wp = 0;
    for (int r = 0; r < 9; ++r) {
      bp += d.board[r][f] == "P";
      wp += d.board[r][f] == "p";
    }
    if (bp > 1 || wp > 1) return false;
  }
  return true;
}

/// 詰み手順 pv で動かず取られもしない駒のうち、除いても同じ手数で詰むものを除く（完全性は問わない。余詰を消している
/// 玉方の駒も除くが、それは後の余詰消し（RepairAlternatives）で必要な所に置き直す）
inline Diagram StripIdleLite(Diagram d, std::vector<Move>& pv, int len, int max_len) {
  for (bool changed = true; changed;) {
    changed = false;
    const std::string sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
    for (const auto& [r, f] : UntouchedCells(sfen, ToUsi(pv))) {
      Diagram red = d;
      red.board[r][f].clear();
      if (!red.Plausible()) continue;
      const std::string s2 = detail::CompleteDefenderReserve(red.Sparse(), false);
      if (!ValidTsumeSfen(s2)) continue;
      std::vector<Move> pv2;
      if (ProbeMate(s2, max_len, Context::NodeMs(max_len), &pv2) != len) continue;
      d = red;
      pv = pv2;
      changed = true;
      break;
    }
  }
  return d;
}

/**
 * @brief 余詰を玉方の駒で消す（作家が余詰を「駒で消す」のと同じ）
 *
 * sum の最初の余詰の手について、その手の直前の局面での行き先・その周り・飛び駒の経路の升（初形で空き、作意で使わない升）に
 * 玉方の駒を置いてみる。同じ手数で詰み、完全作になれば st を更新して true。完全作でなくても余詰の数が減れば
 * その形から続ける（最大 4 段）。verifies は完全性を調べた回数（budget まで）
 */
inline bool RepairAlternatives(Stage& st, int len, Context& ctx, AnswerSummary sum, int budget, int& verifies) {
  static const std::array<const char*, 8> kTypes = {"p", "l", "n", "s", "g", "+p", "b", "r"};
  static constexpr std::array<double, 8> kW = {3, 1.5, 1.5, 2.5, 2.5, 1, 0.6, 0.6};
  for (int depth = 0; depth < 4 && verifies < budget && !ctx.TimeUp(); ++depth) {
    if (sum.alternatives.empty()) return false;  // 余詰以外の理由（変同・駒余り・判定できない）は消せない
    const auto alt = sum.alternatives.front();
    Position pos;
    StateListPtr sl(new StateList(1));
    pos.set(st.sfen, &sl->back(), Threads.main());
    std::array<bool, SQ_NB> used{};
    for (const Move m : sum.answer) {
      used[to_sq(m)] = true;
      if (!is_drop(m)) used[from_sq(m)] = true;
    }
    for (int i = 0; i + 1 < alt.ply && i < static_cast<int>(sum.answer.size()); ++i) {
      sl->emplace_back();
      pos.do_move(sum.answer[i], sl->back());
    }
    const Square to = to_sq(alt.move);
    std::vector<Square> squares{to};
    const int tr = static_cast<int>(to) % 9, tf = 8 - static_cast<int>(to) / 9;
    for (int dr = -1; dr <= 1; ++dr)
      for (int df = -1; df <= 1; ++df) {
        const int r = tr + dr, f = tf + df;
        if ((dr || df) && r >= 0 && r < 9 && f >= 0 && f < 9) squares.push_back(ArraySquare(r, f));
      }
    if (!is_drop(alt.move)) {
      const Square fr = from_sq(alt.move);
      const int fr_r = static_cast<int>(fr) % 9, fr_f = 8 - static_cast<int>(fr) / 9;
      const int sr = (tr > fr_r) - (tr < fr_r), sf = (tf > fr_f) - (tf < fr_f);
      if (std::abs(tr - fr_r) == std::abs(tf - fr_f) || tr == fr_r || tf == fr_f)
        for (int r = fr_r + sr, f = fr_f + sf; r != tr || f != tf; r += sr, f += sf) squares.push_back(ArraySquare(r, f));
    }
    const Diagram base = Diagram::Parse(st.sfen);
    std::vector<std::pair<int, std::string>> cands;  // {升, 駒}
    for (const Square sq : squares) {
      const int r = static_cast<int>(sq) % 9, f = 8 - static_cast<int>(sq) / 9;
      if (used[sq] || !base.board[r][f].empty()) continue;
      for (int k = 0; k < 3; ++k) cands.emplace_back(static_cast<int>(sq), kTypes[PickWeighted(kW, ctx.rng)]);
    }
    std::shuffle(cands.begin(), cands.end(), ctx.rng);
    bool progressed = false;
    std::unordered_set<std::string> local;
    for (const auto& [sqi, piece] : cands) {
      if (verifies >= budget || ctx.TimeUp()) break;
      const int r = sqi % 9, f = 8 - sqi / 9;
      if (DeadPiece(piece, r)) continue;
      Diagram d = base;
      d.board[r][f] = piece;
      if (!d.Plausible() || !NoNifu(d)) continue;
      const std::string s2 = detail::CompleteDefenderReserve(d.Sparse(), false);
      if (!local.insert(s2).second || !ValidTsumeSfen(s2)) continue;
      if (ProbeMate(s2, len, Context::NodeMs(len)) != len) continue;
      AnswerSummary sum2;
      ++verifies;
      const bool ok = VerifyStage(s2, len, ctx, sum2);
      if (ok) {
        st.sfen = s2;
        st.answer = ToUsi(sum2.answer);
        st.history.push_back("repair: " + piece + " " + std::to_string(9 - f) + static_cast<char>('a' + r));
        return true;
      }
      if (sum2.valid && sum2.answer_ok && static_cast<int>(sum2.answer.size()) == len && !sum2.alternatives.empty() &&
          sum2.alternative_count < sum.alternative_count) {
        st.sfen = s2;
        st.answer = ToUsi(sum2.answer);
        st.history.push_back("repair (partial): " + piece + " " + std::to_string(9 - f) + static_cast<char>('a' + r));
        sum = std::move(sum2);
        progressed = true;
        break;
      }
    }
    if (!progressed) return false;
  }
  return false;
}

/**
 * @brief 中身の濃い詰みを先に探し、余詰は後から駒で消す（`user tsume_rich`）
 *
 * tsume_improve は完全作だけを辿るので、1手の変更のたびに完全性を調べて（数秒）ほとんどが余詰で落ちた。
 * ここでは完全性を問わず「詰む局面」を辿り、安い見積り（詰み手順の技巧＋解く読みの量で予想評価）を上げる。
 * 見積りが trigger 以上になった局面だけ完全性を調べ、余詰があれば RepairAlternatives で玉方の駒を置いて消す。
 * 作意に関わらない駒は辿るたびに除く（StripIdleLite。飾りの駒で駒数の特徴を水増ししないため）。
 */
inline int RichSearch(const std::string& seed_file, const std::string& file, int seconds, std::uint32_t seed,
                      int min_ply, int max_ply, double save_score, double trigger) {
  QuietDfpnScope scope(32);
  Context ctx;
  ctx.target = max_ply;
  ctx.rng.seed(seed);
  const auto start = std::chrono::steady_clock::now();
  ctx.deadline = start + std::chrono::seconds(seconds);
  tsume::SkipMisdirection() = true;
  struct RestoreMisdirection {
    ~RestoreMisdirection() { tsume::SkipMisdirection() = false; }
  } restore_misdirection;
  std::unordered_set<std::string> seen, tried, triggered;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string n = tsume::detail::NormalizeSfenHandText(detail::CompleteDefenderReserve(p.sfen, false));
    seen.insert(n);
    seen.insert(MirrorSfen(n));
  }
  struct Cand {
    Diagram d;
    std::string sfen;
    std::vector<Move> pv;
    int len{0};
    double est{0};
    std::string sig;
  };
  constexpr std::size_t kPop = 16;
  std::vector<Cand> pop;
  std::uint64_t children = 0, mates = 0, triggers = 0, sound = 0, repaired = 0, passed = 0;
  double sec_probe = 0, sec_strip = 0, sec_est = 0, sec_verify = 0, sec_eval = 0;
  int saved = 0;
  const auto consider = [&](const Diagram& d0) -> std::optional<Cand> {
    if (!d0.Plausible() || !NoNifu(d0)) return std::nullopt;
    std::string sfen = detail::CompleteDefenderReserve(d0.Sparse(), false);
    if (!ValidTsumeSfen(sfen)) return std::nullopt;
    if (!tried.insert(tsume::detail::NormalizeSfenHandText(sfen)).second) return std::nullopt;
    ++children;
    auto t0 = std::chrono::steady_clock::now();
    const auto lap = [&](double& acc) {
      const auto now = std::chrono::steady_clock::now();
      acc += std::chrono::duration<double>(now - t0).count();
      t0 = now;
    };
    Cand c;
    c.len = ProbeMate(sfen, max_ply, Context::NodeMs(max_ply), &c.pv);
    lap(sec_probe);
    if (c.len < min_ply) return std::nullopt;
    ++mates;
    c.d = StripIdleLite(d0, c.pv, c.len, max_ply);
    c.sfen = detail::CompleteDefenderReserve(c.d.Sparse(), false);
    lap(sec_strip);
    c.est = QuickEstimate(c.sfen, c.pv, c.len);
    c.sig = EndingSig(c.sfen, ToUsi(c.pv), c.len);
    lap(sec_est);
    return c;
  };
  const auto insert = [&](Cand c) {
    for (auto& x : pop)
      if (x.sig == c.sig) {
        if (c.est > x.est) x = std::move(c);
        std::sort(pop.begin(), pop.end(), [](const Cand& a, const Cand& b) { return a.est > b.est; });
        return;
      }
    pop.push_back(std::move(c));
    std::sort(pop.begin(), pop.end(), [](const Cand& a, const Cand& b) { return a.est > b.est; });
    if (pop.size() > kPop) pop.pop_back();
  };
  const auto save = [&](const Evaluated& quick) {
    if (!quick.pass || quick.score < save_score) return;
    tsume::SkipMisdirection() = false;
    auto full = EvaluateStage(quick.st, ctx, true);
    tsume::SkipMisdirection() = true;
    if (!full || !full->pass || full->score < save_score) {
      sync_cout << "info string [tsume_rich] full evaluation dropped " << quick.score << " -> "
                << (full ? full->score : -1) << ' ' << quick.st.sfen << sync_endl;
      return;
    }
    const Evaluated& e = *full;
    const std::string n = tsume::detail::NormalizeSfenHandText(e.st.sfen);
    if (seen.count(n)) return;
    seen.insert(n);
    seen.insert(MirrorSfen(n));
    TsumeGeneratedProblem prob;
    prob.sfen = e.st.sfen;
    prob.mate_in = static_cast<int>(e.st.answer.size());
    prob.solution = e.st.answer;
    prob.record_json = e.json;
    if (!file.empty()) SaveTsumeProblems({prob}, file);
    ++saved;
    std::ostringstream line;
    for (const auto& m : prob.solution) line << ' ' << m;
    sync_cout << "info string [tsume_rich] saved " << saved << " score=" << e.score << " sacrifices=" << e.sacrifices
              << ' ' << prob.mate_in << "ply: " << prob.sfen << " answer" << line.str() << sync_endl;
  };
  // 見積りの高い詰みの完全性を調べ、余詰を消して評価する
  const auto try_sound = [&](const Cand& c) {
    if (!triggered.insert(tsume::detail::NormalizeSfenHandText(c.sfen)).second) return;
    ++triggers;
    auto t0 = std::chrono::steady_clock::now();
    Stage st{c.sfen, ToUsi(c.pv), {"rich est " + std::to_string(static_cast<int>(c.est))}};
    AnswerSummary sum;
    int verifies = 1;
    bool ok = VerifyStage(c.sfen, c.len, ctx, sum);
    if (ok) {
      st.answer = ToUsi(sum.answer);
    } else {
      std::ostringstream why;
      why << "valid=" << sum.valid << " answerOk=" << sum.answer_ok << " answerLen=" << sum.answer.size()
          << " alts=" << sum.alternative_count << " unresolved=" << sum.unresolved_count
          << " hendou=" << sum.hendou.size() << " surplus=" << sum.surplus << " overBudget=" << sum.over_budget;
      for (const auto& a : sum.alternatives) why << ' ' << a.ply << ':' << a.kind;
      sync_cout << "info string [tsume_rich] unsound est=" << c.est << ' ' << c.len << "ply " << c.sfen << " | "
                << why.str() << sync_endl;
      if (sum.valid && sum.answer_ok && static_cast<int>(sum.answer.size()) == c.len) {
        ok = RepairAlternatives(st, c.len, ctx, sum, 30, verifies);
        if (ok) ++repaired;
        sync_cout << "info string [tsume_rich] repair " << (ok ? "ok" : "failed") << " verifies=" << verifies
                  << sync_endl;
      }
    }
    sec_verify += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!ok) return;
    ++sound;
    t0 = std::chrono::steady_clock::now();
    auto e = EvaluateStage(st, ctx, false);
    sec_eval += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!e) return;
    sync_cout << "info string [tsume_rich] sound est=" << c.est << " score=" << e->score << " pass=" << e->pass
              << " sacrifices=" << e->sacrifices << ' ' << e->st.answer.size() << "ply " << e->st.sfen << " | "
              << e->why << sync_endl;
    if (!e->pass) return;
    ++passed;
    save(*e);
  };
  for (const auto& p : LoadTsumeProblems(seed_file)) {
    if (ctx.TimeUp()) break;
    if (p.mate_in < min_ply || p.mate_in > max_ply) continue;
    if (auto c = consider(Diagram::Parse(detail::CompleteDefenderReserve(p.sfen, false)))) insert(std::move(*c));
  }
  while (pop.size() < kPop / 2 && !ctx.TimeUp())  // 種が足りなければ密な乱数配置から
    if (auto c = consider(Diagram::Parse(DenseSfen(ctx.rng)))) insert(std::move(*c));
  {
    std::ostringstream s;
    for (const auto& c : pop) s << static_cast<int>(c.est) << ' ';
    sync_cout << "info string [tsume_rich] start pop " << s.str() << sync_endl;
  }
  auto last_report = std::chrono::steady_clock::now();
  while (!ctx.TimeUp() && !pop.empty()) {
    if (std::chrono::steady_clock::now() - last_report > std::chrono::seconds(120)) {
      last_report = std::chrono::steady_clock::now();
      std::ostringstream s;
      for (const auto& c : pop) s << static_cast<int>(c.est) << ' ';
      sync_cout << "info string [tsume_rich] stats children=" << children << " mates=" << mates
                << " triggers=" << triggers << " sound=" << sound << " repaired=" << repaired << " passed=" << passed
                << " saved=" << saved << " sec probe/strip/est/verify/eval=" << static_cast<int>(sec_probe) << '/'
                << static_cast<int>(sec_strip) << '/' << static_cast<int>(sec_est) << '/'
                << static_cast<int>(sec_verify) << '/' << static_cast<int>(sec_eval) << " pop " << s.str()
                << sync_endl;
    }
    std::vector<double> w;
    for (std::size_t i = 0; i < pop.size(); ++i) w.push_back(1.0 / (static_cast<double>(i) + 2.0));
    const std::size_t pi = std::discrete_distribution<std::size_t>(w.begin(), w.end())(ctx.rng);
    const double parent_est = pop[pi].est;
    Diagram d = pop[pi].d;
    const int steps = 1 + static_cast<int>(ctx.rng() % 4);
    bool ok = true;
    for (int k = 0; k < steps && ok; ++k) {
      auto m = MutateForImprove(d, ctx.rng);
      if (m) d = *m;
      else ok = false;
    }
    if (!ok) continue;
    auto c = consider(d);
    if (!c) continue;
    if (c->est >= trigger) try_sound(*c);
    const double frac = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / seconds;
    const double temp = 12.0 * (1.0 - frac) + 2.0 * frac;
    const double worst = pop.size() < kPop ? -1e9 : pop.back().est;
    const bool better = c->est > worst;
    const bool anneal = !better && std::uniform_real_distribution<double>(0, 1)(ctx.rng) <
                                       std::exp((c->est - parent_est) / temp) * 0.3;
    if (better) {
      insert(std::move(*c));
    } else if (anneal) {
      pop.back() = std::move(*c);
      std::sort(pop.begin(), pop.end(), [](const Cand& a, const Cand& b) { return a.est > b.est; });
    }
  }
  if (!file.empty()) {
    std::ofstream po(file + ".pop", std::ios::app);
    for (const auto& c : pop) {
      po << "sfen " << c.sfen << " ; moves";
      for (const auto& m : ToUsi(c.pv)) po << ' ' << m;
      po << " ; mate_in " << c.len << " ; est " << c.est << "\n";
    }
  }
  sync_cout << "info string [tsume_rich] done children=" << children << " mates=" << mates << " triggers=" << triggers
            << " sound=" << sound << " repaired=" << repaired << " passed=" << passed << " saved=" << saved
            << sync_endl;
  return saved;
}

/// 局面の1手の変更を全て並べる（駒を足す・除く・種類を変える・隣へ動かす・持駒の増減・盤全体を1升ずらす）
inline std::vector<Diagram> AllNeighbors(const Diagram& src) {
  std::vector<Diagram> out;
  int kr = -1, kf = -1;
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f)
      if (src.board[r][f] == "k") kr = r, kf = f;
  if (kr < 0) return out;
  static const std::array<const char*, 10> kDef = {"p", "l", "n", "s", "g", "+p", "b", "r", "+b", "+r"};
  static const std::array<const char*, 10> kAtt = {"P", "L", "N", "S", "G", "+P", "B", "R", "+B", "+R"};
  const auto push = [&](Diagram d) {
    if (d.Plausible() && NoNifu(d)) out.push_back(std::move(d));
  };
  for (int r = 0; r < 9; ++r)
    for (int f = 0; f < 9; ++f) {
      const auto& c = src.board[r][f];
      const int dist = std::max(std::abs(r - kr), std::abs(f - kf));
      if (c.empty()) {
        if (dist <= 3)
          for (const char* t : kDef)
            if (!DeadPiece(t, r)) {
              Diagram d = src;
              d.board[r][f] = t;
              push(std::move(d));
            }
        if (dist <= 4)
          for (const char* t : kAtt)
            if (!DeadPiece(t, r)) {
              Diagram d = src;
              d.board[r][f] = t;
              push(std::move(d));
            }
        continue;
      }
      if (c == "k") continue;
      const bool black = std::isupper(static_cast<unsigned char>(c.back()));
      {  // 除く
        Diagram d = src;
        d.board[r][f].clear();
        push(std::move(d));
      }
      for (const char* t : black ? kAtt : kDef)  // 種類を変える
        if (c != t && !DeadPiece(t, r)) {
          Diagram d = src;
          d.board[r][f] = t;
          push(std::move(d));
        }
      for (int dr = -1; dr <= 1; ++dr)  // 隣へ動かす
        for (int df = -1; df <= 1; ++df) {
          const int nr = r + dr, nf = f + df;
          if ((!dr && !df) || nr < 0 || nr > 8 || nf < 0 || nf > 8 || !src.board[nr][nf].empty() ||
              DeadPiece(c, nr))
            continue;
          Diagram d = src;
          d.board[nr][nf] = c;
          d.board[r][f].clear();
          push(std::move(d));
        }
    }
  for (int pt = PAWN; pt <= GOLD; ++pt) {  // 攻方の持駒
    Diagram d = src;
    ++d.hand[pt];
    push(d);
    if (src.hand[pt] > 0) {
      Diagram e = src;
      --e.hand[pt];
      push(std::move(e));
    }
  }
  for (const auto [sr, sf] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {  // 盤全体をずらす
    Diagram d = src;
    for (auto& row : d.board) row.fill("");
    bool ok = true;
    for (int r = 0; r < 9 && ok; ++r)
      for (int f = 0; f < 9 && ok; ++f) {
        if (src.board[r][f].empty()) continue;
        const int nr = r + sr, nf = f + sf;
        if (nr < 0 || nr > 8 || nf < 0 || nf > 8 || DeadPiece(src.board[r][f], nr)) ok = false;
        else d.board[nr][nf] = src.board[r][f];
      }
    if (ok) push(std::move(d));
  }
  return out;
}

/**
 * @brief 完全作から1手の変更を全て試して一番良い完全作へ移る（タブー探索、`user tsume_climb`）
 *
 * 乱数の変更では良い近傍を引けず、59点の作から2時間で1度も上がらなかった。ここでは近傍を全て並べ、
 * 詰むものを安い見積りで並べて上から verify 局だけ完全性を調べ、完全作の中で一番良いものへ移る（良くならなくても移り、
 * 来た局面には戻らない）。審美点が save_score 以上の作品を保存する。
 */
inline int ClimbSearch(const std::string& seed_file, const std::string& file, int seconds, int min_ply, int max_ply,
                       double save_score, int verify) {
  QuietDfpnScope scope(32);
  Context ctx;
  ctx.target = max_ply;
  ctx.rng.seed(1);
  ctx.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  tsume::SkipMisdirection() = true;
  struct RestoreMisdirection {
    ~RestoreMisdirection() { tsume::SkipMisdirection() = false; }
  } restore_misdirection;
  std::unordered_set<std::string> seen, visited, tried;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string n = tsume::detail::NormalizeSfenHandText(detail::CompleteDefenderReserve(p.sfen, false));
    seen.insert(n);
    seen.insert(MirrorSfen(n));
  }
  int saved = 0;
  const auto save = [&](const Evaluated& quick) {
    if (!quick.pass || quick.score < save_score) return;
    tsume::SkipMisdirection() = false;
    auto full = EvaluateStage(quick.st, ctx, true);
    tsume::SkipMisdirection() = true;
    if (!full || !full->pass || full->score < save_score) {
      sync_cout << "info string [tsume_climb] full evaluation dropped " << quick.score << " -> "
                << (full ? full->score : -1) << ' ' << quick.st.sfen << sync_endl;
      return;
    }
    const Evaluated& e = *full;
    const std::string n = tsume::detail::NormalizeSfenHandText(e.st.sfen);
    if (seen.count(n)) return;
    seen.insert(n);
    seen.insert(MirrorSfen(n));
    TsumeGeneratedProblem prob;
    prob.sfen = e.st.sfen;
    prob.mate_in = static_cast<int>(e.st.answer.size());
    prob.solution = e.st.answer;
    prob.record_json = e.json;
    if (!file.empty()) SaveTsumeProblems({prob}, file);
    ++saved;
    std::ostringstream line;
    for (const auto& m : prob.solution) line << ' ' << m;
    sync_cout << "info string [tsume_climb] saved " << saved << " score=" << e.score << " sacrifices=" << e.sacrifices
              << ' ' << prob.mate_in << "ply: " << prob.sfen << " answer" << line.str() << sync_endl;
  };
  for (const auto& p : LoadTsumeProblems(seed_file)) {
    if (ctx.TimeUp()) break;
    if (p.mate_in < min_ply || p.mate_in > max_ply) continue;
    auto cur = EvaluateStage(Stage{detail::CompleteDefenderReserve(p.sfen, false), p.solution, {"climb seed"}}, ctx, false);
    if (!cur || !cur->pass) continue;
    double best_score = cur->score;
    sync_cout << "info string [tsume_climb] seed score=" << cur->score << ' ' << cur->st.sfen << sync_endl;
    for (int step = 0; step < 100 && !ctx.TimeUp(); ++step) {
      visited.insert(tsume::detail::NormalizeSfenHandText(cur->st.sfen));
      const auto t0 = std::chrono::steady_clock::now();
      struct Nb {
        std::string sfen;
        std::vector<Move> pv;
        int len;
        double est;
      };
      std::vector<Nb> nbs;
      int n_all = 0;
      for (const auto& d : AllNeighbors(Diagram::Parse(cur->st.sfen))) {
        if (ctx.TimeUp()) break;
        const std::string sfen = detail::CompleteDefenderReserve(d.Sparse(), false);
        const std::string key = tsume::detail::NormalizeSfenHandText(sfen);
        if (visited.count(key) || !tried.insert(key).second || !ValidTsumeSfen(sfen)) continue;
        ++n_all;
        Nb nb{sfen, {}, 0, 0};
        nb.len = ProbeMate(sfen, max_ply, Context::NodeMs(max_ply), &nb.pv);
        if (nb.len < min_ply) continue;
        nb.est = QuickEstimate(sfen, nb.pv, nb.len);
        nbs.push_back(std::move(nb));
      }
      std::sort(nbs.begin(), nbs.end(), [](const Nb& a, const Nb& b) { return a.est > b.est; });
      const double t_probe = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      std::optional<Evaluated> next;
      int n_verified = 0, n_sound = 0;
      for (const auto& nb : nbs) {
        if (n_verified >= verify || ctx.TimeUp()) break;
        ++n_verified;
        AnswerSummary sum;
        if (!VerifyStage(nb.sfen, nb.len, ctx, sum)) continue;
        if (!sum.hendou.empty()) continue;
        auto e = EvaluateStage(Stage{nb.sfen, ToUsi(sum.answer), cur->st.history}, ctx, false);
        if (!e || !e->pass) continue;
        ++n_sound;
        if (visited.count(tsume::detail::NormalizeSfenHandText(e->st.sfen))) continue;
        save(*e);
        if (!next || e->score > next->score) next = std::move(e);
      }
      const double t_all = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      sync_cout << "info string [tsume_climb] step " << step << " neighbors=" << n_all << " mates=" << nbs.size()
                << " verified=" << n_verified << " sound=" << n_sound << " cur=" << cur->score
                << " next=" << (next ? next->score : -1) << " best=" << best_score << " sec=" << static_cast<int>(t_probe)
                << '/' << static_cast<int>(t_all) << ' ' << (next ? next->st.sfen : std::string()) << sync_endl;
      if (!next) break;
      next->st.history.push_back("climb " + std::to_string(static_cast<int>(next->score)));
      cur = std::move(next);
      best_score = std::max(best_score, cur->score);
    }
  }
  sync_cout << "info string [tsume_climb] done saved=" << saved << sync_endl;
  return saved;
}

/// 作品の読みの量（Ishitobi・Cincotti・Iida 2013 の証明数・反証数にあたる量）。
/// solve: 初形を解く局面数。alt_*: 作意の攻方の各手について、ほかの王手それぞれを「詰まない」と示す局面数。
struct Effort {
  std::uint64_t solve{0};
  std::uint64_t alt_first_sum{0}, alt_first_max{0};  ///< 初手
  std::uint64_t alt_all_sum{0}, alt_all_max{0};      ///< 全ての攻方の手（最終手を除く）
  int alt_count{0}, alt_unknown{0};
  std::vector<std::uint64_t> per_move;  ///< 攻方の手ごとの合計
};

inline Effort MeasureWorkEffort(const std::string& sfen, const std::vector<Move>& line, std::uint64_t ms,
                                bool alts = true) {
  Effort e;
  e.solve = MeasureEffort(sfen, kSolveEffortMs).nodes;
  if (!alts) return e;
  Position pos;
  StateListPtr sl(new StateList(1));
  pos.set(sfen, &sl->back(), Threads.main());
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (i % 2 == 0 && i + 1 < line.size()) {
      std::uint64_t sum = 0;
      std::vector<Move> alts;
      for (const auto& ext : MoveList<LEGAL_ALL>(pos))
        if (ext.move != line[i] && pos.gives_check(ext.move)) alts.push_back(ext.move);
      for (Move a : alts) {
        StateInfo st;
        pos.do_move(a, st);
        const std::string child = pos.sfen();
        pos.undo_move(a);
        const auto r = MeasureEffort(child, ms);
        ++e.alt_count;
        if (r.state == komori::NodeState::kUnknown) ++e.alt_unknown;
        sum += r.nodes;
        e.alt_all_max = std::max(e.alt_all_max, r.nodes);
        if (i == 0) e.alt_first_max = std::max(e.alt_first_max, r.nodes);
      }
      if (i == 0) e.alt_first_sum = sum;
      e.alt_all_sum += sum;
      e.per_move.push_back(sum);
    }
    sl->emplace_back();
    pos.do_move(line[i], sl->back());
  }
  return e;
}

/// 作品ファイルの各作品の遊び駒を数えて出す（`user tsume_idle <ファイル> [ms]`）
inline void ReportIdle(const std::string& file, std::uint64_t ms) {
  QuietDfpnScope scope(32);
  int n = 0;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string sfen = detail::CompleteDefenderReserve(p.sfen, false);
    std::string which;
    const int idle = CountIdlePieces(sfen, p.solution, ms, &which);
    sync_cout << "info string [tsume_idle] " << ++n << ' ' << idle << ' ' << sfen << " | " << which << sync_endl;
  }
  sync_cout << "info string [tsume_idle] done " << n << sync_endl;
}

/// 既存の作品（SFEN と作意）を今の審美評価で採点し直す。完全性は調べない（作意をそのまま使う）。
/// 1問1行で「審美点・紛れと意外性・形の減点・初手の紛れ・3,5手目の紛れ・初手の意外性」を出す。
/// alts=false なら紛れ（作意以外の王手を読む量）を測らない（審美点には使わないので、点だけ見るときは速い）
inline void Rescore(const std::string& file, const std::string& out_file, std::uint64_t ms, bool alts = true) {
  QuietDfpnScope scope(32);
  std::ofstream out;
  if (!out_file.empty()) out.open(out_file, std::ios::app);
  const auto probe = MakeProbe(ms);
  int n = 0;
  for (const auto& p : LoadTsumeProblems(file)) {
    const std::string sfen = detail::CompleteDefenderReserve(p.sfen, false);
    Position pos;
    StateListPtr sl(new StateList(1));
    pos.set(sfen, &sl->back(), Threads.main());
    std::vector<Move> line;
    {
      Position walk;
      StateListPtr wl(new StateList(1));
      walk.set(sfen, &wl->back(), Threads.main());
      for (const auto& u : p.solution) {
        const Move m = USI::to_move(walk, u);
        if (m == MOVE_NONE) break;
        line.push_back(m);
        wl->emplace_back();
        walk.do_move(m, wl->back());
      }
    }
    if (line.size() != p.solution.size() || line.empty()) {
      sync_cout << "info string [tsume_rescore] skip (bad moves) " << sfen << sync_endl;
      continue;
    }
    tsume::VerifyResult v;
    v.proof = tsume::Proof::kMate;
    v.mate_ply = static_cast<int>(line.size());
    v.complete = true;
    v.unique = true;
    v.principal = line;
    tsume::VerifyOptions opts;
    opts.max_ply = v.mate_ply;
    const std::string normalized = tsume::detail::NormalizeSfenHandText(sfen);
    auto record = tsume::MakeRecord(pos, normalized, opts, std::move(v), "", &probe);
    const Effort eff = MeasureWorkEffort(sfen, line, ms, alts);
    record.techniques.idle_pieces = CountIdlePieces(sfen, p.solution, ms * 2);
    ApplySolveEffort(record, pos, eff.solve);
    const auto& t = record.techniques;
    const auto& sc = record.scores;
    ++n;
    std::ostringstream per;
    for (auto x : eff.per_move) per << x << ',';
    sync_cout << "info string [tsume_effort] " << n << ' ' << line.size() << "ply solve=" << eff.solve
              << " altFirstSum=" << eff.alt_first_sum << " altFirstMax=" << eff.alt_first_max
              << " altAllSum=" << eff.alt_all_sum << " altAllMax=" << eff.alt_all_max << " alts=" << eff.alt_count
              << " unknown=" << eff.alt_unknown << " perMove=" << per.str() << ' ' << sfen << sync_endl;
    sync_cout << "info string [tsume_rescore] " << n << ' ' << line.size() << "ply score=" << sc.aestheticScore
              << " misdirection=" << sc.misdirection_score << " form=" << sc.form_penalty
              << " nearFirst=" << t.near_miss_first << " nearOther=" << t.near_miss_other
              << " surpriseFirst=" << t.surprise_first << " surpriseOther=" << t.surprise_other
              << " recaptures=" << t.recaptures << " pass=" << (record.aesthetic_pass ? 1 : 0) << ' ' << sfen
              << sync_endl;
    if (out) out << tsume::ToJson(record, pos) << '\n';
  }
  sync_cout << "info string [tsume_rescore] done " << n << sync_endl;
}

}  // namespace compose
