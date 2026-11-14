/**
 * @file tsume_workbench.hpp
 * @brief Exhaustive tsume verification and machine-readable reporting.
 *
 * This is deliberately separate from KomoringHeights' df-pn solver.  df-pn is
 * the fast proof engine; this class enumerates the bounded AND/OR tree needed
 * for composition checks (shorter mates, alternative attacks, and every
 * longest defence).
 */
#ifndef KOMORI_TSUME_WORKBENCH_HPP_
#define KOMORI_TSUME_WORKBENCH_HPP_

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "move_picker.hpp"
#include "node.hpp"
#include "../../usi.h"

namespace komori::tsume {

enum class Proof { kMate, kNoMate, kUnknown, kRepetition };

struct Line {
  std::vector<Move> moves;
  int mate_ply{-1};
};

struct Branch {
  Move move{MOVE_NONE};
  Proof proof{Proof::kUnknown};
  int mate_ply{-1};
  std::vector<Move> principal;
};

struct VerifyOptions {
  int max_ply{31};
  std::uint64_t max_nodes{5'000'000};
  bool double_king{false};
  std::vector<std::string> intended_usi;
};

struct VerifyResult {
  Proof proof{Proof::kUnknown};
  int mate_ply{-1};
  std::uint64_t nodes{0};
  bool complete{false};
  bool unique{false};
  bool alternative_mate{false};
  bool shorter_mate{false};
  bool no_mate_branch{false};
  bool repetition{false};
  bool illegal_intended{false};
  bool intended_mismatch{false};
  bool symmetric_solutions_collapsed{false};
  bool piece_surplus{false};
  bool unnecessary_piece{false};
  bool futile_interposition{false};
  bool prohibited_move{false};
  int hendou_count{0};  // 変同数: 受け方に同手数の最善応手が複数あったノード数の合計
  bool line_alternative{false};  // 作意途中（最終手を除く攻方手番）に別の詰み手がある
  std::vector<std::pair<int, Branch>> line_alternatives;  // (手目 0-origin, 別の詰み手)
  std::vector<std::string> unnecessary_squares;
  std::vector<Move> principal;
  std::vector<Branch> attacks;
  std::vector<Line> longest_lines;
  std::vector<std::string> reasons;
};

struct AestheticScores {
  double legalityScore{0}, uniquenessScore{0}, lengthScore{0}, complexityScore{0};
  double sacrificeScore{0}, techniqueScore{0}, economyScore{0}, visualScore{0};
  double originalityScore{0}, aestheticScore{0}, totalScore{0};
  // Raw X-variable values (Hirose 1998) for regression dataset export
  double x5_spread{0};    // X5: 配置の広さ (bounding box, 0-100)
  int    x6_count{0};     // X6: 盤上駒数
  double x7_weighted{0};  // X7: 駒種重み付き平均 (0-100)
  double x8_ratio{0};     // X8: 駒種数/駒数比率 (0-100)
  double x10_difficulty{0}; // X10: 探索局面数（難解さ）(0-100)
  /// 形の減点（初形の成駒・大駒の多さ・攻方の駒取り・清算）。aestheticScore から引いた値
  double form_penalty{0};
  /// 紛れと意外性（AnalyzeMisdirection）。参考値（掲載作と生成作を見分けられなかったので点には使わない）
  double misdirection_score{0};
  /// 掲載作らしさ（PublicationScore。0〜100、50 が詰パラ掲載作の中央）と、その元の典型度
  double publication_score{0}, publication_typicality{0};
  /// 詰パラ解答者の予想平均点（A=3, B=2, C=1）と、同じ手数帯の掲載作の中での百分位（0〜100、50 が掲載作の中央）
  double rating_avg{0}, rating_percentile{0};
};

struct TechniqueSummary {
  int sacrifices{0}, major_sacrifices{0}, consecutive_sacrifices{0};
  int drops{0}, promotions{0}, non_promotions{0}, discovered_checks{0}, double_checks{0};
  int attacker_moves{0}, contact_checks{0}, defender_moves{0}, defender_king_moves{0};
  int non_king_defences{0};
  int captures_by_attacker{0};  // X3: 攻め方の駒取り数 (Hirose 1998, negative coefficient)
  bool first_move_capture{false};  ///< 初手が駒を取る手（初手の駒取りは特に嫌われる）
  int king_openness{0};         // X4: 詰み局面での玉の開放度 (Hirose 1998, positive) — computed at final position
  double piece_utilization{0};  // X9: 駒の使用率 (Hirose 1998, positive)
  int king_final_edge_dist{0};  // X12: 詰み局面での玉の辺からの距離 (Hirose 1998, positive)
  double chase_ratio{0};
  bool chasing_mate{false};
  // 合駒の解析（作意上の玉方の応手。作意に無駄合は現れないので、ここで数える合は全て有効な合）
  int interpositions{0};         ///< 合駒（打ち合・移動合）
  int middle_interpositions{0};  ///< 中合（玉と離れた升への合）
  // df-pn による「手の意味」の解析（AnalyzeSemanticThemes。semantic_checked が false なら未解析）
  bool semantic_checked{false};
  int limited_drops{0};           ///< 限定打（同じ筋の他の距離への打では詰まない飛び駒の打）
  int distant_drops{0};           ///< 遠打（限定打のうち、より近くに打てるのに離して打つもの）
  int limited_non_promotions{0};  ///< 限定不成（成ると詰まない不成）
  int probes{0};                  ///< 打診（取る・取らないで攻方の続きが変わる、取れる駒での王手）
  int limited_interpositions{0};  ///< 限定合（同じ升への他の駒の合では早く詰む打ち合）
  int unlimited_interpositions{0};      ///< 非限定合（他の駒の合でも同じ手数で詰む打ち合。減点）
  int unlimited_middle_interpositions{0};  ///< 非限定合のうち中合
  /// 遊び駒（作意で一度も動かず取られもしない盤上の駒のうち、除いても作意の手数以内に詰むもの。
  /// 余詰・早詰を消すためだけに置かれた駒。-1 は未解析）
  int idle_pieces{-1};
  int recaptures{0};              ///< 清算（玉方が取った升で攻方が取り返す手）
  // 紛れと意外性（AnalyzeMisdirection。misdirection_checked が false なら未解析）
  bool misdirection_checked{false};
  int near_miss_first{0};      ///< 初手の紛れ: 作意以外の王手で、玉方の正しい応手が1〜2通りしかないもの
  int near_miss_other{0};      ///< 3・5手目の紛れ
  double surprise_first{0};    ///< 初手の意外性: 作意より「自然」な王手の割合（0〜1）
  double surprise_other{0};    ///< 3手目以降の攻方の手の意外性の平均
  std::vector<std::string> names;
};

/// df-pn による詰みの判定（AnalyzeSemanticThemes 用）。
/// p から max_len 手以内に詰むなら手数を返し、first に初手、pv に詰み手順を入れる（別の Position で作った手なので、
/// 使うときは USI 表記で変換する）。詰まない・判定できないなら -1。
using MateProbe = std::function<int(Position& p, int max_len, Move* first, std::vector<Move>* pv)>;

struct WorkRecord {
  std::string id, canonical_id, parent_id, sfen, normalized_sfen;
  std::string title, author, notes, generated_at, parent_diff;
  std::string attacker_hand, defender_hand;
  std::string extension_reason;
  double parent_similarity{0};
  int parent_mate_ply{-1};
  bool double_king{false}, perfect{false};
  std::string verifier{"exhaustive"};  ///< 完全性の検証方法（exhaustive: 全幅探索 / dfpn: tsume_answer）
  VerifyOptions conditions;
  VerifyResult verification;
  AestheticScores scores;
  TechniqueSummary techniques;
  bool aesthetic_pass{false};
  std::vector<std::string> aesthetic_reasons;
};

namespace detail {

struct Eval {
  Proof proof{Proof::kUnknown};
  int len{-1};
  std::vector<Move> pv;
  std::vector<Line> longest;
  bool futile_interposition{false};
  int hendou_count{0};  // 変同数: ANDノードで同手数複数応手が存在した回数の累積
};

struct CacheKey {
  Key key{};
  int remain{};
  bool operator==(const CacheKey& rhs) const { return key == rhs.key && remain == rhs.remain; }
};
struct CacheHash {
  std::size_t operator()(const CacheKey& k) const {
    return static_cast<std::size_t>(k.key ^ (static_cast<Key>(k.remain) * 0x9e3779b97f4a7c15ULL));
  }
};

inline std::string EscapeJson(const std::string& s) {
  std::ostringstream out;
  for (unsigned char c : s) {
    switch (c) {
      case '\\': out << "\\\\"; break;
      case '"': out << "\\\""; break;
      case '\n': out << "\\n"; break;
      case '\r': out << "\\r"; break;
      case '\t': out << "\\t"; break;
      default:
        if (c < 0x20) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(c);
        else out << static_cast<char>(c);
    }
  }
  return out.str();
}

inline const char* ProofName(Proof p) {
  switch (p) {
    case Proof::kMate: return "mate";
    case Proof::kNoMate: return "nomate";
    case Proof::kRepetition: return "repetition";
    default: return "unverified";
  }
}

inline std::string UsiLine(const std::vector<Move>& line) {
  std::ostringstream out;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (i) out << ' ';
    out << USI::move(line[i]);
  }
  return out.str();
}

inline std::string HumanLine(Position& pos, const std::vector<Move>& line) {
  std::ostringstream out;
  std::vector<StateInfo> states(line.size());
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (i) out << ' ';
    const std::string usi = USI::move(line[i]);
    const Piece pc = pos.moved_piece_before(line[i]);
    // raw_type_of は玉を区別しないので、玉は type_of で判定する
    const PieceType pt = type_of(pc) == KING ? KING : raw_type_of(pc);
    const char* name = pt == PAWN ? "P" : pt == LANCE ? "L" : pt == KNIGHT ? "N" :
                       pt == SILVER ? "S" : pt == GOLD ? "G" : pt == BISHOP ? "B" :
                       pt == ROOK ? "R" : pt == KING ? "K" : "?";
    out << (i + 1) << ':' << name << ' ';
    if (is_drop(line[i])) out << "drop->" << usi.substr(2, 2);
    else out << usi.substr(0, 2) << "->" << usi.substr(2, 2)
             << (is_promote(line[i]) ? " promote" : "");
    pos.do_move(line[i], states[i]);
  }
  for (auto it = line.rbegin(); it != line.rend(); ++it) pos.undo_move(*it);
  return out.str();
}

inline std::string StableId(const std::string& value) {
  std::uint64_t h = 1469598103934665603ULL;
  for (unsigned char c : value) { h ^= c; h *= 1099511628211ULL; }
  std::ostringstream out; out << std::hex << std::setw(16) << std::setfill('0') << h;
  return out.str();
}

inline std::string HandSfen(Hand hand, bool lower) {
  const std::array<std::pair<PieceType,char>, 7> order{{{ROOK,'R'},{BISHOP,'B'},{GOLD,'G'},
      {SILVER,'S'},{KNIGHT,'N'},{LANCE,'L'},{PAWN,'P'}}};
  std::string out;
  for (auto [pt, c] : order) { const int n = hand_count(hand, pt); if (!n) continue;
    if (n > 1) out += std::to_string(n); out += lower ? static_cast<char>(std::tolower(c)) : c; }
  return out.empty() ? "-" : out;
}

inline std::string NormalizeSfenHandText(const std::string& sfen) {
  std::istringstream in(sfen);
  std::string board, turn, hand, move_no;
  if (!(in >> board >> turn >> hand >> move_no) || hand == "-") return sfen;
  const std::string order = "RBGSNLPrbgsnlp";
  std::array<int, 14> counts{};
  for (std::size_t i = 0; i < hand.size();) {
    int n = 0;
    while (i < hand.size() && std::isdigit(static_cast<unsigned char>(hand[i])))
      n = n * 10 + (hand[i++] - '0');
    if (i >= hand.size()) return sfen;
    const auto at = order.find(hand[i++]);
    if (at == std::string::npos) return sfen;
    counts[at] += n == 0 ? 1 : n;
  }
  std::string normalized;
  for (std::size_t i = 0; i < order.size(); ++i) {
    if (counts[i] == 0) continue;
    if (counts[i] > 1) normalized += std::to_string(counts[i]);
    normalized += order[i];
  }
  return board + " " + turn + " " + (normalized.empty() ? "-" : normalized) + " " + move_no;
}

