#include <cmath>
#include <map>
#include <optional>
#include <random>
#include <unordered_set>

#include "komoring_heights.hpp"
#include "path_keys.hpp"
#include "thread_initialization.hpp"
#include "tsume_generator.hpp"
#include "tsume_validator.hpp"
#include "tsume_workbench.hpp"
#include "typedefs.hpp"

#if defined(USER_ENGINE)

namespace {
/// 探索器。[0] は通常用、[1] は tsume_answer の合駒割引（下界）探索用、[2] は手順を取り出せなかった探索を
/// 空の置換表でやり直す用（RunDfpn）。置換表を分けて持つ。
komori::KomoringHeights g_searchers[3];
/// やり直し用の探索器 g_searchers[2] の置換表[MB]
constexpr std::uint64_t kRetrySearcherHashMb = 64;

/// 全ての探索器を option で初期化する（やり直し用は小さい置換表）
void InitSearchers(const komori::EngineOption& option) {
  const auto threads = static_cast<std::uint32_t>(Threads.size());
  g_searchers[0].Init(option, threads);
  g_searchers[1].Init(option, threads);
  komori::EngineOption retry = option;
  retry.hash_mb = std::min(option.hash_mb, kRetrySearcherHashMb);
  g_searchers[2].Init(retry, threads);
}
komori::KomoringHeights* g_active_searcher = &g_searchers[0];
komori::KomoringHeights& Searcher() { return *g_active_searcher; }
komori::EngineOption g_option;
std::atomic_bool g_path_key_init_flag;

komori::NodeState g_search_result = komori::NodeState::kUnknown;

/// tsume_generate / tsume_batch_generate 実行中に checkmate/bestmove 出力を抑制するフラグ
bool g_tsume_gen_silent = false;

/// 局面が OR node っぽいかどうかを調べる。困ったら OR node として処理する。
bool IsPosOrNode(const Position& root_pos) {
  const Color us = root_pos.side_to_move();
  const Color them = ~us;

  if (root_pos.king_square(us) == SQ_NB) {
    return true;
  } else if (root_pos.king_square(them) == SQ_NB) {
    return false;
  }

  if (root_pos.in_check() && g_option.root_is_and_node_if_checked) {
    return false;
  }
  return true;
}

enum class LoseKind {
  kTimeout,
  kNoMate,
  kMate,
};

void PrintResult(bool is_mate_search, LoseKind kind, const std::string& pv_moves = "resign") {
  if (g_tsume_gen_silent) return;

  if (is_mate_search) {
    switch (kind) {
      case LoseKind::kTimeout:
        sync_cout << "checkmate timeout" << sync_endl;
        break;
      case LoseKind::kNoMate:
        sync_cout << "checkmate nomate" << sync_endl;
        break;
      default:
        sync_cout << "checkmate " << pv_moves << sync_endl;
    }
  }
  // `go` モードの場合は KomoringHeights::Search() 内で出力済み
}

// -----------------------------------------------------------------------
// 完全作解答モード（df-pn ベース）
//
// 全幅検証（tsume_verify）は長手数で現実的な時間に終わらないため、KomoringHeights の
// df-pn を部分問題の判定に使う。df-pn 自体は無駄合を有効な応手として数えるので、
// その手数は詰将棋ルールの手数の上界にしかならない。そこで
//   1. 玉方の打ち合（王手している飛び駒と玉の間への打）は、取った後に取った駒を
//      使わずに詰むなら無駄合として応手から外す
//   2. 玉方ノードでは残った応手の詰み手数を上界の大きい順に再帰的に求め、最長を選ぶ
//      （上界が現在の最長以下になった時点で打ち切る）
// として詰将棋ルールでの解を求め、作意（なければ求めた解）上の最終手以外の攻方手番で
// 他の王手が残り手数以内に詰むかを調べて余詰を判定する。
// -----------------------------------------------------------------------

struct DfpnOutcome {
  komori::NodeState state{komori::NodeState::kUnknown};
  int len{-1};  // 証明された手数（下界モードでは合駒を2手割り引いた手数）
  std::vector<Move> moves;
  bool min_proven{false};
};

/// 手順が合法な詰み手順か。final_check が false なら最終局面の応手の有無は調べない。
bool IsValidMatePath(Position& p, const std::vector<Move>& moves, bool or_root, bool no_drops = false,
                     bool final_check = true) {
  if (moves.size() % 2 != (or_root ? 1u : 0u)) return false;
  std::vector<StateInfo> st(moves.size());
  std::size_t made = 0;
  bool valid = true;
  for (; made < moves.size(); ++made) {
    const Move m = moves[made];
    const bool attacker = (made % 2 == 0) == or_root;
    if (!p.pseudo_legal_s<true>(m) || !p.legal(m) || (attacker && !p.gives_check(m))) { valid = false; break; }
    p.do_move(m, st[made]);
  }
  if (valid && final_check) {
    // 無駄合判定中は、残る応手が王手駒と玉の間への打ち合だけなら詰み（df-pn が無駄合と判定済み）
    const Bitboard checkers = p.checkers();
    Bitboard between{};
    if (checkers.pop_count() == 1) {
      Bitboard tmp = checkers;
      between = between_bb(p.king_square(p.side_to_move()), tmp.pop());
    }
    for (const auto& ext : MoveList<LEGAL_ALL>(p)) {
      const bool futile_drop = komori::g_futile_interposition && is_drop(ext.move) && between.test(to_sq(ext.move));
      if (!(no_drops && is_drop(ext.move)) && !futile_drop) { valid = false; break; }
    }
  }
  while (made-- > 0) p.undo_move(moves[made]);
  return valid;
}

DfpnOutcome RunDfpn(const std::string& sfen, std::uint64_t time_ms, int max_len = 0, bool no_drops = false);

/// 読みの量の計測結果。空の置換表から df-pn で解いたときの結果と探索局面数
struct EffortResult {
  komori::NodeState state{komori::NodeState::kUnknown};
  std::uint64_t nodes{0};
};
EffortResult MeasureEffort(const std::string& sfen, std::uint64_t time_ms);

/// 途中で切れた PV を直す。pv の先頭から合法に指せる所まで進め、その局面から残り（proven_len まで）を
/// df-pn で解き直してつなぐ。つないだ手順が詰み手順になっていれば返す。
std::optional<std::vector<Move>> RepairPv(const std::string& sfen, const std::vector<Move>& pv, int proven_len,
                                          std::uint64_t time_ms) {
  Position q;
  StateListPtr qs(new StateList(1));
  q.set(sfen, &qs->back(), Threads.main());
  const bool or_root = IsPosOrNode(q);
  std::vector<StateInfo> st(pv.size());
  std::size_t k = 0;
  for (; k < pv.size(); ++k) {
    const Move m = pv[k];
    const bool attacker = (k % 2 == 0) == or_root;
    if (!q.pseudo_legal_s<true>(m) || !q.legal(m) || (attacker && !q.gives_check(m))) break;
    q.do_move(m, st[k]);
  }
  if (k == 0 || static_cast<int>(k) >= proven_len) return std::nullopt;
  const auto rest = RunDfpn(q.sfen(), time_ms, proven_len - static_cast<int>(k));
  if (rest.state != komori::NodeState::kProven) return std::nullopt;
  std::vector<Move> joined(pv.begin(), pv.begin() + static_cast<std::ptrdiff_t>(k));
  joined.insert(joined.end(), rest.moves.begin(), rest.moves.end());
  Position r;
  StateListPtr rs(new StateList(1));
  r.set(sfen, &rs->back(), Threads.main());
  if (!IsValidMatePath(r, joined, or_root)) return std::nullopt;
  return joined;
}

/// 局面を空の置換表から df-pn で解き、探索した局面数を返す（手番側が詰ませる側なら詰み、受ける側なら
/// 「詰まないこと」の証明に要した読みの量）。他の探索の置換表の影響を受けないよう、やり直し用の探索器を空にして使う。
EffortResult MeasureEffort(const std::string& sfen, std::uint64_t time_ms) {
  komori::g_discount_defender_drops = false;
  g_option.max_mate_len = 0;
  g_active_searcher = &g_searchers[2];
  Searcher().Clear();
  Searcher().UpdateOption(g_option);
  Position p;
  StateListPtr states(new StateList(1));
  p.set(sfen, &states->back(), Threads.main());
  Search::LimitsType limits;
  limits.mate = static_cast<int>(std::max<std::uint64_t>(1, time_ms));
  Time.reset();
  Threads.start_thinking(p, states, limits, false);
  Threads.main()->wait_for_search_finished();
  EffortResult r;
  r.state = g_search_result;
  r.nodes = Threads.nodes_searched();
  g_active_searcher = &g_searchers[0];
  return r;
}

/// df-pn を1回実行する。max_len > 0 ならその手数以内の詰みだけを探す。
DfpnOutcome RunDfpn(const std::string& sfen, std::uint64_t time_ms, int max_len, bool no_drops) {
  // no_drops: 下界モード。玉方の打ちを2手少なく数える（無駄合を除いた手数の下界）
  komori::g_discount_defender_drops = no_drops;
  const bool saved_futile = komori::g_futile_interposition;
  if (no_drops) komori::g_futile_interposition = false;  // 割引モードでは無駄合判定は不要
  g_option.max_mate_len = max_len;
  // 合駒あり／なしで結果の意味が違うので置換表を分ける。同じモード同士では置換表を使い回す
  // （証明は手順を並べ直して確認するので、別局面の証明が紛れても誤りにはならない）。
  g_active_searcher = &g_searchers[no_drops ? 1 : 0];
  Searcher().UpdateOption(g_option);
  Position p;
  auto search = [&](std::uint64_t ms) {
    StateListPtr states(new StateList(1));
    p.set(sfen, &states->back(), Threads.main());
    Search::LimitsType limits;
    limits.mate = static_cast<int>(std::max<std::uint64_t>(1, ms));
    Time.reset();
    Threads.start_thinking(p, states, limits, false);
    Threads.main()->wait_for_search_finished();
  };
  search(time_ms);
  DfpnOutcome out;
  out.state = g_search_result;
  if (out.state == komori::NodeState::kProven && no_drops) {
    // 下界モードでは PV を作らないので手数だけを使う
    out.len = static_cast<int>(Searcher().ProvenLen().Len());
    out.min_proven = Searcher().MinLengthProven();
  } else if (out.state == komori::NodeState::kProven) {
    out.moves = Searcher().BestMoves();
    out.len = static_cast<int>(out.moves.size());
    out.min_proven = Searcher().MinLengthProven();
    // 時間切れ間際に不正な証明が返ることがあるので、手順を並べ直して詰みを確認する
    if (!IsValidMatePath(p, out.moves, IsPosOrNode(p))) {
      const int proven_len = static_cast<int>(Searcher().ProvenLen().Len());
      auto pv = std::move(out.moves);
      out.moves.clear();
      out.min_proven = false;
      out.state = komori::NodeState::kUnknown;
      // 詰みは証明できても手順が途中で切れることがある（"Failed to detect PV"。無駄合判定や手数上限つきの探索で
      // 起きやすい）。切れた所から残りを解き直してつなぐ。
      if (auto repaired = RepairPv(sfen, pv, proven_len, time_ms)) {
        out.state = komori::NodeState::kProven;
        out.moves = std::move(*repaired);
        out.len = static_cast<int>(out.moves.size());
      } else {
        // 置換表を他の部分問題（手数上限や無駄合判定の手数が違う探索）と共有していることが原因のこともあるので、
        // 空の置換表の探索器でやり直す。
        g_option.max_mate_len = max_len;
        g_active_searcher = &g_searchers[2];
        Searcher().Clear();
        Searcher().UpdateOption(g_option);
        search(time_ms);
        if (g_search_result == komori::NodeState::kProven) {
          auto moves = Searcher().BestMoves();
          const int len2 = static_cast<int>(Searcher().ProvenLen().Len());
          const bool min2 = Searcher().MinLengthProven();
          if (!IsValidMatePath(p, moves, IsPosOrNode(p))) {
            auto fixed = RepairPv(sfen, moves, len2, time_ms);
            moves = fixed ? std::move(*fixed) : std::vector<Move>{};
          }
          if (!moves.empty()) {
            out.state = komori::NodeState::kProven;
            out.len = static_cast<int>(moves.size());
            out.min_proven = min2;
            out.moves = std::move(moves);
          }
        } else if (g_search_result == komori::NodeState::kDisproven ||
                   g_search_result == komori::NodeState::kRepetition) {
          out.state = g_search_result;  // 空の置換表では詰まなかった（元の証明が誤り）
        }
      }
    }
  }
  komori::g_discount_defender_drops = false;
  komori::g_futile_interposition = saved_futile;
  g_active_searcher = &g_searchers[0];
  if (out.state == komori::NodeState::kUnknown) {
    sync_cout << "info string [tsume_answer] unresolved " << sfen << " max_len=" << max_len
              << (no_drops ? " no_drops" : "") << sync_endl;
  }
  return out;
}

bool HasSurplusAfter(Position& root, const std::vector<Move>& line) {
  std::vector<StateInfo> st(line.size());
  for (std::size_t i = 0; i < line.size(); ++i) root.do_move(line[i], st[i]);
  const bool surplus = root.hand_of(BLACK) != HAND_ZERO;
  for (auto it = line.rbegin(); it != line.rend(); ++it) root.undo_move(*it);
  return surplus;
}

/// false なら tsume_answer で余詰検証（作意途中の別の王手の探索）を省き、解答だけを求める
bool g_answer_check_alternatives = true;

const char* NodeStateName(komori::NodeState s) {
  switch (s) {
    case komori::NodeState::kProven: return "mate";
    case komori::NodeState::kDisproven: return "nomate";
    case komori::NodeState::kRepetition: return "repetition";
    default: return "unknown";
  }
}

/// 詰将棋ルールで組み立てた解答手順
struct AnswerLine {
  std::vector<Move> moves;
  bool surplus{false};  ///< 詰め上がりで攻方の持駒が余る
  bool ok{false};       ///< 手順を組み立てられた
};

/// 変同（同手数・駒余りなしの応手が複数ある玉方手番）
struct Hendou {
  int ply;                       ///< 手目（1 始まり）
  std::vector<Move> prefix;      ///< その手番までの手順
  std::vector<AnswerLine> lines; ///< 同手数の各応手からの手順
};

/// 同手数・駒余りなしで並んだ玉方の応手の優先度（大きいほど優先）。攻方の駒を取る手（大駒ほど優先）、
/// 次に合駒でない手、最後に安い駒の打ち合。どの合駒でも同じ手順で詰むなら解答は最も安い駒で示す
/// （生成順のままだと飛車合が選ばれ、不自然な解答になる）。
int ReplyRank(const Position& p, Move m) {
  static constexpr int kValue[] = {0, 1, 2, 3, 4, 6, 7, 5, 0};  // -, 歩, 香, 桂, 銀, 角, 飛, 金, 玉
  int rank = 0;
  if (!is_drop(m) && p.piece_on(to_sq(m)) != NO_PIECE) {
    const PieceType pt = raw_type_of(p.piece_on(to_sq(m)));
    rank += 100 + kValue[pt] * 10 + (type_of(p.piece_on(to_sq(m))) != pt ? 5 : 0);
  }
  if (is_drop(m)) rank -= kValue[move_dropped_piece(m)];
  else rank += 1;
  return rank;
}

/// 解答木のノード。攻方の手の子は玉方の応手、玉方の手の子は攻方の詰め手。
struct TreeNode {
  Move move{MOVE_NONE};
  int mate{0};             ///< この手を指した後、詰みまでの手数（詰め上がりの手は 0）
  bool surplus{false};     ///< この手以降、攻方が持駒を余らせて詰められる
  bool cut{false};         ///< 予算切れで、この手以降を展開していない
  bool unknown{false};     ///< 時間内に詰むか判定できなかった手（mate は -1。木が不完全なことを示す）
  std::vector<Move> also;  ///< 同じ升への別の駒の合で、続きが全く同じもの（安い順）
  std::vector<TreeNode> next;
};

/// 解答木の予算（user tsume_answer_tree <max_nodes> [ms]）。max_nodes が 0 なら木を出力しない。
/// ms が 0 なら tsume_answer の全体 df-pn ms を使う。解答手順（usi/answer）は予算に関係なく必ず展開する。
std::size_t g_tree_max_nodes = 300;
std::uint64_t g_tree_ms = 0;

void WriteTree(std::ostream& os, const std::vector<TreeNode>& nodes) {
  os << '[';
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    if (i) os << ',';
    const TreeNode& n = nodes[i];
    os << "{\"usi\":\"" << USI::move(n.move) << "\",\"mate\":" << n.mate;
    if (!n.also.empty()) {
      os << ",\"also\":[";
      for (std::size_t j = 0; j < n.also.size(); ++j) os << (j ? "," : "") << '"' << USI::move(n.also[j]) << '"';
      os << ']';
    }
    if (n.surplus) os << ",\"surplus\":true";
    if (n.cut) os << ",\"cut\":true";
    if (n.unknown) os << ",\"unknown\":true";
    if (!n.next.empty()) {
      os << ",\"next\":";
      WriteTree(os, n.next);
    }
    os << '}';
  }
  os << ']';
}

