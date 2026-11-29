// Shared solver for the manuscript-aligned CC/QNICC/tabu experiment.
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

enum class Mode { CC, QNICC, Tabu };

struct Options {
    int type = 0, time_limit = 900, imax1 = 10000, imax2 = 500;
    unsigned seed = 1;
    double lambda = 0.9, gamma = 1;
    Mode mode = Mode::QNICC;
    std::string path, certificate, mode_name = "qnicc";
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
        else if (k == "--mode") {
            o.mode_name = v;
            if (v == "cc") o.mode = Mode::CC;
            else if (v == "qnicc") o.mode = Mode::QNICC;
            else if (v == "tabu") o.mode = Mode::Tabu;
            else throw std::runtime_error("mode must be cc, qnicc or tabu");
        } else throw std::runtime_error("unknown option: " + k);
    }
    if (!o.type || o.path.empty()) throw std::runtime_error("--input_type and --data_file required");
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
    std::mt19937_64 choose_rng, tenure_rng;
    std::vector<unsigned char> selected, best, locked, changed;
    std::vector<int> cover;
    std::vector<i64> contribution, tabu_until, pulls;
    std::vector<double> icc, rewards;
    i64 cost = 0, profit = 0, best_profit = 0, arm_pulls = 0;
    i64 rounds = 0, moves = 0, resets = 0, main_step = 0, waits = 0;
    i64 additions = 0, removals = 0, main_checks = 0, blocked = 0;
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
        if (track && o.mode == Mode::QNICC) icc[j] -= std::abs(delta);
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
            if (track && o.mode == Mode::CC)
                for (int j : g.sets[e]) changed[j] = 1;
        }
        if (track) {
            if (o.mode == Mode::CC) changed[i] = 0;
            else if (o.mode == Mode::QNICC) icc[i] = o.lambda * contribution[i];
            else {
                const int tenure = std::uniform_int_distribution<int>(0, 9)(tenure_rng);
                // Deny the next 'tenure' iterations. Zero imposes no denial.
                tabu_until[i] = main_step + tenure + 1;
            }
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

    bool eligible(int i, bool add) const {
        if (o.mode == Mode::CC) return changed[i] != 0;
        if (o.mode == Mode::QNICC) return icc[i] <= 0;
        if (main_step >= tabu_until[i]) return true;
        const i64 new_cost = cost + (add ? g.cost[i] : -g.cost[i]);
        const i64 new_profit = profit + (add ? contribution[i] : -contribution[i]);
        return new_cost <= g.budget && new_profit > best_profit;
    }

    struct Selection { int item = -1; int ties = 0; double ucb = 0; };
    void consider(Selection& s, int i, bool add, bool mab, double log_pulls) {
        int cmp = 0;
        double value = 0;
        if (mab) {
            value = pulls[i] == 0 ? std::numeric_limits<double>::infinity() :
                rewards[i] / pulls[i] + o.gamma * std::sqrt(log_pulls / pulls[i]);
            cmp = (value > s.ucb) - (value < s.ucb);
        } else if (s.item >= 0) {
            const __int128 a = __int128(contribution[i]) * g.cost[s.item];
            const __int128 b = __int128(contribution[s.item]) * g.cost[i];
            cmp = (a > b) - (a < b);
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

    int select_main(bool add, bool mab, bool& had_candidates) {
        const double log_pulls = arm_pulls > 0 ? std::log(double(arm_pulls)) : 0;
        Selection s;
        had_candidates = false;
        for (int i = 0; i < g.m; ++i) {
            if (selected[i] == add) continue;
            had_candidates = true;
            ++main_checks;
            if (eligible(i, add)) consider(s, i, add, mab, log_pulls);
            else ++blocked;
        }
        if (s.item < 0 && had_candidates && o.mode != Mode::Tabu) {
            ++resets;
            for (int i = 0; i < g.m; ++i) if (selected[i] != add) {
                if (o.mode == Mode::CC) changed[i] = 1;
                else icc[i] = 0;
                consider(s, i, add, mab, log_pulls);
            }
        }
        return s.item;
    }

    void construct() {
        while (!expired()) {
            Selection s;
            for (int i = 0; i < g.m; ++i)
                if (!selected[i]) consider(s, i, true, false, 0);
            if (s.item < 0 || cost + g.cost[s.item] > g.budget || expired()) break;
            move(s.item, false);
            save_best();
        }
    }

    void main_search() {
        std::fill(changed.begin(), changed.end(), 1);
        std::fill(icc.begin(), icc.end(), 0);
        std::fill(tabu_until.begin(), tabu_until.end(), 0);
        for (int nonimproving = 0; nonimproving < o.imax1 && !expired();) {
            const bool add = cost <= g.budget;
            const bool mab = add && draw(1) == 1;
            bool had_candidates;
            const int i = select_main(add, mab, had_candidates);
            if (expired() || !had_candidates) break;
            bool improvement = false;
            if (i >= 0) {
                if (mab) {
                    rewards[i] += double(contribution[i]) / std::max<i64>(cost + g.cost[i] - g.budget, 1);
                    ++pulls[i];
                    ++arm_pulls;
                }
                move(i, true);
                improvement = save_best();
            } else {
                // No admissible tabu move: let the tenure advance one step.
                ++waits;
            }
            ++main_step;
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
                if (!selected[i] && cost + g.cost[i] <= g.budget) consider(s, i, true, false, 0);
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
                if (selected[i] != add && (add || !locked[i])) consider(s, i, add, false, 0);
            if (s.item < 0 || expired()) break;
            move(s.item, false);
            save_best();
        }
    }

public:
    Solver(const Graph& g, const Options& o)
        : g(g), o(o), choose_rng(o.seed), tenure_rng(std::uint64_t(o.seed) ^ 0x243f6a8885a308d3ULL),
          selected(g.m), best(g.m), locked(g.m), changed(g.m),
          cover(g.n), contribution(g.m), tabu_until(g.m), pulls(g.m), icc(g.m), rewards(g.m) {}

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
                  << " main_checks=" << main_checks << " blocked=" << blocked << " tabu_waits=" << waits << '\n';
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