inline bool IsMirrorSymmetric(const Position& pos) {
  for (int s = 0; s < SQ_NB; ++s) {
    const Square sq = static_cast<Square>(s);
    if (pos.piece_on(sq) != pos.piece_on(Mir(sq))) return false;
  }
  return true;
}

inline std::string MirrorUsi(std::string move) {
  auto mirror_file = [](char c) { return static_cast<char>('0' + (10 - (c - '0'))); };
  if (move.size() >= 4 && move[1] == '*') move[2] = mirror_file(move[2]);
  else if (move.size() >= 4) { move[0] = mirror_file(move[0]); move[2] = mirror_file(move[2]); }
  return move;
}

}  // namespace detail

class ExhaustiveVerifier {
 public:
  explicit ExhaustiveVerifier(VerifyOptions options) : options_{std::move(options)} {}

  VerifyResult Run(Position& pos) {
    result_ = {};
    table_.clear();
    Node root(pos, true);
    auto eval = Search(root, options_.max_ply);
    result_.proof = eval.proof;
    result_.mate_ply = eval.len;
    result_.principal = eval.pv;
    result_.longest_lines = eval.longest;
    result_.futile_interposition = eval.futile_interposition;
    result_.hendou_count = eval.hendou_count;
    result_.complete = eval.proof != Proof::kUnknown && !budget_hit_;

    // Root attacks are intentionally searched again only through cached values;
    // this records every attack, including refutations and alternatives.
    MovePicker picker(root);
    int shortest = std::numeric_limits<int>::max();
    int mating_attacks = 0;
    for (const auto& ext : picker) {
      const Move move = ext.move;
      detail::Eval child;
      if (root.IsRepetitionAfter(move)) child.proof = Proof::kRepetition;
      else { root.DoMove(move); child = Search(root, options_.max_ply - 1); root.UndoMove(); }
      Branch b{move, child.proof, child.len < 0 ? -1 : child.len + 1, {move}};
      b.principal.insert(b.principal.end(), child.pv.begin(), child.pv.end());
      result_.attacks.push_back(std::move(b));
      if (child.proof == Proof::kUnknown) result_.complete = false;
      if (child.proof == Proof::kMate) {
        shortest = std::min(shortest, child.len + 1);
      }
      if (child.proof == Proof::kRepetition) result_.repetition = true;
      result_.futile_interposition |= child.futile_interposition;
      if (child.proof == Proof::kNoMate) result_.no_mate_branch = true;
    }
    std::unordered_set<std::string> solution_classes;
    const bool mirror_symmetric = detail::IsMirrorSymmetric(pos);
    for (const auto& b : result_.attacks) if (b.proof == Proof::kMate && b.mate_ply == result_.mate_ply) {
      std::string move = USI::move(b.move);
      if (mirror_symmetric) move = std::min(move, detail::MirrorUsi(move));
      solution_classes.insert(std::move(move));
    }
    mating_attacks = static_cast<int>(solution_classes.size());
    result_.symmetric_solutions_collapsed = mirror_symmetric &&
        solution_classes.size() < static_cast<std::size_t>(std::count_if(result_.attacks.begin(), result_.attacks.end(),
            [&](const Branch& b) { return b.proof == Proof::kMate && b.mate_ply == result_.mate_ply; }));
    result_.alternative_mate = mating_attacks > 1;
    result_.shorter_mate = result_.mate_ply >= 0 && shortest < result_.mate_ply;
    result_.unique = result_.complete && result_.proof == Proof::kMate && mating_attacks == 1;
    if (result_.proof == Proof::kMate) CheckLineAlternatives(root);
    ValidateIntended(pos);
    if (!options_.intended_usi.empty() && result_.mate_ply >= 0 &&
        result_.mate_ply < static_cast<int>(options_.intended_usi.size())) result_.shorter_mate = true;
    AddReasons();
    return result_;
  }

 private:
  detail::Eval Search(Node& node, int remain) {
    ++result_.nodes;
    if (result_.nodes > options_.max_nodes) { budget_hit_ = true; return {}; }
    if (remain < 0) return {};

    const detail::CacheKey ck{node.GetKey(), remain};
    if (auto it = table_.find(ck); it != table_.end()) return it->second;

    MovePicker picker(node);
    if (!node.IsOrNode() && picker.empty()) {
      detail::Eval terminal{Proof::kMate, 0, {}, {Line{{}, 0}}, false};
      table_[ck] = terminal;
      return terminal;
    }
    if (node.IsOrNode() && picker.empty()) {
      detail::Eval fail{Proof::kNoMate, -1, {}, {}, false};
      table_[ck] = fail;
      return fail;
    }
    // A live node at the horizon is a disproof for the bounded "mate within
    // max_ply" question. This is exact for early-mate/alternative checks at
    // that bound; callers must raise max_ply to make a stronger claim.
    if (remain == 0) return {Proof::kNoMate, -1, {}, {}, false};

    detail::Eval best;
    bool saw_unknown = false;
    bool saw_repetition = false;
    if (node.IsOrNode()) {
      int min_len = std::numeric_limits<int>::max();
      for (const auto& ext : picker) {
        const Move m = ext.move;
        detail::Eval child;
        if (node.IsRepetitionAfter(m)) child.proof = Proof::kRepetition;
        else { node.DoMove(m); child = Search(node, remain - 1); node.UndoMove(); }
        if (child.proof == Proof::kMate && child.len + 1 < min_len) {
          min_len = child.len + 1;
          best = child;
          best.len = min_len;
          best.pv.insert(best.pv.begin(), m);
          best.longest.clear();
          for (auto line : child.longest) { line.moves.insert(line.moves.begin(), m); line.mate_ply++; best.longest.push_back(std::move(line)); }
        } else if (child.proof == Proof::kUnknown) saw_unknown = true;
        else if (child.proof == Proof::kRepetition) saw_repetition = true;
      }
      if (min_len != std::numeric_limits<int>::max()) best.proof = Proof::kMate;
      else if (saw_unknown) best.proof = Proof::kUnknown;
      else if (saw_repetition) best.proof = Proof::kRepetition;
      else best.proof = Proof::kNoMate;
    } else {
      int max_len = -1;
      int moves_at_max = 0;     // max_lenを達成する有効応手数（変同カウント用）
      int max_child_hendou = 0; // max_len達成子ノードの変同数の最大値
      bool refuted = false;
      int effective_replies = 0;
      std::vector<Line> longest;
      for (const auto& ext : picker) {
        const Move m = ext.move;
        detail::Eval child;
        if (node.IsRepetitionAfter(m)) child.proof = Proof::kRepetition;
        else { node.DoMove(m); child = Search(node, remain - 1); node.UndoMove(); }
        // A non-king interposition which is immediately captured for mate has
        // no effect other than adding two plies. Under tsume rules it is a
        // futile interposition and is excluded from the defender's replies.
        // Only a drop between the king and a ranged checker is an interposition;
        // captures of the checker and moved interpositions are real defences.
        const bool futile = is_drop(m) && IsInterposition(node.Pos(), to_sq(m)) &&
                            child.proof == Proof::kMate && child.len == 1 &&
                            !child.pv.empty() && !is_drop(child.pv.front()) &&
                            to_sq(child.pv.front()) == to_sq(m);
        if (futile) { best.futile_interposition = true; continue; }
        ++effective_replies;
        best.futile_interposition |= child.futile_interposition;
        if (child.proof == Proof::kNoMate || child.proof == Proof::kRepetition) {
          refuted = true;
          saw_repetition |= child.proof == Proof::kRepetition;
          if (best.pv.empty()) { best.pv = {m}; best.pv.insert(best.pv.end(), child.pv.begin(), child.pv.end()); }
        } else if (child.proof == Proof::kUnknown) {
          saw_unknown = true;
        } else {
          const int len = child.len + 1;
          if (len > max_len) {
            max_len = len; moves_at_max = 1; max_child_hendou = child.hendou_count;
            longest.clear(); best.pv = {m}; best.pv.insert(best.pv.end(), child.pv.begin(), child.pv.end());
          } else if (len == max_len) {
            ++moves_at_max;
            max_child_hendou = std::max(max_child_hendou, child.hendou_count);
          }
          if (len == max_len) for (auto line : child.longest) { line.moves.insert(line.moves.begin(), m); line.mate_ply++; longest.push_back(std::move(line)); }
        }
      }
      if (effective_replies == 0) {
        best.proof = Proof::kMate; best.len = 0; best.pv.clear();
        best.longest = {Line{{}, 0}};
        if (best.proof == Proof::kMate) table_[ck] = best;
        return best;
      }
      if (refuted) best.proof = saw_repetition ? Proof::kRepetition : Proof::kNoMate;
      else if (saw_unknown) best.proof = Proof::kUnknown;
      else {
        best.proof = Proof::kMate; best.len = max_len; best.longest = std::move(longest);
        // 変同数: このノードでの変同(moves_at_max-1) + 子ノードの変同
        best.hendou_count = std::max(0, moves_at_max - 1) + max_child_hendou;
      }
    }
    // Unknown and repetition are path-sensitive and must not be cached.
    if (best.proof == Proof::kMate || best.proof == Proof::kNoMate) table_[ck] = best;
    return best;
  }

  static bool IsInterposition(const Position& pos, Square to) {
    const Square ksq = pos.king_square(pos.side_to_move());
    Bitboard checkers = pos.checkers();
    while (checkers) {
      if (between_bb(ksq, checkers.pop()).test(to)) return true;
    }
    return false;
  }

  // 作意（principal）上の攻方手番で、最終手以外に別の詰み手があれば余詰として記録する。
  // OR ノードは全王手を探索済みなので、ここでの Search はほぼ置換表の参照で済む。
  void CheckLineAlternatives(Node& root) {
    const auto& line = result_.principal;
    std::size_t made = 0;
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
      if (i % 2 == 0 && i > 0) {
        const int remain = options_.max_ply - static_cast<int>(i);
        MovePicker picker(root);
        for (const auto& ext : picker) {
          const Move m = ext.move;
          if (m == line[i] || root.IsRepetitionAfter(m)) continue;
          root.DoMove(m);
          const auto child = Search(root, remain - 1);
          root.UndoMove();
          if (child.proof == Proof::kUnknown) result_.complete = false;
          if (child.proof != Proof::kMate) continue;
          Branch b{m, child.proof, child.len + 1, {m}};
          b.principal.insert(b.principal.end(), child.pv.begin(), child.pv.end());
          result_.line_alternatives.emplace_back(static_cast<int>(i), std::move(b));
          result_.line_alternative = true;
        }
      }
      root.DoMove(line[i]);
      ++made;
    }
    while (made-- > 0) root.UndoMove();
  }

  void ValidateIntended(Position& pos) {
    if (options_.intended_usi.empty()) return;
    std::vector<StateInfo> states(options_.intended_usi.size());
    std::vector<Move> made;
    std::vector<std::string> parsed;
    for (std::size_t i = 0; i < options_.intended_usi.size(); ++i) {
      Move m = USI::to_move(pos, options_.intended_usi[i]);
      if (m == MOVE_NONE || !pos.legal(m) || (i % 2 == 0 && !pos.gives_check(m))) {
        result_.illegal_intended = true;
        result_.prohibited_move = true;
        for (auto it = made.rbegin(); it != made.rend(); ++it) pos.undo_move(*it);
        return;
      }
      parsed.push_back(USI::move(m));
      pos.do_move(m, states[i]);
      made.push_back(m);
    }
    for (auto it = made.rbegin(); it != made.rend(); ++it) pos.undo_move(*it);
    std::vector<std::string> actual;
    for (Move m : result_.principal) actual.push_back(USI::move(m));
    result_.intended_mismatch = parsed != actual;
  }

  void AddReasons() {
    if (budget_hit_) result_.reasons.push_back("node limit reached; completeness checks are unverified");
    else if (!result_.complete) result_.reasons.push_back("the ply limit leaves at least one alternative attack unverified");
    if (result_.proof == Proof::kMate) result_.reasons.push_back("all replies on the principal AND branches are mated");
    if (result_.proof == Proof::kNoMate) result_.reasons.push_back("no forced mate exists within the requested ply bound");
    if (result_.alternative_mate) result_.reasons.push_back("multiple root checking moves force mate (alternative solution)");
    if (result_.line_alternative) result_.reasons.push_back("another checking move mates in the middle of the main line (alternative solution)");
    if (result_.symmetric_solutions_collapsed) result_.reasons.push_back("mirror-equivalent root moves were treated as one solution");
    if (result_.repetition) result_.reasons.push_back("a checking sequence repeats and is a failure for the attacker");
    if (result_.illegal_intended) result_.reasons.push_back("the supplied intended line contains an illegal or non-checking attack");
    if (result_.intended_mismatch) result_.reasons.push_back("the supplied intended line differs from the shortest/longest principal line");
  }

  VerifyOptions options_;
  VerifyResult result_;
  bool budget_hit_{false};
  std::unordered_map<detail::CacheKey, detail::Eval, detail::CacheHash> table_;
};