/// RunAnswer の入力
struct AnswerParams {
  std::uint64_t node_ms{3000};             ///< 部分問題1つあたりの df-pn 時間
  std::uint64_t raw_ms{30000};             ///< 全体の df-pn 時間
  std::vector<std::string> intended_usi;   ///< 作意（空なら求めた解で余詰を調べる）
  bool check_alternatives{true};           ///< 余詰を調べる
  std::size_t tree_max_nodes{0};           ///< 解答木の最大ノード数（0: 木を作らない）
  std::uint64_t tree_ms{0};                ///< 解答木の時間（0: raw_ms）
  int max_len{0};                          ///< >0 なら、この手数以内の詰みだけを探す（生成用の打ち切り）
  /// >=0 なら、余詰を調べるのは作意の最初の alt_check_plies 手（攻方手番）までにする。逆算で後半が検証済みの
  /// 作意と同じときに使う（同じ局面・同じ残り手数なので、後半の余詰は調べ直さなくてよい）。
  int alt_check_plies{-1};
  /// >0 なら全体の時間上限[ms]。超えたら残りの部分問題は「判定できなかった」として扱い、すぐに終える
  /// （同手数の応手が多いと解答の組み立てで部分問題が爆発的に増えることがあるため。生成用）
  std::uint64_t budget_ms{0};
  /// true なら最初の余詰（または判定できない分岐）が見つかった所で余詰の検査をやめる（完全作かどうかだけ知りたいとき）
  bool stop_at_first_alternative{false};
};

/// RunAnswer の結果のうち、生成器が使う部分
struct AnswerSummary {
  bool valid{false};                 ///< 局面が詰将棋として有効
  std::string sfen;                  ///< 完全駒集合を補った SFEN
  komori::NodeState status{komori::NodeState::kUnknown};
  int mate_ply{-1};                  ///< 無駄合を除いた df-pn の手数
  bool min_proven{false};
  bool answer_ok{false};
  std::vector<Move> answer;          ///< 詰将棋ルールで組み立てた解答手順
  bool answer_surplus{false};
  std::vector<Hendou> hendou;        ///< 変同
  struct Alternative {
    int ply;                         ///< 手目（1 始まり）
    Move move;
    std::string kind;                ///< shorter / alternative / promotion-nonlimited / unknown
    int mate_ply;
  };
  std::vector<Alternative> alternatives;
  int alternative_count{0}, unresolved_count{0};
  bool surplus{false}, length_ok{false}, perfect{false};
  bool over_budget{false};           ///< 時間上限に達して打ち切った
  std::uint64_t dfpn_calls{0};
  long long time_ms{0};
};

/// 詰将棋ルールで解き、余詰を調べる。tsume_answer の JSON（info string を除く本体）を返す。
std::string RunAnswer(const std::string& input_sfen, const AnswerParams& params, AnswerSummary* summary = nullptr) {
  const std::uint64_t node_ms = params.node_ms, raw_ms = params.raw_ms;
  const std::vector<std::string>& intended_usi = params.intended_usi;
  AnswerSummary local_summary;
  AnswerSummary& sum = summary ? *summary : local_summary;
  sum = AnswerSummary{};

  bool double_king = false;
  {
    Position probe;
    StateListPtr probe_states(new StateList(1));
    probe.set(input_sfen, &probe_states->back(), Threads.main());
    double_king = probe.king_square(probe.side_to_move()) != SQ_NB;
  }
  const std::string sfen = komori::detail::CompleteDefenderReserve(input_sfen, double_king);
  sum.sfen = sfen;
  std::ostringstream json;
  json << "{\"sfen\":\"" << sfen << "\"";

  Position root;
  StateListPtr root_states(new StateList(1));
  root.set(sfen, &root_states->back(), Threads.main());
  if (const auto err = komori::ValidateTsumePosition(root); !err.empty()) {
    json << ",\"status\":\"invalid\",\"error\":\"" << komori::tsume::detail::EscapeJson(err) << "\"}";
    return json.str();
  }
  sum.valid = true;

  const auto saved_option = g_option;
  const bool saved_silent = g_tsume_gen_silent;
  komori::EngineOption quiet = g_option;
  quiet.silent = true;
  quiet.pv_interval = std::numeric_limits<std::uint64_t>::max() / 2;
  quiet.post_search_level = komori::PostSearchLevel::kMinLength;
  quiet.root_is_and_node_if_checked = true;
  g_option = quiet;
  InitSearchers(quiet);
  g_tsume_gen_silent = true;

  const auto start = std::chrono::steady_clock::now();
  // 無駄合を応手として数えない df-pn で解く（詰将棋ルールでの最短手数・最長抵抗）
  komori::g_futile_interposition = true;
  std::uint64_t dfpn_calls = 0;
  bool over_budget = false;
  auto out_of_budget = [&]() {
    if (params.budget_ms > 0 && !over_budget &&
        std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(params.budget_ms))
      over_budget = true;
    return over_budget;
  };
  auto dfpn = [&](const std::string& s, std::uint64_t ms, int max_len) {
    if (out_of_budget()) return DfpnOutcome{};
    ++dfpn_calls;
    auto out = RunDfpn(s, ms, max_len);
    if (out.state == komori::NodeState::kUnknown) out = RunDfpn(s, ms * 4, max_len);
    return out;
  };

  // 上限なしの探索は無駄合判定用の局面 V にも上限がなくなって遅い。そこでまず無駄合判定なしの df-pn で
  // 手数の上界（無駄合も応手に数えた手数）を求め、その上限で無駄合判定ありの探索をする。
  // 最短性（それより短い詰みがないこと）は MinLength の余詰探索で残り時間の範囲で証明する。
  DfpnOutcome solved;
  bool uncertain = false;
  {
    komori::g_futile_interposition = false;
    const auto upper = RunDfpn(sfen, raw_ms / 4, params.max_len);
    ++dfpn_calls;
    // 無駄合判定なしの結果（無駄合を応手に数えた不詰など）が混ざらないよう置換表を消す
    g_searchers[0].Clear();
    komori::g_futile_interposition = true;
    const int bound = upper.state == komori::NodeState::kProven ? static_cast<int>(upper.moves.size())
                                                                 : params.max_len;
    komori::g_futile_probe_len = bound > 0 ? bound : 31;  // 解答の組み立て直しの上限に使う
    solved = dfpn(sfen, raw_ms, bound);
    uncertain = solved.state == komori::NodeState::kProven && !solved.min_proven;
  }
  if (uncertain && solved.state == komori::NodeState::kProven) json << ",\"minLengthUncertain\":true";
  const int mate_ply = solved.state == komori::NodeState::kProven ? static_cast<int>(solved.moves.size()) : -1;
  json << ",\"status\":\"" << NodeStateName(solved.state) << "\",\"matePly\":" << mate_ply
       << ",\"minLengthProven\":" << (solved.min_proven ? "true" : "false")
       << ",\"usi\":\"" << komori::ToString(solved.moves) << "\"";

  // 玉方は最長手順を選び、同手数なら攻方の持駒が余らない手順を選ぶ（詰将棋ルール）。
  // df-pn の手順はこのタイブレークをしないので、玉方手番ごとに最長の応手を全て調べ直して組み立てる。
  std::vector<Hendou> hendou;
  // 打ち合 m（玉方手番の pos で）が無駄合か: 取って駒を返した局面が詰むか
  auto is_futile_drop = [&](Position& p, Move m) {
    if (!is_drop(m)) return false;
    const Bitboard checkers = p.checkers();
    if (checkers.pop_count() != 1) return false;
    Bitboard tmp = checkers;
    if (!between_bb(p.king_square(p.side_to_move()), tmp.pop()).test(to_sq(m))) return false;
    StateInfo s1;
    p.do_move(m, s1);
    bool futile = false;
    for (const auto& ext : MoveList<LEGAL_ALL>(p)) {
      const Move c = ext.move;
      if (is_drop(c) || to_sq(c) != to_sq(m) || !p.gives_check(c)) continue;
      StateInfo s2;
      p.do_move(c, s2);
      const PieceType pr = raw_type_of(p.state()->capturedPiece);
      p.steal_hand(pr);
      const std::string v = p.sfen();
      p.give_hand(pr);
      p.undo_move(c);
      if (dfpn(v, node_ms, komori::g_futile_probe_len).state == komori::NodeState::kProven) { futile = true; break; }
    }
    p.undo_move(m);
    return futile;
  };
  std::function<AnswerLine(Position&, int, std::vector<Move>&)> build_line =
      [&](Position& p, int remaining, std::vector<Move>& prefix) -> AnswerLine {
    AnswerLine out;
    if (remaining <= 0) {
      out.ok = true;
      out.surplus = p.hand_of(BLACK) != HAND_ZERO;
      return out;
    }
    const bool or_node = remaining % 2 == 1;
    if (or_node && remaining == 1) {
      // 攻方の最終手: 詰ませる手を全て調べる。駒を余らせて詰む手が1つでもあれば、この変化は駒余り
      // （玉方は攻方に持駒を全部使わせるように逃げなければならない）。解答には駒余りのない詰め手を使う。
      std::vector<Move> clean_mates, surplus_mates;
      for (const auto& ext : MoveList<LEGAL_ALL>(p)) {
        const Move m = ext.move;
        if (!p.gives_check(m)) continue;
        StateInfo st;
        p.do_move(m, st);
        const bool mate = dfpn(p.sfen(), node_ms, 1).state == komori::NodeState::kProven;
        const bool surplus = p.hand_of(BLACK) != HAND_ZERO;
        p.undo_move(m);
        if (mate) (surplus ? surplus_mates : clean_mates).push_back(m);
      }
      if (clean_mates.empty() && surplus_mates.empty()) return out;
      out.ok = true;
      out.surplus = !surplus_mates.empty();
      out.moves = {clean_mates.empty() ? surplus_mates.front() : clean_mates.front()};
      return out;
    }
    if (or_node) {
      const auto d = dfpn(p.sfen(), node_ms, remaining);
      if (d.state != komori::NodeState::kProven || d.moves.empty()) return out;
      const Move m = d.moves.front();
      StateInfo st;
      p.do_move(m, st);
      prefix.push_back(m);
      auto child = build_line(p, remaining - 1, prefix);
      prefix.pop_back();
      p.undo_move(m);
      if (!child.ok) return out;
      out = child;
      out.moves.insert(out.moves.begin(), m);
      return out;
    }
    // 玉方手番: 無駄合を除く各応手の正確な手数を求め、最長のものを残す
    std::vector<Move> longest;
    for (const auto& ext : MoveList<LEGAL_ALL>(p)) {
      const Move m = ext.move;
      if (is_futile_drop(p, m)) continue;
      StateInfo st;
      p.do_move(m, st);
      const auto d = dfpn(p.sfen(), node_ms, remaining - 1);
      p.undo_move(m);
      if (d.state == komori::NodeState::kProven && static_cast<int>(d.moves.size()) == remaining - 1) {
        longest.push_back(m);
      }
    }
    // 同手数・駒余りなしで並んだときの優先順（ReplyRank）
    auto reply_rank = [&](Move m) { return ReplyRank(p, m); };
    std::stable_sort(longest.begin(), longest.end(), [&](Move a, Move b) { return reply_rank(a) > reply_rank(b); });
    std::vector<AnswerLine> lines;
    for (const Move m : longest) {
      StateInfo st;
      p.do_move(m, st);
      prefix.push_back(m);
      auto child = build_line(p, remaining - 1, prefix);
      prefix.pop_back();
      p.undo_move(m);
      if (!child.ok) continue;
      child.moves.insert(child.moves.begin(), m);
      lines.push_back(std::move(child));
    }
    if (lines.empty()) return out;
    // 駒余りのない手順を優先する
    std::stable_partition(lines.begin(), lines.end(), [](const AnswerLine& l) { return !l.surplus; });
    const auto clean = std::count_if(lines.begin(), lines.end(), [](const AnswerLine& l) { return !l.surplus; });
    // 玉方最終手（どの応手にも1手で詰む）の違いは変同として数えない
    if (clean >= 2 && remaining > 2) {
      std::vector<AnswerLine> same(lines.begin(), lines.begin() + clean);
      hendou.push_back(Hendou{static_cast<int>(prefix.size()) + 1, prefix, std::move(same)});
    }
    return lines.front();
  };

  // 解答手順を組み立てる。組み立てられなければ df-pn の手数は誤り（無駄合判定が手数上限に依存するため、
  // まれに短すぎる手数が返る）なので、2手ずつ長くして組み立て直す。
  AnswerLine answer;
  int answer_ply = mate_ply;
  if (solved.state == komori::NodeState::kProven) {
    for (; answer_ply <= std::max(mate_ply, komori::g_futile_probe_len) + 4; answer_ply += 2) {
      std::vector<Move> prefix;
      hendou.clear();
      answer = build_line(root, answer_ply, prefix);
      if (answer.ok) break;
    }
    if (answer.ok && answer_ply != mate_ply) json << ",\"lengthCorrectedFrom\":" << mate_ply;
  }
  if (answer.ok) {
    json << ",\"answerPly\":" << answer.moves.size();
    json << ",\"answer\":\"" << komori::ToString(answer.moves) << "\",\"answerSurplus\":"
         << (answer.surplus ? "true" : "false");
  }
  json << ",\"hendou\":[";
  for (std::size_t i = 0; i < hendou.size(); ++i) {
    if (i) json << ',';
    json << "{\"ply\":" << hendou[i].ply << ",\"prefix\":\"" << komori::ToString(hendou[i].prefix)
         << "\",\"lines\":[";
    for (std::size_t j = 0; j < hendou[i].lines.size(); ++j) {
      if (j) json << ',';
      json << '"' << komori::ToString(hendou[i].lines[j].moves) << '"';
    }
    json << "]}";
  }
  json << "]";

  // 解答木: 解答手順を1本の直線でなく木で示す。
  //   攻方手番: 残り手数以内に詰む王手を全て（無駄合は応手に数えない）
  //   玉方手番: 無駄合を除く最長の応手。駒余りにならない応手があればそれだけ。
  //             同じ升への合で続きが全く同じものは、最も安い駒の1つにまとめて also に並べる
  // 各手番で解答手順の手を先頭に置き、解答手順は予算に関係なく展開する。
  if (answer.ok && params.tree_max_nodes > 0) {
    std::size_t tree_nodes = 0, tree_unresolved = 0;
    bool tree_truncated = false;
    const auto tree_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(params.tree_ms ? params.tree_ms : raw_ms);
    auto out_of_budget = [&]() {
      if (tree_nodes >= params.tree_max_nodes || std::chrono::steady_clock::now() >= tree_deadline) {
        tree_truncated = true;
        return true;
      }
      return false;
    };
    using MainIt = std::vector<Move>::const_iterator;
    const MainIt main_end = answer.moves.cend();
    std::function<std::vector<TreeNode>(Position&, int, MainIt)> build_tree =
        [&](Position& p, int remaining, MainIt main_it) -> std::vector<TreeNode> {
      const Move main_move = main_it != main_end ? *main_it : MOVE_NONE;
      const bool or_node = remaining % 2 == 1;
      // 候補を集める（解答手順の手を先頭に）
      // 手と、その後の詰みまでの手数（kUnknownLen: 時間内に判定できなかった）
      constexpr int kUnknownLen = -2;
      std::vector<std::pair<Move, int>> cand;
      const auto settled = [](komori::NodeState st) {
        return st == komori::NodeState::kProven || st == komori::NodeState::kDisproven ||
               st == komori::NodeState::kRepetition;
      };
      for (const auto& ext : MoveList<LEGAL_ALL>(p)) {
        const Move m = ext.move;
        if (or_node && !p.gives_check(m)) continue;
        if (!or_node && is_futile_drop(p, m)) continue;
        StateInfo st;
        p.do_move(m, st);
        int len = -1;
        if (or_node && remaining == 1) {
          const auto st1 = dfpn(p.sfen(), node_ms, 1).state;
          if (st1 == komori::NodeState::kProven) len = 0;
          else if (!settled(st1)) len = kUnknownLen;
        } else if (or_node) {
          // 残り手数以内に詰むか。まず合駒割引の軽い探索で否定を試みる
          const std::string s = p.sfen();
          const auto lower = out_of_budget() ? DfpnOutcome{} : RunDfpn(s, node_ms, remaining - 1, true);
          ++dfpn_calls;
          if (lower.state != komori::NodeState::kDisproven && lower.state != komori::NodeState::kRepetition) {
            const auto d = dfpn(s, node_ms, remaining - 1);
            if (d.state == komori::NodeState::kProven && !d.moves.empty()) len = static_cast<int>(d.moves.size());
            else if (!settled(d.state)) len = kUnknownLen;
          }
        } else {
          // 玉方: 残り手数ちょうどで詰む応手が最長。詰まない・判定できない応手は木が不完全なので unknown で残す
          const auto d = dfpn(p.sfen(), node_ms, remaining - 1);
          if (d.state == komori::NodeState::kProven) {
            if (static_cast<int>(d.moves.size()) == remaining - 1) len = remaining - 1;
          } else {
            len = kUnknownLen;
          }
        }
        p.undo_move(m);
        if (len >= 0 || len == kUnknownLen) cand.emplace_back(m, len);
      }
      std::stable_sort(cand.begin(), cand.end(), [&](const auto& a, const auto& b) {
        if ((a.first == main_move) != (b.first == main_move)) return a.first == main_move;
        if ((a.second == kUnknownLen) != (b.second == kUnknownLen)) return b.second == kUnknownLen;
        if (or_node) return a.second < b.second;  // 短い詰みを先に
        return ReplyRank(p, a.first) > ReplyRank(p, b.first);
      });

      std::vector<TreeNode> out;
      for (const auto& [m, len] : cand) {
        const bool on_main = m == main_move;
        if (!on_main && out_of_budget()) break;
        TreeNode n;
        n.move = m;
        n.mate = len;
        ++tree_nodes;
        if (len == kUnknownLen) {
          n.mate = -1;
          n.unknown = true;
          ++tree_unresolved;
          out.push_back(std::move(n));
          continue;
        }
        StateInfo st;
        p.do_move(m, st);
        if (len == 0) {
          n.surplus = p.hand_of(BLACK) != HAND_ZERO;
        } else if (!on_main && out_of_budget()) {
          n.cut = true;
        } else {
          n.next = build_tree(p, len, on_main ? main_it + 1 : main_end);
          if (n.next.empty()) n.cut = true;
          // 攻方の手: 玉方が駒余りを避けられないときだけ駒余り。玉方の手: 攻方が余らせて詰められれば駒余り
          // 判定できなかった手は駒余りの判定に使わない
          const auto is_surplus = [](const TreeNode& c) { return c.surplus || c.unknown; };
          const auto known_surplus = [](const TreeNode& c) { return c.surplus && !c.unknown; };
          const bool any_known =
              std::any_of(n.next.begin(), n.next.end(), [](const TreeNode& c) { return !c.unknown; });
          n.surplus = any_known && (or_node ? std::all_of(n.next.begin(), n.next.end(), is_surplus)
                                            : std::any_of(n.next.begin(), n.next.end(), known_surplus));
        }
        p.undo_move(m);
        out.push_back(std::move(n));
      }
      if (!or_node && !out.empty()) {
        // 駒余りにならない応手があれば、駒余りになる応手は玉方は選ばない
        if (std::any_of(out.begin(), out.end(), [](const TreeNode& c) { return !c.surplus && !c.unknown; })) {
          out.erase(std::remove_if(out.begin(), out.end(),
                                   [&](const TreeNode& c) { return c.surplus && c.move != main_move; }),
                    out.end());
        }
        // 同じ升への合で続きが同じものをまとめる（並びは ReplyRank 順なので先頭が最も安い駒）
        std::vector<TreeNode> merged;
        std::vector<std::string> keys;
        for (auto& c : out) {
          std::string key;
          if (is_drop(c.move) && !c.unknown) {
            std::ostringstream os;
            WriteTree(os, c.next);
            key = std::to_string(static_cast<int>(to_sq(c.move))) + (c.surplus ? "s" : "") + (c.cut ? "c" : "") +
                  os.str();
          }
          const auto hit = key.empty() ? keys.end() : std::find(keys.begin(), keys.end(), key);
          if (hit != keys.end()) {
            merged[hit - keys.begin()].also.push_back(c.move);
          } else {
            keys.push_back(key);
            merged.push_back(std::move(c));
          }
        }
        out = std::move(merged);
      }
      return out;
    };
    const int tree_ply = static_cast<int>(answer.moves.size());
    const auto tree = build_tree(root, tree_ply, answer.moves.cbegin());
    json << ",\"tree\":{\"plies\":" << tree_ply << ",\"nodes\":" << tree_nodes
         << ",\"truncated\":" << (tree_truncated ? "true" : "false") << ",\"unresolved\":" << tree_unresolved
         << ",\"moves\":";
    WriteTree(json, tree);
    json << "}";
  }

  // 作意の検査
  std::vector<Move> intended;
  bool intended_legal = !intended_usi.empty();
  {
    std::vector<StateInfo> st(intended_usi.size());
    for (std::size_t i = 0; i < intended_usi.size(); ++i) {
      const Move m = USI::to_move(root, intended_usi[i]);
      if (m == MOVE_NONE) { intended_legal = false; break; }
      intended.push_back(m);
      root.do_move(m, st[i]);
    }
    std::string final_sfen = root.sfen();
    for (auto it = intended.rbegin(); it != intended.rend(); ++it) root.undo_move(*it);
    if (intended_legal) intended_legal = IsValidMatePath(root, intended, true, false, false);
    if (intended_legal) {
      // 最終局面は、応手が無いか全て無駄合であること（玉方手番で 0 手詰）
      intended_legal = dfpn(final_sfen, node_ms, 1).state == komori::NodeState::kProven;
    }
    if (!intended_legal) intended.clear();
  }
  if (!intended_usi.empty()) {
    json << ",\"intendedPly\":" << intended_usi.size()
         << ",\"intendedLegal\":" << (intended_legal ? "true" : "false")
         << ",\"sameAsIntended\":" << (intended_legal && answer.moves == intended ? "true" : "false");
  }

  // 余詰を調べる手順: 作意が正しく駒余りもなければ作意、それ以外は組み立てた解答
  const int final_ply = answer.ok ? static_cast<int>(answer.moves.size()) : mate_ply;
  const bool use_intended = intended_legal && static_cast<int>(intended.size()) == final_ply &&
                            !HasSurplusAfter(root, intended);
  const std::vector<Move>& line = use_intended ? intended : (answer.ok ? answer.moves : solved.moves);
  int alternatives = 0, unresolved = 0;
  json << ",\"checkedLine\":\"" << (use_intended ? "intended" : "answer") << "\",\"alternatives\":[";
  bool first = true;
  if (!line.empty()) {
    std::vector<StateInfo> st(line.size());
    for (std::size_t i = 0; i < line.size(); ++i) {
      const bool in_range = params.alt_check_plies < 0 || static_cast<int>(i) < params.alt_check_plies;
      const bool stopped = params.stop_at_first_alternative && alternatives + unresolved > 0;
      if (params.check_alternatives && in_range && !stopped && i % 2 == 0 && i + 1 < line.size()) {
        const int remaining = static_cast<int>(line.size() - i);
        for (const auto& ext : MoveList<LEGAL_ALL>(root)) {
          if (params.stop_at_first_alternative && alternatives + unresolved > 0) break;
          const Move m = ext.move;
          if (m == line[i] || !root.gives_check(m)) continue;
          StateInfo alt_st;
          root.do_move(m, alt_st);
          // 残り手数以内に詰むか（無駄合は数えない）。まず合駒割引の軽い探索で否定を試みる
          const std::string alt_sfen = root.sfen();
          const auto lower = out_of_budget() ? DfpnOutcome{} : RunDfpn(alt_sfen, node_ms, remaining - 1, true);
          ++dfpn_calls;
          DfpnOutcome d;
          if (lower.state == komori::NodeState::kDisproven || lower.state == komori::NodeState::kRepetition) {
            d = lower;
          } else {
            d = dfpn(alt_sfen, node_ms, remaining - 1);
          }
          root.undo_move(m);
          if (d.state == komori::NodeState::kDisproven || d.state == komori::NodeState::kRepetition) continue;
          std::string kind;
          int alt_len = -1;
          // 作意と同じ升への成・不成違いは余詰ではなく非限定として扱う
          const bool promotion_variant = !is_drop(m) && !is_drop(line[i]) && from_sq(m) == from_sq(line[i]) &&
                                         to_sq(m) == to_sq(line[i]);
          if (d.state != komori::NodeState::kProven) { kind = "unknown"; ++unresolved; }
          else {
            alt_len = static_cast<int>(d.moves.size()) + 1;
            if (promotion_variant) kind = "promotion-nonlimited";
            else { kind = alt_len < remaining ? "shorter" : "alternative"; ++alternatives; }
          }
          sum.alternatives.push_back({static_cast<int>(i) + 1, m, kind, alt_len});
          if (!first) json << ',';
          first = false;
          std::vector<Move> alt_line{m};
          alt_line.insert(alt_line.end(), d.moves.begin(), d.moves.end());
          json << "{\"ply\":" << i + 1 << ",\"move\":\"" << USI::move(m) << "\",\"kind\":\"" << kind
               << "\",\"matePly\":" << alt_len << ",\"line\":\"" << komori::ToString(alt_line) << "\"}";
        }
      }
      root.do_move(line[i], st[i]);
    }
    for (auto it = line.rbegin(); it != line.rend(); ++it) root.undo_move(*it);
  }
  json << "]";
  komori::g_futile_interposition = false;

  const bool surplus = !line.empty() && HasSurplusAfter(root, line);
  const bool length_ok = final_ply >= 0 && solved.min_proven && answer.ok && final_ply == mate_ply &&
                         (intended_usi.empty() || (intended_legal && final_ply == static_cast<int>(intended.size())));
  const bool perfect = params.check_alternatives && length_ok && alternatives == 0 && unresolved == 0 && !surplus &&
                       !over_budget;
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start).count();
  json << ",\"alternativeCount\":" << alternatives << ",\"unresolvedCount\":" << unresolved
       << ",\"pieceSurplus\":" << (surplus ? "true" : "false")
       << ",\"lengthMatchesIntended\":" << (length_ok ? "true" : "false")
       << ",\"alternativesChecked\":" << (params.check_alternatives ? "true" : "false")
       << ",\"perfect\":" << (perfect ? "true" : "false") << (over_budget ? ",\"overBudget\":true" : "")
       << ",\"dfpnCalls\":" << dfpn_calls
       << ",\"timeMs\":" << elapsed << "}";

  g_tsume_gen_silent = saved_silent;
  g_option = saved_option;
  // 無駄合ルールで書いた置換表を通常の探索で使わないよう作り直す
  g_searchers[0].Init(saved_option, static_cast<std::uint32_t>(Threads.size()));

  sum.status = solved.state;
  sum.mate_ply = mate_ply;
  sum.min_proven = solved.min_proven;
  sum.answer_ok = answer.ok;
  sum.answer = answer.moves;
  sum.answer_surplus = answer.surplus;
  sum.hendou = std::move(hendou);
  sum.alternative_count = alternatives;
  sum.unresolved_count = unresolved;
  sum.surplus = surplus;
  sum.length_ok = length_ok;
  sum.perfect = perfect;
  sum.over_budget = over_budget;
  sum.dfpn_calls = dfpn_calls;
  sum.time_ms = elapsed;
  return json.str();
}

