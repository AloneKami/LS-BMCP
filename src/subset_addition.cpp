// Shared solver for the manuscript-aligned MAB addition-policy experiment.
// Incremental coverage updates follow the Add_Item/Remove_Item kernel in
// historical snapshot 6447915; search control follows the manuscript.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

using i64 = std::int64_t;

enum class Policy { UCB, Greedy, Random, Mixed };
enum class Rule { Greedy, UCB, Uniform };

struct Options {
    int type = 0, time_limit = 900, imax1 = 10000, imax2 = 500;
    unsigned seed = 1;
    int greedy_pct = 50, ucb_pct = 25;
    double lambda = 0.9, gamma = 1;
    Policy policy = Policy::UCB;
    std::string path, certificate, mode_name = "ucb";
    bool verify_moves = false;
};

static i64 integer(const std::string& arg, i64 low, i64 high) {
    std::size_t pos = 0;
    const i64 x = std::stoll(arg, &pos);
    if (pos != arg.size() || x < low || x > high)
        throw std::runtime_error("invalid integer: " + arg);
    return x;
}

static double real(const std::string& arg, double low, double high) {
    std::size_t pos = 0;
    const double x = std::stod(arg, &pos);
    if (pos != arg.size() || !std::isfinite(x) || x < low || x > high)
        throw std::runtime_error("invalid real: " + arg);
    return x;
}

static Options parse_args(int argc, char** argv) {
    Options o;
    bool custom_mix = false;
    if (argc % 2 != 1) throw std::runtime_error("each option requires a value");
    for (int j = 1; j < argc; j += 2) {
        const std::string k = argv[j], v = argv[j + 1];
        if (k == "--input_type") o.type = integer(v, 1, 2);
        else if (k == "--data_file") o.path = v;
        else if (k == "--seed") o.seed = integer(v, 0, std::numeric_limits<unsigned>::max());
        else if (k == "--time_limit") o.time_limit = integer(v, 1, 86400);
        else if (k == "--imax1") o.imax1 = integer(v, 1, 10000000);
        else if (k == "--imax2") o.imax2 = integer(v, 1, 10000000);
        else if (k == "--lambda") o.lambda = real(v, 0.000001, 1000);
        else if (k == "--gamma") o.gamma = real(v, 0, 1000);
        else if (k == "--certificate") o.certificate = v;
        else if (k == "--verify_moves") o.verify_moves = integer(v, 0, 1);
        else if (k == "--greedy_pct") {
            o.greedy_pct = integer(v, 0, 100);
            custom_mix = true;
        } else if (k == "--ucb_pct") {
            o.ucb_pct = integer(v, 0, 100);
            custom_mix = true;
        } else if (k == "--mode") {
            o.mode_name = v;
            if (v == "ucb") o.policy = Policy::UCB;
            else if (v == "greedy") o.policy = Policy::Greedy;
            else if (v == "random") o.policy = Policy::Random;
            else if (v == "mixed") o.policy = Policy::Mixed;
            else throw std::runtime_error("mode must be ucb, greedy, random or mixed");
        } else throw std::runtime_error("unknown option: " + k);
    }
    if (!o.type || o.path.empty()) throw std::runtime_error("--input_type and --data_file required");
    if (custom_mix && o.policy != Policy::Mixed)
        throw std::runtime_error("percentage options require --mode mixed");
    if (o.greedy_pct + o.ucb_pct > 100)
        throw std::runtime_error("--greedy_pct + --ucb_pct must not exceed 100");
    return o;
}

struct Graph {
    int m, n;
    i64 budget;
    std::vector<i64> cost, profit;
    std::vector<std::vector<int>> elem, sets;
    Graph(int m, int n, i64 budget)
        : m(m), n(n), budget(budget), cost(m), profit(n), elem(m), sets(n) {}
    void incidence(int i, int e) {
        elem[i].push_back(e);
        sets[e].push_back(i);
    }
};