inline TechniqueSummary AnalyzeTechniques(Position& pos, const std::vector<Move>& line) {
  TechniqueSummary t;
  std::vector<StateInfo> states(line.size());
  uint8_t used_types_mask = 0;  // X9: bit i = piece type (i+1) used by attacker
  const Color attacker_color = pos.side_to_move();  // X2: 不成判定用
  bool previous_sacrifice = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const Move m = line[i];
    const Piece moved = pos.moved_piece_before(m);
    if (i % 2 == 0) {
      ++t.attacker_moves;
      if (is_drop(m)) ++t.drops;
      if (is_promote(m)) ++t.promotions;
      // X3: 攻め方の駒取り (非drop移動で行先に駒がある)
      if (!is_drop(m) && pos.piece_on(to_sq(m)) != NO_PIECE && i > 0 && !is_drop(line[i - 1]) &&
          to_sq(line[i - 1]) == to_sq(m))
        ++t.recaptures;
      if (!is_drop(m) && pos.piece_on(to_sq(m)) != NO_PIECE) {
        ++t.captures_by_attacker;
        if (i == 0) t.first_move_capture = true;
      }
      // X2: 不成 — 成れる駒が成り区域に入るのに成らない
      if (!is_drop(m) && !is_promote(m)) {
        const PieceType rpt = raw_type_of(moved);
        // 成っていない PAWN..ROOK だけが成れる（金・玉・成駒は除く）
        const bool can_promo = rpt >= PAWN && rpt <= ROOK && type_of(moved) == rpt;
        if (can_promo) {
          const int to_r  = static_cast<int>(rank_of(to_sq(m)));
          const int from_r = static_cast<int>(rank_of(from_sq(m)));
          const bool in_zone = (attacker_color == BLACK) ?
              (to_r <= 2 || from_r <= 2) : (to_r >= 6 || from_r >= 6);
          if (in_zone) ++t.non_promotions;
        }
      }
      // X9: 使用駒種を記録
      const int pt_idx = static_cast<int>(raw_type_of(moved));
      if (pt_idx >= 1 && pt_idx <= 7) used_types_mask |= static_cast<uint8_t>(1u << (pt_idx - 1));
    } else {
      ++t.defender_moves;
      // KING is encoded outside raw_type_of()'s three-bit unpromoted mask.
      if (type_of(moved) == KING) ++t.defender_king_moves;
      else ++t.non_king_defences;
      // 合駒: 1枚の飛び駒による王手に、玉と王手駒の間へ駒を入れる手（打ち合・移動合）
      Bitboard checkers = pos.checkers();
      if (type_of(moved) != KING && checkers.pop_count() == 1) {
        const Square ksq = pos.king_square(pos.side_to_move());
        const Square to = to_sq(m);
        if (between_bb(ksq, checkers.pop()).test(to)) {
          ++t.interpositions;
          const int fd = std::abs(static_cast<int>(file_of(to)) - static_cast<int>(file_of(ksq)));
          const int rd = std::abs(static_cast<int>(rank_of(to)) - static_cast<int>(rank_of(ksq)));
          if (std::max(fd, rd) >= 2) ++t.middle_interpositions;
        }
      }
    }
    bool sacrifice = false;
    if (i % 2 == 0 && i + 1 < line.size()) {
      // The following defence captures the checking piece on its arrival square.
      sacrifice = !is_drop(line[i + 1]) && from_sq(line[i + 1]) != to_sq(m) &&
                  to_sq(line[i + 1]) == to_sq(m);
      // 取られた升で攻方がすぐ取り返すのは清算（駒の交換）で、捨駒ではない
      if (sacrifice && i + 2 < line.size() && !is_drop(line[i + 2]) && to_sq(line[i + 2]) == to_sq(m))
        sacrifice = false;
      // 同じか高い駒を取ってから取られるのは駒の交換（取り捨てでも損をしていない）で、捨駒ではない
      if (sacrifice && !is_drop(m)) {
        static constexpr int kValue[] = {0, 1, 3, 3, 5, 8, 10, 6};  // NO_PIECE_TYPE,P,L,N,S,B,R,G
        const Piece captured = pos.piece_on(to_sq(m));
        if (captured != NO_PIECE && kValue[raw_type_of(captured)] >= kValue[raw_type_of(moved)]) sacrifice = false;
      }
      if (sacrifice) {
        ++t.sacrifices;
        const PieceType pt = raw_type_of(moved);
        if (pt == ROOK || pt == BISHOP) ++t.major_sacrifices;
        if (previous_sacrifice) ++t.consecutive_sacrifices;
      }
    }
    previous_sacrifice = sacrifice;
    pos.do_move(m, states[i]);
    if (i % 2 == 0) {
      const Square king = pos.king_square(pos.side_to_move());
      const Square arrival = to_sq(m);
      const int file_distance = std::abs(static_cast<int>(file_of(arrival)) - static_cast<int>(file_of(king)));
      const int rank_distance = std::abs(static_cast<int>(rank_of(arrival)) - static_cast<int>(rank_of(king)));
      if (std::max(file_distance, rank_distance) <= 1) ++t.contact_checks;
      if (pos.checkers().pop_count() > 1) ++t.double_checks;
      else if (!pos.checkers().test(arrival)) ++t.discovered_checks;
    }
  }
  // ループ後: posは詰み局面 — X4・X12・X9を論文通り詰み局面で計算
  if (!line.empty()) {
    // 詰み局面では pos.side_to_move() == 受け方（詰まれた側）
    const Color mated = pos.side_to_move();
    const Square ksq = pos.king_square(mated);
    const int kf = static_cast<int>(file_of(ksq));
    const int kr = static_cast<int>(rank_of(ksq));
    // X4: 詰み局面での王の開放度 (論文: 詰み局面で計算)
    for (int df = -1; df <= 1; ++df) {
      for (int dr = -1; dr <= 1; ++dr) {
        if (df == 0 && dr == 0) continue;
        const int nf = kf + df, nr = kr + dr;
        if (nf < 0 || nf > 8 || nr < 0 || nr > 8) continue;
        const Square adj = static_cast<Square>(nf * 9 + nr);
        const Piece p = pos.piece_on(adj);
        if (p == NO_PIECE || color_of(p) != mated) ++t.king_openness;
      }
    }
    // X12: 詰み局面での玉の辺からの距離 (中央ほど高得点)
    t.king_final_edge_dist = std::min({kf, 8 - kf, kr, 8 - kr});
  }
  // X9: 駒の使用率 = 使用した駒種数 / 7種
  t.piece_utilization = static_cast<double>(__builtin_popcount(used_types_mask)) / 7.0;

  for (auto it = line.rbegin(); it != line.rend(); ++it) pos.undo_move(*it);
  if (t.sacrifices) t.names.push_back("sacrifice");
  if (t.major_sacrifices) t.names.push_back("major-piece sacrifice");
  if (t.consecutive_sacrifices) t.names.push_back("consecutive sacrifices");
  if (t.discovered_checks) t.names.push_back("discovered check");
  if (t.double_checks) t.names.push_back("double check");
  if (t.non_king_defences) t.names.push_back("non-king defence");
  if (t.interpositions) t.names.push_back("interposition");
  if (t.middle_interpositions) t.names.push_back("middle interposition");
  const double king_escape_ratio = t.defender_moves ?
      static_cast<double>(t.defender_king_moves) / t.defender_moves : 0.0;
  const double contact_ratio = t.attacker_moves ?
      static_cast<double>(t.contact_checks) / t.attacker_moves : 0.0;
  t.chase_ratio = (king_escape_ratio + contact_ratio) / 2.0;
  t.chasing_mate = t.attacker_moves >= 3 && t.sacrifices == 0 &&
                   t.discovered_checks == 0 && t.double_checks == 0 &&
                   t.non_king_defences == 0 &&
                   (t.chase_ratio >= 0.75 || king_escape_ratio >= 0.90);
  if (t.chasing_mate) t.names.push_back("chasing mate");
  return t;
}

/**
 * @brief 作意の各手の意味を df-pn で調べる（限定打・遠打・限定不成・打診）
 * @param pos   出題局面（攻方手番）。終了時には元に戻る
 * @param line  詰将棋ルールでの作意
 * @param probe 詰みの判定
 * @param t     AnalyzeTechniques の結果。ここに書き足す
 *
 * - 限定打: 飛び駒の打で、玉から同じ直線上の他の升に同じ駒を打っても（王手になるが）詰まない
 * - 遠打: 限定打のうち、より玉に近い升にも打てるもの
 * - 限定不成: 成れるのに成らない手で、成ると王手にならないか詰まない
 * - 打診: 取れる駒を打つ王手で、取る・取らないのどちらの応手も最長に近い抵抗になり（手数の差が2手以内）、
 *         攻方の次の手が変わる
 * 最終手（詰め上がり）は調べない。
 */