//   user tsume_answer <部分問題1つあたりms> <全体のdf-pn ms> [作意USI手順...]
void AnswerTsume(Position& pos, std::istringstream& is) {
  AnswerParams params;
  std::string arg;
  if (is >> arg) params.node_ms = std::stoull(arg);
  if (is >> arg) params.raw_ms = std::stoull(arg);
  while (is >> arg) params.intended_usi.push_back(arg);
  params.check_alternatives = g_answer_check_alternatives;
  params.tree_max_nodes = g_tree_max_nodes;
  params.tree_ms = g_tree_ms;
  // RunAnswer は内部で sync_cout に書くので、ロックを取る前に結果を作る
  const std::string json = RunAnswer(pos.sfen(), params);
  sync_cout << "info string tsume_answer " << json << sync_endl;
}


// -----------------------------------------------------------------------
// 内部ヘルパー: 指定手数の詰将棋を count 問生成して found へ追加する
//
// 詰将棋ルール準拠:
//   - 攻め方は毎手王手のみ（OR ノードで王手のみ生成）
//   - 打ち歩詰め禁止（合法手生成で除外済み）
//   - 連続王手の千日手は攻め方の負け（repetition 検出）
//   - 受け方は最善手で応じる（AND ノードで全回避手評価）
// -----------------------------------------------------------------------
static std::string VerificationSignature(const komori::tsume::VerifyResult& r) {
  std::vector<std::string> branches, lines;
  for (const auto& b : r.attacks)
    branches.push_back(USI::move(b.move) + ":" + komori::tsume::detail::ProofName(b.proof) +
                       ":" + std::to_string(b.mate_ply));
  for (const auto& l : r.longest_lines) lines.push_back(komori::tsume::detail::UsiLine(l.moves));
  std::sort(branches.begin(), branches.end()); std::sort(lines.begin(), lines.end());
  std::ostringstream out;
  out << komori::tsume::detail::ProofName(r.proof) << ':' << r.mate_ply << ':' << r.unique << ':';
  for (const auto& x : branches) out << x << ';'; out << '|';
  for (const auto& x : lines) out << x << ';';
  return out.str();
}

static std::string IsomorphismSignature(const komori::tsume::VerifyResult& r) {
  std::vector<std::string> branches;
  for (const auto& b : r.attacks)
    branches.push_back(std::string(komori::tsume::detail::ProofName(b.proof)) + ":" +
                       std::to_string(b.mate_ply) + ":" + std::to_string(b.principal.size()));
  std::sort(branches.begin(), branches.end());
  std::vector<std::size_t> variation_lengths;
  for (const auto& l : r.longest_lines) variation_lengths.push_back(l.moves.size());
  std::sort(variation_lengths.begin(), variation_lengths.end());
  std::ostringstream out; out << komori::tsume::detail::ProofName(r.proof) << ':' << r.mate_ply
                              << ':' << r.unique << ':' << r.complete << '|';
  for (const auto& x : branches) out << x << ';'; out << '|';
  for (auto x : variation_lengths) out << x << ';';
  return out.str();
}

static bool VerifyIsomorphic(const std::string& sfen, const komori::tsume::VerifyOptions& options,
                             const std::string& wanted, komori::tsume::VerifyResult* result = nullptr) {
  Position p; StateListPtr states(new StateList(1)); p.set(sfen, &states->back(), Threads.main());
  if (!komori::ValidateTsumePosition(p).empty()) return false;
  komori::tsume::ExhaustiveVerifier verifier(options); auto checked = verifier.Run(p);
  if (!checked.complete || IsomorphismSignature(checked) != wanted) return false;
  if (result) *result = std::move(checked);
  return true;
}

// Normalize only through re-proven isomorphisms: maximize upward movement,
// then rightward movement, then consider a mirror under the documented tie-break.
static std::string CanonicalizeVerified(const std::string& sfen,
                                        const komori::tsume::VerifyOptions& options,
                                        const komori::tsume::VerifyResult& original) {
  std::istringstream in(sfen); std::string board_text, turn, hands, move_no;
  in >> board_text >> turn >> hands >> move_no;
  const std::string wanted = IsomorphismSignature(original);
  auto normalize = [&](komori::detail::SfenBoard board) {
    for (;;) {
      bool can = true; for (int f = 0; f < 9; ++f) if (!board[0][f].empty()) can = false;
      if (!can) break;
      auto next = komori::detail::TransformBoard(board, false, 0, 1);
      const std::string candidate = komori::detail::BuildSfenBoard(next) + " " + turn + " " + hands + " " + move_no;
      if (!VerifyIsomorphic(candidate, options, wanted)) break; board = std::move(next);
    }
    for (;;) {
      bool can = true; for (int r = 0; r < 9; ++r) if (!board[r][8].empty()) can = false;
      if (!can) break;
      auto next = komori::detail::TransformBoard(board, false, -1, 0);
      const std::string candidate = komori::detail::BuildSfenBoard(next) + " " + turn + " " + hands + " " + move_no;
      if (!VerifyIsomorphic(candidate, options, wanted)) break; board = std::move(next);
    }
    return board;
  };
  komori::detail::SfenBoard source; komori::detail::ParseSfenBoard(board_text, source);
  auto normal = normalize(source);
  auto mirrored = normalize(komori::detail::TransformBoard(source, true, 0, 0));
  const std::string ns = komori::detail::BuildSfenBoard(normal) + " " + turn + " " + hands + " " + move_no;
  const std::string ms = komori::detail::BuildSfenBoard(mirrored) + " " + turn + " " + hands + " " + move_no;
  const bool mirror_ok = VerifyIsomorphic(ms, options, wanted);
  if (!mirror_ok) return ns;
  auto priority = [](const komori::detail::SfenBoard& b) {
    int king = -1, major = 0;
    for (int r = 0; r < 9; ++r) for (int f = 0; f < 9; ++f) {
      if (b[r][f] == "k") king = f;
      if (b[r][f] == "R" || b[r][f] == "+R" || b[r][f] == "B" || b[r][f] == "+B") major += f;
    }
    return std::pair<int,int>{king, major};
  };
  const auto np = priority(normal), mp = priority(mirrored);
  if (mp > np) return ms; if (np > mp) return ns;
  return std::min(ns, ms);
}