static i64 read_number(std::istream& in, i64 low, i64 high) {
    i64 x;
    if (!(in >> x) || x < low || x > high)
        throw std::runtime_error("invalid or truncated numerical input");
    return x;
}

static void read_label(std::istream& in, const std::regex& label) {
    std::string line;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        if (!std::regex_match(line, label)) throw std::runtime_error("unexpected input label: " + line);
        return;
    }
    throw std::runtime_error("missing input label");
}

static Graph read_graph(const Options& o) {
    std::ifstream in(o.path);
    if (!in) throw std::runtime_error("cannot read " + o.path);
    constexpr int max_size = 10000000;
    constexpr int max_value = std::numeric_limits<int>::max();
    if (o.type == 2) {
        const int m = read_number(in, 1, max_size);
        const int n = read_number(in, 1, max_size);
        const i64 edges = read_number(in, 0, i64(m) * n);
        const i64 b = read_number(in, 0, max_value);
        Graph g(m, n, b);
        for (i64 k = 0; k < edges; ++k) {
            const int i = read_number(in, 1, m) - 1;
            const int e = read_number(in, 1, n) - 1;
            g.incidence(i, e);
        }
        for (auto& row : g.elem) {
            std::sort(row.begin(), row.end());
            if (std::adjacent_find(row.begin(), row.end()) != row.end())
                throw std::runtime_error("duplicate incidence");
        }
        for (i64& x : g.cost) x = read_number(in, 1, max_value);
        for (i64& x : g.profit) x = read_number(in, 0, max_value);
        std::string extra;
        if (in >> extra) throw std::runtime_error("trailing input tokens");
        return g;
    }
    std::string line;
    while (std::getline(in, line) && line.find_first_not_of(" \t\r") == std::string::npos) {}
    std::smatch match;
    if (!std::regex_match(line, match, std::regex(R"(\s*m\s*=\s*([0-9]+)\s+n\s*=\s*([0-9]+)\s+knapsack size\s*=\s*([0-9]+)\s*)")))
        throw std::runtime_error("bad dense instance header");
    const int m = integer(match[1], 1, max_size);
    const int n = integer(match[2], 1, max_size);
    Graph g(m, n, integer(match[3], 0, max_value));
    read_label(in, std::regex(R"(\s*The weight of [0-9]+ items(?:_next)?\s*)"));
    for (i64& x : g.cost) x = read_number(in, 1, max_value);
    read_label(in, std::regex(R"(\s*The profit of [0-9]+ elements(?:_next)?\s*)"));
    for (i64& x : g.profit) x = read_number(in, 0, max_value);
    read_label(in, std::regex(R"(\s*Relation mat(?:ix|rix)\s*)"));
    for (int i = 0; i < m; ++i) {
        for (int e = 0; e < n; ++e) {
            char x;
            if (!(in >> x) || (x != '0' && x != '1'))
                throw std::runtime_error("invalid or truncated dense matrix");
            if (x == '1') g.incidence(i, e);
        }
    }
    std::string extra;
    if (in >> extra) throw std::runtime_error("trailing input tokens");
    return g;
}

class Solver {
    const Graph& g;
    const Options& o;
    std::mt19937_64 choose_rng, uniform_rng;
    std::vector<unsigned char> selected, best, locked;
    std::vector<int> cover;
    std::vector<i64> contribution, pulls;
    std::vector<double> icc, rewards;
    i64 cost = 0, profit = 0, best_profit = 0, arm_pulls = 0;
    i64 rounds = 0, moves = 0, resets = 0;
    i64 additions = 0, removals = 0, main_checks = 0, blocked = 0;
    i64 greedy_adds = 0, ucb_adds = 0, random_adds = 0;
    i64 explore_checks = 0, explore_nongreedy = 0;
    static constexpr i64 check_stride = 64;
    double time_best = 0;
    std::clock_t started{};