inline void AnalyzeSemanticThemes(Position& pos, const std::vector<Move>& line, const MateProbe& probe,
                                  TechniqueSummary& t) {
  t.semantic_checked = true;
  auto chebyshev = [](Square a, Square b) {
    return std::max(std::abs(static_cast<int>(file_of(a)) - static_cast<int>(file_of(b))),
                    std::abs(static_cast<int>(rank_of(a)) - static_cast<int>(rank_of(b))));
  };
  std::vector<StateInfo> states(line.size());
  std::size_t made = 0;
  for (std::size_t i = 0; i + 1 < line.size(); ++i) {
    const Move m = line[i];
    if (i % 2 == 0) {
      const int remain = static_cast<int>(line.size() - i);  // この手を含む残り手数
      const Square ksq = pos.king_square(~pos.side_to_move());
      const Square to = to_sq(m);

      if (is_drop(m)) {
        const PieceType pt = move_dropped_piece(m);
        if (pt == LANCE || pt == BISHOP || pt == ROOK) {
          // 玉から to の方向へ延びる直線上の他の升への同じ駒の打
          const int df = (file_of(to) > file_of(ksq)) - (file_of(to) < file_of(ksq));
          const int dr = (rank_of(to) > rank_of(ksq)) - (rank_of(to) < rank_of(ksq));
          int alt_checks = 0;
          bool alt_mates = false, closer = false;
          for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
            const Move a = ext.move;
            if (!is_drop(a) || move_dropped_piece(a) != pt || a == m || !pos.gives_check(a)) continue;
            const Square s = to_sq(a);
            const int sf = (file_of(s) > file_of(ksq)) - (file_of(s) < file_of(ksq));
            const int sr = (rank_of(s) > rank_of(ksq)) - (rank_of(s) < rank_of(ksq));
            if (sf != df || sr != dr) continue;
            ++alt_checks;
            if (chebyshev(s, ksq) < chebyshev(to, ksq)) closer = true;
            StateInfo st;
            pos.do_move(a, st);
            if (probe(pos, remain - 1, nullptr, nullptr) >= 0) alt_mates = true;
            pos.undo_move(a);
            if (alt_mates) break;
          }
          if (alt_checks > 0 && !alt_mates) {
            ++t.limited_drops;
            if (closer) ++t.distant_drops;
          }
        }
      } else if (!is_promote(m)) {
        // 同じ手の成りがあるか
        for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
          const Move a = ext.move;
          if (is_drop(a) || !is_promote(a) || from_sq(a) != from_sq(m) || to_sq(a) != to_sq(m)) continue;
          bool limited = !pos.gives_check(a);
          if (!limited) {
            StateInfo st;
            pos.do_move(a, st);
            limited = probe(pos, remain - 1, nullptr, nullptr) < 0;
            pos.undo_move(a);
          }
          if (limited) ++t.limited_non_promotions;
          break;
        }
      }

      // 打診: 取る・取らないの両方が本当の抵抗で、攻方の次の手が違う
      if (is_drop(m) && i + 2 < line.size()) {
        StateInfo st;
        pos.do_move(m, st);
        const Move reply = line[i + 1];
        const bool reply_captures = !is_drop(reply) && to_sq(reply) == to;
        bool can_capture = false, found = false;
        for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
          if (!is_drop(ext.move) && to_sq(ext.move) == to) { can_capture = true; break; }
        }
        if (can_capture) {
          for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
            const Move r = ext.move;
            if (r == reply || is_drop(r)) continue;
            const bool captures = to_sq(r) == to;
            if (captures == reply_captures) continue;
            StateInfo st2;
            pos.do_move(r, st2);
            Move first = MOVE_NONE;
            const int len = probe(pos, remain - 2, &first, nullptr);
            pos.undo_move(r);
            // probe の手は別の Position で作られるので USI 表記で比べる
            if (len >= remain - 4 && first != MOVE_NONE && USI::move(first) != USI::move(line[i + 2])) {
              found = true;
              break;
            }
          }
        }
        pos.undo_move(m);
        if (found) ++t.probes;
      }
    } else if (line.size() - i > 2 && is_drop(m) && pos.in_check() && pos.checkers().pop_count() == 1 &&
               between_bb(pos.king_square(pos.side_to_move()), pos.checkers().pop()).test(to_sq(m))) {
      // 合駒（打ち合）の駒が限定されているか: 同じ升への他の駒の合で、同じ手数で詰むものがあれば非限定合（減点）。
      // 詰みの直前の合（次の攻方の手で詰む）は何を合しても同じことが多く、掲載作にも普通にあるので調べない
      // （詰パラ掲載作で非限定合と出た5問のうち4問がこの形だった）
      const int remain = static_cast<int>(line.size() - i);  // この手を含む残り手数
      int alts = 0;
      bool same = false;
      for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
        const Move a = ext.move;
        if (!is_drop(a) || a == m || to_sq(a) != to_sq(m)) continue;
        ++alts;
        StateInfo st;
        pos.do_move(a, st);
        std::vector<Move> pv;
        if (probe(pos, remain - 1, nullptr, &pv) == remain - 1) {
          // 詰み上がりで攻方に駒が余る同手数の変化は、作意より劣る応手なので数えない（駒余りの変化同手数は傷でない）
          const Color attacker = pos.side_to_move();
          std::vector<StateInfo> ps(pv.size());
          std::vector<Move> played;
          bool ok = true;
          for (Move pm : pv) {
            const Move mm = USI::to_move(pos, USI::move(pm));
            if (mm == MOVE_NONE || !pos.pseudo_legal(mm) || !pos.legal(mm)) { ok = false; break; }
            pos.do_move(mm, ps[played.size()]);
            played.push_back(mm);
          }
          // （df-pn の手順が駒余りの変化を選んだときは、駒の余らない同手数の変化があっても見落とす）
          same = ok && static_cast<int>(played.size()) == remain - 1 && pos.hand_of(attacker) == HAND_ZERO;
          while (!played.empty()) {
            pos.undo_move(played.back());
            played.pop_back();
          }
        }
        pos.undo_move(a);
        if (same) break;
      }
      if (same) {
        ++t.unlimited_interpositions;
        if (chebyshev(to_sq(m), pos.king_square(pos.side_to_move())) >= 2) ++t.unlimited_middle_interpositions;
      } else if (alts > 0) {
        ++t.limited_interpositions;
      }
    }
    pos.do_move(m, states[made++]);
  }
  while (made > 0) pos.undo_move(line[--made]);

  if (t.limited_drops) t.names.push_back("limited drop");
  if (t.distant_drops) t.names.push_back("distant drop");
  if (t.limited_non_promotions) t.names.push_back("limited non-promotion");
  if (t.probes) t.names.push_back("probe");
  if (t.limited_interpositions) t.names.push_back("limited interposition");
  if (t.unlimited_interpositions) t.names.push_back("unlimited interposition");
  // 手の意味が見つかったものは追い詰めではない
  if (t.chasing_mate && (t.limited_drops || t.limited_non_promotions || t.probes)) {
    t.chasing_mate = false;
    t.names.erase(std::remove(t.names.begin(), t.names.end(), std::string("chasing mate")), t.names.end());
  }
}

/// 王手の「自然さ」。駒を取る・成る・取られない升への王手・玉に接する王手ほど自然（最初に読まれる）。
inline int CheckNaturalness(const Position& pos, Move m) {
  const Color us = pos.side_to_move();
  const Square to = to_sq(m);
  const Square ksq = pos.king_square(~us);
  int n = 0;
  if (!is_drop(m) && pos.piece_on(to) != NO_PIECE) n += 3;
  if (is_promote(m)) n += 2;
  const Bitboard defenders = pos.attackers_to(~us, to);
  Bitboard supporters = pos.attackers_to(us, to);
  if (!is_drop(m)) supporters = supporters ^ (supporters & Bitboard(from_sq(m)));
  const bool only_king = defenders && !(defenders ^ (defenders & Bitboard(ksq)));
  if (!defenders || (only_king && supporters)) n += 2;  // 取られない
  const int d = std::max(std::abs(static_cast<int>(file_of(to)) - static_cast<int>(file_of(ksq))),
                         std::abs(static_cast<int>(rank_of(to)) - static_cast<int>(rank_of(ksq))));
  if (d == 1) n += 1;
  return n;
}

/// 攻方の手番の局面で、作意 key 以外の王手（自然な順に max_alts 個まで）のうち紛れになるものの数。
/// 紛れ: 逃れる応手が1〜2通りしかなく、それ以上の応手が詰む王手（作意より2手長くても詰めば詰みとみなす）。
/// 打ち合は無駄合が多く数を水増しするので、逃れる手としてだけ数える。remain は key を含む残り手数。
inline int CountNearMisses(Position& pos, Move key, int remain, const MateProbe& probe, int max_alts = 6) {
  constexpr int kMaxRefutations = 2;
  std::vector<std::pair<int, Move>> alts;
  for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
    const Move a = ext.move;
    if (a == key || !pos.gives_check(a)) continue;
    alts.emplace_back(CheckNaturalness(pos, a), a);
  }
  std::stable_sort(alts.begin(), alts.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
  if (alts.size() > static_cast<std::size_t>(max_alts)) alts.resize(max_alts);
  int near = 0;
  for (const auto& [n, a] : alts) {
    StateInfo st;
    pos.do_move(a, st);
    int losing = 0, refutations = 0;
    bool king_escape = false;  // 逃れが玉の移動だけで済むか
    const Square ksq = pos.king_square(pos.side_to_move());
    for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
      StateInfo st2;
      pos.do_move(ext.move, st2);
      const bool mated = probe(pos, remain, nullptr, nullptr) >= 0;
      pos.undo_move(ext.move);
      if (!mated) {
        ++refutations;
        if (!is_drop(ext.move) && from_sq(ext.move) == ksq) king_escape = true;
      } else if (!is_drop(ext.move)) {
        ++losing;
      }
      if (refutations > kMaxRefutations) break;
    }
    pos.undo_move(a);
    // 紛れ: 逃れ方が1通りで、それが玉の素直な逃げではない（合駒・玉以外で取る）か、ほかの応手が3通り以上詰む。
    // 逃れが2通りなら、ほかの応手が4通り以上詰むときだけ。玉がそのまま逃げて終わる王手は、解く人が迷わない
    const bool hidden = refutations == 1 && (!king_escape || losing >= 3);
    const bool narrow = refutations == 2 && losing >= 4;
    if (hidden || narrow) ++near;
  }
  return near;
}

/// 紛れと意外性を測る。作意の攻方の手（最終手を除く1・3・5手目）について、
/// - 紛れ: 作意以外の王手のうち、玉方の正しい応手が1〜2通りしかないもの（それ以外の応手では詰む）
/// - 意外性: 作意より自然な王手（CheckNaturalness が高い）の割合
/// probe は「攻方の手番の局面が max_len 手以内に詰むか」に使う。
inline void AnalyzeMisdirection(Position& pos, const std::vector<Move>& line, const MateProbe& probe,
                                TechniqueSummary& t) {
  t.misdirection_checked = true;
  std::vector<StateInfo> states(line.size());
  std::size_t made = 0;
  double other_sum = 0;
  int other_n = 0;
  for (std::size_t i = 0; i + 1 < line.size() && i <= 4; i += 2) {
    const Move key = line[i];
    const int remain = static_cast<int>(line.size() - i);
    int more_natural = 0, checks = 0;
    const int key_n = CheckNaturalness(pos, key);
    for (const auto& ext : MoveList<LEGAL_ALL>(pos)) {
      const Move a = ext.move;
      if (a == key || !pos.gives_check(a)) continue;
      ++checks;
      if (CheckNaturalness(pos, a) > key_n) ++more_natural;
    }
    const double surprise = checks == 0 ? 0.0 : static_cast<double>(more_natural) / checks;
    if (i == 0) t.surprise_first = surprise;
    else { other_sum += surprise; ++other_n; }
    const int near = CountNearMisses(pos, key, remain, probe);
    if (i == 0) t.near_miss_first = near;
    else t.near_miss_other += near;
    pos.do_move(key, states[made++]);
    pos.do_move(line[i + 1], states[made++]);
  }
  while (made > 0) pos.undo_move(line[--made]);
  t.surprise_other = other_n ? other_sum / other_n : 0.0;
}

inline bool HasSurplusAttackerHand(Position& pos, const std::vector<Move>& line) {
  const Color attacker = pos.side_to_move();
  const Hand initial_hand = pos.hand_of(attacker);
  if (initial_hand == 0) return false;  // no initial hand pieces, nothing to be surplus
  std::vector<StateInfo> states(line.size());
  for (std::size_t i = 0; i < line.size(); ++i) pos.do_move(line[i], states[i]);
  const Hand final_hand = pos.hand_of(attacker);
  for (auto it = line.rbegin(); it != line.rend(); ++it) pos.undo_move(*it);
  // Surplus = initial hand pieces still in hand at the end (never dropped)
  // Heuristic: if final_count >= initial_count for any piece type, that type is surplus.
  // Edge case (drop then recapture same type) is accepted as rare.
  static constexpr PieceType kPieceTypes[] = {PAWN, LANCE, KNIGHT, SILVER, GOLD, BISHOP, ROOK};
  for (auto pt : kPieceTypes) {
    const int init_cnt = hand_count(initial_hand, pt);
    if (init_cnt <= 0) continue;
    if (hand_count(final_hand, pt) >= init_cnt) return true;
  }
  return false;
}