// A piece is unnecessary only if removing it (and consequently restoring it
// to the defender reserve) preserves the complete bounded solution tree.
static void AnalyzeUnnecessaryPieces(const std::string& completed_sfen,
                                     const komori::tsume::VerifyOptions& options,
                                     komori::tsume::VerifyResult& original) {
  if (!original.complete) return;
  std::istringstream in(completed_sfen);
  std::string board_text, turn, hands, move_no; in >> board_text >> turn >> hands >> move_no;
  komori::detail::SfenBoard board; komori::detail::ParseSfenBoard(board_text, board);
  const std::string signature = VerificationSignature(original);
  for (int r = 0; r < 9; ++r) for (int f = 0; f < 9; ++f) {
    if (board[r][f].empty() || board[r][f] == "K" || board[r][f] == "k") continue;
    auto reduced = board; reduced[r][f].clear();
    std::string test_sfen = komori::detail::BuildSfenBoard(reduced) + " " + turn + " " + hands + " " + move_no;
    test_sfen = komori::detail::CompleteDefenderReserve(test_sfen, options.double_king);
    Position test; StateListPtr states(new StateList(1)); test.set(test_sfen, &states->back(), Threads.main());
    if (!komori::ValidateTsumePosition(test).empty()) continue;
    komori::tsume::ExhaustiveVerifier verifier(options); auto result = verifier.Run(test);
    original.nodes += result.nodes;
    if (result.complete && VerificationSignature(result) == signature) {
      original.unnecessary_piece = true;
      original.unnecessary_squares.push_back(std::to_string(9 - f) + char('a' + r));
    }
  }
}

// 審美惜しく不合格の局面（EV合格・変同1-3）を PerturbAndRetry 用にキャプチャする
// TryCandidate が審美却下時に書き込む。GenerateProblemsForMoves が読み出して活用する。
struct AestheticNearMiss {
  std::string sfen;
  int hendou_count = -1;
  int target_moves = 0;
  std::vector<std::string> solution;
  bool valid() const { return hendou_count >= 1 && hendou_count <= 3 && !sfen.empty(); }
  void clear() { sfen.clear(); hendou_count = -1; }
};
static AestheticNearMiss g_aesthetic_near_miss;

// 試す1個のSFEN候補をdf-pn+EV+aesthetic gateに通す共通ヘルパー
// 合格したら TsumeGeneratedProblem を返す。不合格や検証失敗なら nullopt。
static std::optional<komori::TsumeGeneratedProblem> TryCandidate(
    const std::string& new_sfen,
    const komori::tsume::VerifyOptions& verify_options,
    int target_moves,
    std::uint64_t time_limit_ms) {
  Position candidate; StateListPtr states(new StateList(1));
  candidate.set(new_sfen, &states->back(), Threads.main());
  if (!komori::ValidateTsumePosition(candidate).empty()) return std::nullopt;
  if (candidate.in_check()) return std::nullopt;

  Search::LimitsType limits;
  limits.mate = static_cast<int>(time_limit_ms / 3);
  Time.reset();
  Threads.start_thinking(candidate, states, limits, false);
  Threads.main()->wait_for_search_finished();

  if (g_search_result != komori::NodeState::kProven) {
    sync_cout << "info string [TC reject] dfpn-fail " << new_sfen << sync_endl;
    return std::nullopt;
  }
  const auto& bm = Searcher().BestMoves();
  if (static_cast<int>(bm.size()) != target_moves) {
    sync_cout << "info string [TC reject] ply=" << bm.size() << " want=" << target_moves
              << " " << new_sfen << sync_endl;
    return std::nullopt;
  }
  if (komori::tsume::HasSurplusAttackerHand(candidate, bm)) {
    sync_cout << "info string [TC reject] surplus-hand " << new_sfen << sync_endl;
    return std::nullopt;
  }

  {
    komori::tsume::VerifyOptions quick_opts;
    quick_opts.max_ply = target_moves;
    quick_opts.max_nodes = std::max<std::uint64_t>(1'500'000ULL,
        komori::detail::ComputeNodesLimit(target_moves));
    quick_opts.double_king = false;
    Position qp; StateListPtr qs(new StateList(1));
    qp.set(new_sfen, &qs->back(), Threads.main());
    komori::tsume::ExhaustiveVerifier qev(quick_opts);
    const auto qr = qev.Run(qp);
    if (qr.complete && (!qr.unique || qr.proof != komori::tsume::Proof::kMate ||
                        qr.mate_ply != target_moves)) {
      sync_cout << "info string [TC reject] quick-ev unique=" << qr.unique
                << " ply=" << qr.mate_ply << " " << new_sfen << sync_endl;
      return std::nullopt;
    }
  }

  Position verify_pos; StateListPtr vs(new StateList(1));
  verify_pos.set(new_sfen, &vs->back(), Threads.main());
  komori::tsume::ExhaustiveVerifier ev(verify_options);
  auto result = ev.Run(verify_pos);
  // complete=false かつ ply==target_moves の場合のみ再試行（パス発見済みだが完了できず）
  // ply=-1（パス未発見）は再試行しない: 250Mノードでも詰まる可能性があり非常に高コスト
  if (!result.complete && result.mate_ply == target_moves) {
    sync_cout << "info string [EV再試行] complete=0 ply=" << target_moves
              << " → 5倍ノードで再試行: " << new_sfen << sync_endl;
    komori::tsume::VerifyOptions retry_opts = verify_options;
    retry_opts.max_nodes = verify_options.max_nodes * 5;
    Position retry_pos2; StateListPtr rs2(new StateList(1));
    retry_pos2.set(new_sfen, &rs2->back(), Threads.main());
    komori::tsume::ExhaustiveVerifier ev2(retry_opts);
    const auto result2 = ev2.Run(retry_pos2);
    if (result2.complete) {
      // 再試行で完了: verify_pos を再初期化して result2 に差し替え
      verify_pos.set(new_sfen, &vs->back(), Threads.main());
      result = result2;
    }
    // complete=false のままなら result は初回のまま（その後の complete チェックで弾かれる）
  }
  // EV完了時のみ余剰駒チェック: EV未完了時は principal が不完全で誤strip を引き起こす
  if (result.complete && komori::tsume::HasSurplusAttackerHand(verify_pos, result.principal)) {
    // surplus-ev: 攻め方手持ちに使われない駒がある → stripped 局面で再試行
    const std::string stripped = komori::detail::StripSurplusAttackerHand(
        new_sfen, verify_pos, result.principal);
    if (!stripped.empty() && stripped != new_sfen) {
      sync_cout << "info string [surplus-ev strip] " << stripped << sync_endl;
      return TryCandidate(stripped, verify_options, target_moves, time_limit_ms);
    }
    sync_cout << "info string [TC reject] surplus-ev " << new_sfen << sync_endl;
    return std::nullopt;
  }
  if (!result.complete || result.proof != komori::tsume::Proof::kMate ||
      !result.unique || result.mate_ply != target_moves) {
    sync_cout << "info string [TC reject] ev fail complete=" << result.complete
              << " unique=" << result.unique << " ply=" << result.mate_ply << sync_endl;
    return std::nullopt;
  }

  AnalyzeUnnecessaryPieces(new_sfen, verify_options, result);
  if (result.unnecessary_piece) return std::nullopt;

  auto record = komori::tsume::MakeRecord(verify_pos, new_sfen, verify_options,
                                          std::move(result));
  if (!record.aesthetic_pass) {
    sync_cout << "info string [TryCandidate] 審美却下 hendou=" << record.verification.hendou_count
              << " " << new_sfen << sync_endl;
    // 変同が少なく EV 合格の局面は近傍摂動の種として保存
    if (record.verification.complete && record.verification.unique &&
        record.verification.proof == komori::tsume::Proof::kMate &&
        record.verification.mate_ply == target_moves &&
        record.verification.hendou_count >= 1 && record.verification.hendou_count <= 3) {
      g_aesthetic_near_miss.sfen = new_sfen;
      g_aesthetic_near_miss.hendou_count = record.verification.hendou_count;
      g_aesthetic_near_miss.target_moves = target_moves;
      g_aesthetic_near_miss.solution.clear();
      for (Move m : record.verification.principal)
        g_aesthetic_near_miss.solution.push_back(USI::move(m));
    }
    return std::nullopt;
  }

  komori::TsumeGeneratedProblem prob;
  prob.sfen = new_sfen;
  prob.mate_in = target_moves;
  for (Move m : record.verification.principal) prob.solution.push_back(USI::move(m));
  prob.record_json = komori::tsume::ToJson(record, verify_pos);
  return prob;
}

// 攻め方の持ち駒にpiece_upperを1枚追加したhand文字列を返す
static std::string AddToAttackerHand(const std::string& hand_str, char piece_upper) {
  std::map<char, int> ahand, dhand;
  int cnt = 0;
  for (char c : hand_str) {
    if (c == '-') continue;
    if (std::isdigit((unsigned char)c)) { cnt = cnt * 10 + (c - '0'); }
    else {
      int n = cnt ? cnt : 1; cnt = 0;
      if (std::isupper((unsigned char)c)) ahand[c] += n;
      else dhand[(char)std::toupper((unsigned char)c)] += n;
    }
  }
  ahand[piece_upper]++;
  std::string result;
  for (char c : {'R','B','G','S','N','L','P'}) {
    if (ahand[c] > 0) { if (ahand[c] > 1) result += std::to_string(ahand[c]); result += c; }
  }
  for (char c : {'R','B','G','S','N','L','P'}) {
    char lc = (char)std::tolower((unsigned char)c);
    if (dhand[c] > 0) { if (dhand[c] > 1) result += std::to_string(dhand[c]); result += lc; }
  }
  return result.empty() ? "-" : result;
}

// 逆算ステップ（df-pn のみ、EV なし）: N手詰め局面 → N+2手詰め候補を返す
// 中間ステップ用。EV は最終ステップの RetrogradExtend に任せる。
// 戦略: 攻め方駒1枚を手持ちに戻し、玉を盤上の任意の空きマスへ移動（または同位置維持）
static std::optional<komori::TsumeGeneratedProblem> RetrogradStep(
    const komori::TsumeGeneratedProblem& base,
    int target_moves,
    std::uint64_t time_limit_ms,
    std::uint64_t budget_ms = 30'000) {
  const auto t0 = std::chrono::steady_clock::now();
  std::istringstream ss(base.sfen);
  std::string board_str, turn, hand_str, move_no;
  if (!(ss >> board_str >> turn >> hand_str >> move_no)) return std::nullopt;
  komori::detail::SfenBoard board{};
  komori::detail::ParseSfenBoard(board_str, board);
  int kr = -1, kf = -1;
  for (int r = 0; r < 9 && kr < 0; ++r)
    for (int f = 0; f < 9 && kr < 0; ++f)
      if (board[r][f] == "k") { kr = r; kf = f; }
  if (kr < 0) return std::nullopt;

  const auto test_candidate = [&](const std::string& new_sfen) -> bool {
    Position candidate; StateListPtr states(new StateList(1));
    candidate.set(new_sfen, &states->back(), Threads.main());
    if (!komori::ValidateTsumePosition(candidate).empty()) return false;
    if (candidate.in_check()) return false;
    Search::LimitsType limits;
    limits.mate = static_cast<int>(std::min<std::uint64_t>(time_limit_ms / 3, 500));
    Time.reset();
    Threads.start_thinking(candidate, states, limits, false);
    Threads.main()->wait_for_search_finished();
    return g_search_result == komori::NodeState::kProven &&
           static_cast<int>(Searcher().BestMoves().size()) == target_moves;
  };

  int cand_cnt = 0;

  // 駒除去なしで玉だけ移動（手数を伸ばす最もシンプルな手段）
  for (int er = 0; er < 9; ++er) {
    for (int ef = 0; ef < 9; ++ef) {
      if (er == kr && ef == kf) continue;
      if (!board[er][ef].empty()) continue;
      komori::detail::SfenBoard board2 = board;
      board2[kr][kf] = "";
      board2[er][ef] = "k";
      const std::string new_sfen = komori::detail::BuildSfenBoard(board2)
                                   + " " + turn + " " + hand_str + " " + move_no;
      if (test_candidate(new_sfen)) {
        const auto& bm = Searcher().BestMoves();
        std::vector<std::string> sol;
        for (const auto& m : bm) sol.push_back(USI::move(m));
        sync_cout << "info string [逆算ステップ合格] " << target_moves << "ply(王移動): "
                  << new_sfen << sync_endl;
        return komori::TsumeGeneratedProblem{new_sfen, target_moves, sol, ""};
      }
      ++cand_cnt;
      if (cand_cnt % 100 == 0) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (static_cast<std::uint64_t>(elapsed) >= budget_ms) {
          sync_cout << "info string [逆算ステップ] 時間切れ " << cand_cnt << "候補試行" << sync_endl;
          return std::nullopt;
        }
      }
    }
  }

  for (int pr = 0; pr < 9; ++pr) {
    for (int pf = 0; pf < 9; ++pf) {
      const std::string& cell = board[pr][pf];
      if (cell.empty()) continue;
      char bc = cell.back();
      if (!std::isupper((unsigned char)bc) || bc == 'K') continue;
      char hand_ch = bc;
      komori::detail::SfenBoard board2 = board;
      board2[pr][pf] = "";
      const std::string hand2 = AddToAttackerHand(hand_str, hand_ch);

      // 玉を同位置維持（駒除去のみ）
      {
        const std::string new_sfen = komori::detail::BuildSfenBoard(board2)
                                     + " " + turn + " " + hand2 + " " + move_no;
        if (test_candidate(new_sfen)) {
          const auto& bm = Searcher().BestMoves();
          std::vector<std::string> sol;
          for (const auto& m : bm) sol.push_back(USI::move(m));
          sync_cout << "info string [逆算ステップ合格] " << target_moves << "ply: "
                    << new_sfen << sync_endl;
          return komori::TsumeGeneratedProblem{new_sfen, target_moves, sol, ""};
        }
        ++cand_cnt;
      }

      // 玉を盤上の全マスへ移動（近傍から遠傍まで）
      for (int er = 0; er < 9; ++er) {
        for (int ef = 0; ef < 9; ++ef) {
          if (er == kr && ef == kf) continue;  // 同位置は上で処理済み
          if (!board2[er][ef].empty()) continue;
          komori::detail::SfenBoard board3 = board2;
          board3[kr][kf] = "";
          board3[er][ef] = "k";
          const std::string new_sfen = komori::detail::BuildSfenBoard(board3)
                                       + " " + turn + " " + hand2 + " " + move_no;
          if (test_candidate(new_sfen)) {
            const auto& bm = Searcher().BestMoves();
            std::vector<std::string> sol;
            for (const auto& m : bm) sol.push_back(USI::move(m));
            sync_cout << "info string [逆算ステップ合格] " << target_moves << "ply: "
                      << new_sfen << sync_endl;
            return komori::TsumeGeneratedProblem{new_sfen, target_moves, sol, ""};
          }
          ++cand_cnt;
          if (cand_cnt % 100 == 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            if (static_cast<std::uint64_t>(elapsed) >= budget_ms) {
              sync_cout << "info string [逆算ステップ] 時間切れ " << cand_cnt
                        << "候補試行" << sync_endl;
              return std::nullopt;
            }
          }
        }
      }
    }
  }
  return std::nullopt;
}