    double cpu() const { return double(std::clock() - started) / CLOCKS_PER_SEC; }
    bool expired() const { return cpu() >= o.time_limit; }
    int draw(int high) { return std::uniform_int_distribution<int>(0, high)(choose_rng); }

    void empty_solution() {
        std::fill(selected.begin(), selected.end(), 0);
        std::fill(cover.begin(), cover.end(), 0);
        std::fill(contribution.begin(), contribution.end(), 0);
        cost = profit = 0;
        for (int i = 0; i < g.m; ++i)
            for (int e : g.elem[i]) contribution[i] += g.profit[e];
    }

    void change_contribution(int j, i64 delta, bool track) {
        contribution[j] += delta;
        // In one move, every changed contribution of an unmoved subset
        // changes in the same direction, so the elementwise impacts add.
        if (track) icc[j] -= std::abs(delta);
    }

    void move(int i, bool track) {
        const bool add = !selected[i];
        selected[i] = add;
        cost += add ? g.cost[i] : -g.cost[i];
        for (int e : g.elem[i]) {
            const int previous = cover[e];
            cover[e] += add ? 1 : -1;
            const i64 p = g.profit[e];
            if (add && previous == 0) {
                profit += p;
                for (int j : g.sets[e]) if (j != i && !selected[j]) change_contribution(j, -p, track);
            } else if (!add && previous == 1) {
                profit -= p;
                for (int j : g.sets[e]) if (j != i && !selected[j]) change_contribution(j, p, track);
            } else if ((add && previous == 1) || (!add && previous == 2)) {
                for (int j : g.sets[e]) if (j != i && selected[j]) {
                    change_contribution(j, add ? -p : p, track);
                    break;
                }
            }
        }
        if (track) {
            icc[i] = o.lambda * contribution[i];
            add ? ++additions : ++removals;
        }
        ++moves;
        if (o.verify_moves) verify_state();
    }

    void verify_state() const {
        std::vector<int> counted(g.n);
        i64 c = 0, p = 0;
        for (int i = 0; i < g.m; ++i) if (selected[i]) {
            c += g.cost[i];
            for (int e : g.elem[i]) ++counted[e];
        }
        for (int e = 0; e < g.n; ++e) if (counted[e]) p += g.profit[e];
        if (c != cost || p != profit || counted != cover) throw std::logic_error("state mismatch");
        for (int i = 0; i < g.m; ++i) {
            i64 d = 0;
            for (int e : g.elem[i]) if (counted[e] == selected[i]) d += g.profit[e];
            if (d != contribution[i]) throw std::logic_error("contribution mismatch");
        }
    }

    bool save_best() {
        if (cost > g.budget || profit <= best_profit) return false;
        const double now = cpu();
        if (now >= o.time_limit) return false;
        best_profit = profit;
        best = selected;
        time_best = now;
        std::cout << "TRACE time_s=" << now << " profit=" << profit << '\n';
        return true;
    }

    int compare_score(int i, int j) const {
        const __int128 a = __int128(contribution[i]) * g.cost[j];
        const __int128 b = __int128(contribution[j]) * g.cost[i];
        return (a > b) - (a < b);
    }

    struct Selection { int item = -1; int ties = 0; double ucb = 0; };
    void consider(Selection& s, int i, bool add, Rule rule, double log_pulls) {
        if (rule == Rule::Uniform) {
            // Reservoir sampling: every candidate has the same final probability.
            if (s.item < 0 || std::uniform_int_distribution<int>(0, s.ties)(uniform_rng) == 0)
                s.item = i;
            ++s.ties;
            return;
        }
        int cmp = 0;
        double value = 0;
        if (rule == Rule::UCB) {
            value = pulls[i] == 0 ? std::numeric_limits<double>::infinity() :
                rewards[i] / pulls[i] + o.gamma * std::sqrt(log_pulls / pulls[i]);
            cmp = (value > s.ucb) - (value < s.ucb);
        } else if (s.item >= 0) {
            cmp = compare_score(i, s.item);
            if (!add) cmp = -cmp;
        }
        if (s.item < 0 || cmp > 0) {
            s.item = i;
            s.ties = 1;
            s.ucb = value;
        } else if (cmp == 0 && draw(++s.ties - 1) == 0) {
            s.item = i;
        }
    }