/**
 * @brief 掲載作らしさ（典型度）
 *
 * 詰パラ掲載作（7〜13手、127問。2025〜2026年の誌面）の初形と作意から測った特徴の分布だけを基準に、
 * 作品の各特徴が掲載作の中でどれだけ普通かを両側 p 値（攻方の駒取り・清算は多い側だけ）で測り、
 * log p の平均を典型度とする。点は「掲載作の典型度の中での百分位」（50 が掲載作の中央）。
 * 生成作を学習に使っていないので、生成器の癖に合わせた採点にはならない。
 * 生成作 65 問と掲載作の判別 AUC は 0.98（生成作の中央 0 点・最高 17 点、2026-11 時点）。
 */
struct PublicationFeatures {
  double king_rank, king_edge, def_pieces, att_pieces, hand_att, captures, recaptures, promo_rate, sac_rate,
      att_prom, def_prom, drops_frac;
  /// 解く読みの量 log10(空の置換表から df-pn で解いた局面数+1)。負なら測っていない（特徴に入れない）
  double log_solve{-1};
};

namespace detail {
// 掲載作の特徴の値（昇順）。0〜11 は PublicationFeatures の並び、12 は掲載作の典型度（1問抜き）、
// 13 は解く読みの量 log10(局面数+1)、14 は読みの量を含めた典型度
inline const std::array<std::vector<double>, 15>& PublicationReference() {
  static const std::array<std::vector<double>, 15> kRef = {{
  // kingRank (n=127)
      {1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
      3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5,
      5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
      6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 9, 9},
  // kingEdge (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
      3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4,
      4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4},
  // defPieces (n=127)
      {1, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4,
      4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
      5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 7, 7,
      7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8, 10},
  // attPieces (n=127)
      {0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4,
      4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5,
      5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
      7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 9, 9, 10},
  // handAtt (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
      2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4,
      4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6},
  // captures (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2},
  // recaptures (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1},
  // promoRate (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.143, 0.143, 0.143, 0.143, 0.143, 0.143, 0.143,
      0.143, 0.143, 0.143, 0.143, 0.143, 0.143, 0.143, 0.143, 0.167, 0.167, 0.167, 0.167, 0.167, 0.167, 0.167,
      0.167, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25,
      0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.286, 0.286, 0.286, 0.286, 0.286, 0.286,
      0.333, 0.333, 0.333, 0.333, 0.4, 0.4, 0.5, 0.5, 0.5, 0.5, 0.5, 0.571, 0.6},
  // sacRate (n=127)
      {0, 0, 0, 0, 0, 0.143, 0.143, 0.167, 0.2, 0.2, 0.2, 0.2, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25,
      0.25, 0.25, 0.25, 0.25, 0.286, 0.286, 0.286, 0.286, 0.333, 0.333, 0.333, 0.333, 0.333, 0.333, 0.4, 0.4, 0.4,
      0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.429, 0.429, 0.429, 0.429, 0.429, 0.429, 0.429, 0.429, 0.429, 0.429,
      0.429, 0.429, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5,
      0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.571, 0.571, 0.571, 0.571, 0.571, 0.571, 0.6,
      0.6, 0.6, 0.6, 0.6, 0.6, 0.6, 0.667, 0.667, 0.667, 0.714, 0.714, 0.714, 0.714, 0.714, 0.714, 0.714, 0.75,
      0.75, 0.75, 0.75, 0.75, 0.75, 0.75, 0.75, 0.75, 0.75, 0.8, 0.8, 0.8, 0.833, 0.857},
  // attProm (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
      2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 5},
  // defProm (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3,
      3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4},
  // dropsFrac (n=127)
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.143, 0.143, 0.143, 0.143, 0.167, 0.2, 0.2, 0.2, 0.2, 0.25, 0.25, 0.25, 0.25,
      0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.25, 0.286, 0.286, 0.286, 0.286, 0.286, 0.286, 0.286,
      0.286, 0.333, 0.333, 0.333, 0.333, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.4, 0.429, 0.429, 0.429,
      0.429, 0.429, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5,
      0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.571, 0.571, 0.571, 0.571, 0.571, 0.6, 0.6, 0.6, 0.6, 0.6, 0.6, 0.667, 0.667,
      0.667, 0.667, 0.667, 0.714, 0.714, 0.714, 0.714, 0.714, 0.714, 0.714, 0.75, 0.75, 0.75, 0.75, 0.75, 0.75,
      0.75, 0.75, 0.75, 0.75, 0.75, 0.8, 0.8, 0.8, 0.8, 0.833, 0.857, 0.857, 0.857},
  // _typ (n=127)
      {-1.333, -1.307, -1.27, -1.234, -1.222, -1.199, -1.124, -1.088, -1.086, -1.059, -0.995, -0.927, -0.924,
      -0.915, -0.885, -0.861, -0.849, -0.832, -0.827, -0.815, -0.812, -0.81, -0.765, -0.753, -0.752, -0.739, -0.73,
      -0.707, -0.702, -0.699, -0.684, -0.677, -0.665, -0.664, -0.648, -0.646, -0.645, -0.63, -0.617, -0.609, -0.603,
      -0.602, -0.601, -0.594, -0.585, -0.583, -0.583, -0.577, -0.572, -0.569, -0.567, -0.562, -0.544, -0.543,
      -0.538, -0.538, -0.532, -0.528, -0.527, -0.525, -0.524, -0.523, -0.519, -0.514, -0.513, -0.513, -0.504,
      -0.503, -0.49, -0.48, -0.478, -0.473, -0.472, -0.471, -0.466, -0.464, -0.464, -0.461, -0.452, -0.446, -0.435,
      -0.431, -0.411, -0.411, -0.409, -0.403, -0.396, -0.39, -0.384, -0.376, -0.371, -0.367, -0.356, -0.355, -0.35,
      -0.349, -0.348, -0.342, -0.338, -0.336, -0.324, -0.318, -0.318, -0.31, -0.308, -0.295, -0.274, -0.272, -0.269,
      -0.264, -0.262, -0.26, -0.257, -0.249, -0.241, -0.238, -0.238, -0.22, -0.218, -0.215, -0.197, -0.195, -0.178,
      -0.115, -0.095, -0.095, -0.089},
  // logSolve (n=127)
      {1.778, 2.164, 3.433, 3.472, 3.511, 3.589, 3.74, 3.774, 3.853, 3.904, 3.917, 4.061, 4.065, 4.071, 4.095,
      4.114, 4.146, 4.185, 4.22, 4.304, 4.324, 4.325, 4.366, 4.367, 4.423, 4.423, 4.498, 4.499, 4.588, 4.593, 4.632,
      4.676, 4.683, 4.752, 4.78, 4.828, 4.83, 4.861, 4.862, 4.892, 4.897, 4.902, 4.958, 4.975, 4.976, 4.979, 4.996,
      4.997, 4.997, 5.002, 5.008, 5.024, 5.046, 5.047, 5.058, 5.059, 5.076, 5.082, 5.086, 5.092, 5.097, 5.099, 5.11,
      5.117, 5.132, 5.132, 5.139, 5.153, 5.18, 5.182, 5.196, 5.241, 5.255, 5.269, 5.276, 5.278, 5.279, 5.283, 5.303,
      5.323, 5.327, 5.329, 5.332, 5.336, 5.339, 5.339, 5.361, 5.365, 5.369, 5.369, 5.372, 5.375, 5.379, 5.412,
      5.422, 5.457, 5.469, 5.472, 5.481, 5.485, 5.505, 5.527, 5.529, 5.547, 5.554, 5.567, 5.568, 5.576, 5.576,
      5.579, 5.585, 5.594, 5.6, 5.609, 5.622, 5.622, 5.634, 5.675, 5.689, 5.711, 5.723, 5.734, 5.743, 5.771, 5.778,
      5.781, 5.817},
  // _typ (13 features) (n=127)
      {-1.28, -1.235, -1.225, -1.225, -1.192, -1.178, -1.172, -1.16, -1.091, -1.055, -1.021, -0.983, -0.964, -0.921,
      -0.907, -0.884, -0.877, -0.874, -0.868, -0.841, -0.812, -0.787, -0.784, -0.764, -0.755, -0.752, -0.744,
      -0.735, -0.73, -0.713, -0.711, -0.697, -0.694, -0.667, -0.666, -0.66, -0.66, -0.657, -0.655, -0.646, -0.643,
      -0.64, -0.634, -0.623, -0.619, -0.619, -0.618, -0.617, -0.61, -0.609, -0.609, -0.605, -0.603, -0.601, -0.598,
      -0.595, -0.584, -0.583, -0.581, -0.58, -0.579, -0.576, -0.559, -0.552, -0.549, -0.549, -0.544, -0.543, -0.523,
      -0.522, -0.521, -0.518, -0.518, -0.509, -0.505, -0.503, -0.49, -0.488, -0.488, -0.48, -0.473, -0.458, -0.458,
      -0.456, -0.454, -0.452, -0.444, -0.436, -0.436, -0.432, -0.426, -0.425, -0.424, -0.415, -0.411, -0.401,
      -0.398, -0.396, -0.386, -0.371, -0.368, -0.358, -0.356, -0.356, -0.353, -0.348, -0.342, -0.341, -0.341, -0.34,
      -0.319, -0.303, -0.302, -0.279, -0.274, -0.271, -0.266, -0.263, -0.262, -0.255, -0.238, -0.229, -0.217,
      -0.215, -0.205, -0.112, -0.097}
  }};
  return kRef;
}

/// 標本 sample（昇順）の中での x の p 値。side: 0 両側、+1 大きい側だけ
inline double SampleP(double x, const std::vector<double>& sample, int side) {
  const double n = static_cast<double>(sample.size());
  const double le = static_cast<double>(std::upper_bound(sample.begin(), sample.end(), x + 1e-9) - sample.begin()) / n;
  const double ge = static_cast<double>(sample.end() - std::lower_bound(sample.begin(), sample.end(), x - 1e-9)) / n;
  const double p = side > 0 ? ge : side < 0 ? le : std::min(1.0, 2.0 * std::min(le, ge));
  return std::max(p, 0.5 / n);
}
}  // namespace detail

/// 初形 pos（攻方手番）と作意の技巧集計から特徴を作る
inline PublicationFeatures MakePublicationFeatures(const Position& pos, const TechniqueSummary& t) {
  PublicationFeatures f{};
  const Color attacker = pos.side_to_move();
  const Square ksq = pos.king_square(~attacker);
  f.king_rank = static_cast<int>(rank_of(ksq)) + 1;
  const int file = static_cast<int>(file_of(ksq));
  f.king_edge = std::min(file, 8 - file);
  int def = 0, att = 0, att_prom = 0, def_prom = 0;
  for (int sq = 0; sq < SQ_NB; ++sq) {
    const Piece p = pos.piece_on(static_cast<Square>(sq));
    if (p == NO_PIECE || type_of(p) == KING) continue;
    const bool promoted = type_of(p) != raw_type_of(p);
    if (color_of(p) == attacker) {
      ++att;
      att_prom += promoted;
    } else {
      ++def;
      def_prom += promoted;
    }
  }
  int hand = 0;
  for (PieceType pt : {PAWN, LANCE, KNIGHT, SILVER, GOLD, BISHOP, ROOK}) hand += hand_count(pos.hand_of(attacker), pt);
  const double n_att = std::max(1, t.attacker_moves);
  f.def_pieces = def;
  f.att_pieces = att;
  f.hand_att = hand;
  f.captures = t.captures_by_attacker;
  f.recaptures = t.recaptures;
  f.promo_rate = t.promotions / n_att;
  f.sac_rate = t.sacrifices / n_att;
  f.att_prom = att_prom;
  f.def_prom = def_prom;
  f.drops_frac = t.drops / n_att;
  return f;
}