// 逆算式拡張: (target_moves-2)手詰め局面 → target_moves手詰めを探す
// 攻め方駒1枚を手持ちに戻し、玉を盤上の任意の空きマス（または同位置）に置いて試す。
// 近傍マス優先→全マスの順で探索し、合格したら TryCandidate の結果を返す。
static std::optional<komori::TsumeGeneratedProblem> RetrogradExtend(
    const komori::TsumeGeneratedProblem& base,
    const komori::tsume::VerifyOptions& opts,
    int target_moves,
    std::uint64_t time_limit_ms,
    std::uint64_t budget_ms = 120'000) {
  const auto t0 = std::chrono::steady_clock::now();

  std::istringstream ss(base.sfen);
  std::string board_str, turn, hand_str, move_no;
  if (!(ss >> board_str >> turn >> hand_str >> move_no)) return std::nullopt;

  komori::detail::SfenBoard board{};
  komori::detail::ParseSfenBoard(board_str, board);

  int kr = -1, kf = -1;
  for (int r = 0; r < 9 && kr < 0; ++r)
    for (int f = 0; f < 9 && kr < 0; ++f)
      if (board[r][f] == "k") { kr = r; kf = f; }
  if (kr < 0) return std::nullopt;

  // 攻め方盤上駒数が少なすぎる場合は延伸が現実的でない（単駒は除去後に空盤になる）
  {
    int atk_board = 0;
    for (const auto& row : board) for (const auto& cell : row) {
      if (cell.empty()) continue;
      const char bc = cell.back();
      if (std::isupper(static_cast<unsigned char>(bc)) && bc != 'K') ++atk_board;
    }
    // 手持ちも含めた総攻め方駒数を数える
    int atk_hand = 0;
    if (hand_str != "-") {
      int cnt2 = 0;
      for (char c : hand_str) {
        if (std::isdigit((unsigned char)c)) { cnt2 = cnt2 * 10 + (c - '0'); continue; }
        int n = cnt2 ? cnt2 : 1; cnt2 = 0;
        if (std::isupper((unsigned char)c)) atk_hand += n;
      }
    }
    if (atk_board + atk_hand < 2) {
      sync_cout << "info string [逆算] 攻め方駒不足(" << (atk_board+atk_hand)
                << "枚), スキップ" << sync_endl;
      return std::nullopt;
    }
  }

  int cand_cnt = 0;

  // 攻め方手持ちをクリアした sparse SFEN を返す（chain で積まれた駒を受け方予備へ）
  const auto clear_attacker_hand = [](const std::string& sparse) -> std::string {
    std::istringstream ss2(sparse);
    std::string bd, tr, hs, mn;
    if (!(ss2 >> bd >> tr >> hs >> mn)) return sparse;
    std::string dh;
    int cnt2 = 0;
    for (char c : hs) {
      if (c == '-') continue;
      if (std::isdigit((unsigned char)c)) { cnt2 = cnt2 * 10 + (c - '0'); continue; }
      if (std::islower((unsigned char)c)) {
        int n = cnt2 ? cnt2 : 1; cnt2 = 0;
        if (n > 1) dh += std::to_string(n); dh += c;
      } else { cnt2 = 0; }  // skip attacker pieces
    }
    return bd + " " + tr + " " + (dh.empty() ? "-" : dh) + " " + mn;
  };

  const auto try_39 = [&](const std::string& sparse) -> std::optional<komori::TsumeGeneratedProblem> {
    // バージョン1: chain hand pieces を攻め方持ち駒に保持したまま
    const std::string sfen39 = komori::detail::CompleteDefenderReserve(sparse, false);
    {
      Position p39; StateListPtr s39(new StateList(1));
      p39.set(sfen39, &s39->back(), Threads.main());
      if (komori::ValidateTsumePosition(p39).empty()) {
        auto r = TryCandidate(sfen39, opts, target_moves, time_limit_ms);
        if (r) return r;
      }
    }
    // バージョン2: 攻め方手持ちをクリア（surplus-hand 回避）
    const std::string sparse2 = clear_attacker_hand(sparse);
    if (sparse2 != sparse) {
      const std::string sfen39b = komori::detail::CompleteDefenderReserve(sparse2, false);
      Position p39b; StateListPtr s39b(new StateList(1));
      p39b.set(sfen39b, &s39b->back(), Threads.main());
      if (komori::ValidateTsumePosition(p39b).empty()) {
        return TryCandidate(sfen39b, opts, target_moves, time_limit_ms);
      }
    }
    return std::nullopt;
  };

  const auto check_budget = [&]() -> bool {
    if (cand_cnt % 100 != 0) return true;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    if (static_cast<std::uint64_t>(elapsed) >= budget_ms) {
      sync_cout << "info string [逆算] 時間切れ " << cand_cnt << "候補試行" << sync_endl;
      return false;
    }
    return true;
  };

  // 駒除去なしで玉だけ移動（board 上の全空きマス）
  for (int er = 0; er < 9; ++er) {
    for (int ef = 0; ef < 9; ++ef) {
      if (er == kr && ef == kf) continue;
      if (!board[er][ef].empty()) continue;
      komori::detail::SfenBoard board2 = board;
      board2[kr][kf] = "";
      board2[er][ef] = "k";
      const std::string sparse = komori::detail::BuildSfenBoard(board2)
                                 + " " + turn + " " + hand_str + " " + move_no;
      auto result = try_39(sparse);
      ++cand_cnt;
      if (result) {
        sync_cout << "info string [逆算合格(王移動)] " << target_moves << "ply: "
                  << result->sfen << sync_endl;
        return result;
      }
      if (!check_budget()) return std::nullopt;
    }
  }

  // 盤上の攻め方駒(大文字、王以外)を1枚ずつ受け方予備駒として除去
  for (int pr = 0; pr < 9; ++pr) {
    for (int pf = 0; pf < 9; ++pf) {
      const std::string& cell = board[pr][pf];
      if (cell.empty()) continue;
      char bc = cell.back();
      if (!std::isupper((unsigned char)bc) || bc == 'K') continue;

      komori::detail::SfenBoard board2 = board;
      board2[pr][pf] = "";
      // 駒は攻め方手持ちに加えず CompleteDefenderReserve で受け方予備として扱う

      // 玉を同位置維持（駒除去のみ）
      {
        const std::string sparse = komori::detail::BuildSfenBoard(board2)
                                   + " " + turn + " " + hand_str + " " + move_no;
        auto result = try_39(sparse);
        ++cand_cnt;
        if (result) {
          sync_cout << "info string [逆算合格] " << target_moves << "ply: "
                    << result->sfen << sync_endl;
          return result;
        }
        if (!check_budget()) return std::nullopt;
      }

      // 玉を近傍8マスへ移動（優先探索）
      for (int dr = -1; dr <= 1; ++dr) {
        for (int df = -1; df <= 1; ++df) {
          if (!dr && !df) continue;
          const int er = kr + dr, ef = kf + df;
          if (er < 0 || er >= 9 || ef < 0 || ef >= 9) continue;
          if (board2[er][ef].empty()) {
            komori::detail::SfenBoard board3 = board2;
            board3[kr][kf] = "";
            board3[er][ef] = "k";
            const std::string sparse = komori::detail::BuildSfenBoard(board3)
                                       + " " + turn + " " + hand_str + " " + move_no;
            auto result = try_39(sparse);
            ++cand_cnt;
            if (result) {
              sync_cout << "info string [逆算合格] " << target_moves << "ply: "
                        << result->sfen << sync_endl;
              return result;
            }
            if (!check_budget()) return std::nullopt;
          }
        }
      }

      // 玉を全マスへ移動（近傍で見つからない場合の網羅探索）
      for (int er = 0; er < 9; ++er) {
        for (int ef = 0; ef < 9; ++ef) {
          if (er == kr && ef == kf) continue;  // 同位置は上で処理済み
          if (std::abs(er - kr) <= 1 && std::abs(ef - kf) <= 1) continue;
          if (board2[er][ef].empty()) {
            komori::detail::SfenBoard board3 = board2;
            board3[kr][kf] = "";
            board3[er][ef] = "k";
            const std::string sparse = komori::detail::BuildSfenBoard(board3)
                                       + " " + turn + " " + hand_str + " " + move_no;
            auto result = try_39(sparse);
            ++cand_cnt;
            if (result) {
              sync_cout << "info string [逆算合格] " << target_moves << "ply: "
                        << result->sfen << sync_endl;
              return result;
            }
            if (!check_budget()) return std::nullopt;
          }
        }
      }
    }
  }

  // 攻め方盤上駒を別マスに移動（reposition）して target_moves 手詰めを探す
  // 駒除去とは異なり攻め方の戦力は変わらない（配置のみ変更）
  for (int pr = 0; pr < 9; ++pr) {
    for (int pf = 0; pf < 9; ++pf) {
      const std::string& cell = board[pr][pf];
      if (cell.empty()) continue;
      char bc = cell.back();
      if (!std::isupper((unsigned char)bc) || bc == 'K') continue;

      komori::detail::SfenBoard board2 = board;
      board2[pr][pf] = "";

      // 移動先: 王から4マス以内に優先して配置（遠距離移動は攻撃力が変わりすぎる）
      for (int nr = std::max(0, kr - 4); nr <= std::min(8, kr + 4); ++nr) {
        for (int nf = std::max(0, kf - 4); nf <= std::min(8, kf + 4); ++nf) {
          if (nr == pr && nf == pf) continue;
          if (!board2[nr][nf].empty()) continue;
          if (!komori::detail::IsValidBoardPlacement(bc, nr)) continue;

          komori::detail::SfenBoard board3 = board2;
          board3[nr][nf] = cell;
          const std::string sparse = komori::detail::BuildSfenBoard(board3)
                                     + " " + turn + " " + hand_str + " " + move_no;
          auto result = try_39(sparse);
          ++cand_cnt;
          if (result) {
            sync_cout << "info string [逆算合格(駒移動)] " << target_moves << "ply: "
                      << result->sfen << sync_endl;
            return result;
          }
          if (!check_budget()) return std::nullopt;
        }
      }
    }
  }

  sync_cout << "info string [逆算] " << cand_cnt << "候補試行, 合格なし" << sync_endl;
  return std::nullopt;
}

static std::optional<komori::TsumeGeneratedProblem> PerturbAndRetry(
    const komori::TsumeGeneratedProblem& base_problem,
    const komori::tsume::VerifyOptions& verify_options,
    int target_moves,
    std::uint64_t time_limit_ms) {
  std::istringstream ss(base_problem.sfen);
  std::string board_str, turn, hand_str, move_no;
  if (!(ss >> board_str >> turn >> hand_str >> move_no)) return std::nullopt;

  komori::detail::SfenBoard board;
  komori::detail::ParseSfenBoard(board_str, board);

  int cnt_dfpn = 0, cnt_ev = 0, cnt_no_unnec = 0, cnt_aesthetic = 0;
  for (int r = 0; r < 9; ++r) {
    for (int f = 0; f < 9; ++f) {
      const std::string& cell = board[r][f];
      if (cell.empty()) continue;
      const char base_ch = cell.back();
      const char upper_ch = static_cast<char>(std::toupper(static_cast<unsigned char>(base_ch)));
      if (upper_ch == 'K') continue;  // 玉は動かさない

      const bool is_attacker = std::isupper(static_cast<unsigned char>(base_ch));

      for (int nr = 0; nr < 9; ++nr) {
        for (int nf = 0; nf < 9; ++nf) {
          if (nr == r && nf == f) continue;
          if (!board[nr][nf].empty()) continue;  // 占有済み

          // 行き所なし駒チェック
          if (is_attacker && !komori::detail::IsValidBoardPlacement(upper_ch, nr)) continue;
          if (!is_attacker) {
            if ((upper_ch == 'P' || upper_ch == 'L') && nr == 8) continue;
            if (upper_ch == 'N' && nr >= 7) continue;
          }

          komori::detail::SfenBoard perturbed = board;
          perturbed[nr][nf] = cell;
          perturbed[r][f] = "";

          const std::string new_sfen = komori::detail::BuildSfenBoard(perturbed)
              + " " + turn + " " + hand_str + " " + move_no;

          Position candidate; StateListPtr states(new StateList(1));
          candidate.set(new_sfen, &states->back(), Threads.main());
          if (!komori::ValidateTsumePosition(candidate).empty()) continue;
          if (candidate.in_check()) continue;

          Search::LimitsType limits;
          limits.mate = static_cast<int>(time_limit_ms / 3);
          Time.reset();
          Threads.start_thinking(candidate, states, limits, false);
          Threads.main()->wait_for_search_finished();

          if (g_search_result != komori::NodeState::kProven) continue;
          const auto& bm = Searcher().BestMoves();
          if (static_cast<int>(bm.size()) != target_moves) continue;
          if (komori::tsume::HasSurplusAttackerHand(candidate, bm)) continue;
          ++cnt_dfpn;
          sync_cout << "info string [perturb] df-pn合格: " << cell << " "
                    << (9 - f) << char('a' + r) << "→" << (9 - nf) << char('a' + nr)
                    << " " << new_sfen << sync_endl;

          // 高速EV事前フィルタ: full EVの前に軽量チェック
          {
            komori::tsume::VerifyOptions quick_opts;
            quick_opts.max_ply = target_moves;
            quick_opts.max_nodes = std::max<std::uint64_t>(1'500'000ULL,
                komori::detail::ComputeNodesLimit(target_moves));
            quick_opts.double_king = false;
            Position qp; StateListPtr qs(new StateList(1));
            qp.set(new_sfen, &qs->back(), Threads.main());
            komori::tsume::ExhaustiveVerifier qev(quick_opts);
            const auto qr = qev.Run(qp);
            if (qr.complete && (!qr.unique || qr.proof != komori::tsume::Proof::kMate ||
                                qr.mate_ply != target_moves)) {
              sync_cout << "info string [perturb] quick-EV却下" << sync_endl;
              continue;
            }
          }

          Position verify_pos; StateListPtr vs(new StateList(1));
          verify_pos.set(new_sfen, &vs->back(), Threads.main());
          komori::tsume::ExhaustiveVerifier ev(verify_options);
          auto result = ev.Run(verify_pos);
          if (komori::tsume::HasSurplusAttackerHand(verify_pos, result.principal)) continue;
          // complete=0 かつ ply==target_moves の場合、ノード不足の可能性 → 3倍ノードで再試行
          if (!result.complete && result.mate_ply == target_moves) {
            sync_cout << "info string [perturb] ノード不足再試行(3x): " << new_sfen << sync_endl;
            komori::tsume::VerifyOptions retry_opts = verify_options;
            retry_opts.max_nodes = verify_options.max_nodes * 3;
            Position retry_pos; StateListPtr rs(new StateList(1));
            retry_pos.set(new_sfen, &rs->back(), Threads.main());
            komori::tsume::ExhaustiveVerifier ev2(retry_opts);
            result = ev2.Run(retry_pos);
            if (komori::tsume::HasSurplusAttackerHand(retry_pos, result.principal)) continue;
          }
          if (!result.complete || result.proof != komori::tsume::Proof::kMate ||
              !result.unique || result.mate_ply != target_moves) {
            sync_cout << "info string [perturb] full-EV却下 complete=" << result.complete
                      << " unique=" << result.unique << " ply=" << result.mate_ply << sync_endl;
            continue;
          }
          ++cnt_ev;

          AnalyzeUnnecessaryPieces(new_sfen, verify_options, result);
          if (result.unnecessary_piece) {
            sync_cout << "info string [perturb] 邪魔駒却下" << sync_endl;
            continue;
          }
          ++cnt_no_unnec;

          auto record = komori::tsume::MakeRecord(verify_pos, new_sfen, verify_options,
                                                  std::move(result));
          if (!record.aesthetic_pass) {
            sync_cout << "info string [perturb] 審美却下: "
                      << (record.aesthetic_reasons.empty() ? "?" : record.aesthetic_reasons[0])
                      << " hendou=" << record.verification.hendou_count << sync_endl;
            continue;
          }
          ++cnt_aesthetic;

          komori::TsumeGeneratedProblem prob;
          prob.sfen = new_sfen;
          prob.mate_in = target_moves;
          for (Move m : record.verification.principal) prob.solution.push_back(USI::move(m));
          prob.record_json = komori::tsume::ToJson(record, verify_pos);
          sync_cout << "info string [perturb] 審美合格: " << cell << " "
                    << (9 - f) << char('a' + r) << "→" << (9 - nf) << char('a' + nr)
                    << " " << new_sfen << sync_endl;
          return prob;
        }
      }
    }
  }
  sync_cout << "info string [perturb] 結果: df-pn合格=" << cnt_dfpn
            << " EV合格=" << cnt_ev << " 邪魔駒なし=" << cnt_no_unnec
            << " 審美合格=" << cnt_aesthetic << sync_endl;
  return std::nullopt;
}

// SFENのボード部分を左右反転する（将棋盤の左右対称局面を同一視するため）
static std::string MirrorSfen(const std::string& sfen) {
  const auto space_pos = sfen.find(' ');
  const std::string board_str = sfen.substr(0, space_pos);
  const std::string rest = (space_pos != std::string::npos) ? sfen.substr(space_pos) : "";
  std::string mirrored;
  bool first_rank = true;
  for (size_t i = 0; i <= board_str.size(); ) {
    size_t j = board_str.find('/', i);
    if (j == std::string::npos) j = board_str.size();
    const std::string rank = board_str.substr(i, j - i);
    std::vector<std::string> pieces;
    for (size_t k = 0; k < rank.size(); ) {
      if (std::isdigit((unsigned char)rank[k])) {
        for (int m = 0; m < rank[k] - '0'; ++m) pieces.push_back(".");
        ++k;
      } else if (rank[k] == '+') {
        pieces.push_back("+" + std::string(1, rank[k + 1]));
        k += 2;
      } else {
        pieces.push_back(std::string(1, rank[k]));
        ++k;
      }
    }
    std::reverse(pieces.begin(), pieces.end());
    if (!first_rank) mirrored += '/';
    first_rank = false;
    int empty = 0;
    for (const auto& p : pieces) {
      if (p == ".") { ++empty; }
      else { if (empty) { mirrored += char('0' + empty); empty = 0; } mirrored += p; }
    }
    if (empty) mirrored += char('0' + empty);
    i = j + 1;
  }
  return mirrored + rest;
}