    int select_main(bool add, Rule rule) {
        const double log_pulls = rule == Rule::UCB && arm_pulls > 0 ? std::log(double(arm_pulls)) : 0;
        Selection s;
        bool had_candidates = false;
        for (int i = 0; i < g.m; ++i) {
            if (selected[i] == add) continue;
            had_candidates = true;
            ++main_checks;
            if (icc[i] <= 0) consider(s, i, add, rule, log_pulls);
            else ++blocked;
        }
        if (s.item < 0 && had_candidates) {
            ++resets;
            for (int i = 0; i < g.m; ++i) if (selected[i] != add) {
                icc[i] = 0;
                consider(s, i, add, rule, log_pulls);
            }
        }
        return s.item;
    }

    void observe_exploration(int chosen) {
        // Sample one in 64 exploratory additions, without RNG or move effects.
        if ((ucb_adds + random_adds - 1) % check_stride != 0) return;
        ++explore_checks;
        for (int i = 0; i < g.m; ++i) {
            if (!selected[i] && icc[i] <= 0 && compare_score(i, chosen) > 0) {
                ++explore_nongreedy;
                break;
            }
        }
    }

    void construct() {
        while (!expired()) {
            Selection s;
            for (int i = 0; i < g.m; ++i)
                if (!selected[i]) consider(s, i, true, Rule::Greedy, 0);
            if (s.item < 0 || cost + g.cost[s.item] > g.budget || expired()) break;
            move(s.item, false);
            save_best();
        }
    }

    void main_search() {
        std::fill(icc.begin(), icc.end(), 0);
        for (int nonimproving = 0; nonimproving < o.imax1 && !expired();) {
            const bool add = cost <= g.budget;
            Rule rule = Rule::Greedy;
            if (add && o.policy == Policy::Mixed) {
                const int branch = draw(99);
                if (branch >= o.greedy_pct + o.ucb_pct) rule = Rule::Uniform;
                else if (branch >= o.greedy_pct) rule = Rule::UCB;
            } else if (add && o.policy != Policy::Greedy && draw(1) == 1) {
                rule = o.policy == Policy::UCB ? Rule::UCB : Rule::Uniform;
            }
            const int i = select_main(add, rule);
            if (i < 0 || expired()) break;
            if (rule == Rule::UCB) {
                rewards[i] += double(contribution[i]) / std::max<i64>(cost + g.cost[i] - g.budget, 1);
                ++pulls[i];
                ++arm_pulls;
                ++ucb_adds;
                observe_exploration(i);
            } else if (rule == Rule::Uniform) {
                ++random_adds;
                observe_exploration(i);
            } else if (add) {
                ++greedy_adds;
            }
            move(i, true);
            const bool improvement = save_best();
            nonimproving = improvement ? 0 : nonimproving + 1;
        }
    }