/// 典型度（log p の平均。0 が最も典型的で、小さいほど掲載作から外れる）
inline double PublicationTypicality(const PublicationFeatures& f) {
  const auto& ref = detail::PublicationReference();
  const double x[12] = {f.king_rank, f.king_edge, f.def_pieces, f.att_pieces, f.hand_att, f.captures,
                        f.recaptures, f.promo_rate, f.sac_rate, f.att_prom, f.def_prom, f.drops_frac};
  double sum = 0;
  for (int i = 0; i < 12; ++i) sum += std::log(detail::SampleP(x[i], ref[i], (i == 5 || i == 6) ? 1 : 0));
  if (f.log_solve < 0) return sum / 12.0;
  // 読みの量は少ない側だけ（掲載作より易しすぎるのが悪い）
  sum += std::log(detail::SampleP(f.log_solve, ref[13], -1));
  return sum / 13.0;
}

/// 掲載作らしさの点（0〜100）。掲載作の典型度の中での百分位。with_effort は読みの量を含めた典型度か
inline double PublicationScore(double typicality, bool with_effort = false) {
  const auto& t = detail::PublicationReference()[with_effort ? 14 : 12];
  return 100.0 * static_cast<double>(std::upper_bound(t.begin(), t.end(), typicality) - t.begin()) / t.size();
}

namespace detail {
// 詰パラ 2025年8月号〜2026年8月号の解答者評価 236 問から学習したリッジ回帰（読みの量は Threads=1 で測ったもの。組抜き交差検証 r=0.57）
constexpr int kRatingFeatures = 12;
// 特徴: ply, attPieces, defPieces, nonKingDefences, middleInterpositions, kingFinalEdgeDist, logSolve, discoveredChecks, sacrifices, captRate, promoRate, limitedDrops（ply は log）
constexpr double kRatingWeight[kRatingFeatures] = {0.17642, 0.12466, 0.07788, 0.14159, 0.13825, 0.09370, 0.16261, 0.09410, 0.06289, -0.07289, -0.07369, 0.08454};
constexpr double kRatingSd[kRatingFeatures] = {0.11258, 1.60661, 1.60898, 1.25429, 0.41030, 1.10411, 0.54522, 0.50413, 1.01735, 0.06978, 0.13853, 0.69368};
constexpr double kRatingWithinSd = 0.1457;  ///< 同じ欄・同じ月の中での平均点の標準偏差
struct RatingBand { int min_ply, max_ply; double avg; double mean[kRatingFeatures]; std::vector<double> z; };
inline const std::vector<RatingBand>& RatingBands() {
  static const std::vector<RatingBand> kBands = {
    {0, 7, 2.4608, {1.89925, 4.71277, 4.05319, 1.51064, 0.12766, 1.62766, 4.06716, 0.35106, 1.78723, 0.01862, 0.13121, 0.51064},
     {-1.648, -1.516, -1.375, -1.309, -0.827, -0.748, -0.725, -0.704, -0.700, -0.656, -0.640, -0.607, -0.583, -0.566, -0.551, -0.546, -0.508, -0.475, -0.447, -0.446, -0.420, -0.385, -0.382, -0.337, -0.328, -0.323, -0.317, -0.310, -0.248, -0.235, -0.197, -0.187, -0.185, -0.153, -0.120, -0.118, -0.116, -0.089, -0.074, -0.069, -0.060, -0.046, -0.043, -0.006, -0.004, -0.001, 0.000, 0.003, 0.022, 0.044, 0.048, 0.080, 0.096, 0.150, 0.153, 0.154, 0.175, 0.185, 0.215, 0.219, 0.239, 0.282, 0.305, 0.321, 0.336, 0.351, 0.383, 0.384, 0.386, 0.413, 0.451, 0.455, 0.466, 0.485, 0.487, 0.492, 0.503, 0.529, 0.551, 0.569, 0.614, 0.620, 0.624, 0.634, 0.634, 0.662, 0.665, 0.723, 0.756, 0.819, 0.848, 0.879, 0.936, 0.985}},
    {8, 11, 2.5178, {2.33519, 4.29167, 4.83333, 1.91667, 0.14583, 1.39583, 4.78041, 0.16667, 2.75000, 0.02639, 0.16250, 0.70833},
     {-1.086, -0.847, -0.766, -0.747, -0.626, -0.551, -0.525, -0.519, -0.417, -0.361, -0.347, -0.311, -0.274, -0.221, -0.181, -0.165, -0.161, -0.154, -0.153, -0.120, -0.104, -0.078, -0.060, -0.043, 0.029, 0.055, 0.061, 0.129, 0.139, 0.146, 0.200, 0.257, 0.276, 0.291, 0.306, 0.431, 0.445, 0.451, 0.468, 0.472, 0.476, 0.489, 0.498, 0.499, 0.561, 0.565, 0.615, 0.959}},
    {12, 17, 2.6576, {2.68504, 4.69388, 5.20408, 2.83673, 0.30612, 1.44898, 5.02503, 0.44898, 3.67347, 0.06693, 0.12099, 0.75510},
     {-1.205, -1.017, -0.939, -0.928, -0.779, -0.678, -0.668, -0.619, -0.379, -0.364, -0.335, -0.263, -0.228, -0.198, -0.189, -0.137, -0.088, -0.069, -0.063, -0.053, -0.052, -0.051, -0.050, -0.013, -0.012, 0.084, 0.084, 0.130, 0.156, 0.184, 0.216, 0.217, 0.221, 0.233, 0.266, 0.292, 0.323, 0.324, 0.351, 0.362, 0.402, 0.406, 0.489, 0.557, 0.591, 0.702, 0.785, 0.984, 1.017}},
    {18, 999, 2.6937, {3.15734, 5.60000, 4.68889, 3.86667, 0.35556, 1.04444, 5.32848, 0.24444, 5.31111, 0.13112, 0.16776, 0.84444},
     {-1.245, -1.207, -0.941, -0.894, -0.874, -0.870, -0.740, -0.688, -0.670, -0.666, -0.494, -0.452, -0.388, -0.380, -0.290, -0.284, -0.254, -0.215, -0.059, -0.043, -0.019, -0.013, 0.050, 0.093, 0.110, 0.136, 0.144, 0.170, 0.175, 0.187, 0.244, 0.263, 0.306, 0.310, 0.321, 0.371, 0.439, 0.669, 0.795, 0.799, 0.887, 0.912, 1.032, 1.348, 1.925}},
  };
  return kBands;
}
}  // namespace detail

struct RatingPrediction {
  double avg{0};         ///< 予想平均点
  double percentile{0};  ///< 同じ手数帯の掲載作の中での百分位
};

/// 詰パラ解答者の評価を予想する。掲載作は「掲載作らしさ」ではほとんど差がつかず（評価との相関 0.13）、
/// 評価の高い作は手数が長い・玉方の玉以外の応手（合駒・中合）が多い・盤上の駒が多い・中段で詰む・
/// 読みの量が多い・攻方の駒取りと成りが少ない。同じ欄・同じ月の作品の中での差から学習した（組抜き交差検証 r=0.55）。
/// log_solve < 0 なら読みの量は掲載作の平均とみなす
/// 遊び駒1枚あたりの減点（組の中の z）。`user tsume_idle_weight <x>` で変えられる
inline double& IdleWeight() {
  static double w = 0.0;  // 掲載作では解答者評価と相関がない（r=+0.11、236問）ので既定は減点しない
  return w;
}

/// true なら MakeRecord で紛れ（AnalyzeMisdirection）を調べない。紛れは予想評価にも審美ゲートにも使わず、
/// 作意の攻方の手ごとに最大6つの王手を df-pn で調べるので評価の時間の大半を占めていた（改良の探索中に使う）
inline bool& SkipMisdirection() {
  static bool b = false;
  return b;
}

inline RatingPrediction PredictRating(const Position& pos, const TechniqueSummary& t, int ply, double log_solve) {
  const Color attacker = pos.side_to_move();
  int att = 0, def = 0;
  for (int sq = 0; sq < SQ_NB; ++sq) {
    const Piece p = pos.piece_on(static_cast<Square>(sq));
    if (p == NO_PIECE || type_of(p) == KING) continue;
    (color_of(p) == attacker ? att : def) += 1;
  }
  const double n_att = std::max(1, t.attacker_moves);
  const auto& bands = detail::RatingBands();
  const auto* band = &bands.back();
  for (const auto& b : bands)
    if (ply >= b.min_ply && ply <= b.max_ply) band = &b;
  // 非限定合（他の駒の合でも同じ手数で詰む合駒）は減点。掲載作には非限定合がなく学習できないので、
  // 限定合1つの加点と同じ大きさを引く（玉以外の応手・中合の数で +1 の代わりに −1 と数える）
  const int non_king = t.non_king_defences - 2 * t.unlimited_interpositions;
  const int middle = t.middle_interpositions - 2 * t.unlimited_middle_interpositions;
  const double x[detail::kRatingFeatures] = {
      std::log(static_cast<double>(std::max(1, ply))), static_cast<double>(att), static_cast<double>(def),
      static_cast<double>(non_king), static_cast<double>(middle),
      static_cast<double>(t.king_final_edge_dist), log_solve < 0 ? band->mean[6] : log_solve,
      static_cast<double>(t.discovered_checks), static_cast<double>(t.sacrifices), t.captures_by_attacker / n_att,
      t.promotions / n_att, static_cast<double>(t.limited_drops)};
  double z = 0;
  for (int i = 0; i < detail::kRatingFeatures; ++i)
    z += detail::kRatingWeight[i] * (x[i] - band->mean[i]) / detail::kRatingSd[i];
  // 遊び駒（余詰消しの駒）の減点。掲載作には普通にあり解答者評価と相関がないので既定は 0（IdleWeight）
  if (t.idle_pieces > 0) z -= IdleWeight() * t.idle_pieces;
  RatingPrediction r;
  r.avg = band->avg + z * detail::kRatingWithinSd;
  r.percentile = 100.0 * static_cast<double>(std::upper_bound(band->z.begin(), band->z.end(), z) - band->z.begin()) /
                 band->z.size();
  return r;
}