void GenerateProblemsForMoves(int target_moves, int count,
                               std::mt19937& rng,
                               std::vector<komori::TsumeGeneratedProblem>& found,
                               const std::string& output_file = "") {
  // 生成ループ用: 小さい TT + silent で Init（大 TT だと初回アクセス時のページフォルトで詰まる）
  komori::EngineOption gen_option = g_option;
  gen_option.hash_mb              = 64;
  gen_option.silent               = true;
  gen_option.pv_interval          = std::numeric_limits<std::uint64_t>::max() / 2;
  Searcher().Init(gen_option, static_cast<std::uint32_t>(Threads.size()));

  const int target_count  = static_cast<int>(found.size()) + count;
  const int max_attempts  = count * 10000;

  // 手数に応じた探索時間上限（ms）
  const auto time_limit_ms = static_cast<std::uint64_t>(komori::detail::ComputeTimeLimitMs(target_moves));

  // 重複除去: 既に発見済みのSFEN集合（左右対称局面も同一視）
  std::unordered_set<std::string> seen_sfens;
  auto seen_insert = [&](const std::string& s) {
    seen_sfens.insert(s);
    seen_sfens.insert(MirrorSfen(s));
  };
  for (const auto& p : found) seen_insert(p.sfen);

  // ウォームシード: 9手詰め39枚制では守方手持ちが35枚になり全候補が変同必発。スキップ。

  for (int attempt = 0; attempt < max_attempts && static_cast<int>(found.size()) < target_count;
       ++attempt) {
    if (attempt > 0 && attempt % 500 == 0)
      sync_cout << "info string [tsume_generate] 試行 " << attempt << "/" << max_attempts
                << " 発見済み " << (static_cast<int>(found.size()) - target_count + count)
                << "/" << count << sync_endl;
    // 候補局面を生成: 9手以上は30%の確率で構造化シード（N+S+B_hand パターン）を使用
    const std::string raw_sfen = [&]() -> std::string {
      if (target_moves >= 9) {
        std::bernoulli_distribution use_template(0.30);
        if (use_template(rng)) return komori::detail::GenerateStructuredSeed9ply(rng);
      }
      return komori::detail::GenerateCandidateSfen(rng, target_moves);
    }();

    Position gen_pos;
    StateListPtr st(new StateList(1));
    gen_pos.set(raw_sfen, &st->back(), Threads.main());

    // 詰将棋ルール検証: 受け方の玉が盤上にある & 出題局面で王手でない
    if (!komori::ValidateTsumePosition(gen_pos).empty()) continue;
    if (gen_pos.in_check()) continue;

    // 事前フィルタ: 玉の逃げ道と攻め方の脅威を静的評価（df-pn 前の高速スキップ）
    {
      std::istringstream pss(raw_sfen);
      std::string pboard, pturn, phand;
      pss >> pboard >> pturn >> phand;
      komori::detail::SfenBoard pb;
      komori::detail::ParseSfenBoard(pboard, pb);
      int kr = -1, kf = -1;
      for (int r = 0; r < 9 && kr < 0; ++r)
        for (int f = 0; f < 9 && kr < 0; ++f)
          if (pb[r][f] == "k") { kr = r; kf = f; }
      bool prefilter_ok = false;
      if (kr >= 0) {
        // 攻め方の駒が玉に近いか、長距離駒か（盤上）
        for (int r = 0; r < 9 && !prefilter_ok; ++r)
          for (int f = 0; f < 9 && !prefilter_ok; ++f) {
            const std::string& cell = pb[r][f];
            if (cell.empty()) continue;
            const char ch = cell.back();
            if (!std::isupper(static_cast<unsigned char>(ch))) continue;
            const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (up == 'R' || up == 'B') {
              prefilter_ok = true;  // 飛角は常に脅威
            } else {
              const int dist = std::abs(r - kr) + std::abs(f - kf);
              if (dist <= 3) prefilter_ok = true;
            }
          }
        // 持ち駒があれば打ち込み可能
        if (!prefilter_ok && phand != "-")
          for (char c : phand)
            if (std::isupper(static_cast<unsigned char>(c))) { prefilter_ok = true; break; }
      }
      if (!prefilter_ok) continue;

      // 最初から詰みそうなフィルター: 玉の逃げ道が1マス以下なら配置が自明すぎる
      if (kr >= 0) {
        int free_neighbors = 0;
        for (int dr = -1; dr <= 1; ++dr)
          for (int df2 = -1; df2 <= 1; ++df2) {
            if (dr == 0 && df2 == 0) continue;
            const int nr2 = kr + dr, nf2 = kf + df2;
            if (nr2 < 0 || nr2 >= 9 || nf2 < 0 || nf2 >= 9) continue;
            if (pb[nr2][nf2].empty()) ++free_neighbors;
          }
        if (free_neighbors <= 1) continue;
      }
    }

    // 詰み探索: limits.mate を時間上限(ms)として使用（KomoringHeights の慣習）
    Search::LimitsType limits;
    limits.mate = static_cast<int>(time_limit_ms);

    Time.reset();
    Threads.start_thinking(gen_pos, st, limits, false);
    Threads.main()->wait_for_search_finished();

    if (g_search_result == komori::NodeState::kProven) {
      const auto& best_moves_raw = Searcher().BestMoves();
      const int mate_in_raw      = static_cast<int>(best_moves_raw.size());

      sync_cout << "info string [small-hand hit] " << mate_in_raw << "ply " << raw_sfen << sync_endl;
      // 逆算式: 3以上の奇数手詰め（target以下、target と同じ偶奇）を受け入れる
      if (mate_in_raw < 3 || mate_in_raw > target_moves
          || (target_moves - mate_in_raw) % 2 != 0) continue;

      // 低審美確率制御: 攻め方に駒打ちが一切ない場合、確率を下げる（禁止ではない）
      if (mate_in_raw >= 5) {
        bool attacker_has_drop = false;
        for (int mi = 0; mi < mate_in_raw; mi += 2)
          if (is_drop(best_moves_raw[mi])) { attacker_has_drop = true; break; }
        if (!attacker_has_drop && rng() % 5 != 0) continue;  // 20%に確率削減
      }

      // 逆算式チェーン候補 (mate_in_raw < target_moves):
      // 39枚制の事前確認は不要（失敗しても逆算チェーンへ進む）
      if (mate_in_raw < target_moves) {
        komori::tsume::VerifyOptions retro_opts;
        retro_opts.max_ply = target_moves;
        retro_opts.max_nodes = komori::detail::ComputeNodesLimit(target_moves);
        retro_opts.double_king = false;

        // 39枚制が既に target_moves 手詰め → ショートカット (直接 TryCandidate)
        {
          const std::string sfen39_fast = komori::detail::CompleteDefenderReserve(raw_sfen, false);
          Position pos39_fast; StateListPtr st39_fast(new StateList(1));
          pos39_fast.set(sfen39_fast, &st39_fast->back(), Threads.main());
          if (komori::ValidateTsumePosition(pos39_fast).empty()) {
            Search::LimitsType lim39_fast; lim39_fast.mate = static_cast<int>(time_limit_ms);
            Searcher().Init(gen_option, static_cast<std::uint32_t>(Threads.size()));
            Time.reset();
            Threads.start_thinking(pos39_fast, st39_fast, lim39_fast, false);
            Threads.main()->wait_for_search_finished();
            if (g_search_result == komori::NodeState::kProven &&
                static_cast<int>(Searcher().BestMoves().size()) == target_moves) {
              sync_cout << "info string [39枚変換] " << raw_sfen << " → " << sfen39_fast
                        << " (" << target_moves << "手)" << sync_endl;
              sync_cout << "info string [39枚直接候補] " << target_moves << "ply: " << sfen39_fast << sync_endl;
              if (seen_sfens.count(sfen39_fast)) { continue; }
              auto result = TryCandidate(sfen39_fast, retro_opts, target_moves, time_limit_ms * 3);
              if (result && seen_sfens.find(result->sfen) == seen_sfens.end()) {
                seen_insert(result->sfen);
                found.push_back(*result);
                sync_cout << "info string [" << target_moves << "手詰め] 発見(39枚直接) "
                          << static_cast<int>(found.size()) << "/" << count
                          << ": " << result->sfen << sync_endl;
                if (!output_file.empty()) komori::SaveTsumeProblems({*result}, output_file);
                if (static_cast<int>(found.size()) >= target_count) break;
                continue;  // 成功 → 次の候補へ
              }
              // TryCandidate 失敗 → 逆算チェーンへ fall through
            }
          }
        }

        // 逆算チェーン: スパース局面(raw_sfen)から延伸
        std::vector<std::string> raw_base_sol;
        for (const auto& m : best_moves_raw) raw_base_sol.push_back(USI::move(m));
        komori::TsumeGeneratedProblem cur_prob{raw_sfen, mate_in_raw, raw_base_sol, ""};
        sync_cout << "info string [逆算開始] " << mate_in_raw << "手詰め(スパース) → "
                  << target_moves << "手詰めへ: " << raw_sfen << sync_endl;

        // 中間ステップ: df-pn のみ（EV なし）で延伸
        bool chain_ok = true;
        for (int ply = mate_in_raw + 2; ply <= target_moves - 2; ply += 2) {
          auto step = RetrogradStep(cur_prob, ply, time_limit_ms, 30'000);
          if (!step) { chain_ok = false; break; }
          cur_prob = *step;
          sync_cout << "info string [逆算チェーン] " << ply << "手: " << cur_prob.sfen << sync_endl;
        }
        if (!chain_ok) continue;

        // 最終ステップ: RetrogradExtend（try_39 内で39枚変換済み）
        g_aesthetic_near_miss.clear();  // 前の試行の残りをクリア
        auto extended = RetrogradExtend(cur_prob, retro_opts, target_moves, time_limit_ms);
        if (extended) {
          // surplus-strip で手持ちが変わった可能性があるため再度 CompleteDefenderReserve を適用
          const std::string sfen39_chain = komori::detail::CompleteDefenderReserve(extended->sfen, false);
          {
            Position p39c; StateListPtr st39c(new StateList(1));
            p39c.set(sfen39_chain, &st39c->back(), Threads.main());
            if (komori::ValidateTsumePosition(p39c).empty()) {
              Search::LimitsType lim39c; lim39c.mate = static_cast<int>(time_limit_ms);
              Searcher().Init(gen_option, static_cast<std::uint32_t>(Threads.size()));
              Time.reset();
              Threads.start_thinking(p39c, st39c, lim39c, false);
              Threads.main()->wait_for_search_finished();
              if (g_search_result == komori::NodeState::kProven &&
                  static_cast<int>(Searcher().BestMoves().size()) == target_moves) {
                extended->solution.clear();
                for (Move m : Searcher().BestMoves()) extended->solution.push_back(USI::move(m));
                if (seen_sfens.count(extended->sfen)) continue;
                seen_insert(extended->sfen);
                found.push_back(*extended);
                sync_cout << "info string [" << target_moves << "手詰め] 発見(逆算チェーン) "
                          << static_cast<int>(found.size()) << "/" << count
                          << ": " << extended->sfen << sync_endl;
                if (!output_file.empty()) komori::SaveTsumeProblems({*extended}, output_file);
                if (static_cast<int>(found.size()) >= target_count) break;
              }
            }
          }
        }
        // 審美惜しく不合格の近傍候補があれば PerturbAndRetry で変同除去を試みる
        if (g_aesthetic_near_miss.valid() && g_aesthetic_near_miss.target_moves == target_moves) {
          sync_cout << "info string [近傍摂動] 審美近傍候補(hendou="
                    << g_aesthetic_near_miss.hendou_count << "): "
                    << g_aesthetic_near_miss.sfen << sync_endl;
          komori::TsumeGeneratedProblem nm_prob;
          nm_prob.sfen     = g_aesthetic_near_miss.sfen;
          nm_prob.mate_in  = target_moves;
          nm_prob.solution = g_aesthetic_near_miss.solution;
          g_aesthetic_near_miss.clear();
          auto perturbed = PerturbAndRetry(nm_prob, retro_opts, target_moves, time_limit_ms);
          if (perturbed && !seen_sfens.count(perturbed->sfen)) {
            seen_insert(perturbed->sfen);
            found.push_back(*perturbed);
            sync_cout << "info string [" << target_moves << "手詰め] 発見(摂動) "
                      << static_cast<int>(found.size()) << "/" << count
                      << ": " << perturbed->sfen << sync_endl;
            if (!output_file.empty()) komori::SaveTsumeProblems({*perturbed}, output_file);
            if (static_cast<int>(found.size()) >= target_count) break;
          }
        } else {
          g_aesthetic_near_miss.clear();
        }
        sync_cout << "info string [逆算] " << mate_in_raw << "手詰め種→失敗: " << raw_sfen << sync_endl;
        continue;
      }

      // mate_in_raw == target_moves: 39枚制に変換してdf-pn再確認
      const std::string sfen39 = komori::detail::CompleteDefenderReserve(raw_sfen, false);
      {
        Position pos39; StateListPtr st39(new StateList(1));
        pos39.set(sfen39, &st39->back(), Threads.main());
        if (!komori::ValidateTsumePosition(pos39).empty()) continue;
        Search::LimitsType lim39; lim39.mate = static_cast<int>(time_limit_ms);
        Searcher().Init(gen_option, static_cast<std::uint32_t>(Threads.size()));  // TT汚染防止
        Time.reset();
        Threads.start_thinking(pos39, st39, lim39, false);
        Threads.main()->wait_for_search_finished();
        if (g_search_result != komori::NodeState::kProven) continue;
        const int mate_in_39 = static_cast<int>(Searcher().BestMoves().size());
        if (mate_in_39 != target_moves) continue;
        sync_cout << "info string [39枚変換] " << raw_sfen << " → " << sfen39
                  << " (" << mate_in_39 << "手)" << sync_endl;
      }

      const std::string& sfen = sfen39;
      Position pos39_ev; StateListPtr st39_ev(new StateList(1));
      pos39_ev.set(sfen, &st39_ev->back(), Threads.main());
      const auto& best_moves = Searcher().BestMoves();
      const int mate_in      = static_cast<int>(best_moves.size());

      sync_cout << "info string [39枚候補] " << mate_in << " ply: " << sfen << sync_endl;

      if (mate_in == target_moves) {
        // 既にsfen39で target_moves 手詰め確認済み → 直接 TryCandidate（審美もsfen39で評価）
        sync_cout << "info string [39枚直接候補2] " << mate_in << " ply: " << sfen << sync_endl;
        if (seen_sfens.count(sfen)) continue;  // 既知SFEN: EV不要でスキップ
        {
          komori::tsume::VerifyOptions opts39;
          opts39.max_ply = target_moves;
          opts39.max_nodes = komori::detail::ComputeNodesLimit(target_moves);
          opts39.double_king = false;
          // sfen39でdf-pn確認済みのため3倍時間を渡す（TryCandidate内でtime/3使用のため）
          auto result = TryCandidate(sfen, opts39, target_moves, time_limit_ms * 3);
          if (!result || seen_sfens.count(result->sfen)) continue;
          seen_insert(result->sfen);
          found.push_back(*result);
          sync_cout << "info string [" << target_moves << "手詰め] 発見(直接39枚) "
                    << static_cast<int>(found.size()) << "/" << count
                    << ": " << result->sfen << sync_endl;
          if (!output_file.empty()) komori::SaveTsumeProblems({*result}, output_file);
          if (static_cast<int>(found.size()) >= target_count) break;
        }
      }
    }
  }

  if (static_cast<int>(found.size()) < target_count) {
    sync_cout << "info string [" << target_moves
              << "手詰め] 試行回数上限（" << max_attempts << "回）に達しました" << sync_endl;
  }

  // TT とオプションを元に戻す
  Searcher().Init(g_option, static_cast<std::uint32_t>(Threads.size()));
}

// 逆算による創作（user tsume_compose）。df-pn の状態を共有するのでこの名前空間の中で読み込む。
#include "tsume_compose.ipp"

/// 全幅検証で現実的に作れる手数の上限。これより長い手数は逆算（tsume_compose）で作る。
constexpr int kExhaustiveGenerateMaxPly = 9;

/// 手数ごとの1問あたりの創作時間[秒]
int ComposeSecondsFor(int ply) { return ply <= 11 ? 300 : ply <= 17 ? 600 : 1200; }
}  // namespace

// USI拡張コマンド "user" のディスパッチャ
//
// サブコマンド:
//   user tsume_solve
//       現在の局面を詰将棋ルール検証付きで解答する
//       出力: checkmate <手順> / checkmate nomate / checkmate timeout
//
//   user tsume_generate <target_moves> [count] [output_file]
//       指定手数の詰将棋を count 問生成してファイルに保存する
//       target_moves : 目標手数 (default: 3)
//       count        : 生成問題数 (default: 1)
//       output_file  : 出力ファイル (default: tsume_output.sfen)
//
//   user tsume_batch_generate <start_moves> <end_moves> <step> [count_each] [output_file]
//       start_moves から end_moves まで step 刻みで各手数の詰将棋を生成する
//       count_each   : 各手数の生成問題数 (default: 1)
//       output_file  : 出力ファイル (default: tsume_batch.sfen)
//       例: user tsume_batch_generate 5 31 2 2 batch.sfen
//           → 5,7,9,11,...,31手詰めを各2問生成