    void deepopt() {
        std::vector<unsigned char> incumbent_cover(g.n);
        for (int i = 0; i < g.m; ++i) if (best[i])
            for (int e : g.elem[i]) incumbent_cover[e] = 1;
        std::vector<int> u;
        for (int e = 0; e < g.n; ++e) if (!incumbent_cover[e]) u.push_back(e);
        const i64 total_cost = std::accumulate(g.cost.begin(), g.cost.end(), i64(0));
        const i64 lock_count = (g.budget * g.m) / (10 * total_cost);
        const int limit = int(std::min<i64>(u.size(), lock_count));
        // Partial Fisher-Yates yields a uniform distinct sample of uncovered elements.
        for (int j = 0; j < limit; ++j) std::swap(u[j], u[j + draw(int(u.size()) - 1 - j)]);
        u.resize(limit);
        empty_solution();
        std::fill(locked.begin(), locked.end(), 0);
        for (int e : u) {
            if (expired()) return;
            if (cover[e]) continue;
            Selection s;
            for (int i : g.sets[e])
                if (!selected[i] && cost + g.cost[i] <= g.budget) consider(s, i, true, Rule::Greedy, 0);
            if (s.item < 0) continue;
            if (expired()) return;
            locked[s.item] = 1;
            move(s.item, false);
            save_best();
        }
        for (int step = 0; step < o.imax2 && !expired(); ++step) {
            const bool add = cost <= g.budget;
            Selection s;
            for (int i = 0; i < g.m; ++i)
                if (selected[i] != add && (add || !locked[i])) consider(s, i, add, Rule::Greedy, 0);
            if (s.item < 0 || expired()) break;
            move(s.item, false);
            save_best();
        }
    }

public:
    Solver(const Graph& g, const Options& o)
        : g(g), o(o), choose_rng(o.seed), uniform_rng(std::uint64_t(o.seed) ^ 0x243f6a8885a308d3ULL),
          selected(g.m), best(g.m), locked(g.m),
          cover(g.n), contribution(g.m), pulls(g.m), icc(g.m), rewards(g.m) {}

    int solve() {
        started = std::clock();
        std::cout << std::fixed << std::setprecision(6);
        std::cout << "TRACE time_s=0.000000 profit=0\n";
        empty_solution();
        construct();
        while (!expired()) {
            ++rounds;
            main_search();
            if (!expired()) deepopt();
        }
        const double elapsed = cpu();
        std::vector<unsigned char> covered(g.n);
        i64 checked_cost = 0, checked_profit = 0;
        for (int i = 0; i < g.m; ++i) if (best[i]) {
            checked_cost += g.cost[i];
            for (int e : g.elem[i]) covered[e] = 1;
        }
        for (int e = 0; e < g.n; ++e) if (covered[e]) checked_profit += g.profit[e];
        const bool feasible = checked_cost <= g.budget && checked_profit == best_profit && time_best < o.time_limit;
        if (feasible && !o.certificate.empty()) {
            std::ofstream out(o.certificate);
            if (!out) throw std::runtime_error("cannot write certificate");
            for (int i = 0; i < g.m; ++i) if (best[i]) out << i + 1 << ' ';
            out << '\n';
            out.close();
            if (!out) throw std::runtime_error("cannot finish certificate");
        }
        std::cout << "RESULT mode=" << o.mode_name << " seed=" << o.seed
                  << " profit=" << best_profit << " cost=" << checked_cost << " budget=" << g.budget
                  << " feasible=" << feasible << " time_best_s=" << time_best << " elapsed_s=" << elapsed
                  << " rounds=" << rounds << " moves=" << moves << " resets=" << resets
                  << " additions=" << additions << " removals=" << removals
                  << " main_checks=" << main_checks << " blocked=" << blocked
                  << " greedy_adds=" << greedy_adds << " ucb_adds=" << ucb_adds
                  << " random_adds=" << random_adds << " explore_checks=" << explore_checks
                  << " explore_nongreedy=" << explore_nongreedy;
        if (o.policy == Policy::Mixed) {
            std::cout << " greedy_pct=" << o.greedy_pct << " ucb_pct=" << o.ucb_pct
                      << " random_pct=" << 100 - o.greedy_pct - o.ucb_pct;
        }
        std::cout << '\n';
        return feasible ? 0 : 2;
    }
};

int main(int argc, char** argv) {
    try {
        const auto options = parse_args(argc, argv);
        const auto graph = read_graph(options);
        Solver solver(graph, options);
        return solver.solve();
    } catch (const std::exception& e) {
        std::cerr << "ERROR " << e.what() << '\n';
        return 1;
    }
}