inline AestheticScores Score(Position& pos, const VerifyResult& v, const TechniqueSummary& t) {
  AestheticScores s;
  s.legalityScore = v.complete && v.proof == Proof::kMate && !v.prohibited_move ? 100 : 0;
  s.uniquenessScore = v.unique ? 100 : (v.proof == Proof::kMate ? 20 : 0);
  s.lengthScore = std::min(100.0, std::max(0, v.mate_ply) * 5.0);

  // X5: 配置の広さ (bounding box of board pieces, negative — compact = better)
  // X6: 駒数 (board piece count, negative)
  // X7: 駒種重み付き駒数 (negative — valuable idle pieces are wasteful)
  // X8: 駒数に対する駒種比率 (negative)
  const int board_pieces = pos.pieces().pop_count();
  double x5_spread = 0.0;
  double x7_weighted = 0.0, x8_ratio = 0.0;
  {
    // Approximate piece values: P=1, L=3, N=3, S=5, B=8, R=9, G=5
    static constexpr int kW[] = {0, 1, 3, 3, 5, 8, 9, 5};
    int min_f = 8, max_f = 0, min_r = 8, max_r = 0;
    uint8_t type_mask = 0;
    int w_total = 0;
    for (int sq = 0; sq < SQ_NB; ++sq) {
      const Piece p = pos.piece_on(static_cast<Square>(sq));
      if (p == NO_PIECE) continue;
      const int f = static_cast<int>(file_of(static_cast<Square>(sq)));
      const int r = static_cast<int>(rank_of(static_cast<Square>(sq)));
      min_f = std::min(min_f, f); max_f = std::max(max_f, f);
      min_r = std::min(min_r, r); max_r = std::max(max_r, r);
      const int rpt = static_cast<int>(raw_type_of(p));
      if (rpt >= 1 && rpt <= 7) { w_total += kW[rpt]; type_mask |= static_cast<uint8_t>(1u << (rpt - 1)); }
    }
    if (board_pieces > 0) {
      x5_spread = static_cast<double>((max_f - min_f) * (max_r - min_r)) / 64.0 * 100.0;
      x7_weighted = static_cast<double>(w_total) / board_pieces * 10.0;  // avg piece value
      x8_ratio = static_cast<double>(__builtin_popcount(type_mask)) / board_pieces * 100.0;
    }
  }

  // X10: 探索局面数 (search difficulty, positive — harder to solve = better)
  const double x10_difficulty = v.nodes > 0 ?
      std::min(100.0, std::log2(static_cast<double>(v.nodes)) /
               std::log2(50'000'000.0) * 100.0) : 0.0;

  // Store raw X values for regression export
  s.x5_spread = x5_spread;
  s.x6_count  = board_pieces;
  s.x7_weighted = x7_weighted;
  s.x8_ratio  = x8_ratio;
  s.x10_difficulty = x10_difficulty;

  // X3: 攻め方の駒取りはマイナス評価（追い詰め的で非美的）
  const double capture_penalty = std::min(50.0, t.captures_by_attacker * 15.0);

  // complexityScore: 変化の多さ + X10（難解さ）- X3（駒取り）
  s.complexityScore = std::max(0.0, std::min(100.0,
      static_cast<double>(v.longest_lines.size()) * 10.0 +
      t.non_king_defences * 8.0 + t.discovered_checks * 12.0 +
      x10_difficulty * 0.4) - capture_penalty);

  s.sacrificeScore = std::min(100.0, t.sacrifices * 18.0 + t.major_sacrifices * 22.0 +
                                      t.consecutive_sacrifices * 12.0);

  // techniqueScore: X1 + X2 + X9 + X11
  s.techniqueScore = std::min(100.0, t.sacrifices * 10.0 + t.major_sacrifices * 18.0 +
                                      t.consecutive_sacrifices * 15.0 +
                                      t.discovered_checks * 18.0 + t.double_checks * 20.0 +
                                      t.non_king_defences * 4.0 +
                                      // X2: 不成。df-pn で解析済みなら意味のある（限定）不成だけを数える
                                      (t.semantic_checked ? t.limited_non_promotions * 14.0
                                                          : t.non_promotions * 12.0) +
                                      t.interpositions * 6.0 + t.middle_interpositions * 15.0 +
                                      t.limited_drops * 14.0 + t.distant_drops * 10.0 +
                                      t.probes * 12.0 +
                                      t.piece_utilization * (t.misdirection_checked ? 10.0 : 25.0));  // X9

  // economyScore: X6（駒数少）- X5（配置広い）- X7（重い駒）- X8（種類比率）
  s.economyScore = std::max(0.0, 100.0 - std::max(0, board_pieces - 3) * 5.0
                                        - x5_spread * 0.25   // X5 penalty
                                        - x7_weighted * 0.5  // X7 penalty
                                        - x8_ratio * 0.15);  // X8 penalty
  if (v.unnecessary_piece) s.economyScore = 0;

  // visualScore: X4（詰み局面の王の開放度）+ X12（玉の位置）
  s.visualScore = std::min(100.0, std::max(0.0,
      85.0 - std::max(0, board_pieces - 8) * 3.0 +
      t.king_openness * 5.0 +         // X4: 詰み局面での開放度（論文通り）
      t.king_final_edge_dist * 8.0));  // X12: 玉が中央寄りほど高評価
  s.originalityScore = 50;
  s.aestheticScore = (s.lengthScore + s.complexityScore + s.sacrificeScore +
                      s.techniqueScore + s.economyScore + s.visualScore) / 6.0;
  if (t.misdirection_checked) {
    // 手数・見た目は良し悪しと関係がなく、ほぼ無条件に高い点が付くので加点に使わない。
    // 駒の多さ（economy）は悪いときの減点だけにする
    s.aestheticScore = (s.complexityScore + s.sacrificeScore + s.techniqueScore) / 3.0 -
                       std::max(0.0, 50.0 - s.economyScore) * 0.3;
  }
  // 紛れと意外性: 技巧が並んでいても、自然な王手を順に指すだけで紛れもない手順は価値が低い。
  // 解析済みなら審美点の半分をこれで決める
  if (t.misdirection_checked) {
    s.misdirection_score = std::min(100.0, std::min(3, t.near_miss_first) * 20.0 +
                                               std::min(4, t.near_miss_other) * 8.0 +
                                               t.surprise_first * 15.0 + t.surprise_other * 5.0);
    s.aestheticScore = s.aestheticScore * 0.5 + s.misdirection_score * 0.5;
  }
  // 変同による大幅減点: 変同1件につき-20点（最大-60点）
  if (v.hendou_count > 0)
    s.aestheticScore = std::max(0.0, s.aestheticScore - std::min(60.0, v.hendou_count * 20.0));
  // 形の減点: 初形の成駒（攻方8・玉方4）、盤上の攻方の大駒の2枚目以降（4）、攻方の駒取り（5、初手ならさらに10）
  {
    int attacker_promoted = 0, defender_promoted = 0, attacker_majors = 0;
    const Color attacker = pos.side_to_move();
    for (int sq = 0; sq < SQ_NB; ++sq) {
      const Piece p = pos.piece_on(static_cast<Square>(sq));
      if (p == NO_PIECE || type_of(p) == KING) continue;
      const bool promoted = type_of(p) != raw_type_of(p);
      if (color_of(p) == attacker) {
        if (promoted) ++attacker_promoted;
        if (raw_type_of(p) == ROOK || raw_type_of(p) == BISHOP) ++attacker_majors;
      } else if (promoted) {
        ++defender_promoted;
      }
    }
    s.form_penalty = std::min(60.0, attacker_promoted * 8.0 + defender_promoted * 4.0 +
                                        std::max(0, attacker_majors - 1) * 4.0 + t.captures_by_attacker * 8.0 +
                                        t.recaptures * 6.0 + (t.first_move_capture ? 10.0 : 0.0));
    s.aestheticScore = std::max(0.0, s.aestheticScore - s.form_penalty);
  }
  // 審美点は詰パラ解答者の予想評価（同じ手数帯の掲載作の中での百分位）で決める。
  // 手で決めた重みの合成（上）は掲載作と生成作をほとんど見分けられず（AUC 0.77）、掲載作らしさ
  // （publicationScore）は掲載作か否かは見分けられる（AUC 0.97）が、掲載作の中の評価の高低とは無関係だった。
  // 掲載作らしさは最低条件（ゲート）に使い、上の各点は参考値として残す。
  s.publication_typicality = PublicationTypicality(MakePublicationFeatures(pos, t));
  s.publication_score = PublicationScore(s.publication_typicality);
  const auto rating = PredictRating(pos, t, v.mate_ply, -1);
  s.rating_avg = rating.avg;
  s.rating_percentile = rating.percentile;
  s.aestheticScore = s.rating_percentile;
  if (v.hendou_count > 0)
    s.aestheticScore = std::max(0.0, s.aestheticScore - std::min(60.0, v.hendou_count * 20.0));
  if (t.chasing_mate) s.aestheticScore = std::min(s.aestheticScore, 20.0);
  s.totalScore = s.legalityScore * .18 + s.uniquenessScore * .18 + s.lengthScore * .10 +
                 s.complexityScore * .08 + s.sacrificeScore * .10 + s.techniqueScore * .10 +
                 s.economyScore * .09 + s.visualScore * .05 + s.originalityScore * .04 +
                 s.aestheticScore * .08;
  if (!(v.complete && v.proof == Proof::kMate && v.unique) || v.piece_surplus ||
      v.unnecessary_piece || v.futile_interposition || v.prohibited_move)
    s.totalScore = std::min(s.totalScore, 49.0);
  if (t.chasing_mate) s.totalScore = std::min(s.totalScore, 25.0);
  return s;
}

inline WorkRecord MakeRecord(Position& pos, const std::string& normalized_sfen,
                             const VerifyOptions& options, VerifyResult verification,
                             const std::string& parent_id = "", const MateProbe* probe = nullptr) {
  WorkRecord r;
  r.sfen = pos.sfen();
  r.normalized_sfen = detail::NormalizeSfenHandText(normalized_sfen.empty() ? r.sfen : normalized_sfen);
  r.id = detail::StableId(r.sfen + detail::UsiLine(verification.principal));
  r.canonical_id = detail::StableId(r.normalized_sfen);
  r.parent_id = parent_id; r.double_king = options.double_king; r.conditions = options;
  r.attacker_hand = detail::HandSfen(pos.hand_of(BLACK), false);
  r.defender_hand = detail::HandSfen(pos.hand_of(WHITE), true);
  verification.piece_surplus = verification.proof == Proof::kMate &&
                               HasSurplusAttackerHand(pos, verification.principal);
  r.techniques = AnalyzeTechniques(pos, verification.principal);
  if (probe && verification.proof == Proof::kMate) {
    AnalyzeSemanticThemes(pos, verification.principal, *probe, r.techniques);
    if (!SkipMisdirection()) AnalyzeMisdirection(pos, verification.principal, *probe, r.techniques);
  }
  r.scores = Score(pos, verification, r.techniques);
  r.verification = std::move(verification);
  r.perfect = r.verification.complete && r.verification.proof == Proof::kMate && r.verification.unique &&
              !r.verification.line_alternative && !r.verification.shorter_mate && !r.verification.piece_surplus &&
              !r.verification.unnecessary_piece && !r.verification.prohibited_move;
  if (!r.perfect) r.aesthetic_reasons.push_back("composition completeness gate failed");
  if (r.verification.mate_ply < 7)
    r.aesthetic_reasons.push_back("shorter than the formal seven-ply minimum");
  if (r.techniques.chasing_mate) r.aesthetic_reasons.push_back("mechanical chasing mate");
  const bool meaningful_technique = r.techniques.sacrifices > 0 ||
      r.techniques.major_sacrifices > 0 || r.techniques.consecutive_sacrifices > 0 ||
      r.techniques.discovered_checks > 0 || r.techniques.double_checks > 0 ||
      r.techniques.non_king_defences > r.techniques.unlimited_interpositions ||
      r.techniques.interpositions > r.techniques.unlimited_interpositions ||
      r.techniques.limited_drops > 0 || r.techniques.limited_non_promotions > 0 ||
      r.techniques.probes > 0;
  if (!meaningful_technique) r.aesthetic_reasons.push_back("no detected thematic technique");
  if (r.techniques.non_king_defences <= r.techniques.unlimited_interpositions)
    r.aesthetic_reasons.push_back("all defender replies are king moves (lure-and-chase pattern) or unlimited interpositions only");
  if (r.verification.hendou_count > 0) {
    std::ostringstream hs;
    hs << "hendou (same-move-count alternatives): " << r.verification.hendou_count << " occurrences";
    r.aesthetic_reasons.push_back(hs.str());
  }
  if (r.scores.publication_score < 10.0) r.aesthetic_reasons.push_back("publication score below 10");
  r.aesthetic_pass = r.perfect && r.verification.mate_ply >= 7 && !r.techniques.chasing_mate &&
                     meaningful_technique && r.techniques.non_king_defences > 0 &&
                     r.scores.publication_score >= 10.0;
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &now);
#else
  gmtime_r(&now, &tm);
#endif
  std::ostringstream date; date << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ"); r.generated_at = date.str();
  return r;
}