void user_test(Position& pos, std::istringstream& is) {
  std::string token;
  is >> token;

  auto verify_and_output = [&](const std::string& input_sfen, komori::tsume::VerifyOptions options,
                               const std::string& save_file) {
    Position verify_pos; StateListPtr verify_states(new StateList(1));
    verify_pos.set(input_sfen, &verify_states->back(), Threads.main());
    const std::string canonical_input_sfen = verify_pos.sfen();
    const auto err = komori::ValidateTsumePosition(verify_pos);
    if (!err.empty()) { sync_cout << "info string [tsume] position error: " << err << sync_endl; return; }
    komori::tsume::ExhaustiveVerifier verifier(options);
    auto result = verifier.Run(verify_pos);
    const std::string normalized = result.complete
        ? CanonicalizeVerified(canonical_input_sfen, options, result) : canonical_input_sfen;
    AnalyzeUnnecessaryPieces(canonical_input_sfen, options, result);
    auto record = komori::tsume::MakeRecord(verify_pos, normalized, options, std::move(result));
    sync_cout << "info string tsume_json " << komori::tsume::ToJson(record, verify_pos) << sync_endl;
    if (!save_file.empty())
      sync_cout << "info string [tsume_save] "
                << (komori::tsume::SaveJson(record, verify_pos, save_file) ? "saved " : "save failed ")
                << save_file << sync_endl;
    if (record.verification.proof == komori::tsume::Proof::kMate)
      sync_cout << "checkmate " << komori::tsume::detail::UsiLine(record.verification.principal) << sync_endl;
    else if (record.verification.complete) sync_cout << "checkmate nomate" << sync_endl;
    else sync_cout << "checkmate timeout" << sync_endl;
  };

  // user tsume_load <jsonl> [max_ply] [max_nodes]
  if (token == "tsume_load") {
    std::string filename; is >> filename;
    std::string loaded_sfen;
    if (filename.empty() || !komori::tsume::LoadSfenFromJson(filename, loaded_sfen)) {
      sync_cout << "info string [tsume_load] load failed " << filename << sync_endl; return;
    }
    komori::tsume::VerifyOptions options; std::string arg;
    if (is >> arg) options.max_ply = std::max(1, std::stoi(arg));
    if (is >> arg) options.max_nodes = std::max<std::uint64_t>(1, std::stoull(arg));
    Position probe; StateListPtr states(new StateList(1)); probe.set(loaded_sfen, &states->back(), Threads.main());
    options.double_king = probe.king_square(probe.side_to_move()) != SQ_NB;
    verify_and_output(komori::detail::CompleteDefenderReserve(loaded_sfen, options.double_king), options, "");
    return;
  }

  // Local extension search from the current composition.
  // user tsume_extend <count> <max_ply> <max_nodes> <jsonl>
  if (token == "tsume_extend") {
    int wanted_count = 3; komori::tsume::VerifyOptions options; std::string arg, filename = "tsume_extensions.jsonl";
    if (is >> arg) wanted_count = std::max(1, std::stoi(arg));
    if (is >> arg) options.max_ply = std::max(7, std::stoi(arg));
    if (is >> arg) options.max_nodes = std::max<std::uint64_t>(1, std::stoull(arg));
    if (is >> arg) filename = arg;
    options.double_king = pos.king_square(pos.side_to_move()) != SQ_NB;
    const std::string base_sparse = pos.sfen();
    const std::string base_sfen = komori::detail::CompleteDefenderReserve(base_sparse, options.double_king);
    Position base; StateListPtr base_states(new StateList(1)); base.set(base_sfen, &base_states->back(), Threads.main());
    komori::tsume::ExhaustiveVerifier base_verifier(options); auto base_result = base_verifier.Run(base);
    if (!base_result.complete || base_result.proof != komori::tsume::Proof::kMate) {
      sync_cout << "info string [tsume_extend] base position is not a verified mate" << sync_endl; return;
    }
    const std::string parent_id = komori::tsume::detail::StableId(base.sfen() + komori::tsume::detail::UsiLine(base_result.principal));
    std::istringstream parts(base_sparse); std::string board_text, turn, hands, move_no;
    parts >> board_text >> turn >> hands >> move_no;
    komori::detail::SfenBoard source; komori::detail::ParseSfenBoard(board_text, source);
    std::mt19937 rng(std::random_device{}()); std::uniform_int_distribution<int> sq(0, 8), type(0, 6);
    const std::array<char, 7> piece_chars{{'P','L','N','S','G','B','R'}};
    std::unordered_set<std::string> ids; int saved = 0;
    for (int attempt = 0; attempt < 1000 && saved < wanted_count; ++attempt) {
      auto board = source; const int operation = attempt % 6; std::string diff;
      std::vector<std::pair<int,int>> movable, empty;
      for (int r = 0; r < 9; ++r) for (int f = 0; f < 9; ++f) {
        if (board[r][f].empty()) empty.push_back({r,f});
        else if (board[r][f] != "k" && board[r][f] != "K") movable.push_back({r,f});
      }
      if (operation == 0 && !movable.empty() && !empty.empty()) {
        auto from = movable[rng() % movable.size()], to = empty[rng() % empty.size()];
        board[to.first][to.second] = board[from.first][from.second]; board[from.first][from.second].clear(); diff = "piece move";
      } else if (operation == 1 && !movable.empty()) {
        auto at = movable[rng() % movable.size()]; board[at.first][at.second].clear(); diff = "piece removal";
      } else if (operation == 2 && !movable.empty()) {
        auto at = movable[rng() % movable.size()]; const bool black = std::isupper(static_cast<unsigned char>(board[at.first][at.second].back()));
        char c = piece_chars[type(rng)]; board[at.first][at.second] = std::string(1, black ? c : static_cast<char>(std::tolower(c))); diff = "piece type change";
      } else if (operation == 3 && !movable.empty()) {
        auto at = movable[rng() % movable.size()]; auto& p = board[at.first][at.second];
        const char raw = static_cast<char>(std::toupper(static_cast<unsigned char>(p.back())));
        if (raw != 'G') { p = p.size() == 2 ? p.substr(1) : "+" + p; diff = "promotion toggle"; }
      } else if (operation == 4 && !empty.empty()) {
        bool done = false; for (int r = 0; r < 9 && !done; ++r) for (int f = 0; f < 9 && !done; ++f)
          if (board[r][f] == "k") { auto to = empty[rng() % empty.size()]; board[to.first][to.second] = "k"; board[r][f].clear(); done = true; diff = "defender king move"; }
      } else if (operation == 5 && !empty.empty()) {
        auto to = empty[rng() % empty.size()]; board[to.first][to.second] = std::string(1, piece_chars[type(rng)]); diff = "attacker piece addition";
      }
      if (diff.empty()) continue;
      std::string candidate_sparse = komori::detail::BuildSfenBoard(board) + " " + turn + " " + hands + " " + move_no;
      std::string candidate_sfen = komori::detail::CompleteDefenderReserve(candidate_sparse, options.double_king);
      Position candidate; StateListPtr states(new StateList(1)); candidate.set(candidate_sfen, &states->back(), Threads.main());
      if (!komori::ValidateTsumePosition(candidate).empty()) continue;
      komori::tsume::ExhaustiveVerifier verifier(options); auto result = verifier.Run(candidate);
      if (!result.complete || result.proof != komori::tsume::Proof::kMate || !result.unique) continue;
      AnalyzeUnnecessaryPieces(candidate.sfen(), options, result);
      auto normalized = CanonicalizeVerified(candidate.sfen(), options, result);
      auto record = komori::tsume::MakeRecord(candidate, normalized, options, std::move(result), parent_id);
      if (!record.aesthetic_pass || !ids.insert(record.canonical_id).second) continue;
      int same = 0, total = 0; for (int r = 0; r < 9; ++r) for (int f = 0; f < 9; ++f)
        if (!source[r][f].empty() || !board[r][f].empty()) { ++total; if (source[r][f] == board[r][f]) ++same; }
      record.parent_similarity = total ? double(same) / total : 1.0; record.parent_mate_ply = base_result.mate_ply;
      record.parent_diff = diff; record.extension_reason = record.verification.mate_ply > base_result.mate_ply
          ? "added a forced checking/escape phase" : "preserved the mating structure under local mutation";
      if (!komori::tsume::SaveJson(record, candidate, filename)) break;
      ++saved; sync_cout << "info string [tsume_extend] " << saved << '/' << wanted_count << ' '
                        << base_result.mate_ply << "->" << record.verification.mate_ply << " " << diff << sync_endl;
    }
    sync_cout << "info string [tsume_extend] saved " << saved << " candidates to " << filename << sync_endl;
    return;
  }

  // Bounded exhaustive composition verification.  Unlike tsume_solve this
  // enumerates every root attack and every legal defence and emits one JSON
  // object suitable for saving/reloading by tools.
  //   user tsume_verify [max_ply] [max_nodes] [known USI moves...]
  if (token == "tsume_answer_alternatives") {
    std::string v;
    is >> v;
    g_answer_check_alternatives = v != "off";
    return;
  }
  if (token == "tsume_answer_tree") {
    //   user tsume_answer_tree <max_nodes> [ms]   (max_nodes 0: 木を出力しない)
    std::string v;
    if (is >> v) g_tree_max_nodes = static_cast<std::size_t>(std::stoull(v));
    if (is >> v) g_tree_ms = std::stoull(v);
    return;
  }
  if (token == "tsume_answer") {
    AnswerTsume(pos, is);
    return;
  }
  // 診断用: user dfpn_probe <max_len> <無駄合判定 0/1> <ms>
  //   tsume_answer の部分問題と同じ設定で df-pn を1回動かし、状態と手順（検証前）を出力する
  if (token == "dfpn_probe") {
    int max_len = 0, futile = 1;
    std::uint64_t ms = 1000;
    std::string v;
    if (is >> v) max_len = std::stoi(v);
    if (is >> v) futile = std::stoi(v);
    if (is >> v) ms = std::stoull(v);
    const std::string sfen = pos.sfen();
    std::ostringstream out;
    {
      compose::QuietDfpnScope scope(32);
      komori::g_futile_interposition = futile != 0;
      komori::g_futile_probe_len = max_len > 0 ? max_len : 31;
      const auto d = RunDfpn(sfen, ms, max_len);
      out << "state=" << NodeStateName(d.state) << " len=" << d.len << " minProven=" << d.min_proven
          << " validatedPv=" << komori::ToString(d.moves) << " rawPv=" << komori::ToString(Searcher().BestMoves())
          << " provenLen=" << Searcher().ProvenLen().Len();
    }
    sync_cout << "info string [dfpn_probe] " << out.str() << sync_endl;
    return;
  }

  // user tsume_solve_nodes <ファイル>: 各作品を解く読みの量（局面数、tsume_rescore の solve と同じ測り方）を出す
  if (token == "tsume_solve_nodes") {
    std::string file;
    is >> file;
    compose::QuietDfpnScope scope(32);
    int n = 0;
    for (const auto& p : komori::LoadTsumeProblems(file)) {
      const std::string sfen = komori::detail::CompleteDefenderReserve(p.sfen, false);
      komori::g_futile_interposition = false;
      const auto r = MeasureEffort(sfen, compose::kSolveEffortMs);
      sync_cout << "info string [solve_nodes] " << ++n << ' ' << r.nodes << ' ' << NodeStateName(r.state) << ' '
                << sfen << sync_endl;
    }
    sync_cout << "info string [solve_nodes] done " << n << sync_endl;
    return;
  }

  // 診断用: user effort_probe <ms> <回数>  現局面で MeasureEffort を無駄合判定 0/1 × 手数上限 7/31 で回数ずつ測る
  if (token == "effort_probe") {
    std::uint64_t ms = 1200;
    int reps = 3;
    std::string v;
    if (is >> v) ms = std::stoull(v);
    if (is >> v) reps = std::stoi(v);
    const std::string sfen = pos.sfen();
    compose::QuietDfpnScope scope(32);
    for (int futile = 0; futile < 2; ++futile)
      for (int plen : {7, 31})
        for (int k = 0; k < reps; ++k) {
          komori::g_futile_interposition = futile != 0;
          komori::g_futile_probe_len = plen;
          const auto t0 = std::chrono::steady_clock::now();
          const auto r = MeasureEffort(sfen, ms);
          const auto el = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
          sync_cout << "info string [effort_probe] futile=" << futile << " plen=" << plen << " nodes=" << r.nodes
                    << " state=" << NodeStateName(r.state) << " ms=" << el.count() << sync_endl;
        }
    sync_cout << "info string [effort_probe] done" << sync_endl;
    return;
  }

  if (token == "tsume_verify") {
    const bool double_king = pos.king_square(pos.side_to_move()) != SQ_NB;
    const std::string completed_sfen =
        komori::detail::CompleteDefenderReserve(pos.sfen(), double_king);
    komori::tsume::VerifyOptions options;
    std::string arg;
    if (is >> arg) options.max_ply = std::max(1, std::stoi(arg));
    if (is >> arg) options.max_nodes = std::max<std::uint64_t>(1, std::stoull(arg));
    while (is >> arg) options.intended_usi.push_back(arg);
    options.double_king = double_king;
    verify_and_output(completed_sfen, options, "");
    return;
  }

  // user tsume_save <max_ply> <max_nodes> <jsonl> [known USI moves...]
  if (token == "tsume_save") {
    komori::tsume::VerifyOptions options; std::string arg, filename;
    if (is >> arg) options.max_ply = std::max(1, std::stoi(arg));
    if (is >> arg) options.max_nodes = std::max<std::uint64_t>(1, std::stoull(arg));
    is >> filename; while (is >> arg) options.intended_usi.push_back(arg);
    options.double_king = pos.king_square(pos.side_to_move()) != SQ_NB;
    verify_and_output(komori::detail::CompleteDefenderReserve(pos.sfen(), options.double_king), options, filename);
    return;
  }

  // -----------------------------------------------------------------------
  // モード1: 詰将棋解答モード
  // -----------------------------------------------------------------------
  if (token == "tsume_solve") {
    const auto err = komori::ValidateTsumePosition(pos);
    if (!err.empty()) {
      sync_cout << "info string [tsume_solve] 局面エラー: " << err << sync_endl;
      return;
    }

    sync_cout << "info string [tsume_solve] ルール検証: OK" << sync_endl;
    sync_cout << "info string [tsume_solve] 探索開始..." << sync_endl;

    const std::string sfen = pos.sfen();
    Position solve_pos;
    StateListPtr st(new StateList(1));
    solve_pos.set(sfen, &st->back(), Threads.main());

    Search::LimitsType limits;
    limits.mate = INT32_MAX;

    Time.reset();
    Threads.start_thinking(solve_pos, st, limits, false);
    Threads.main()->wait_for_search_finished();

    if (g_search_result == komori::NodeState::kProven) {
      sync_cout << "info string [tsume_solve] "
                << Searcher().BestMoves().size() << "手詰め" << sync_endl;
    } else if (g_search_result == komori::NodeState::kDisproven) {
      sync_cout << "info string [tsume_solve] 不詰" << sync_endl;
    } else if (g_search_result == komori::NodeState::kRepetition) {
      sync_cout << "info string [tsume_solve] 連続王手の千日手（攻め方の負け）" << sync_endl;
    } else {
      sync_cout << "info string [tsume_solve] 探索打ち切り" << sync_endl;
    }
    return;
  }

  // -----------------------------------------------------------------------
  // モード2: 詰将棋単手数生成モード
  // user tsume_generate <target_moves> [count] [output_file]
  // -----------------------------------------------------------------------
  if (token == "tsume_generate") {
    int target_moves        = 9;
    int count               = 1;
    std::string output_file = "tsume_output.sfen";
    {
      std::string t;
      if (is >> t) target_moves = std::stoi(t);
      if (is >> t) count        = std::stoi(t);
      if (is >> t) output_file  = t;
    }
    if (target_moves < 7 || target_moves % 2 == 0) {
      sync_cout << "info string [tsume_generate] エラー: 正式生成は7手以上の奇数のみです" << sync_endl;
      return;
    }

    sync_cout << "info string [tsume_generate] 開始: "
              << target_moves << "手詰め × " << count << "問"
              << " → " << output_file << sync_endl;
    sync_cout << "info string [tsume_generate] 時間上限: "
              << komori::detail::ComputeTimeLimitMs(target_moves) << "ms/局面" << sync_endl;

    std::mt19937 rng(std::random_device{}());
    // 既存ファイルを読み込み、重複・鏡像スキップに活用（target = count 問合計）
    auto found = komori::LoadTsumeProblems(output_file);
    const int existing = static_cast<int>(found.size());
    if (existing > 0)
      sync_cout << "info string [tsume_generate] 既存問題ロード: " << existing << "問" << sync_endl;
    const int need = std::max(0, count - existing);
    if (need == 0) {
      sync_cout << "info string [tsume_generate] 既に" << existing << "問あります（目標達成）" << sync_endl;
      return;
    }

    if (target_moves > kExhaustiveGenerateMaxPly) {
      // 全幅検証は 11 手以上で終わらないので、df-pn で検証する逆算創作を使う
      sync_cout << "info string [tsume_generate] " << target_moves
                << "手は逆算創作（tsume_compose）で作ります" << sync_endl;
      ComposeProblems(target_moves, need, output_file, compose::Theme::kAny, ComposeSecondsFor(target_moves),
                      static_cast<std::uint32_t>(rng()));
      return;
    }
    g_tsume_gen_silent = true;
    GenerateProblemsForMoves(target_moves, need, rng, found, output_file);
    g_tsume_gen_silent = false;

    if (found.empty()) {
      sync_cout << "info string [tsume_generate] 問題を生成できませんでした" << sync_endl;
    } else if (output_file.empty()) {
      komori::SaveTsumeProblems(found, output_file);
    }
    return;
  }

  // -----------------------------------------------------------------------
  // 逆算創作モード
  // user tsume_compose <手数> [件数] [ファイル] [テーマ] [1問あたり秒] [乱数seed]
  //   テーマ: any / sacrifice / interposition / non-promotion / discovered / limited-drop / probe
  // -----------------------------------------------------------------------
  // user tsume_avoid <ファイル|clear>
  //   以降の tsume_compose で、このファイルの作品と同じ収束（最後の3・5手の形）を出にくくする。重複局面も避ける
  // user tsume_rescore <SFENファイル> [出力jsonl] [部分問題ms=300]
  //   既存の作品を今の審美評価（紛れと意外性を含む）で採点し直す。完全性は調べない
  // user tsume_score <ファイル> [出力] [ms=300]: tsume_rescore と同じ審美点を、紛れの読みを測らずに速く付ける
  if (token == "tsume_score") {
    std::string file, out_file, t;
    std::uint64_t ms = 300;
    is >> file;
    if (is >> t) out_file = t == "-" ? "" : t;
    if (is >> t) ms = std::max<std::uint64_t>(50, std::stoull(t));
    compose::Rescore(file, out_file, ms, false);
    return;
  }

  if (token == "tsume_rescore") {
    std::string file, out_file;
    std::uint64_t ms = 300;
    is >> file >> out_file;
    std::string t;
    if (is >> t) ms = std::max<std::uint64_t>(50, std::stoull(t));
    if (out_file == "-") out_file.clear();
    compose::Rescore(file, out_file, ms);
    return;
  }

  // user tsume_idle <SFENファイル> [ms=600]: 各作品の遊び駒（動かず、除いても作意の手数以内に詰む駒）を数える
  if (token == "tsume_idle") {
    std::string file, t;
    std::uint64_t ms = 600;
    is >> file;
    if (is >> t) ms = std::max<std::uint64_t>(50, std::stoull(t));
    compose::ReportIdle(file, ms);
    return;
  }
  // user tsume_idle_weight <x>: 遊び駒1枚あたりの減点（組の中の z）
  if (token == "tsume_idle_weight") {
    double w;
    if (is >> w) komori::tsume::IdleWeight() = w;
    sync_cout << "info string [tsume_idle_weight] " << komori::tsume::IdleWeight() << sync_endl;
    return;
  }
  if (token == "tsume_avoid") {
    std::string file;
    if (!(is >> file)) {
      sync_cout << "info string [tsume_avoid] usage: user tsume_avoid <file|clear>" << sync_endl;
      return;
    }
    if (file == "clear")
      compose::AvoidFiles().clear();
    else
      compose::AvoidFiles().push_back(file);
    sync_cout << "info string [tsume_avoid] " << compose::AvoidFiles().size() << " files" << sync_endl;
    return;
  }

  // user tsume_seeds <件数> <ファイル> [最大手数=3] [秒=600] [乱数seed] [主題=any]
  //   乱数配置から短い完全作（金打ち以外で終わり、初形に成駒のないもの）を集める。収束テンプレートの候補探し用
  if (token == "tsume_seeds") {
    int count = 20, max_ply = 3, seconds = 600;
    std::string file = "tsume_seeds.sfen", t;
    std::uint32_t seed = std::random_device{}();
    if (is >> t) count = std::max(1, std::stoi(t));
    if (is >> t) file = t;
    if (is >> t) max_ply = std::max(1, std::stoi(t));
    if (is >> t) seconds = std::max(1, std::stoi(t));
    if (is >> t) seed = static_cast<std::uint32_t>(std::stoul(t));
    compose::Theme theme = compose::Theme::kAny;
    if (is >> t && !compose::ParseTheme(t, theme)) {
      sync_cout << "info string [tsume_seeds] unknown theme (invalid theme): " << t << sync_endl;
      return;
    }
    compose::CollectSeeds(count, max_ply, file, seed, seconds, theme);
    return;
  }

  // user tsume_dense <件数> <ファイル> [秒=600] [乱数seed] [最短手数=7] [最長手数=11] [修正回数=40]
  //   掲載作の初形くらい駒を置いた乱数配置を解き、完全作を審美評価で選んで保存する（逆算を使わない）
  if (token == "tsume_dense") {
    int count = 1, seconds = 600, min_ply = 7, max_ply = 11, repair = 40;
    std::string file = "tsume_dense.sfen", t;
    std::uint32_t seed = std::random_device{}();
    if (is >> t) count = std::max(1, std::stoi(t));
    if (is >> t) file = t;
    if (is >> t) seconds = std::max(1, std::stoi(t));
    if (is >> t) seed = static_cast<std::uint32_t>(std::stoul(t));
    if (is >> t) min_ply = std::max(1, std::stoi(t));
    if (is >> t) max_ply = std::max(min_ply, std::stoi(t));
    if (is >> t) repair = std::max(0, std::stoi(t));
    sync_cout << "info string [tsume_dense] start count=" << count << " " << min_ply << "-" << max_ply << "ply "
              << seconds << "s seed=" << seed << " repair=" << repair << " -> " << file << sync_endl;
    compose::DenseSearch(count, file, seconds, seed, min_ply, max_ply, repair);
    return;
  }

  // user tsume_improve <種ファイル> <出力ファイル> [秒=1800] [乱数seed] [最短手数=7] [最長手数=11] [保存する点=50]
  //   種の完全作を少しずつ変えて、予想評価（審美点）の高い完全作を探す（焼きなまし）
  // user tsume_rich <種ファイル> <出力ファイル> [秒=3600] [乱数seed] [最短=7] [最長=11] [保存点=60] [完全性を調べる見積り=55]
  //   完全性を問わず中身の濃い詰みを辿り、見積りが高いものだけ完全性を調べて余詰を駒で消す
  // user tsume_climb <種ファイル> <出力ファイル> [秒=3600] [最短=7] [最長=11] [保存点=60] [調べる近傍=30]
  //   完全作の1手の変更を全て試し、一番良い完全作へ移ることを繰り返す（タブー探索）
  if (token == "tsume_climb") {
    std::string seed_file, file = "tsume_climb.sfen", t;
    int seconds = 3600, min_ply = 7, max_ply = 11, verify = 30;
    double save_score = 60;
    is >> seed_file;
    if (is >> t) file = t;
    if (is >> t) seconds = std::max(1, std::stoi(t));
    if (is >> t) min_ply = std::max(1, std::stoi(t));
    if (is >> t) max_ply = std::max(min_ply, std::stoi(t));
    if (is >> t) save_score = std::stod(t);
    if (is >> t) verify = std::max(1, std::stoi(t));
    sync_cout << "info string [tsume_climb] start " << seed_file << " -> " << file << ' ' << seconds << "s "
              << min_ply << '-' << max_ply << "ply save>=" << save_score << " verify=" << verify << sync_endl;
    compose::ClimbSearch(seed_file, file, seconds, min_ply, max_ply, save_score, verify);
    return;
  }

  if (token == "tsume_rich") {
    std::string seed_file, file = "tsume_rich.sfen", t;
    int seconds = 3600, min_ply = 7, max_ply = 11;
    double save_score = 60, trigger = 55;
    std::uint32_t seed = std::random_device{}();
    is >> seed_file;
    if (is >> t) file = t;
    if (is >> t) seconds = std::max(1, std::stoi(t));
    if (is >> t) seed = static_cast<std::uint32_t>(std::stoul(t));
    if (is >> t) min_ply = std::max(1, std::stoi(t));
    if (is >> t) max_ply = std::max(min_ply, std::stoi(t));
    if (is >> t) save_score = std::stod(t);
    if (is >> t) trigger = std::stod(t);
    sync_cout << "info string [tsume_rich] start " << seed_file << " -> " << file << ' ' << seconds << "s seed=" << seed
              << ' ' << min_ply << '-' << max_ply << "ply save>=" << save_score << " trigger>=" << trigger << sync_endl;
    compose::RichSearch(seed_file, file, seconds, seed, min_ply, max_ply, save_score, trigger);
    return;
  }

  if (token == "tsume_improve") {
    std::string seed_file, file = "tsume_improve.sfen", t;
    int seconds = 1800, min_ply = 7, max_ply = 11;
    double save_score = 50;
    std::uint32_t seed = std::random_device{}();
    is >> seed_file;
    if (is >> t) file = t;
    if (is >> t) seconds = std::max(1, std::stoi(t));
    if (is >> t) seed = static_cast<std::uint32_t>(std::stoul(t));
    if (is >> t) min_ply = std::max(1, std::stoi(t));
    if (is >> t) max_ply = std::max(min_ply, std::stoi(t));
    if (is >> t) save_score = std::stod(t);
    sync_cout << "info string [tsume_improve] start " << seed_file << " -> " << file << ' ' << seconds
              << "s seed=" << seed << ' ' << min_ply << '-' << max_ply << "ply save>=" << save_score << sync_endl;
    compose::ImproveSearch(seed_file, file, seconds, seed, min_ply, max_ply, save_score);
    return;
  }

  // user tsume_compose_from <種ファイル> <手数> [件数] [ファイル] [テーマ] [1問あたり秒] [乱数seed]
  //   種ファイル（tsume_compose / tsume_generate の SFEN ファイル）の作品から逆算を続ける（長手数向け）
  if (token == "tsume_compose" || token == "tsume_compose_from") {
    std::vector<komori::TsumeGeneratedProblem> seed_pool;
    if (token == "tsume_compose_from") {
      std::string seed_file;
      is >> seed_file;
      seed_pool = komori::LoadTsumeProblems(seed_file);
      if (seed_pool.empty()) {
        sync_cout << "info string [tsume_compose] エラー (invalid seed file): 作品を読めません " << seed_file
                  << sync_endl;
        return;
      }
    }
    int target = 11, count = 1;
    std::string output_file = "tsume_compose.sfen", theme_name = "any", t;
    int seconds = -1;
    std::uint32_t seed = std::random_device{}();
    if (is >> t) target = std::stoi(t);
    if (is >> t) count = std::max(1, std::stoi(t));
    if (is >> t) output_file = t;
    if (is >> t) theme_name = t;
    if (is >> t) seconds = std::stoi(t);  // 0 以下なら手数に応じた既定値
    if (is >> t) seed = static_cast<std::uint32_t>(std::stoul(t));
    compose::Theme theme;
    if (target < 7 || target % 2 == 0) {
      sync_cout << "info string [tsume_compose] エラー (invalid ply): 手数は7以上の奇数です" << sync_endl;
      return;
    }
    if (!compose::ParseTheme(theme_name, theme)) {
      sync_cout << "info string [tsume_compose] エラー (invalid theme): 不明なテーマ " << theme_name
                << " (any / sacrifice / interposition / non-promotion / discovered / limited-drop / probe)"
                << sync_endl;
      return;
    }
    if (seconds <= 0) seconds = ComposeSecondsFor(target);
    sync_cout << "info string [tsume_compose] 開始: " << target << "手 × " << count << "問 テーマ=" << theme_name
              << " 1問あたり" << seconds << "秒 seed=" << seed << " → " << output_file << sync_endl;
    ComposeProblems(target, count, output_file, theme, seconds, seed, seed_pool);
    return;
  }

  // -----------------------------------------------------------------------
  // モード3: 詰将棋バッチ生成モード
  // user tsume_batch_generate <start_moves> <end_moves> <step> [count_each] [output_file]
  // -----------------------------------------------------------------------
  if (token == "tsume_batch_generate") {
    int start_moves         = 7;
    int end_moves           = 11;
    int step                = 2;
    int count_each          = 1;
    std::string output_file = "tsume_batch.sfen";
    {
      std::string t;
      if (is >> t) start_moves = std::stoi(t);
      if (is >> t) end_moves   = std::stoi(t);
      if (is >> t) step        = std::stoi(t);
      if (is >> t) count_each  = std::stoi(t);
      if (is >> t) output_file = t;
    }

    // 生成する手数リストを構築
    std::vector<int> move_counts;
    for (int m = start_moves; m <= end_moves; m += step) {
      if (m >= 7 && m % 2 == 1) move_counts.push_back(m);
    }

    if (move_counts.empty()) {
      sync_cout << "info string [tsume_batch_generate] エラー: 有効な手数がありません" << sync_endl;
      return;
    }

    sync_cout << "info string [tsume_batch_generate] 開始: "
              << start_moves << "〜" << end_moves << "手(step=" << step << ") × 各"
              << count_each << "問 → " << output_file << sync_endl;

    std::mt19937 rng(std::random_device{}());
    std::vector<komori::TsumeGeneratedProblem> all_found;
    int total = 0;

    g_tsume_gen_silent = true;

    for (int moves : move_counts) {
      sync_cout << "info string [tsume_batch_generate] ===== " << moves
                << "手詰め生成開始 (時間上限: "
                << komori::detail::ComputeTimeLimitMs(moves) << "ms/局面) =====" << sync_endl;

      int got = 0;
      if (moves > kExhaustiveGenerateMaxPly) {
        got = ComposeProblems(moves, count_each, output_file, compose::Theme::kAny, ComposeSecondsFor(moves),
                              static_cast<std::uint32_t>(rng()));
      } else {
        const std::size_t before = all_found.size();
        GenerateProblemsForMoves(moves, count_each, rng, all_found, output_file);
        got = static_cast<int>(all_found.size() - before);
      }

      total += got;
      sync_cout << "info string [tsume_batch_generate] " << moves << "手詰め: "
                << got << "/" << count_each << "問 完了" << sync_endl;
    }

    g_tsume_gen_silent = false;

    sync_cout << "info string [tsume_batch_generate] 合計 " << total
              << " 問生成完了" << sync_endl;

    if (!all_found.empty() && output_file.empty()) {
      komori::SaveTsumeProblems(all_found, output_file);
    }
    return;
  }

  // 不明なサブコマンド
  if (!token.empty()) {
    sync_cout << "info string [user] 不明なサブコマンド: " << token << sync_endl;
    sync_cout << "info string [user] 使い方:" << sync_endl;
    sync_cout << "info string [user]   user tsume_answer [部分問題ms] [全体df-pn ms] [作意USI手順...]" << sync_endl;
    sync_cout << "info string [user]   user tsume_answer_tree <最大ノード数> [ms]  (解答木の予算。0 で木なし)" << sync_endl;
    sync_cout << "info string [user]   user tsume_verify [上限手数] [上限ノード数] [既知USI手順...]" << sync_endl;
    sync_cout << "info string [user]   user tsume_save <上限手数> <上限ノード数> <JSONLファイル> [既知USI手順...]" << sync_endl;
    sync_cout << "info string [user]   user tsume_load <JSONLファイル> [上限手数] [上限ノード数]" << sync_endl;
    sync_cout << "info string [user]   user tsume_extend <件数> <上限手数> <上限ノード数> <JSONLファイル>" << sync_endl;
    sync_cout << "info string [user]   user tsume_solve" << sync_endl;
    sync_cout << "info string [user]   user tsume_generate <手数> [問題数] [ファイル]" << sync_endl;
    sync_cout << "info string [user]   user tsume_compose <手数> [問題数] [ファイル] [テーマ] [1問あたり秒] [seed]"
              << sync_endl;
    sync_cout << "info string [user]   user tsume_compose_from <種ファイル> <手数> [問題数] [ファイル] [テーマ] [秒] [seed]"
              << sync_endl;
    sync_cout << "info string [user]   user tsume_batch_generate <開始手数> <終了手数> <ステップ> [各問題数] [ファイル]" << sync_endl;
  }
}