inline std::string ToJson(const VerifyResult& r, Position& root) {
  std::ostringstream o;
  o << "{";
  o << "\"schemaVersion\":1,\"mode\":\"tsume\",\"sfen\":\"" << detail::EscapeJson(root.sfen()) << "\",";
  o << "\"status\":\"" << detail::ProofName(r.proof) << "\",\"complete\":" << (r.complete ? "true" : "false") << ',';
  o << "\"matePly\":" << r.mate_ply << ",\"nodes\":" << r.nodes << ',';
  o << "\"unique\":" << (r.unique ? "true" : "false") << ",\"alternativeMate\":" << (r.alternative_mate ? "true" : "false") << ',';
  o << "\"earlyMate\":" << (r.shorter_mate ? "true" : "false") << ",\"repetition\":" << (r.repetition ? "true" : "false") << ',';
  o << "\"usi\":\"" << detail::EscapeJson(detail::UsiLine(r.principal)) << "\",";
  o << "\"human\":\"" << detail::EscapeJson(detail::HumanLine(root, r.principal)) << "\",";
  o << "\"attacks\":[";
  for (std::size_t i = 0; i < r.attacks.size(); ++i) { const auto& b = r.attacks[i]; if (i) o << ','; o << "{\"move\":\"" << USI::move(b.move) << "\",\"status\":\"" << detail::ProofName(b.proof) << "\",\"matePly\":" << b.mate_ply << ",\"line\":\"" << detail::EscapeJson(detail::UsiLine(b.principal)) << "\"}"; }
  o << "],\"hendouCount\":" << r.hendou_count << ",\"sameLengthVariations\":[";
  for (std::size_t i = 0; i < r.longest_lines.size(); ++i) { if (i) o << ','; o << '"' << detail::EscapeJson(detail::UsiLine(r.longest_lines[i].moves)) << '"'; }
  o << "],\"reasons\":[";
  for (std::size_t i = 0; i < r.reasons.size(); ++i) { if (i) o << ','; o << '"' << detail::EscapeJson(r.reasons[i]) << '"'; }
  o << "]}";
  return o.str();
}

inline void WriteScores(std::ostringstream& o, const AestheticScores& s) {
  o << "\"legalityScore\":" << s.legalityScore << ",\"uniquenessScore\":" << s.uniquenessScore
    << ",\"lengthScore\":" << s.lengthScore << ",\"complexityScore\":" << s.complexityScore
    << ",\"sacrificeScore\":" << s.sacrificeScore << ",\"techniqueScore\":" << s.techniqueScore
    << ",\"economyScore\":" << s.economyScore << ",\"visualScore\":" << s.visualScore
    << ",\"originalityScore\":" << s.originalityScore << ",\"aestheticScore\":" << s.aestheticScore
    << ",\"totalScore\":" << s.totalScore
    << ",\"x5Spread\":" << s.x5_spread << ",\"x6Count\":" << s.x6_count
    << ",\"x7Weighted\":" << s.x7_weighted << ",\"x8Ratio\":" << s.x8_ratio
    << ",\"x10Difficulty\":" << s.x10_difficulty << ",\"formPenalty\":" << s.form_penalty
    << ",\"misdirectionScore\":" << s.misdirection_score << ",\"publicationScore\":" << s.publication_score
    << ",\"publicationTypicality\":" << s.publication_typicality << ",\"predictedRating\":" << s.rating_avg
    << ",\"ratingPercentile\":" << s.rating_percentile;
}

inline std::string ToJson(const WorkRecord& r, Position& root) {
  std::ostringstream o;
  o << "{\"schemaVersion\":1,\"id\":\"" << r.id << "\",\"canonicalId\":\"" << r.canonical_id
    << "\",\"parentId\":\"" << detail::EscapeJson(r.parent_id) << "\",\"sfen\":\""
    << detail::EscapeJson(r.sfen) << "\",\"normalizedSfen\":\"" << detail::EscapeJson(r.normalized_sfen)
    << "\",\"kingMode\":\"" << (r.double_king ? "double" : "single") << "\",\"verifier\":\""
    << r.verifier << "\",\"matePly\":"
    << r.verification.mate_ply << ",\"attackerHand\":\"" << r.attacker_hand
    << "\",\"defenderHand\":\"" << r.defender_hand << "\",\"usi\":\""
    << detail::EscapeJson(detail::UsiLine(r.verification.principal))
    << "\",\"human\":\"" << detail::EscapeJson(detail::HumanLine(root, r.verification.principal)) << "\",";
  o << "\"complete\":" << (r.verification.complete ? "true" : "false")
    << ",\"status\":\"" << detail::ProofName(r.verification.proof) << "\""
    << ",\"perfect\":" << (r.perfect ? "true" : "false")
    << ",\"unique\":" << (r.verification.unique ? "true" : "false")
    << ",\"alternativeMate\":" << (r.verification.alternative_mate ? "true" : "false")
    << ",\"lineAlternativeMate\":" << (r.verification.line_alternative ? "true" : "false")
    << ",\"earlyMate\":" << (r.verification.shorter_mate ? "true" : "false")
    << ",\"noMateBranch\":" << (r.verification.no_mate_branch ? "true" : "false")
    << ",\"pieceSurplus\":" << (r.verification.piece_surplus ? "true" : "false")
    << ",\"unnecessaryPiece\":" << (r.verification.unnecessary_piece ? "true" : "false")
    << ",\"futileInterposition\":" << (r.verification.futile_interposition ? "true" : "false")
    << ",\"repetition\":" << (r.verification.repetition ? "true" : "false")
    << ",\"prohibitedMove\":" << (r.verification.prohibited_move ? "true" : "false")
    << ",\"intendedMismatch\":" << (r.verification.intended_mismatch ? "true" : "false")
    << ",\"symmetricSolutionsCollapsed\":" << (r.verification.symmetric_solutions_collapsed ? "true" : "false")
    << ",\"nodes\":" << r.verification.nodes << ",\"maxPly\":" << r.conditions.max_ply
    << ",\"maxNodes\":" << r.conditions.max_nodes << ",\"generatedAt\":\"" << r.generated_at << "\",";
  o << "\"scores\":{"; WriteScores(o, r.scores); o << "},\"techniques\":[";
  for (std::size_t i = 0; i < r.techniques.names.size(); ++i) { if (i) o << ','; o << '"' << detail::EscapeJson(r.techniques.names[i]) << '"'; }
  o << "],\"aestheticPass\":" << (r.aesthetic_pass ? "true" : "false")
    << ",\"aestheticReasons\":[";
  for (std::size_t i = 0; i < r.aesthetic_reasons.size(); ++i) {
    if (i) o << ',';
    o << '"' << detail::EscapeJson(r.aesthetic_reasons[i]) << '"';
  }
  o << "],\"chaseRatio\":" << r.techniques.chase_ratio
    << ",\"aestheticMetrics\":{\"attackerMoves\":" << r.techniques.attacker_moves
    << ",\"contactChecks\":" << r.techniques.contact_checks
    << ",\"defenderMoves\":" << r.techniques.defender_moves
    << ",\"defenderKingMoves\":" << r.techniques.defender_king_moves
    << ",\"nonKingDefences\":" << r.techniques.non_king_defences
    << ",\"sacrifices\":" << r.techniques.sacrifices
    << ",\"discoveredChecks\":" << r.techniques.discovered_checks
    << ",\"doubleChecks\":" << r.techniques.double_checks
    << ",\"capturesByAttacker\":" << r.techniques.captures_by_attacker
    << ",\"nonPromotions\":" << r.techniques.non_promotions
    << ",\"kingOpenness\":" << r.techniques.king_openness
    << ",\"pieceUtilization\":" << r.techniques.piece_utilization
    << ",\"kingFinalEdgeDist\":" << r.techniques.king_final_edge_dist
    << ",\"interpositions\":" << r.techniques.interpositions
    << ",\"middleInterpositions\":" << r.techniques.middle_interpositions
    << ",\"semanticChecked\":" << (r.techniques.semantic_checked ? "true" : "false")
    << ",\"limitedDrops\":" << r.techniques.limited_drops
    << ",\"limitedInterpositions\":" << r.techniques.limited_interpositions
    << ",\"unlimitedInterpositions\":" << r.techniques.unlimited_interpositions
    << ",\"idlePieces\":" << r.techniques.idle_pieces
    << ",\"distantDrops\":" << r.techniques.distant_drops
    << ",\"limitedNonPromotions\":" << r.techniques.limited_non_promotions
    << ",\"probes\":" << r.techniques.probes
    << ",\"recaptures\":" << r.techniques.recaptures
    << ",\"misdirectionChecked\":" << (r.techniques.misdirection_checked ? "true" : "false")
    << ",\"nearMissFirst\":" << r.techniques.near_miss_first
    << ",\"nearMissOther\":" << r.techniques.near_miss_other
    << ",\"surpriseFirst\":" << r.techniques.surprise_first
    << ",\"surpriseOther\":" << r.techniques.surprise_other << "}"
    << ",\"attacks\":[";
  for (std::size_t i = 0; i < r.verification.attacks.size(); ++i) {
    const auto& b = r.verification.attacks[i]; if (i) o << ',';
    o << "{\"move\":\"" << USI::move(b.move) << "\",\"status\":\"" << detail::ProofName(b.proof)
      << "\",\"matePly\":" << b.mate_ply << ",\"counterexample\":\""
      << detail::EscapeJson(detail::UsiLine(b.principal)) << "\"}";
  }
  o << "],\"lineAlternatives\":[";
  for (std::size_t i = 0; i < r.verification.line_alternatives.size(); ++i) {
    const auto& [ply, b] = r.verification.line_alternatives[i]; if (i) o << ',';
    o << "{\"ply\":" << ply + 1 << ",\"move\":\"" << USI::move(b.move) << "\",\"matePly\":" << b.mate_ply
      << ",\"line\":\"" << detail::EscapeJson(detail::UsiLine(b.principal)) << "\"}";
  }
  o << "],\"variations\":[";
  for (std::size_t i = 0; i < r.verification.longest_lines.size(); ++i) { if (i) o << ','; o << '"' << detail::EscapeJson(detail::UsiLine(r.verification.longest_lines[i].moves)) << '"'; }
  o << "],\"unnecessarySquares\":[";
  for (std::size_t i = 0; i < r.verification.unnecessary_squares.size(); ++i) { if (i) o << ','; o << '"' << r.verification.unnecessary_squares[i] << '"'; }
  o << "],\"reasons\":[";
  for (std::size_t i = 0; i < r.verification.reasons.size(); ++i) { if (i) o << ','; o << '"' << detail::EscapeJson(r.verification.reasons[i]) << '"'; }
  o << "],\"title\":\"" << detail::EscapeJson(r.title) << "\",\"author\":\"" << detail::EscapeJson(r.author)
    << "\",\"notes\":\"" << detail::EscapeJson(r.notes) << "\",\"parentDiff\":\""
    << detail::EscapeJson(r.parent_diff) << "\",\"parentSimilarity\":" << r.parent_similarity
    << ",\"parentMatePly\":" << r.parent_mate_ply << ",\"extensionReason\":\""
    << detail::EscapeJson(r.extension_reason) << "\"}";
  return o.str();
}

inline bool SaveJson(const WorkRecord& record, Position& root, const std::string& filename) {
  std::ofstream out(filename, std::ios::binary | std::ios::app);
  if (!out) return false;
  out << ToJson(record, root) << '\n';
  return out.good();
}

inline std::string ExtractJsonString(const std::string& json, const std::string& key) {
  const std::string marker = "\"" + key + "\":\"";
  auto p = json.find(marker); if (p == std::string::npos) return {};
  p += marker.size(); std::string out; bool escaped = false;
  for (; p < json.size(); ++p) {
    const char c = json[p];
    if (escaped) { if (c == 'n') out += '\n'; else if (c == 'r') out += '\r'; else if (c == 't') out += '\t'; else out += c; escaped = false; }
    else if (c == '\\') escaped = true;
    else if (c == '"') break;
    else out += c;
  }
  return out;
}

inline bool LoadSfenFromJson(const std::string& filename, std::string& sfen) {
  std::ifstream in(filename, std::ios::binary); if (!in) return false;
  std::string line, last; while (std::getline(in, line)) if (!line.empty()) last = line;
  sfen = ExtractJsonString(last, "sfen"); return !sfen.empty();
}

}  // namespace komori::tsume

#endif  // KOMORI_TSUME_WORKBENCH_HPP_