// USIに追加オプションを設定したいときは、この関数を定義すること。
void USI::extra_option(USI::OptionsMap& o) {
  komori::EngineOption::Init(o);
}

void Search::init() {}

void Search::clear() {
  Threads.main()->wait_for_search_finished();
  Threads.clear();

  if (!g_path_key_init_flag) {
    g_path_key_init_flag = true;
    komori::PathKeyInit();
  }
  g_option.Reload(Options);

#if defined(USE_DEEP_DFPN)
  auto d = g_option.deep_dfpn_d_;
  auto e = g_option.deep_dfpn_e_;
  komori::DeepDfpnInit(d, e);
#endif

  Searcher().Init(g_option, Threads.size());
}

void MainThread::search() {
  const bool is_mate_search  = Search::Limits.mate != 0;
  const bool is_root_or_node = IsPosOrNode(rootPos);

  Searcher().NewSearch(rootPos, is_root_or_node);
  Threads.start_searching();
  Thread::search();
  Threads.stop = true;
  Threads.wait_for_search_finished();

  Move best_move = MOVE_NONE;
  if (g_search_result == komori::NodeState::kProven) {
    auto best_moves = Searcher().BestMoves();
    PrintResult(is_mate_search, LoseKind::kMate, komori::ToString(best_moves));
    if (!best_moves.empty()) best_move = best_moves[0];
  } else {
    if (g_search_result == komori::NodeState::kDisproven ||
        g_search_result == komori::NodeState::kRepetition) {
      PrintResult(is_mate_search, LoseKind::kNoMate);
    } else {
      PrintResult(is_mate_search, LoseKind::kTimeout);
    }
  }

  if (Search::Limits.mate == 0) {
    while (!Threads.stop && Search::Limits.infinite) Tools::sleep(1);
    sync_cout << "bestmove " << (best_move == MOVE_NONE ? "resign" : USI::move(best_move))
              << sync_endl;
    return;
  }
}

void Thread::search() {
  komori::InitializeThread(id(), Threads.size());
  const auto result = Searcher().Search(rootPos, IsPosOrNode(rootPos));
  if (id() == 0) g_search_result = result;
}

#endif  // USER_ENGINE
