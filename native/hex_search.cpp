// Hex-Search 2.0: Zero-Dependency Pure-CPU C++17 Hex AI Engine.
// Standard-library C++17 only; strict 11x11 flat arena, Lock-Free Shared-Tree GRAVE-UCB,
// 18-cell Radius-2 progressive bias, ICE fill-in, H-Search + in-tree knowledge, Exact VC Solver.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <numeric>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace hex {
using Clock = std::chrono::steady_clock;
constexpr int MAX_SIZE = 11, MAX_CELLS = MAX_SIZE * MAX_SIZE;
// Clockwise cyclic 6-neighbour offsets on the Hex grid.
constexpr int RING_DX[6] = {-1, -1, 0, 1, 1, 0};
constexpr int RING_DY[6] = {0, 1, 1, 0, -1, -1};
constexpr int16_t RING_RED_EDGE = -1;
constexpr int16_t RING_BLUE_EDGE = -2;
constexpr int16_t RING_CORNER = -3;
constexpr int16_t BRIDGE_EDGE_START = -1;
constexpr int16_t BRIDGE_EDGE_END = -2;

enum Colour : std::uint8_t { RED = 0, BLUE = 1, EMPTY = 2 };
inline Colour opposite(Colour c) { return c == RED ? BLUE : RED; }

inline double elapsed(Clock::time_point begin) {
    return std::chrono::duration<double>(Clock::now() - begin).count();
}
inline std::uint64_t mixed(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

#if defined(__SIZEOF_INT128__)
__extension__ using U128 = unsigned __int128;
constexpr bool HAS_BITBOARD128 = true;
#else
constexpr bool HAS_BITBOARD128 = false;
#endif
constexpr std::uint8_t BB_SENTINEL_RED = 128;
constexpr std::uint8_t BB_SENTINEL_BLUE = 129;
constexpr std::uint8_t BB_SENTINEL_EMPTY = 130;

// Exact 128-strip Marsaglia-Tsang Ziggurat table for N(0, 1).
struct ZigguratNormal {
    static constexpr double R = 3.44261985589665187;
    static constexpr double V = 9.91256303533647083e-03;
    std::array<double, 129> x{};
    std::array<double, 129> f{};
    std::array<double, 128> w{};
    std::array<std::uint64_t, 128> k{};

    ZigguratNormal() {
        constexpr double S = 72057594037927936.0; // 2^56
        constexpr double INV_S = 1.0 / S;
        const double fr = std::exp(-0.5 * R * R);
        x[0] = V / fr;
        x[1] = R;
        f[0] = 0.0;
        f[1] = fr;
        for (int i = 2; i < 128; ++i) {
            f[i] = f[i - 1] + V / x[i - 1];
            x[i] = std::sqrt(-2.0 * std::log(f[i]));
        }
        x[128] = 0.0;
        f[128] = 1.0;
        for (int i = 0; i < 128; ++i) {
            w[i] = x[i] * INV_S;
            k[i] = static_cast<std::uint64_t>((x[i + 1] / x[i]) * S);
        }
    }

    static const ZigguratNormal& instance() {
        static const ZigguratNormal table;
        return table;
    }
};

// Fast deterministic PRNG (xoshiro256**) with 128-strip Ziggurat normal and
// exact Marsaglia-Tsang Gamma / Beta sampling.
struct FastRng {
    std::uint64_t s[4]{};

    explicit FastRng(std::uint64_t seed = 378) { reseed(seed); }
    void reseed(std::uint64_t seed) {
        for (int i = 0; i < 4; ++i) {
            seed = mixed(seed);
            s[i] = seed;
        }
    }
    static inline std::uint64_t rotl(const std::uint64_t x, int k) {
        return (x << k) | (x >> (64 - k));
    }
    inline std::uint64_t next_u64() {
        const std::uint64_t result = rotl(s[1] * 5, 7) * 9;
        const std::uint64_t t = s[1] << 17;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 45);
        return result;
    }
    // Uniform double in (0, 1).
    inline double next_uniform() {
        return (static_cast<double>(next_u64() >> 11) + 0.5) * (1.0 / 9007199254740992.0);
    }
    // Division-free fast bounded integer in [0, range).
    inline int next_bounded(int range) {
        const std::uint64_t r = static_cast<std::uint64_t>(static_cast<std::uint32_t>(next_u64()));
        return static_cast<int>((r * static_cast<std::uint64_t>(range)) >> 32);
    }
    inline double next_normal() {
        const auto& zig = ZigguratNormal::instance();
        for (;;) {
            const std::uint64_t u = next_u64();
            const int i = static_cast<int>(u & 127ULL);
            const bool neg = ((u >> 7) & 1ULL) != 0ULL;
            const std::uint64_t r56 = u >> 8;
            const double x = static_cast<double>(r56) * zig.w[i];
            if (r56 < zig.k[i]) return neg ? -x : x;
            if (i == 0) {
                double tx, ty;
                do {
                    tx = -std::log(next_uniform()) / ZigguratNormal::R;
                    ty = -std::log(next_uniform());
                } while (ty + ty < tx * tx);
                const double res = ZigguratNormal::R + tx;
                return neg ? -res : res;
            }
            const double y = zig.f[i] + next_uniform() * (zig.f[i + 1] - zig.f[i]);
            if (y < std::exp(-0.5 * x * x)) return neg ? -x : x;
        }
    }
    // Exact Marsaglia-Tsang Gamma(shape, 1) sampler for shape > 0.
    inline double sample_gamma(double shape) {
        if (shape < 1.0) {
            const double u = next_uniform();
            return sample_gamma(shape + 1.0) * std::pow(u, 1.0 / shape);
        }
        const double d = shape - 1.0 / 3.0;
        const double c = 1.0 / std::sqrt(9.0 * d);
        for (;;) {
            double x, v;
            do {
                x = next_normal();
                v = 1.0 + c * x;
            } while (v <= 0.0);
            v = v * v * v;
            const double u = next_uniform();
            const double x2 = x * x;
            if (u < 1.0 - 0.0331 * x2 * x2) return d * v;
            if (std::log(u) < 0.5 * x2 + d * (1.0 - v + std::log(v))) return d * v;
        }
    }
    inline double sample_beta(double alpha, double beta_p, int fast_mode = 0) {
        if (fast_mode == 1 && alpha >= 1.0 && beta_p >= 1.0) {
            const double total = alpha + beta_p;
            const double mean = alpha / total;
            const double sd = std::sqrt((alpha * beta_p) / (total * total * (total + 1.0)));
            const double x = mean + sd * next_normal();
            return x <= 0.0 ? 1e-9 : (x >= 1.0 ? 1.0 - 1e-9 : x);
        }
        if (alpha >= 16.0 && beta_p >= 16.0) {
            const double total = alpha + beta_p;
            const double mean = alpha / total;
            const double sd = std::sqrt((alpha * beta_p) / (total * total * (total + 1.0)));
            const double x = mean + sd * next_normal();
            return x <= 0.0 ? 1e-9 : (x >= 1.0 ? 1.0 - 1e-9 : x);
        }
        const double ga = sample_gamma(alpha);
        const double gb = sample_gamma(beta_p);
        const double denom = ga + gb;
        return denom > 0.0 ? ga / denom : 0.5;
    }
};

struct BridgeCheck {
    std::int16_t ep1;
    std::int16_t ep2;
    std::int16_t save;
};

struct BridgeCheckBB {
    std::uint8_t ep1;
    std::uint8_t ep2;
    std::uint8_t save;
};

struct EdgeTemplate3 {
    std::int16_t stone;
    std::uint8_t edge_gid; // 0 = GID_START, 1 = GID_END
    std::array<std::int16_t, 8> carrier;
};

struct BoardTopology {
    int n = 0, cells = 0;
    std::array<std::uint8_t, MAX_CELLS> deg{};
    std::array<std::array<std::int16_t, 6>, MAX_CELLS> neighbors{};
    std::array<std::array<std::int16_t, 6>, MAX_CELLS> ring6{};
    std::array<std::array<std::int16_t, 6>, MAX_CELLS> bridge6{};
    std::array<std::array<std::int16_t, 6>, MAX_CELLS> straight6{};
    std::array<std::array<std::uint8_t, MAX_CELLS>, 2> edge_mask{};
    std::array<std::array<std::uint8_t, MAX_CELLS>, 2> bridge_count{};
    std::array<std::array<std::array<BridgeCheck, 6>, MAX_CELLS>, 2> bridges{};
    std::array<std::vector<EdgeTemplate3>, 2> edge3_templates{};
    std::array<double, MAX_CELLS> center_score{};
#if defined(__SIZEOF_INT128__)
    U128 bb_edge_start[2]{0, 0};
    U128 bb_edge_end[2]{0, 0};
    U128 bb_not_left = 0;
    U128 bb_not_right = 0;
    std::array<std::array<std::array<std::uint8_t, 6>, 121>, 2> ring6_bb{};
    std::array<std::array<std::array<std::uint8_t, 6>, 121>, 2> bridge6_bb{};
    std::array<std::array<std::array<std::uint8_t, 6>, 121>, 2> straight6_bb{};
    std::array<std::array<std::array<BridgeCheckBB, 6>, 121>, 2> bridges_bb{};
#endif

    static const BoardTopology& get(int size) {
        static std::array<BoardTopology, MAX_SIZE + 1> cache;
        static std::array<bool, MAX_SIZE + 1> ready{};
        if (!ready[size]) {
            BoardTopology t;
            t.init(size);
            cache[size] = t;
            ready[size] = true;
        }
        return cache[size];
    }

    void init(int size) {
        n = size;
        cells = size * size;
        const double center = (n - 1) / 2.0;
#if defined(__SIZEOF_INT128__)
        bb_edge_start[0] = bb_edge_start[1] = 0;
        bb_edge_end[0] = bb_edge_end[1] = 0;
        bb_not_left = 0;
        bb_not_right = 0;
#endif
        for (int x = 0; x < n; ++x) {
            for (int y = 0; y < n; ++y) {
                const int m = x * n + y;
                deg[m] = 0;
                edge_mask[RED][m] = static_cast<std::uint8_t>((x == 0 ? 1 : 0) | (x == n - 1 ? 2 : 0));
                edge_mask[BLUE][m] = static_cast<std::uint8_t>((y == 0 ? 1 : 0) | (y == n - 1 ? 2 : 0));
                center_score[m] = -std::abs(x - center) - std::abs(y - center);
#if defined(__SIZEOF_INT128__)
                if (n <= 11) {
                    const U128 bit = static_cast<U128>(1) << m;
                    if (x == 0) bb_edge_start[RED] |= bit;
                    if (x == n - 1) bb_edge_end[RED] |= bit;
                    if (y == 0) bb_edge_start[BLUE] |= bit;
                    if (y == n - 1) bb_edge_end[BLUE] |= bit;
                    if (y > 0) bb_not_left |= bit;
                    if (y < n - 1) bb_not_right |= bit;
                }
#endif
                for (int d = 0; d < 6; ++d) {
                    const int ax = x + RING_DX[d], ay = y + RING_DY[d];
                    if (ax >= 0 && ax < n && ay >= 0 && ay < n) {
                        const auto nb = static_cast<std::int16_t>(ax * n + ay);
                        neighbors[m][deg[m]++] = nb;
                        ring6[m][d] = nb;
                    } else if (ax < 0 && ay >= 0 && ay < n) {
                        ring6[m][d] = RING_RED_EDGE;
                    } else if (ax >= n && ay >= 0 && ay < n) {
                        ring6[m][d] = RING_RED_EDGE;
                    } else if (ay < 0 && ax >= 0 && ax < n) {
                        ring6[m][d] = RING_BLUE_EDGE;
                    } else if (ay >= n && ax >= 0 && ax < n) {
                        ring6[m][d] = RING_BLUE_EDGE;
                    } else {
                        ring6[m][d] = RING_CORNER;
                    }
                }
                static constexpr int B6_DX[6] = {-2, -1, 1, 2, 1, -1};
                static constexpr int B6_DY[6] = {1, 2, 1, -1, -2, -1};
                for (int d = 0; d < 6; ++d) {
                    const int bx = x + B6_DX[d], by = y + B6_DY[d];
                    if (bx >= 0 && bx < n && by >= 0 && by < n) {
                        bridge6[m][d] = static_cast<std::int16_t>(bx * n + by);
                    } else if ((bx < 0 || bx >= n) && by >= 0 && by < n) {
                        bridge6[m][d] = RING_RED_EDGE;
                    } else if ((by < 0 || by >= n) && bx >= 0 && bx < n) {
                        bridge6[m][d] = RING_BLUE_EDGE;
                    } else {
                        bridge6[m][d] = RING_CORNER;
                    }
                    const int sx = x + 2 * RING_DX[d], sy = y + 2 * RING_DY[d];
                    if (sx >= 0 && sx < n && sy >= 0 && sy < n) {
                        straight6[m][d] = static_cast<std::int16_t>(sx * n + sy);
                    } else if ((sx < 0 || sx >= n) && sy >= 0 && sy < n) {
                        straight6[m][d] = RING_RED_EDGE;
                    } else if ((sy < 0 || sy >= n) && sx >= 0 && sx < n) {
                        straight6[m][d] = RING_BLUE_EDGE;
                    } else {
                        straight6[m][d] = RING_CORNER;
                    }
                }
#if defined(__SIZEOF_INT128__)
                if (n <= 11) {
                    auto ring_to_bb = [](std::int16_t nb) -> std::uint8_t {
                        if (nb >= 0) return static_cast<std::uint8_t>(nb);
                        if (nb == RING_RED_EDGE) return BB_SENTINEL_RED;
                        if (nb == RING_BLUE_EDGE) return BB_SENTINEL_BLUE;
                        return BB_SENTINEL_EMPTY;
                    };
                    for (int d = 0; d < 6; ++d) {
                        ring6_bb[RED][m][d] = ring_to_bb(ring6[m][5 - d]);
                        ring6_bb[BLUE][m][d] = ring_to_bb(ring6[m][d]);
                        bridge6_bb[RED][m][d] = ring_to_bb(bridge6[m][(4 - d + 6) % 6]);
                        bridge6_bb[BLUE][m][d] = ring_to_bb(bridge6[m][d]);
                        straight6_bb[RED][m][d] = ring_to_bb(straight6[m][5 - d]);
                        straight6_bb[BLUE][m][d] = ring_to_bb(straight6[m][d]);
                    }
                }
#endif
                // Precompute exact bridge-save checks for both defenders when opponent plays m.
                for (int p = 0; p < 2; ++p) {
                    bridge_count[p][m] = 0;
                    const Colour player = static_cast<Colour>(p);
                    auto endpoint_code = [&](int ex, int ey) -> std::int16_t {
                        if (ex >= 0 && ex < n && ey >= 0 && ey < n) return static_cast<std::int16_t>(ex * n + ey);
                        if (player == RED && ey >= 0 && ey < n) {
                            if (ex < 0) return BRIDGE_EDGE_START;
                            if (ex >= n) return BRIDGE_EDGE_END;
                        }
                        if (player == BLUE && ex >= 0 && ex < n) {
                            if (ey < 0) return BRIDGE_EDGE_START;
                            if (ey >= n) return BRIDGE_EDGE_END;
                        }
                        return RING_CORNER;
                    };
                    for (int d = 0; d < 6; ++d) {
                        const int sx = x + RING_DX[d], sy = y + RING_DY[d];
                        if (sx < 0 || sx >= n || sy < 0 || sy >= n) continue;
                        const int d1 = (d + 5) % 6, d2 = (d + 1) % 6;
                        const std::int16_t ep1 = endpoint_code(x + RING_DX[d1], y + RING_DY[d1]);
                        const std::int16_t ep2 = endpoint_code(x + RING_DX[d2], y + RING_DY[d2]);
                        if (ep1 != RING_CORNER && ep2 != RING_CORNER) {
                            const int idx = bridge_count[p][m]++;
                            bridges[p][m][idx] = {ep1, ep2, static_cast<std::int16_t>(sx * n + sy)};
#if defined(__SIZEOF_INT128__)
                            if (n <= 11) {
                                const std::uint8_t edge_sent = (player == RED) ? BB_SENTINEL_RED : BB_SENTINEL_BLUE;
                                bridges_bb[p][m][idx] = {
                                    ep1 >= 0 ? static_cast<std::uint8_t>(ep1) : edge_sent,
                                    ep2 >= 0 ? static_cast<std::uint8_t>(ep2) : edge_sent,
                                    static_cast<std::uint8_t>(sx * n + sy)
                                };
                            }
#endif
                        }
                    }
                }
            }
        }
        // Precompute exact minimax-verified 8-cell 3rd-row edge templates (Template IIIa L/R)
        // for RED top/bottom edges and transposed BLUE left/right edges (n >= 4).
        edge3_templates[0].clear();
        edge3_templates[1].clear();
        if (n >= 4) {
            auto add_tpl = [&](int sx, int sy, std::uint8_t egid,
                               const std::array<std::pair<int, int>, 8>& coords) {
                EdgeTemplate3 tr, tb;
                tr.stone = static_cast<std::int16_t>(sx * n + sy);
                tr.edge_gid = egid;
                tb.stone = static_cast<std::int16_t>(sy * n + sx);
                tb.edge_gid = egid;
                for (int k = 0; k < 8; ++k) {
                    tr.carrier[k] = static_cast<std::int16_t>(coords[k].first * n + coords[k].second);
                    tb.carrier[k] = static_cast<std::int16_t>(coords[k].second * n + coords[k].first);
                }
                edge3_templates[RED].push_back(tr);
                edge3_templates[BLUE].push_back(tb);
            };
            for (int y = 0; y < n; ++y) {
                if (y >= 1 && y + 2 < n) {
                    std::array<std::pair<int, int>, 8> top_l = {{{0, y - 1}, {0, y}, {0, y + 1}, {0, y + 2},
                                                                 {1, y - 1}, {1, y}, {1, y + 1}, {2, y - 1}}};
                    add_tpl(2, y, 0, top_l);
                    std::array<std::pair<int, int>, 8> bot_l;
                    for (int k = 0; k < 8; ++k) bot_l[k] = {n - 1 - top_l[k].first, n - 1 - top_l[k].second};
                    add_tpl(n - 3, n - 1 - y, 1, bot_l);
                }
                if (y + 3 < n) {
                    std::array<std::pair<int, int>, 8> top_r = {{{0, y}, {0, y + 1}, {0, y + 2}, {0, y + 3},
                                                                 {1, y}, {1, y + 1}, {1, y + 2}, {2, y + 1}}};
                    add_tpl(2, y, 0, top_r);
                    std::array<std::pair<int, int>, 8> bot_r;
                    for (int k = 0; k < 8; ++k) bot_r[k] = {n - 1 - top_r[k].first, n - 1 - top_r[k].second};
                    add_tpl(n - 3, n - 1 - y, 1, bot_r);
                }
            }
        }
    }
};

// Compact, L1-cache-friendly Hex board using edge-reach bitmask Union-Find.
struct Board {
    int n = 11, cells = 121, empty_count = 121;
    std::uint8_t won_mask = 0; // bit0: RED connected, bit1: BLUE connected
    const BoardTopology* topo = nullptr;
    std::array<std::int16_t, MAX_CELLS> parent{};
    std::array<std::uint8_t, MAX_CELLS> rank{};
    std::array<std::uint8_t, MAX_CELLS> edge_flags{};
    std::array<Colour, MAX_CELLS> colour{};
    std::array<std::int16_t, MAX_CELLS> empty{};
    std::array<std::int16_t, MAX_CELLS> position{};

    explicit Board(int size = 11) : n(size), cells(size * size), empty_count(cells), won_mask(0) {
        if (size < 3 || size > MAX_SIZE) throw std::invalid_argument("Board size must be 3 through 11.");
        topo = &BoardTopology::get(size);
        for (int i = 0; i < cells; ++i) {
            parent[i] = static_cast<std::int16_t>(i);
            rank[i] = 0;
            edge_flags[i] = 0;
            colour[i] = EMPTY;
            empty[i] = static_cast<std::int16_t>(i);
            position[i] = static_cast<std::int16_t>(i);
        }
    }
    // Fast copy of only the active n*n prefix (avoids touching unused MAX_CELLS tail).
    inline void copy_from(const Board& src) {
        n = src.n;
        cells = src.cells;
        empty_count = src.empty_count;
        won_mask = src.won_mask;
        topo = src.topo;
        const std::size_t c = static_cast<std::size_t>(cells);
        std::memcpy(parent.data(), src.parent.data(), c * sizeof(std::int16_t));
        std::memcpy(rank.data(), src.rank.data(), c * sizeof(std::uint8_t));
        std::memcpy(edge_flags.data(), src.edge_flags.data(), c * sizeof(std::uint8_t));
        std::memcpy(colour.data(), src.colour.data(), c * sizeof(Colour));
        std::memcpy(empty.data(), src.empty.data(), static_cast<std::size_t>(empty_count) * sizeof(std::int16_t));
        std::memcpy(position.data(), src.position.data(), c * sizeof(std::int16_t));
    }
    inline bool inside(int x, int y) const { return x >= 0 && x < n && y >= 0 && y < n; }
    inline int find(int a) const {
        while (a != parent[a]) a = parent[a];
        return a;
    }
    inline int compressed_find(int a) {
        while (a != parent[a]) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }
        return a;
    }
    inline int join(int a, int b) {
        a = compressed_find(a);
        b = compressed_find(b);
        if (a == b) return a;
        if (rank[a] < rank[b]) std::swap(a, b);
        parent[b] = static_cast<std::int16_t>(a);
        edge_flags[a] |= edge_flags[b];
        if (rank[a] == rank[b]) ++rank[a];
        return a;
    }
    inline void play(int move, Colour player) {
        if (move < 0 || move >= cells || colour[move] != EMPTY || player == EMPTY)
            throw std::logic_error("Illegal simulated move.");
        play_unchecked(move, player);
    }
    inline void play_unchecked(int move, Colour player) {
        colour[move] = player;
        const int old_pos = position[move];
        const std::int16_t tail = empty[--empty_count];
        empty[old_pos] = tail;
        position[tail] = static_cast<std::int16_t>(old_pos);
        position[move] = -1;
        edge_flags[move] = topo->edge_mask[player][move];
        int root = move;
        const auto deg = topo->deg[move];
        const auto& nbs = topo->neighbors[move];
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (colour[nb] == player) root = join(root, nb);
        }
        if (edge_flags[root] == 3) won_mask |= static_cast<std::uint8_t>(1U << player);
    }
    inline bool wins(Colour c) const { return (won_mask & (1U << c)) != 0; }
    inline Colour winner() const {
        return (won_mask & 1U) ? RED : ((won_mask & 2U) ? BLUE : EMPTY);
    }
    bool same_stones(const Board& other) const {
        return n == other.n && std::memcmp(colour.data(), other.colour.data(), static_cast<std::size_t>(cells)) == 0;
    }
};

// Proven 1-cell local dead-cell detector (Bjornsson et al. / MoHex inferior cell analysis).
// A cell is dead if its colour can never alter the winner of any continuation:
// Returns majority colour (RED or BLUE) if `cell` is provably dead, else -1:
//   (1) On interior/edge 6-ring: 4 consecutive same colour, or 3 same + 2 adjacent opposite;
//   (2) On acute-corner 5-cycle (skipping exterior RING_CORNER): 3 consecutive same colour.
inline int dead_cell_color_col(const Colour* col_arr, const BoardTopology& topo, int cell) {
    if (col_arr[cell] != EMPTY) return -1;
    const auto& ring = topo.ring6[cell];
    std::uint8_t r[12];
    int len = 0;
    bool has_corner = false;
    for (int i = 0; i < 6; ++i) {
        const std::int16_t nb = ring[i];
        if (nb == RING_CORNER) {
            has_corner = true;
            continue;
        }
        std::uint8_t col;
        if (nb >= 0) col = static_cast<std::uint8_t>(col_arr[nb]);
        else if (nb == RING_RED_EDGE) col = RED;
        else col = BLUE;
        r[len++] = col;
    }
    for (int i = 0; i < len; ++i) r[len + i] = r[i];
    if (has_corner) {
        for (int i = 0; i < len; ++i) {
            const std::uint8_t c = r[i];
            if (c != EMPTY && r[i + 1] == c && r[i + 2] == c) return static_cast<int>(c);
        }
        return -1;
    }
    for (int i = 0; i < 6; ++i) {
        const std::uint8_t c = r[i];
        if (c == EMPTY) continue;
        if (r[i + 1] == c && r[i + 2] == c) {
            if (r[i + 3] == c) return static_cast<int>(c);
            const std::uint8_t o = static_cast<std::uint8_t>(c ^ 1U);
            if (r[i + 3] == o && r[i + 4] == o) return static_cast<int>(c);
            if (r[i + 4] == o && r[i + 5] == o) return static_cast<int>(c);
        }
    }
    return -1;
}

inline int dead_cell_color(const Board& board, int cell) {
    return dead_cell_color_col(board.colour.data(), *board.topo, cell);
}

inline bool is_dead_cell(const Board& board, int cell) {
    return dead_cell_color_col(board.colour.data(), *board.topo, cell) >= 0;
}

// Fast O(1)-table bridge-save check in rollouts.
inline int bridge_save(const Board& board, int last, Colour player) {
    if (last < 0 || board.colour[last] != opposite(player)) return -1;
    const auto count = board.topo->bridge_count[player][last];
    const auto& checks = board.topo->bridges[player][last];
    for (int i = 0; i < count; ++i) {
        const auto& b = checks[i];
        if (board.colour[b.save] != EMPTY) continue;
        // Check endpoint 1 and endpoint 2 belong to player and are not already connected.
        if (b.ep1 >= 0 && b.ep2 >= 0) {
            if (board.colour[b.ep1] == player && board.colour[b.ep2] == player &&
                board.find(b.ep1) != board.find(b.ep2))
                return b.save;
        } else if (b.ep1 < 0 && b.ep2 >= 0) {
            if (board.colour[b.ep2] == player) {
                const std::uint8_t bit = (b.ep1 == BRIDGE_EDGE_START) ? 1U : 2U;
                if ((board.edge_flags[board.find(b.ep2)] & bit) == 0) return b.save;
            }
        } else if (b.ep1 >= 0 && b.ep2 < 0) {
            if (board.colour[b.ep1] == player) {
                const std::uint8_t bit = (b.ep2 == BRIDGE_EDGE_START) ? 1U : 2U;
                if ((board.edge_flags[board.find(b.ep1)] & bit) == 0) return b.save;
            }
        }
    }
    return -1;
}

// Zero-copy 1-ply immediate win / single-threat block detector using edge_flags.
inline int tactical(const Board& board, Colour player) {
    const auto& topo = *board.topo;
    for (int i = 0; i < board.empty_count; ++i) {
        const int move = board.empty[i];
        std::uint8_t mask = topo.edge_mask[player][move];
        const auto deg = topo.deg[move];
        const auto& nbs = topo.neighbors[move];
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (board.colour[nb] == player) mask |= board.edge_flags[board.find(nb)];
        }
        if (mask == 3) return move;
    }
    return -1;
}

// Count immediate 1-ply winning threats for `player` (capped at 2); outputs first threat move.
inline int count_threats(const Board& board, Colour player, int& first_threat) {
    first_threat = -1;
    int count = 0;
    const auto& topo = *board.topo;
    for (int i = 0; i < board.empty_count; ++i) {
        const int move = board.empty[i];
        std::uint8_t mask = topo.edge_mask[player][move];
        const auto deg = topo.deg[move];
        const auto& nbs = topo.neighbors[move];
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (board.colour[nb] == player) mask |= board.edge_flags[board.find(nb)];
        }
        if (mask == 3) {
            if (count == 0) first_threat = move;
            if (++count >= 2) return 2;
        }
    }
    return count;
}

// Disjoint-carrier virtual connection (VC) solver and mustplay (Shannon pairing):
// a start-to-end chain of 2-bridge hyperedges with pairwise disjoint empty
// carrier pairs guarantees a forced win even when the opponent moves next.
struct CellBitSet {
    std::uint64_t lo = 0ULL;
    std::uint64_t hi = 0ULL; // 128 bits covers all 121 cells of 11x11 Hex
    inline void clear() { lo = 0ULL; hi = 0ULL; }
    inline void set(int idx) {
        if (idx < 64) lo |= (1ULL << idx);
        else hi |= (1ULL << (idx - 64));
    }
    inline void reset(int idx) {
        if (idx < 64) lo &= ~(1ULL << idx);
        else hi &= ~(1ULL << (idx - 64));
    }
    inline bool test(int idx) const {
        return idx < 64 ? ((lo & (1ULL << idx)) != 0ULL) : ((hi & (1ULL << (idx - 64))) != 0ULL);
    }
    inline bool any() const { return (lo | hi) != 0ULL; }
    inline int count() const { return __builtin_popcountll(lo) + __builtin_popcountll(hi); }
    inline void intersect_with(const CellBitSet& other) { lo &= other.lo; hi &= other.hi; }
    inline bool intersects(const CellBitSet& other) const { return ((lo & other.lo) | (hi & other.hi)) != 0ULL; }
    inline void or_with(const CellBitSet& other) { lo |= other.lo; hi |= other.hi; }
};

// Iterated fixed-point Inferior Cell Engine (ICE):
//   - Fills dead cells (6-ring & 5-cycle acute corner) with their majority surrounding colour,
//   - Fills 2-cell captured pairs {a, b} for player P where (O@a, P@b => dead(a)) and (O@b, P@a => dead(b)),
//   - Preserves exact game-theoretic winner for both players to move.
struct IceFillIn {
    Board filled;
    CellBitSet dead{};
    CellBitSet cap[2]{};
    bool any_filled = false;
};

inline void compute_ice_fillin(const Board& board, IceFillIn& out) {
    out.filled.copy_from(board);
    out.dead.clear();
    out.cap[0].clear();
    out.cap[1].clear();
    out.any_filled = false;
    const auto& topo = *board.topo;
    const int cells = board.cells;
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = out.filled.empty_count - 1; i >= 0; --i) {
            const int c = out.filled.empty[i];
            const int dc = dead_cell_color(out.filled, c);
            if (dc >= 0) {
                out.filled.play_unchecked(c, static_cast<Colour>(dc));
                out.dead.set(c);
                out.any_filled = true;
                changed = true;
            }
        }
        Colour* col = out.filled.colour.data();
        for (int a = 0; a < cells; ++a) {
            if (col[a] != EMPTY) continue;
            const auto deg = topo.deg[a];
            const auto& nbs = topo.neighbors[a];
            bool has_context = (topo.edge_mask[RED][a] | topo.edge_mask[BLUE][a]) != 0U;
            if (!has_context) {
                for (int k = 0; k < deg; ++k) {
                    if (col[nbs[k]] != EMPTY) { has_context = true; break; }
                }
            }
            if (!has_context) continue;
            for (int k = 0; k < deg; ++k) {
                const int b = nbs[k];
                if (b <= a || col[b] != EMPTY) continue;
                for (int pi = 0; pi < 2; ++pi) {
                    const Colour p = static_cast<Colour>(pi);
                    col[b] = p;
                    const bool da = dead_cell_color_col(col, topo, a) >= 0;
                    col[b] = EMPTY;
                    if (!da) continue;
                    col[a] = p;
                    const bool db = dead_cell_color_col(col, topo, b) >= 0;
                    col[a] = EMPTY;
                    if (db) {
                        out.filled.play_unchecked(a, p);
                        out.filled.play_unchecked(b, p);
                        out.cap[pi].set(a);
                        out.cap[pi].set(b);
                        out.any_filled = true;
                        changed = true;
                        break;
                    }
                }
                if (col[a] != EMPTY) break;
            }
        }
    }
}

// Acyclic 1-vulnerable domination for `to_play` on an ICE-filled board:
// x is pruned iff opp@k makes x dead, k is not mutually killed by x, and k is kept protected.
inline void compute_ice_vulnerable(const Board& filled, Colour to_play, CellBitSet& vuln_out) {
    vuln_out.clear();
    CellBitSet prot;
    prot.clear();
    const auto& topo = *filled.topo;
    const Colour opp = opposite(to_play);
    std::array<Colour, MAX_CELLS> col = filled.colour;
    for (int i = 0; i < filled.empty_count; ++i) {
        const int x = filled.empty[i];
        if (prot.test(x)) continue;
        const auto deg = topo.deg[x];
        const auto& nbs = topo.neighbors[x];
        for (int j = 0; j < deg; ++j) {
            const int k = nbs[j];
            if (col[k] != EMPTY || vuln_out.test(k)) continue;
            col[k] = opp;
            const bool killed = dead_cell_color_col(col.data(), topo, x) >= 0;
            col[k] = EMPTY;
            if (killed) {
                col[x] = opp;
                const bool mutual = dead_cell_color_col(col.data(), topo, k) >= 0;
                col[x] = EMPTY;
                if (!mutual) {
                    vuln_out.set(x);
                    prot.set(k);
                    break;
                }
            }
        }
    }
}

inline bool has_disjoint_vc_win(const Board& board, Colour player, CellBitSet* carrier_out = nullptr,
                                bool use_edge3 = false, bool use_semi = false) {
    const Colour w = board.winner();
    if (w == player) {
        if (carrier_out) carrier_out->clear();
        return true;
    }
    if (w != EMPTY) return false;

    const int n = board.n;
    const int cells = board.cells;
    constexpr int MAX_VC_G = 40;
    constexpr int GID_START = 0;
    constexpr int GID_END = 1;

    std::array<std::int8_t, MAX_CELLS> root_gid{};
    root_gid.fill(-1);
    int num_groups = 2;
    int player_stones = 0;
    for (int i = 0; i < cells; ++i) {
        if (board.colour[i] == player) {
            ++player_stones;
            const int r = board.find(i);
            if (root_gid[r] < 0) {
                const std::uint8_t ef = board.edge_flags[r];
                if ((ef & 1U) != 0) root_gid[r] = GID_START;
                else if ((ef & 2U) != 0) root_gid[r] = GID_END;
                else {
                    if (num_groups >= MAX_VC_G) return false;
                    root_gid[r] = static_cast<std::int8_t>(num_groups++);
                }
            }
        }
    }
    // Minimum stones for a 2-bridge chain is (n - 1) / 2; with 3rd-row edge templates it is (n - 3) / 2.
    const int min_stones = (use_edge3 && n >= 4) ? std::max(1, (n - 3) / 2) : ((n - 1) / 2);
    if (player_stones < min_stones) return false;

    const auto& topo = *board.topo;
    // common_cnt[u][v] and common_cells[u][v][0..5] for u < v (symmetric).
    std::array<std::array<std::uint8_t, MAX_VC_G>, MAX_VC_G> ccnt{};
    std::array<std::array<std::array<std::int16_t, 6>, MAX_VC_G>, MAX_VC_G> ccells{};
    std::array<std::uint64_t, MAX_VC_G> adj_mask{};

    for (int ei = 0; ei < board.empty_count; ++ei) {
        const int e = board.empty[ei];
        int adj[8];
        int acnt = 0;
        const std::uint8_t em = topo.edge_mask[player][e];
        if ((em & 1U) != 0) adj[acnt++] = GID_START;
        if ((em & 2U) != 0) adj[acnt++] = GID_END;
        const auto deg = topo.deg[e];
        const auto& nbs = topo.neighbors[e];
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (board.colour[nb] == player) {
                const int g = root_gid[board.find(nb)];
                bool dup = false;
                for (int j = 0; j < acnt; ++j) if (adj[j] == g) { dup = true; break; }
                if (!dup) adj[acnt++] = g;
            }
        }
        for (int i = 0; i < acnt; ++i) {
            for (int j = i + 1; j < acnt; ++j) {
                int u = adj[i], v = adj[j];
                if (u > v) std::swap(u, v);
                auto& cnt = ccnt[u][v];
                if (cnt < 6) {
                    ccells[u][v][cnt++] = static_cast<std::int16_t>(e);
                    if (cnt == 2) {
                        adj_mask[u] |= (1ULL << v);
                        adj_mask[v] |= (1ULL << u);
                    }
                }
            }
        }
    }

    // Optional exact 3rd-row edge templates (Template IIIa, 8-cell carrier minus friendly stones).
    std::array<std::array<std::uint8_t, MAX_VC_G>, 2> e3_cnt{};
    std::array<std::array<std::array<CellBitSet, 4>, MAX_VC_G>, 2> e3_masks{};
    if (use_edge3 && !topo.edge3_templates[player].empty()) {
        const Colour opp = opposite(player);
        for (const auto& t : topo.edge3_templates[player]) {
            if (board.colour[t.stone] != player) continue;
            const int g = root_gid[board.find(t.stone)];
            if (g < 0 || g == static_cast<int>(t.edge_gid)) continue;
            CellBitSet mask;
            mask.clear();
            bool intact = true;
            for (int k = 0; k < 8; ++k) {
                const Colour c = board.colour[t.carrier[k]];
                if (c == opp) { intact = false; break; }
                if (c == EMPTY) mask.set(t.carrier[k]);
            }
            if (!intact) continue;
            auto& cnt = e3_cnt[t.edge_gid][g];
            if (cnt < 4) {
                e3_masks[t.edge_gid][g][cnt++] = mask;
                adj_mask[t.edge_gid] |= (1ULL << g);
                adj_mask[g] |= (1ULL << t.edge_gid);
            }
        }
    }

    // Optional exact 4-cell semi-connection OR-rule (H-Search):
    // if (u,v) share 1 cell e, and some w has a 2-bridge {c1,c2} to u (or v) and 1 cell f to v (or u)
    // with {e,f,c1,c2} all distinct, then {e,f,c1,c2} is a proven 4-cell VC between u and v.
    struct Semi4Edge {
        std::uint8_t lo, hi;
        CellBitSet mask;
    };
    std::array<Semi4Edge, 48> s4_edges{};
    std::array<std::uint64_t, MAX_VC_G> s4_adj{};
    int s4_cnt = 0;
    if (use_semi) {
        const auto base_adj = adj_mask;
        for (int u = 0; u < num_groups && s4_cnt < 48; ++u) {
            for (int v = u + 1; v < num_groups && s4_cnt < 48; ++v) {
                if (ccnt[u][v] != 1) continue;
                const int e = ccells[u][v][0];
                bool added = false;
                std::uint64_t wmask = (base_adj[u] | base_adj[v]) & ~((1ULL << u) | (1ULL << v));
                while (wmask != 0ULL && !added) {
                    const int w = __builtin_ctzll(wmask);
                    wmask &= wmask - 1ULL;
                    auto try_side = [&](int a, int b) -> bool {
                        const int alo = a < w ? a : w, ahi = a < w ? w : a;
                        const int blo = b < w ? b : w, bhi = b < w ? w : b;
                        if (ccnt[alo][ahi] < 2 || ccnt[blo][bhi] < 1) return false;
                        for (int fi = 0; fi < ccnt[blo][bhi]; ++fi) {
                            const int f = ccells[blo][bhi][fi];
                            if (f == e) continue;
                            int c1 = -1, c2 = -1;
                            for (int ci = 0; ci < ccnt[alo][ahi]; ++ci) {
                                const int cc = ccells[alo][ahi][ci];
                                if (cc == e || cc == f) continue;
                                if (c1 < 0) c1 = cc;
                                else { c2 = cc; break; }
                            }
                            if (c2 >= 0) {
                                CellBitSet m;
                                m.clear();
                                m.set(e); m.set(f); m.set(c1); m.set(c2);
                                s4_edges[s4_cnt++] = {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(v), m};
                                s4_adj[u] |= (1ULL << v);
                                s4_adj[v] |= (1ULL << u);
                                adj_mask[u] |= (1ULL << v);
                                adj_mask[v] |= (1ULL << u);
                                return true;
                            }
                        }
                        return false;
                    };
                    if ((base_adj[u] & (1ULL << w)) != 0ULL && try_side(u, v)) added = true;
                    else if ((base_adj[v] & (1ULL << w)) != 0ULL && try_side(v, u)) added = true;
                }
            }
        }
    }

    // Fast reachability pre-check on the VC graph (ignore carrier disjointness first).
    std::uint64_t reach = 1ULL << GID_START;
    std::uint64_t frontier = reach;
    while (frontier != 0ULL) {
        std::uint64_t next_f = 0ULL;
        while (frontier != 0ULL) {
            const int u = __builtin_ctzll(frontier);
            frontier &= frontier - 1ULL;
            next_f |= adj_mask[u] & ~reach;
        }
        reach |= next_f;
        frontier = next_f;
        if ((reach & (1ULL << GID_END)) != 0ULL) break;
    }
    if ((reach & (1ULL << GID_END)) == 0ULL) return false;

    // Bounded exact DFS searching for a simple START->END path with pairwise disjoint carriers.
    CellBitSet used;
    used.clear();
    int steps = 0;
    constexpr int MAX_STEPS = 256;

    auto dfs = [&](auto&& self, int u, std::uint64_t vis) -> bool {
        if (u == GID_END) return true;
        if (++steps > MAX_STEPS) return false;

        std::uint64_t cand = adj_mask[u] & ~vis;
        auto try_neighbor = [&](int v) -> bool {
            const int lo = u < v ? u : v;
            const int hi = u < v ? v : u;
            const int cnt = ccnt[lo][hi];
            if (cnt >= 2) {
                int free_c[6];
                int fc = 0;
                for (int i = 0; i < cnt; ++i) {
                    const int cell = ccells[lo][hi][i];
                    if (!used.test(cell)) free_c[fc++] = cell;
                }
                if (fc >= 2) {
                    const int max_pairs = (fc == 2) ? 1 : 3;
                    int tried = 0;
                    for (int i = 0; i < fc && tried < max_pairs; ++i) {
                        for (int j = i + 1; j < fc && tried < max_pairs; ++j) {
                            ++tried;
                            used.set(free_c[i]);
                            used.set(free_c[j]);
                            if (self(self, v, vis | (1ULL << v))) return true;
                            used.reset(free_c[i]);
                            used.reset(free_c[j]);
                            if (steps > MAX_STEPS) return false;
                        }
                    }
                }
            }
            if (use_edge3 && (lo == GID_START || lo == GID_END)) {
                const int ecnt = e3_cnt[lo][hi];
                for (int i = 0; i < ecnt; ++i) {
                    const CellBitSet& m = e3_masks[lo][hi][i];
                    if (!used.intersects(m)) {
                        const CellBitSet prev = used;
                        used.or_with(m);
                        if (self(self, v, vis | (1ULL << v))) return true;
                        used = prev;
                        if (steps > MAX_STEPS) return false;
                    }
                }
                if (lo == GID_START && hi == GID_END) {
                    // Check END->START direction as well (stone on row n-3 touching START group).
                    const int rcnt = e3_cnt[GID_END][GID_START];
                    for (int i = 0; i < rcnt; ++i) {
                        const CellBitSet& m = e3_masks[GID_END][GID_START][i];
                        if (!used.intersects(m)) {
                            const CellBitSet prev = used;
                            used.or_with(m);
                            if (self(self, v, vis | (1ULL << v))) return true;
                            used = prev;
                            if (steps > MAX_STEPS) return false;
                        }
                    }
                }
            }
            if (use_semi && (s4_adj[lo] & (1ULL << hi)) != 0ULL) {
                for (int i = 0; i < s4_cnt; ++i) {
                    if (s4_edges[i].lo == lo && s4_edges[i].hi == hi) {
                        const CellBitSet& m = s4_edges[i].mask;
                        if (!used.intersects(m)) {
                            const CellBitSet prev = used;
                            used.or_with(m);
                            if (self(self, v, vis | (1ULL << v))) return true;
                            used = prev;
                            if (steps > MAX_STEPS) return false;
                        }
                    }
                }
            }
            return false;
        };

        if ((cand & (1ULL << GID_END)) != 0ULL) {
            if (try_neighbor(GID_END)) return true;
            cand &= ~(1ULL << GID_END);
        }
        while (cand != 0ULL) {
            const int v = __builtin_ctzll(cand);
            cand &= cand - 1ULL;
            if (try_neighbor(v)) return true;
            if (steps > MAX_STEPS) return false;
        }
        return false;
    };

    if (dfs(dfs, GID_START, 1ULL << GID_START)) {
        if (carrier_out) *carrier_out = used;
        return true;
    }
    return false;
}

// Find a move for `player` that immediately establishes a proven disjoint-carrier VC win,
// choosing the move with the fewest carriers (strict monotonic convergence to physical win).
inline int find_vc_win_move(const Board& board, Colour player, bool use_edge3 = false, bool use_semi = false) {
    const int min_placed = (use_edge3 && board.n >= 4)
        ? std::max(0, (board.n - 3) / 2 - 1)
        : std::max(1, (board.n - 1) / 2 - 1);
    if (board.cells - board.empty_count < min_placed) return -1;
    Board trial(board.n);
    int best_move = -1;
    int best_carriers = 999;
    for (int i = 0; i < board.empty_count; ++i) {
        const int m = board.empty[i];
        trial.copy_from(board);
        trial.play_unchecked(m, player);
        CellBitSet carriers;
        if (has_disjoint_vc_win(trial, player, &carriers, use_edge3, use_semi)) {
            const int cc = carriers.count();
            if (cc < best_carriers) {
                best_carriers = cc;
                best_move = m;
                if (cc == 0) return m;
            }
        }
    }
    return best_move;
}

// Compute exact VC-Mustplay set at root against opponent's 1-move disjoint-carrier VC threats.
// Returns:
//   -1 if opponent already has a proven win or two disjoint 1-move VC threats (proven loss),
//    0 if opponent has no 1-move VC threats (no pruning),
//   >0 = number of moves in `mustplay_out` (all moves outside `mustplay_out` provably lose).
inline int compute_vc_mustplay(const Board& board, Colour opp, CellBitSet& mustplay_out,
                               bool use_edge3 = false, bool use_semi = false) {
    mustplay_out.clear();
    const int min_placed = (use_edge3 && board.n >= 4)
        ? std::max(0, (board.n - 3) / 2 - 1)
        : std::max(1, (board.n - 1) / 2 - 1);
    if (board.cells - board.empty_count < min_placed) return 0;
    if (has_disjoint_vc_win(board, opp, nullptr, use_edge3, use_semi)) return -1;
    Board trial(board.n);
    bool has_threat = false;
    for (int i = 0; i < board.empty_count; ++i) {
        const int m = board.empty[i];
        trial.copy_from(board);
        trial.play_unchecked(m, opp);
        CellBitSet carriers;
        if (has_disjoint_vc_win(trial, opp, &carriers, use_edge3, use_semi)) {
            carriers.set(m);
            if (!has_threat) {
                mustplay_out = carriers;
                has_threat = true;
            } else {
                mustplay_out.intersect_with(carriers);
                if (!mustplay_out.any()) return -1; // disjoint VC threats -> proven loss!
            }
        }
    }
    return has_threat ? mustplay_out.count() : 0;
}

// Bit-exact proof transposition table for 3-valued Alpha-Beta (zero collision risk, stores only +1/-1).
struct AbTTEntry {
    std::uint64_t r_lo = 0, r_hi = 0, b_lo = 0, b_hi = 0;
    std::uint8_t side = 0;
    std::int8_t val = 0;
};

struct AbProofTT {
    static constexpr int SIZE = 2048;
    static constexpr int MASK = SIZE - 1;
    std::array<AbTTEntry, SIZE> table{};
    std::array<int, 16> killer{};
    AbProofTT() { killer.fill(-1); }

    static inline void board_masks(const Board& b, std::uint64_t& r_lo, std::uint64_t& r_hi,
                                   std::uint64_t& b_lo, std::uint64_t& b_hi) {
        r_lo = r_hi = b_lo = b_hi = 0ULL;
        for (int i = 0; i < b.cells; ++i) {
            const Colour c = b.colour[i];
            if (c == RED) {
                if (i < 64) r_lo |= (1ULL << i); else r_hi |= (1ULL << (i - 64));
            } else if (c == BLUE) {
                if (i < 64) b_lo |= (1ULL << i); else b_hi |= (1ULL << (i - 64));
            }
        }
    }
    static inline std::uint64_t hash_key(std::uint64_t r_lo, std::uint64_t r_hi,
                                         std::uint64_t b_lo, std::uint64_t b_hi, Colour side) {
        std::uint64_t h = mixed(r_lo ^ 0x9e3779b97f4a7c15ULL);
        h = mixed(h ^ r_hi);
        h = mixed(h ^ (b_lo * 0xbf58476d1ce4e5b9ULL));
        h = mixed(h ^ b_hi ^ (static_cast<std::uint64_t>(side) + 1ULL));
        return h;
    }
    inline std::int8_t probe(std::uint64_t r_lo, std::uint64_t r_hi,
                             std::uint64_t b_lo, std::uint64_t b_hi, Colour side) const {
        const auto& e = table[hash_key(r_lo, r_hi, b_lo, b_hi, side) & MASK];
        if (e.val != 0 && e.side == static_cast<std::uint8_t>(side) &&
            e.r_lo == r_lo && e.r_hi == r_hi && e.b_lo == b_lo && e.b_hi == b_hi) {
            return e.val;
        }
        return 0;
    }
    inline void store(std::uint64_t r_lo, std::uint64_t r_hi,
                      std::uint64_t b_lo, std::uint64_t b_hi, Colour side, std::int8_t val) {
        if (val == 0) return;
        auto& e = table[hash_key(r_lo, r_hi, b_lo, b_hi, side) & MASK];
        e = {r_lo, r_hi, b_lo, b_hi, static_cast<std::uint8_t>(side), val};
    }
};

// Exact bounded 3-valued threat-space Alpha-Beta proof search (+1 win, -1 loss, 0 unknown)
// backed by disjoint-carrier VC-Solver leaves, exact VC-Mustplay reduction, and optional bit-exact TT.
inline std::int8_t ab_prove_position(const Board& board, Colour to_play, int depth, int& nodes_left,
                                     bool use_edge3, Clock::time_point ab_deadline,
                                     bool use_semi = false, AbProofTT* tt = nullptr,
                                     std::uint64_t r_lo = 0, std::uint64_t r_hi = 0,
                                     std::uint64_t b_lo = 0, std::uint64_t b_hi = 0,
                                     int endgame_limit = 18) {
    if (tt != nullptr) {
        const std::int8_t cached = tt->probe(r_lo, r_hi, b_lo, b_hi, to_play);
        if (cached != 0) return cached;
    }
    if (nodes_left <= 0 || Clock::now() >= ab_deadline) return 0;
    --nodes_left;
    const Colour w = board.winner();
    if (w != EMPTY) {
        const std::int8_t res = (w == to_play) ? 1 : -1;
        if (tt != nullptr) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, res);
        return res;
    }
    const Colour opp = opposite(to_play);
    if (has_disjoint_vc_win(board, to_play, nullptr, use_edge3, use_semi)) {
        if (tt != nullptr) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, 1);
        return 1;
    }
    if (has_disjoint_vc_win(board, opp, nullptr, use_edge3, use_semi)) {
        if (tt != nullptr) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, -1);
        return -1;
    }
    if (depth <= 0) return 0;
    if (find_vc_win_move(board, to_play, use_edge3, use_semi) >= 0) {
        if (tt != nullptr) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, 1);
        return 1;
    }

    CellBitSet mp;
    const int mp_cnt = compute_vc_mustplay(board, opp, mp, use_edge3, use_semi);
    if (mp_cnt < 0) {
        if (tt != nullptr) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, -1);
        return -1;
    }
    if (depth <= 1) return 0;
    // Focus branching on forcing mustplay sequences or true endgames.
    if (mp_cnt == 0 && board.empty_count > endgame_limit) return 0;

    const auto& topo = *board.topo;
    const int killer_m = (tt != nullptr && depth < 16) ? tt->killer[depth] : -1;
    std::array<std::pair<int, int>, MAX_CELLS> cands;
    int cand_cnt = 0;
    for (int i = 0; i < board.empty_count; ++i) {
        const int m = board.empty[i];
        if (mp_cnt > 0) {
            if (!mp.test(m)) continue;
        } else if (is_dead_cell(board, m)) {
            continue;
        }
        int sc = static_cast<int>(topo.center_score[m] * 2.0);
        if (m == killer_m) sc += 100;
        const auto deg = topo.deg[m];
        const auto& nbs = topo.neighbors[m];
        for (int k = 0; k < deg; ++k) {
            const Colour c = board.colour[nbs[k]];
            if (c == to_play) sc += 4;
            else if (c == opp) sc += 3;
        }
        cands[cand_cnt++] = {sc, m};
    }
    if (cand_cnt == 0) {
        for (int i = 0; i < board.empty_count; ++i) cands[cand_cnt++] = {0, board.empty[i]};
    }
    std::sort(cands.begin(), cands.begin() + cand_cnt,
              [](const auto& a, const auto& b) { return a.first > b.first; });

    bool any_unknown = false;
    Board child(board.n);
    for (int i = 0; i < cand_cnt; ++i) {
        if (nodes_left <= 0 || Clock::now() >= ab_deadline) { any_unknown = true; break; }
        const int m = cands[i].second;
        child.copy_from(board);
        child.play_unchecked(m, to_play);
        std::uint64_t nr_lo = r_lo, nr_hi = r_hi, nb_lo = b_lo, nb_hi = b_hi;
        if (tt != nullptr) {
            if (to_play == RED) {
                if (m < 64) nr_lo |= (1ULL << m); else nr_hi |= (1ULL << (m - 64));
            } else {
                if (m < 64) nb_lo |= (1ULL << m); else nb_hi |= (1ULL << (m - 64));
            }
        }
        const int res = -static_cast<int>(ab_prove_position(child, opp, depth - 1, nodes_left, use_edge3,
                                                            ab_deadline, use_semi, tt,
                                                            nr_lo, nr_hi, nb_lo, nb_hi, endgame_limit));
        if (res == 1) {
            if (tt != nullptr) {
                if (depth < 16) tt->killer[depth] = m;
                tt->store(r_lo, r_hi, b_lo, b_hi, to_play, 1);
            }
            return 1;
        }
        if (res == 0) any_unknown = true;
    }
    const std::int8_t final_res = any_unknown ? 0 : -1;
    if (tt != nullptr && final_res != 0) tt->store(r_lo, r_hi, b_lo, b_hi, to_play, final_res);
    return final_res;
}

// Anshelevich / Benzene multi-pass AND/OR H-Search Virtual Connection & Mustplay solver.
// Discovers multi-step VCs, semi-connections, 1-move winning keys, and exact mustplay sets
// across arbitrary carrier chains (3rd/4th-row templates, ziggurats, ladders, forks).
struct HSearchResult {
    bool has_vc = false;
    int win_move = -1;
    int win_carrier_size = 999;
    int mp_count = 0; // -1: opponent has full VC win, 0: no threats, >0: size of mustplay
    CellBitSet mustplay{};
};

struct HSearchWorkspace {
    static constexpr int MAX_HV = 128;
    static constexpr int MAX_PAIRS = (MAX_HV * (MAX_HV - 1)) / 2;
    static constexpr int MAX_VC = 4;
    static constexpr int MAX_SC = 8;
    static constexpr int MAX_SE_SC = 32;
    static constexpr int MAX_QUEUE = 16384;

    std::array<int, MAX_HV> row_off{};
    std::array<std::int16_t, MAX_HV> cell_of{};
    std::array<std::int16_t, MAX_CELLS> vert_of_cell{};
    std::array<CellBitSet, MAX_HV> vc_adj{};
    std::array<std::uint8_t, MAX_PAIRS> vc_cnt{};
    std::array<std::uint8_t, MAX_PAIRS> vc_has_empty{};
    std::array<std::array<CellBitSet, MAX_VC>, MAX_PAIRS> vc{};
    std::array<std::uint8_t, MAX_PAIRS> sc_cnt{};
    std::array<std::array<CellBitSet, MAX_SC>, MAX_PAIRS> sc{};
    std::array<CellBitSet, MAX_SE_SC> se_sc{};
    std::array<std::int16_t, MAX_SE_SC> se_key{};
    int se_sc_cnt = 0;

    struct QItem {
        std::uint8_t u;
        std::uint8_t v;
        CellBitSet c;
    };
    std::array<QItem, MAX_QUEUE> queue{};
};

inline HSearchResult hsearch_analyze(const Board& board, Colour player,
                                     Clock::time_point deadline,
                                     bool use_edge3 = true,
                                     int max_ops = 250000,
                                     HSearchWorkspace* ws_override = nullptr,
                                     bool use_empty_edge3 = true) {
    HSearchResult res;
    res.mustplay.clear();
    const Colour w = board.winner();
    if (w == player) {
        res.has_vc = true;
        res.mp_count = -1;
        return res;
    }
    if (w != EMPTY) return res;

    HSearchWorkspace* ws_ptr = ws_override;
    if (ws_ptr == nullptr) {
        thread_local std::unique_ptr<HSearchWorkspace> ws_holder;
        if (!ws_holder) ws_holder = std::make_unique<HSearchWorkspace>();
        ws_ptr = ws_holder.get();
    }
    HSearchWorkspace& ws = *ws_ptr;

    const int n = board.n;
    const int cells = board.cells;
    constexpr int GID_START = 0;
    constexpr int GID_END = 1;

    std::array<std::int16_t, MAX_CELLS> root_gid{};
    root_gid.fill(-1);
    int num_groups = 2;
    for (int i = 0; i < cells; ++i) {
        if (board.colour[i] == player) {
            const int r = board.find(i);
            if (root_gid[r] < 0) {
                const std::uint8_t ef = board.edge_flags[r];
                if ((ef & 1U) != 0) root_gid[r] = GID_START;
                else if ((ef & 2U) != 0) root_gid[r] = GID_END;
                else root_gid[r] = static_cast<std::int16_t>(num_groups++);
            }
        }
    }

    int V = num_groups;
    ws.vert_of_cell.fill(-1);
    for (int g = 0; g < num_groups; ++g) ws.cell_of[g] = -1;
    for (int i = 0; i < board.empty_count; ++i) {
        const int c = board.empty[i];
        if (is_dead_cell(board, c)) continue;
        if (V >= HSearchWorkspace::MAX_HV) break;
        ws.cell_of[V] = static_cast<std::int16_t>(c);
        ws.vert_of_cell[c] = static_cast<std::int16_t>(V);
        ++V;
    }
    if (V < 2) return res;

    int off = 0;
    for (int u = 0; u < V; ++u) {
        ws.row_off[u] = off - (u + 1);
        off += (V - 1 - u);
        ws.vc_adj[u].clear();
    }
    const int num_pairs = off;
    std::memset(ws.vc_cnt.data(), 0, static_cast<std::size_t>(num_pairs));
    std::memset(ws.vc_has_empty.data(), 0, static_cast<std::size_t>(num_pairs));
    std::memset(ws.sc_cnt.data(), 0, static_cast<std::size_t>(num_pairs));
    ws.se_sc_cnt = 0;

    auto pair_id = [&](int u, int v) -> int {
        return (u < v) ? (ws.row_off[u] + v) : (ws.row_off[v] + u);
    };
    auto is_subset = [](const CellBitSet& a, const CellBitSet& b) -> bool {
        return ((a.lo & b.lo) == a.lo) && ((a.hi & b.hi) == a.hi);
    };

    int q_head = 0, q_tail = 0;

    auto add_vc = [&](int u, int v, const CellBitSet& C) -> bool {
        if (u == v) return false;
        if (u > v) std::swap(u, v);
        if (u >= num_groups && C.test(ws.cell_of[u])) return false;
        if (v >= num_groups && C.test(ws.cell_of[v])) return false;
        const bool is_se = (u == GID_START && v == GID_END);
        const int csz = C.count();
        const int max_c = is_se ? 36 : (v < num_groups ? 28 : (u < num_groups ? 16 : 4));
        if (csz > max_c) return false;

        const int pid = ws.row_off[u] + v;
        if (ws.vc_has_empty[pid]) return false;
        int cnt = ws.vc_cnt[pid];
        for (int i = 0; i < cnt; ++i) {
            if (is_subset(ws.vc[pid][i], C)) return false;
        }
        int write = 0;
        for (int i = 0; i < cnt; ++i) {
            if (!is_subset(C, ws.vc[pid][i])) ws.vc[pid][write++] = ws.vc[pid][i];
        }
        cnt = write;
        const int vc_lim = (u >= num_groups) ? 2 : HSearchWorkspace::MAX_VC;
        if (cnt >= vc_lim) {
            int worst = 0, worst_sz = ws.vc[pid][0].count();
            for (int i = 1; i < cnt; ++i) {
                const int sz = ws.vc[pid][i].count();
                if (sz > worst_sz) { worst_sz = sz; worst = i; }
            }
            if (csz >= worst_sz) return false;
            ws.vc[pid][worst] = C;
        } else {
            ws.vc[pid][cnt++] = C;
        }
        ws.vc_cnt[pid] = static_cast<std::uint8_t>(cnt);
        if (csz == 0) ws.vc_has_empty[pid] = 1;
        ws.vc_adj[u].set(v);
        ws.vc_adj[v].set(u);
        if (is_se) {
            res.has_vc = true;
            res.mp_count = -1;
            return true;
        }
        if (q_tail < HSearchWorkspace::MAX_QUEUE) {
            ws.queue[q_tail++] = {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(v), C};
        }
        return true;
    };

    auto add_sc = [&](int u, int v, const CellBitSet& S, int key_cell) {
        if (u == v || res.has_vc) return;
        if (u > v) std::swap(u, v);
        if (u >= num_groups && S.test(ws.cell_of[u])) return;
        if (v >= num_groups && S.test(ws.cell_of[v])) return;
        const bool is_se = (u == GID_START && v == GID_END);
        const int ssz = S.count();
        const int max_s = is_se ? 36 : (v < num_groups ? 28 : (u < num_groups ? 15 : 3));
        if (ssz > max_s) return;

        const int pid = ws.row_off[u] + v;
        if (ws.vc_has_empty[pid]) return;
        const int vcnt = ws.vc_cnt[pid];
        for (int i = 0; i < vcnt; ++i) {
            if (is_subset(ws.vc[pid][i], S)) return;
        }

        if (is_se) {
            if (ssz < res.win_carrier_size) {
                res.win_carrier_size = ssz;
                res.win_move = key_cell;
            }
            for (int i = 0; i < ws.se_sc_cnt; ++i) {
                if (is_subset(ws.se_sc[i], S)) return;
            }
            int write = 0;
            for (int i = 0; i < ws.se_sc_cnt; ++i) {
                if (!is_subset(S, ws.se_sc[i])) {
                    ws.se_sc[write] = ws.se_sc[i];
                    ws.se_key[write] = ws.se_key[i];
                    ++write;
                }
            }
            ws.se_sc_cnt = write;
            if (ws.se_sc_cnt < HSearchWorkspace::MAX_SE_SC) {
                ws.se_sc[ws.se_sc_cnt] = S;
                ws.se_key[ws.se_sc_cnt] = static_cast<std::int16_t>(key_cell);
                ++ws.se_sc_cnt;
            }
            // Check exact N-way OR-rule for (START, END): if intersection of all SCs is empty -> proven VC win!
            CellBitSet inter = ws.se_sc[0];
            for (int i = 1; i < ws.se_sc_cnt; ++i) {
                inter.intersect_with(ws.se_sc[i]);
                if (!inter.any()) {
                    res.has_vc = true;
                    res.mp_count = -1;
                    return;
                }
            }
            return;
        }

        int cnt = ws.sc_cnt[pid];
        for (int i = 0; i < cnt; ++i) {
            if (is_subset(ws.sc[pid][i], S)) return;
        }
        int write = 0;
        for (int i = 0; i < cnt; ++i) {
            if (!is_subset(S, ws.sc[pid][i])) ws.sc[pid][write++] = ws.sc[pid][i];
        }
        cnt = write;
        const int sc_lim = (u >= num_groups) ? 4 : HSearchWorkspace::MAX_SC;
        if (cnt >= sc_lim) {
            int worst = 0, worst_sz = ws.sc[pid][0].count();
            for (int i = 1; i < cnt; ++i) {
                const int sz = ws.sc[pid][i].count();
                if (sz > worst_sz) { worst_sz = sz; worst = i; }
            }
            if (ssz >= worst_sz) return;
            ws.sc[pid][worst] = S;
        } else {
            ws.sc[pid][cnt++] = S;
        }
        ws.sc_cnt[pid] = static_cast<std::uint8_t>(cnt);

        // 2-way OR-rule against existing semi-connections of (u, v).
        bool formed_vc = false;
        for (int i = 0; i < cnt; ++i) {
            if (!S.intersects(ws.sc[pid][i])) {
                CellBitSet U = S;
                U.or_with(ws.sc[pid][i]);
                if (add_vc(u, v, U)) formed_vc = true;
            }
        }
        // N-way OR-rule when 2-way didn't fire and >= 3 SCs exist with empty total intersection.
        if (!formed_vc && cnt >= 3) {
            CellBitSet inter_all = ws.sc[pid][0];
            for (int i = 1; i < cnt; ++i) inter_all.intersect_with(ws.sc[pid][i]);
            if (!inter_all.any()) {
                CellBitSet cur_inter = S;
                CellBitSet cur_union = S;
                std::uint16_t used_mask = 0;
                for (int step = 0; step < 4 && cur_inter.any(); ++step) {
                    int best_i = -1, best_rem = cur_inter.count();
                    for (int i = 0; i < cnt; ++i) {
                        if ((used_mask & (1U << i)) != 0U) continue;
                        CellBitSet tmp = cur_inter;
                        tmp.intersect_with(ws.sc[pid][i]);
                        const int rem = tmp.count();
                        if (rem < best_rem) { best_rem = rem; best_i = i; }
                    }
                    if (best_i < 0) break;
                    used_mask |= static_cast<std::uint16_t>(1U << best_i);
                    cur_inter.intersect_with(ws.sc[pid][best_i]);
                    cur_union.or_with(ws.sc[pid][best_i]);
                }
                if (!cur_inter.any()) add_vc(u, v, cur_union);
            }
        }
    };

    // 1. Seed direct adjacencies (empty-carrier VCs).
    const auto& topo = *board.topo;
    const CellBitSet empty_bs{};
    for (int v = num_groups; v < V; ++v) {
        const int c = ws.cell_of[v];
        const std::uint8_t em = topo.edge_mask[player][c];
        if (em & 1U) add_vc(GID_START, v, empty_bs);
        if (em & 2U) add_vc(GID_END, v, empty_bs);
        const auto deg = topo.deg[c];
        const auto& nbs = topo.neighbors[c];
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            const Colour nc = board.colour[nb];
            if (nc == player) {
                add_vc(root_gid[board.find(nb)], v, empty_bs);
            } else if (nc == EMPTY) {
                const int nv = ws.vert_of_cell[nb];
                if (nv > v) add_vc(v, nv, empty_bs);
            }
        }
    }
    // Also seed proven 3rd-row edge templates IIIa as initial VCs (for placed stones and empty row-2 vertices).
    if (use_edge3 && n >= 4) {
        const Colour opp = opposite(player);
        for (const auto& tpl : topo.edge3_templates[player]) {
            const Colour sc = board.colour[tpl.stone];
            int src_v = -1;
            if (sc == player) {
                src_v = root_gid[board.find(tpl.stone)];
            } else if (use_empty_edge3 && sc == EMPTY) {
                src_v = ws.vert_of_cell[tpl.stone];
            }
            if (src_v < 0 || src_v == tpl.edge_gid) continue;
            bool ok = true;
            CellBitSet mask;
            for (int k = 0; k < 8; ++k) {
                const int mc = tpl.carrier[k];
                const Colour c = board.colour[mc];
                if (c == opp) { ok = false; break; }
                if (c == EMPTY) mask.set(mc);
            }
            if (ok) add_vc(src_v, tpl.edge_gid, mask);
        }
    }

    // 2. Frontier-driven AND/OR closure with strict operation and wall-clock caps.
    int ops = 0;
    while (q_head < q_tail && !res.has_vc && ops < max_ops) {
        if ((ops & 1023) == 0 && Clock::now() >= deadline) break;
        const auto item = ws.queue[q_head++];
        const int ends[2][2] = {{item.u, item.v}, {item.v, item.u}};
        for (int side = 0; side < 2 && !res.has_vc; ++side) {
            const int pivot = ends[side][0];
            const int other = ends[side][1];
            if (pivot == GID_START || pivot == GID_END) continue;
            const bool pivot_empty = (pivot >= num_groups);
            const int pivot_cell = pivot_empty ? ws.cell_of[pivot] : -1;
            const bool other_empty = (other >= num_groups);
            const int other_cell = other_empty ? ws.cell_of[other] : -1;

            CellBitSet adj = ws.vc_adj[pivot];
            adj.reset(other);
            auto process_w = [&](int wv) {
                if (wv == pivot || wv == other) return;
                const int pid_pw = pair_id(pivot, wv);
                const int cnt_pw = ws.vc_cnt[pid_pw];
                const int pid_ow = pair_id(other, wv);
                if (ws.vc_has_empty[pid_ow]) return;
                const bool w_empty = (wv >= num_groups);
                const int w_cell = w_empty ? ws.cell_of[wv] : -1;
                if (w_empty && item.c.test(w_cell)) return;
                for (int i = 0; i < cnt_pw; ++i) {
                    ++ops;
                    const CellBitSet& C2 = ws.vc[pid_pw][i];
                    if (item.c.intersects(C2)) continue;
                    if (other_empty && C2.test(other_cell)) continue;
                    CellBitSet U = item.c;
                    U.or_with(C2);
                    if (pivot_empty) {
                        U.set(pivot_cell);
                        add_sc(other, wv, U, pivot_cell);
                    } else {
                        add_vc(other, wv, U);
                    }
                    if (res.has_vc) return;
                }
            };
            std::uint64_t lo = adj.lo;
            while (lo && !res.has_vc && ops < max_ops) {
                const int wv = __builtin_ctzll(lo);
                lo &= lo - 1ULL;
                process_w(wv);
            }
            std::uint64_t hi = adj.hi;
            while (hi && !res.has_vc && ops < max_ops) {
                const int wv = 64 + __builtin_ctzll(hi);
                hi &= hi - 1ULL;
                process_w(wv);
            }
        }
    }

    if (!res.has_vc && ws.se_sc_cnt > 0) {
        CellBitSet mp = ws.se_sc[0];
        for (int i = 1; i < ws.se_sc_cnt; ++i) mp.intersect_with(ws.se_sc[i]);
        if (!mp.any()) {
            res.has_vc = true;
            res.mp_count = -1;
        } else {
            res.mustplay = mp;
            res.mp_count = mp.count();
        }
    }
    return res;
}

// Empirically calibrated 11x11 pie-rule swap boundary (v2.0 self-play 50% contour):
// swaps >55% 3rd-row+ interior and acute-side cells (j2, b3..i3, b4..j4, b5..j5, b6..j6)
// while declining weak edge/obtuse cells (row 0, a2..i2, a3, j3, k3, col 0, col 10).
inline bool should_swap(const Board& board, int last_move) {
    const int n = board.n;
    const int x = last_move / n, y = last_move % n;
    // Canonicalize 11x11 by 180-degree rotational symmetry (x, y) <-> (10-x, 10-y).
    int cx = x, cy = y;
    if (cx > 5 || (cx == 5 && cy > 5)) {
        cx = 10 - cx;
        cy = 10 - cy;
    }
    if (cx == 0) return false;
    if (cx == 1) return cy == 9;
    if (cx == 2) return cy >= 1 && cy <= 8;
    return cy >= 1 && cy <= 9;
}

// Empirically calibrated 11x11 Nash-equilibrium pie-rule first moves (~50% contour):
// omits acute corners k1/a11 (which strong opponents swap) to preserve Turn 1 balance & clock.
inline int pie_rule_opening_11x11(std::uint64_t seed) {
    static constexpr std::array<int, 8> BOOK = {
        1 * 11 + 7,  // h2 (50.0%)
        9 * 11 + 3,  // d10
        0 * 11 + 9,  // j1 (50.0%)
        10 * 11 + 1, // b11
        1 * 11 + 1,  // b2 (50.0%)
        9 * 11 + 9,  // j10
        5 * 11 + 0,  // a6 (50.0%)
        5 * 11 + 10, // k6
    };
    return BOOK[mixed(seed ^ 0x51A9B00FULL) % BOOK.size()];
}

struct Request {
    Colour player;
    Board board;
    int last_move, turn;
    std::string command;
    // V3 budgets come from the independent referee, including earlier pipe latency.
    double move_allowance = -1, external_remaining = -1;
};

std::vector<std::string> fields(const std::string& input, char separator) {
    std::vector<std::string> result;
    std::size_t first = 0;
    for (;;) {
        const auto next = input.find(separator, first);
        result.push_back(input.substr(first, next == std::string::npos ? next : next - first));
        if (next == std::string::npos) break;
        first = next + 1;
    }
    return result;
}
std::uint64_t unsigned_integer(const std::string& s) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
        throw std::invalid_argument("An unsigned decimal integer was expected.");
    std::size_t end = 0;
    auto value = std::stoull(s, &end);
    if (end != s.size()) throw std::invalid_argument("Invalid integer.");
    return value;
}
int bounded_integer(const std::string& s, int low, int high) {
    auto v = unsigned_integer(s);
    if (v < static_cast<std::uint64_t>(low) || v > static_cast<std::uint64_t>(high))
        throw std::invalid_argument("Integer is outside its allowed range.");
    return static_cast<int>(v);
}
double nonnegative_number(const std::string& s) {
    std::size_t end = 0;
    double value = std::stod(s, &end);
    if (end != s.size() || !std::isfinite(value) || value < 0)
        throw std::invalid_argument("A finite nonnegative number was expected.");
    return value;
}
Request parse_request(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto parts = fields(line, ';');
    const bool external_budget = parts[0] == "V3";
    if ((!external_budget && (parts.size() != 7 || parts[0] != "V2")) ||
        (external_budget && parts.size() != 9))
        throw std::invalid_argument("Expected seven V2 or nine V3 protocol fields.");
    if (parts[1] != "R" && parts[1] != "B") throw std::invalid_argument("Current colour must be R or B.");
    const int n = bounded_integer(parts[2], 11, 11);
    if (parts[3] != "START" && parts[3] != "CHANGE" && parts[3] != "SWAP")
        throw std::invalid_argument("Unknown protocol command.");
    int last = -1;
    if (parts[3] == "CHANGE") {
        auto coordinate = fields(parts[4], ',');
        if (coordinate.size() != 2) throw std::invalid_argument("CHANGE requires x,y.");
        last = bounded_integer(coordinate[0], 0, n - 1) * n + bounded_integer(coordinate[1], 0, n - 1);
    } else if (!parts[4].empty()) throw std::invalid_argument("START and SWAP require an empty coordinate field.");
    auto rows = fields(parts[5], ',');
    if (rows.size() != static_cast<std::size_t>(n)) throw std::invalid_argument("Unexpected board row count.");
    Board board(n);
    for (int x = 0; x < n; ++x) {
        if (rows[x].size() != static_cast<std::size_t>(n) || rows[x].find_first_not_of("0RB") != std::string::npos)
            throw std::invalid_argument("Board rows must contain exactly n cells of 0/R/B.");
        for (int y = 0; y < n; ++y)
            if (rows[x][y] != '0') board.play(x * n + y, rows[x][y] == 'R' ? RED : BLUE);
    }
    return {parts[1] == "R" ? RED : BLUE, board, last,
            bounded_integer(parts[6], 1, 1000000), parts[3],
            external_budget ? nonnegative_number(parts[7]) : -1,
            external_budget ? nonnegative_number(parts[8]) : -1};
}

struct Config {
    std::string policy = "grave_ucb";
    std::uint64_t seed = 378, iterations = 10000;
    int workers = 1, node_cap = 200000;
    int expand_threshold = 8;
    int grave_ref = 50;
    double seconds = 0, game_seconds = 300, memory_mb = 128;
    double rave_k = 1000, rave_bias = 0.0005, exploration = 0.0, prior_weight = 8.0, pat_temp = 0.35;
    double prior_span = 0.50; // prior winrate span around 0.50 (default [0.25, 0.75])
    bool bridge = true, ordering = true, swap = true, tactics = true;
    bool win_check = true, block_check = true;
    bool lgr = true, prune_dead = true, tree_reuse = true, solver = true, two_dist = true;
    bool pat_prior = true, pat_rollout = false;
    bool pat12_pb = true; // 18-cell radius-2 softmax policy rho_j for MoHex 2.0 Progressive Bias
    double pat12_temp = 1.0; // softmax temperature for 18-cell policy rho_j
    bool bitboard = true;
    int rollout_check = 0; // 0: full-fill single flood-fill; >0: check every K plies
    bool batched_amaf = true;
    bool prog_widen = true;
    int pw_min = 16;
    double pw_c = 3.0;
    int fast_beta = 0; // 0: exact Gamma when min(a,b)<16 & Ziggurat normal >=16, 1: Ziggurat normal >=1
    bool swindle = true; // widen progressive widening when losing (parent_q < 0.30)
    bool elec = true; // Anshelevich electrical resistance power prior (depth <= 2)
    bool tenuki = true; // reserve far-field global tenuki slots inside pw_min
    double lgr_prob = 0.75; // soft LGR fire probability in rollouts
    bool vc_edge3 = true; // exact 8-cell 3rd-row edge templates (Template IIIa) in VC-Solver
    bool double_vc = true; // root 2-ply unstoppable double-VC winning attack finder
    bool ab_solver = true; // bounded 3-valued Alpha-Beta proof search on mustplay/endgame roots
    bool ab_tt = true; // bit-exact proof TT + killer ordering + endgame<=22 in ab_prove_position
    bool vc_semi = true; // exact 4-cell semi-connection OR-rule (H-Search) inside VC-Solver
    bool elec_val = true; // global electrical conductance behind-detection for swindle & tenuki
    bool hsearch = true; // root multi-pass AND/OR H-Search virtual connection & mustplay solver
    bool ice = true; // iterated ICE dead + 2-cell captured fill-in closure
    bool ice_vuln = true; // acyclic 1-vulnerable domination pruning on ICE-filled boards
    int ice_depth = 4; // max tree depth for unconditional ICE fill-in during expansion
    bool hs_empty_edge3 = true; // seed Template IIIa on empty row-2 vertices inside H-Search
    bool early_stop = false; // optional mathematical early stop in V3 game_time mode (off by default to preserve tree-reuse depth)
    double pb_c = 2.4; // progressive bias coefficient (MoHex 2.0 c_pb)
    bool knowledge = true; // in-tree lock-free knowledge computation (ICE + bounded H-Search mustplay)
    int kn_thresh = 512; // visit threshold to trigger in-tree knowledge computation
    int kn_ops = 25000; // per-node H-Search operation cap inside the tree
    bool opening_book = false;
    bool gtp_mode = false;
    int shared_tree_mode = -1; // -1: auto (shared in timed mode when workers>1), 0: root-parallel, 1: shared-tree
    bool explicit_iterations = false;
    bool explicit_grave_ref = false, explicit_rave_bias = false, explicit_exploration = false;
    bool explicit_expand_threshold = false, explicit_prior_weight = false;

    bool use_shared_tree(const Request& req) const {
        if (workers <= 1) return false;
        if (shared_tree_mode >= 0) return shared_tree_mode != 0;
        return (seconds > 0.0 || req.move_allowance >= 0.0) && !explicit_iterations;
    }

    bool rave() const {
        return policy == "rave_ucb" || policy == "rave_ts" || policy == "grave_ucb" || policy == "grave_ts";
    }
    bool grave() const {
        return (policy == "grave_ucb" || policy == "grave_ts") ? (grave_ref > 0) : (rave() && grave_ref > 0);
    }
    bool thompson() const {
        return policy == "ts" || policy == "rave_ts" || policy == "grave_ts" || policy == "legacy_ts";
    }
    void finalize_defaults() {
        const bool is_grave_policy = (policy == "grave_ucb" || policy == "grave_ts");
        if (!explicit_grave_ref) grave_ref = is_grave_policy ? 50 : 0;
        if (!explicit_rave_bias) rave_bias = is_grave_policy ? 0.0005 : 0.0;
        if (!explicit_exploration) exploration = (policy == "grave_ucb") ? 0.0 : std::sqrt(2.0);
        if (!explicit_prior_weight) prior_weight = (is_grave_policy && ordering) ? 8.0 : 0.0;
        if (!explicit_expand_threshold) expand_threshold = is_grave_policy ? 8 : 4;
    }
};

constexpr std::uint8_t NODE_EXPANDED    = 1U;
constexpr std::uint8_t NODE_TERMINAL    = 2U;
constexpr std::uint8_t NODE_PROVEN_WIN  = 4U;  // to_play has a mathematically proven win
constexpr std::uint8_t NODE_PROVEN_LOSS = 8U;  // to_play has a mathematically proven loss
constexpr std::uint8_t NODE_TRUNCATED   = 16U; // expansion was truncated by node_cap
constexpr std::uint8_t NODE_EXPANDING   = 32U; // lock-free expansion claim bit (shared tree)
constexpr std::uint8_t NODE_ELEC_BEHIND = 64U; // global electrical conductance indicates behind
constexpr std::uint8_t NODE_KNOWLEDGE   = 128U; // lock-free in-tree knowledge (ICE + H-Search) claimed/done

// Compact 24-byte MCTS node (zero heap allocations per leaf).
struct Node {
    std::int16_t move = -1;
    Colour to_play = RED;
    std::uint8_t state = 0;
    std::uint32_t visits = 0;
    std::uint32_t wins = 0;       // wins for to_play; parent explicitly inverts.
    std::int32_t first_child = -1;
    std::uint16_t child_count = 0;
    std::uint16_t prior_bonus = 500; // quantized prior in [0, 1000]
    std::int32_t amaf_offset = -1;   // offset into flat amaf_visits/amaf_wins pool

    inline bool expanded() const { return (state & NODE_EXPANDED) != 0; }
    inline bool terminal() const { return (state & NODE_TERMINAL) != 0; }
    inline bool proven_win() const { return (state & NODE_PROVEN_WIN) != 0; }
    inline bool proven_loss() const { return (state & NODE_PROVEN_LOSS) != 0; }
    inline bool proven() const { return (state & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0; }
    inline bool truncated() const { return (state & NODE_TRUNCATED) != 0; }
};
static_assert(sizeof(Node) <= 32, "Node should stay compact for cache efficiency.");

struct Action { int move; Colour player; };
struct Path { int node; std::size_t start; };

struct SearchTree {
    int board_cells = 0;
    std::vector<Node> arena;
    std::vector<std::uint32_t> amaf_visits;
    std::vector<std::uint32_t> amaf_wins;
    std::array<std::array<std::int16_t, MAX_CELLS>, 2> lgr{};
    std::uint64_t dead_pruned = 0;
    bool valid = false;
    Board root_board;
    Colour root_player = RED;
    int last_decision_move = -1;

    void clear_lgr() {
        lgr[0].fill(-1);
        lgr[1].fill(-1);
    }
    void reset(int cells) {
        board_cells = cells;
        arena.clear();
        amaf_visits.clear();
        amaf_wins.clear();
        clear_lgr();
        dead_pruned = 0;
        valid = false;
        last_decision_move = -1;
    }
    inline int amaf_tables() const {
        return board_cells > 0 ? static_cast<int>(amaf_visits.size() / static_cast<std::size_t>(board_cells)) : 0;
    }
    inline std::int32_t allocate_amaf(int max_amaf_tables) {
        if (amaf_tables() >= max_amaf_tables) return -1;
        const auto offset = static_cast<std::int32_t>(amaf_visits.size());
        amaf_visits.resize(amaf_visits.size() + static_cast<std::size_t>(board_cells), 0);
        amaf_wins.resize(amaf_wins.size() + static_cast<std::size_t>(board_cells), 0);
        return offset;
    }
    // Compact only the subtree rooted at sub_root into a fresh arena (frees dead branches).
    bool rebase_subtree(int sub_root, const Board& new_board, Colour new_player, int node_cap, int max_amaf_tables) {
        if (sub_root < 0 || sub_root >= static_cast<int>(arena.size())) return false;
        std::vector<Node> new_arena;
        std::vector<std::uint32_t> new_av, new_aw;
        new_arena.reserve(std::min<std::size_t>(arena.size(), static_cast<std::size_t>(node_cap)));
        std::vector<int> old_queue;
        old_queue.reserve(1024);
        new_arena.push_back(arena[sub_root]);
        new_arena[0].move = -1;
        new_arena[0].first_child = -1;
        new_arena[0].child_count = 0;
        new_arena[0].amaf_offset = -1;
        if (!new_arena[0].terminal()) {
            new_arena[0].state &= static_cast<std::uint8_t>(~(NODE_EXPANDED | NODE_PROVEN_WIN | NODE_PROVEN_LOSS | NODE_TRUNCATED));
        } else {
            new_arena[0].state &= static_cast<std::uint8_t>(~NODE_EXPANDED);
        }
        old_queue.push_back(sub_root);
        int amaf_count = 0;
        for (std::size_t qi = 0; qi < old_queue.size(); ++qi) {
            const int old_id = old_queue[qi];
            const Node& old_node = arena[old_id];
            if (old_node.amaf_offset >= 0 && amaf_count < max_amaf_tables) {
                const auto off = static_cast<std::int32_t>(new_av.size());
                new_av.insert(new_av.end(), amaf_visits.begin() + old_node.amaf_offset,
                              amaf_visits.begin() + old_node.amaf_offset + board_cells);
                new_aw.insert(new_aw.end(), amaf_wins.begin() + old_node.amaf_offset,
                              amaf_wins.begin() + old_node.amaf_offset + board_cells);
                new_arena[qi].amaf_offset = off;
                ++amaf_count;
            }
            if (old_node.expanded() && old_node.child_count > 0 &&
                static_cast<int>(new_arena.size()) + old_node.child_count <= node_cap) {
                const auto first = static_cast<std::int32_t>(new_arena.size());
                new_arena[qi].first_child = first;
                new_arena[qi].child_count = old_node.child_count;
                new_arena[qi].state |= NODE_EXPANDED;
                if (old_node.truncated()) new_arena[qi].state |= NODE_TRUNCATED;
                for (int c = 0; c < old_node.child_count; ++c) {
                    const int old_child = old_node.first_child + c;
                    Node copy = arena[old_child];
                    copy.first_child = -1;
                    copy.child_count = 0;
                    copy.amaf_offset = -1;
                    // Preserve proven flags only on true terminal/leaf-proven (unexpanded) nodes;
                    // internal nodes will have proven flags cleanly recomputed bottom-up below.
                    if (copy.expanded()) {
                        copy.state &= static_cast<std::uint8_t>(~(NODE_EXPANDED | NODE_PROVEN_WIN | NODE_PROVEN_LOSS | NODE_TRUNCATED));
                    }
                    new_arena.push_back(copy);
                    old_queue.push_back(old_child);
                }
            } else if (!old_node.expanded() && old_node.proven()) {
                // Preserve leaf-level proven state (e.g. terminal or double-threat loss).
                new_arena[qi].state = old_node.state;
            }
        }
        // Bottom-up recomputation of proven flags guarantees 100% parent-child consistency.
        for (std::size_t idx = new_arena.size(); idx-- > 0;) {
            Node& node = new_arena[idx];
            if (!node.expanded() || node.child_count == 0) continue;
            bool any_child_loss = false;
            bool all_children_win = !node.truncated();
            for (int c = 0; c < node.child_count; ++c) {
                const Node& ch = new_arena[node.first_child + c];
                if (ch.proven_loss()) { any_child_loss = true; break; }
                if (!ch.proven_win()) all_children_win = false;
            }
            if (any_child_loss) node.state |= NODE_PROVEN_WIN;
            else if (all_children_win) node.state |= NODE_PROVEN_LOSS;
        }
        arena.swap(new_arena);
        amaf_visits.swap(new_av);
        amaf_wins.swap(new_aw);
        root_board.copy_from(new_board);
        root_player = new_player;
        valid = true;
        return true;
    }
    int find_child(int parent_id, int move) const {
        if (parent_id < 0 || parent_id >= static_cast<int>(arena.size())) return -1;
        const Node& p = arena[parent_id];
        if (!p.expanded() || p.first_child < 0) return -1;
        for (int i = 0; i < p.child_count; ++i) {
            if (arena[p.first_child + i].move == move) return p.first_child + i;
        }
        return -1;
    }
};

// Trained MoHex 2.0-style 6-ring Hex pattern logits (729 raw codes, 216 canonical symmetries,
// learned via convex L-BFGS-B Plackett-Luce from 10,547 pure-CPU self-play positions).
constexpr std::array<float, 729> PAT_LOGIT = {
    +0.0000f, -1.3601f, -1.3263f, -1.3601f, -2.2923f, +1.3173f, -1.3263f, +1.3173f, -2.2059f,
    -1.2949f, -0.4885f, -1.1631f, -1.8932f, -0.7811f, -0.6757f, +1.8366f, +2.5438f, -0.7812f,
    +0.6898f, -0.8849f, +0.6050f, +2.7027f, -2.0163f, +2.7299f, -0.4682f, -0.8360f, -1.6496f,
    -1.3601f, +0.0641f, -0.8379f, -0.6294f, -0.2561f, -0.4996f, -1.8390f, +0.1799f, -0.3891f,
    -1.8932f, +0.0275f, -0.2779f, -0.5408f, +1.0234f, +0.0179f, -0.8552f, +1.2231f, -0.0488f,
    +2.7027f, +0.5643f, +1.6447f, +3.3622f, +2.5232f, +2.4465f, -1.1689f, -0.2414f, -0.0451f,
    -1.3263f, -0.8379f, +0.3577f, -1.8390f, -2.1747f, +2.8516f, +0.8921f, +1.2065f, +0.5822f,
    +1.8366f, -0.2193f, +2.2866f, -0.8552f, -0.2627f, +1.9009f, +3.2616f, +2.6891f, +2.8292f,
    -0.4682f, -1.3574f, +0.4614f, -1.1689f, -1.9356f, +2.7166f, -0.4281f, -0.2967f, +0.2594f,
    -1.3601f, -0.6294f, -1.8390f, +0.0641f, -0.2561f, +0.1799f, -0.8379f, -0.4996f, -0.3891f,
    -0.4885f, +0.5648f, -0.4142f, +0.0275f, +0.4843f, +0.3634f, -0.2193f, +0.4068f, -0.3666f,
    -0.8849f, +0.0598f, +0.0320f, +0.5643f, +0.6863f, +1.2939f, -1.3574f, -0.5209f, -0.3372f,
    -2.2923f, -0.2561f, -2.1747f, -0.2561f, +0.4212f, -0.3947f, -2.1747f, -0.3947f, -1.8872f,
    -0.7811f, +0.4843f, -0.0026f, +1.0234f, +0.5805f, +0.8561f, -0.2627f, +0.3745f, +1.1805f,
    -2.0163f, +0.6863f, +0.1050f, +2.5232f, +1.3760f, +2.9514f, -1.9356f, -0.5108f, +0.6471f,
    +1.3173f, -0.4996f, +2.8516f, +0.1799f, -0.3947f, +1.5323f, +1.2065f, +1.0961f, +0.2120f,
    +2.5438f, +0.4068f, +3.0155f, +1.2231f, +0.3745f, +2.3514f, +2.6891f, +1.2363f, +2.0476f,
    -0.8360f, -0.5209f, +0.3869f, -0.2414f, -0.5108f, +1.1228f, -0.2967f, +0.0526f, +0.1132f,
    -1.3263f, -1.8390f, +0.8921f, -0.8379f, -2.1747f, +1.2065f, +0.3577f, +2.8516f, +0.5822f,
    -1.1631f, -0.4142f, +0.5579f, -0.2779f, -0.0026f, +0.6507f, +2.2866f, +3.0155f, +0.7925f,
    +0.6050f, +0.0320f, +1.0838f, +1.6447f, +0.1050f, +2.1001f, +0.4614f, +0.3869f, +0.4526f,
    +1.3173f, +0.1799f, +1.2065f, -0.4996f, -0.3947f, +1.0961f, +2.8516f, +1.5323f, +0.2120f,
    -0.6757f, +0.3634f, +0.6507f, +0.0179f, +0.8561f, +0.4926f, +1.9009f, +2.3514f, +0.7122f,
    +2.7299f, +1.2939f, +2.1001f, +2.4465f, +2.9514f, +1.0611f, +2.7166f, +1.1228f, +0.5302f,
    -2.2059f, -0.3891f, +0.5822f, -0.3891f, -1.8872f, +0.2120f, +0.5822f, +0.2120f, +0.5866f,
    -0.7812f, -0.3666f, +0.7925f, -0.0488f, +1.1805f, +0.7122f, +2.8292f, +2.0476f, +0.6547f,
    -1.6496f, -0.3372f, +0.4526f, -0.0451f, +0.6471f, +0.5302f, +0.2594f, +0.1132f, +0.5439f,
    -1.2949f, -1.8932f, +1.8366f, -0.4885f, -0.7811f, +2.5438f, -1.1631f, -0.6757f, -0.7812f,
    +0.5020f, +0.3701f, +0.3447f, +0.3701f, +0.5736f, +0.7450f, +0.3447f, +0.7450f, +0.0915f,
    +0.0268f, -0.2395f, +1.0268f, +0.1175f, +0.3695f, +1.9482f, -1.5438f, -1.0318f, -0.6380f,
    -0.4885f, +0.0275f, -0.2193f, +0.5648f, +0.4843f, +0.4068f, -0.4142f, +0.3634f, -0.3666f,
    +0.3701f, +0.5015f, +0.5250f, +0.5817f, +0.5861f, +0.5553f, -0.0745f, +0.0231f, -0.1899f,
    +0.1175f, +0.5761f, +1.0985f, +0.6674f, +1.3121f, +1.4312f, +0.0380f, -0.2966f, -0.3173f,
    -1.1631f, -0.2779f, +2.2866f, -0.4142f, -0.0026f, +3.0155f, +0.5579f, +0.6507f, +0.7925f,
    +0.3447f, +0.5250f, +2.3233f, -0.0745f, +0.4540f, +1.8420f, +2.2311f, +1.9426f, +2.0839f,
    -1.5438f, -1.3629f, +0.1117f, +0.0380f, +1.1844f, +2.5973f, -0.1749f, +0.2033f, +0.2971f,
    -1.8932f, -0.5408f, -0.8552f, +0.0275f, +1.0234f, +1.2231f, -0.2779f, +0.0179f, -0.0488f,
    +0.3701f, +0.5817f, -0.0745f, +0.5015f, +0.5861f, +0.0231f, +0.5250f, +0.5553f, -0.1899f,
    -0.2395f, +0.3412f, +0.6101f, +0.5761f, +0.8392f, +1.0596f, -1.3629f, +0.9590f, -0.0795f,
    -0.7811f, +1.0234f, -0.2627f, +0.4843f, +0.5805f, +0.3745f, -0.0026f, +0.8561f, +1.1805f,
    +0.5736f, +0.5861f, +0.4540f, +0.5861f, +0.5866f, +0.5376f, +0.4540f, +0.5376f, +0.5002f,
    +0.3695f, +0.8392f, +0.6477f, +1.3121f, +0.5685f, +1.7864f, +1.1844f, +0.3001f, +0.2006f,
    -0.6757f, +0.0179f, +1.9009f, +0.3634f, +0.8561f, +2.3514f, +0.6507f, +0.4926f, +0.7122f,
    +0.7450f, +0.5553f, +1.8420f, +0.0231f, +0.5376f, +1.4930f, +1.9426f, +1.3234f, +1.4885f,
    -1.0318f, +0.9590f, +0.6363f, -0.2966f, +0.3001f, +1.7720f, +0.2033f, +0.5531f, -0.0193f,
    +1.8366f, -0.8552f, +3.2616f, -0.2193f, -0.2627f, +2.6891f, +2.2866f, +1.9009f, +2.8292f,
    +0.3447f, -0.0745f, +2.2311f, +0.5250f, +0.4540f, +1.9426f, +2.3233f, +1.8420f, +2.0839f,
    +1.0268f, +0.6101f, +2.0318f, +1.0985f, +0.6477f, +2.2407f, +0.1117f, +0.6363f, +0.4635f,
    +2.5438f, +1.2231f, +2.6891f, +0.4068f, +0.3745f, +1.2363f, +3.0155f, +2.3514f, +2.0476f,
    +0.7450f, +0.0231f, +1.9426f, +0.5553f, +0.5376f, +1.3234f, +1.8420f, +1.4930f, +1.4885f,
    +1.9482f, +1.0596f, +2.2407f, +1.4312f, +1.7864f, +0.9982f, +2.5973f, +1.7720f, +1.8540f,
    -0.7812f, -0.0488f, +2.8292f, -0.3666f, +1.1805f, +2.0476f, +0.7925f, +0.7122f, +0.6547f,
    +0.0915f, -0.1899f, +2.0839f, -0.1899f, +0.5002f, +1.4885f, +2.0839f, +1.4885f, +0.6721f,
    -0.6380f, -0.0795f, +0.4635f, -0.3173f, +0.2006f, +1.8540f, +0.2971f, -0.0193f, +0.3584f,
    +0.6898f, +2.7027f, -0.4682f, -0.8849f, -2.0163f, -0.8360f, +0.6050f, +2.7299f, -1.6496f,
    +0.0268f, +0.1175f, -1.5438f, -0.2395f, +0.3695f, -1.0318f, +1.0268f, +1.9482f, -0.6380f,
    +0.9217f, +2.9936f, +0.6950f, +2.9936f, +1.2007f, +3.8426f, +0.6950f, +3.8426f, +0.6136f,
    -0.8849f, +0.5643f, -1.3574f, +0.0598f, +0.6863f, -0.5209f, +0.0320f, +1.2939f, -0.3372f,
    -0.2395f, +0.5761f, -1.3629f, +0.3412f, +0.8392f, +0.9590f, +0.6101f, +1.0596f, -0.0795f,
    +2.9936f, +1.5677f, +0.6430f, +2.8150f, +3.1321f, +2.6732f, +0.3404f, +0.9865f, -0.0682f,
    +0.6050f, +1.6447f, +0.4614f, +0.0320f, +0.1050f, +0.3869f, +1.0838f, +2.1001f, +0.4526f,
    +1.0268f, +1.0985f, +0.1117f, +0.6101f, +0.6477f, +0.6363f, +2.0318f, +2.2407f, +0.4635f,
    +0.6950f, +0.6430f, +0.3573f, +0.3404f, +0.6612f, +0.7702f, +0.6655f, +0.5388f, +0.4472f,
    +2.7027f, +3.3622f, -1.1689f, +0.5643f, +2.5232f, -0.2414f, +1.6447f, +2.4465f, -0.0451f,
    +0.1175f, +0.6674f, +0.0380f, +0.5761f, +1.3121f, -0.2966f, +1.0985f, +1.4312f, -0.3173f,
    +2.9936f, +2.8150f, +0.3404f, +1.5677f, +3.1321f, +0.9865f, +0.6430f, +2.6732f, -0.0682f,
    -2.0163f, +2.5232f, -1.9356f, +0.6863f, +1.3760f, -0.5108f, +0.1050f, +2.9514f, +0.6471f,
    +0.3695f, +1.3121f, +1.1844f, +0.8392f, +0.5685f, +0.3001f, +0.6477f, +1.7864f, +0.2006f,
    +1.2007f, +3.1321f, +0.6612f, +3.1321f, +2.6918f, +2.4327f, +0.6612f, +2.4327f, -0.0117f,
    +2.7299f, +2.4465f, +2.7166f, +1.2939f, +2.9514f, +1.1228f, +2.1001f, +1.0611f, +0.5302f,
    +1.9482f, +1.4312f, +2.5973f, +1.0596f, +1.7864f, +1.7720f, +2.2407f, +0.9982f, +1.8540f,
    +3.8426f, +2.6732f, +0.7702f, +0.9865f, +2.4327f, +0.5344f, +0.5388f, +1.1909f, +0.6306f,
    -0.4682f, -1.1689f, -0.4281f, -1.3574f, -1.9356f, -0.2967f, +0.4614f, +2.7166f, +0.2594f,
    -1.5438f, +0.0380f, -0.1749f, -1.3629f, +1.1844f, +0.2033f, +0.1117f, +2.5973f, +0.2971f,
    +0.6950f, +0.3404f, +0.6655f, +0.6430f, +0.6612f, +0.5388f, +0.3573f, +0.7702f, +0.4472f,
    -0.8360f, -0.2414f, -0.2967f, -0.5209f, -0.5108f, +0.0526f, +0.3869f, +1.1228f, +0.1132f,
    -1.0318f, -0.2966f, +0.2033f, +0.9590f, +0.3001f, +0.5531f, +0.6363f, +1.7720f, -0.0193f,
    +3.8426f, +0.9865f, +0.5388f, +2.6732f, +2.4327f, +1.1909f, +0.7702f, +0.5344f, +0.6306f,
    -1.6496f, -0.0451f, +0.2594f, -0.3372f, +0.6471f, +0.1132f, +0.4526f, +0.5302f, +0.5439f,
    -0.6380f, -0.3173f, +0.2971f, -0.0795f, +0.2006f, -0.0193f, +0.4635f, +1.8540f, +0.3584f,
    +0.6136f, -0.0682f, +0.4472f, -0.0682f, -0.0117f, +0.6306f, +0.4472f, +0.6306f, +0.5866f
};

// Generation-3 full 18-cell radius-2 + local-response + 3x-spoke + relvec + acute/obtuse zone72 softmax policy
// (L-BFGS-B Plackett-Luce on 33631 11x11 self-play positions; val NLL=1.8833, top1=52.6%, top3=72.9%, top5=79.7%).
constexpr std::array<float, 729> PAT18_RING6 = {
     -0.2279f,  +0.1822f,  -0.1672f,  -0.1182f,  -0.0361f,  +0.4113f,  +0.1522f,  +0.6972f,  -0.4280f,
     +0.2053f,  -0.2312f,  +0.3072f,  -0.3574f,  -0.1990f,  -0.2913f,  +0.7067f,  +0.2380f,  -0.4342f,
     +0.3904f,  -0.6548f,  +0.4099f,  +0.1469f,  -0.2814f,  +0.1712f,  +0.1634f,  -0.2662f,  -0.1887f,
     +0.1822f,  +0.2554f,  -0.5010f,  -0.1613f,  +0.0015f,  -0.3668f,  -0.2997f,  -0.1761f,  -0.0795f,
     -0.0589f,  -0.1676f,  -0.1196f,  -0.1161f,  +0.0000f,  -0.1493f,  -0.4968f,  +0.3018f,  -0.1389f,
     +0.5983f,  +0.1654f,  +0.6396f,  +0.5273f,  +0.0548f,  +0.5859f,  -0.3322f,  -0.1316f,  -0.0235f,
     -0.1672f,  -0.5010f,  -0.0874f,  +0.2110f,  -0.0017f,  +0.5628f,  +0.1559f,  -0.0001f,  -0.1517f,
     +0.0283f,  +0.2377f,  +0.1874f,  -0.3668f,  -0.2186f,  +0.3841f,  +0.4801f,  +0.3631f,  +0.4219f,
     +0.0454f,  -0.1698f,  -0.2206f,  -0.1029f,  -0.1683f,  +0.1442f,  -0.3497f,  -0.0830f,  +0.0000f,
     -0.1182f,  -0.1613f,  +0.2110f,  +0.0488f,  -0.1248f,  -0.0948f,  +0.2578f,  -0.3864f,  -0.1640f,
     -0.1864f,  -0.0120f,  -0.3104f,  -0.0165f,  -0.0016f,  -0.1446f,  -0.5174f,  -0.0334f,  -0.1533f,
     -0.2380f,  -0.4427f,  +0.1885f,  +0.4994f,  -0.1927f,  +0.2189f,  +0.0063f,  -0.5479f,  -0.3508f,
     -0.0361f,  +0.0015f,  -0.0017f,  -0.1248f,  -0.0015f,  -0.4114f,  -0.4610f,  -0.4242f,  -0.5026f,
     +0.5034f,  +0.1698f,  -0.4500f,  +0.0000f,  +0.0000f,  +0.1389f,  -0.1606f,  -0.2280f,  +0.6589f,
     -0.4465f,  -0.1873f,  -0.3981f,  +0.0511f,  -0.1861f,  +0.4548f,  +0.0390f,  -0.1600f,  +0.1935f,
     +0.4113f,  -0.3668f,  +0.5628f,  -0.0948f,  -0.4114f,  -0.0400f,  +0.3786f,  +0.8052f,  -0.2281f,
     +0.1295f,  -0.1098f,  +0.5748f,  -0.0323f,  -0.2407f,  +0.3054f,  +0.5922f,  +0.0666f,  +0.1289f,
     -0.2493f,  -0.3209f,  -0.5010f,  -0.1727f,  -0.2975f,  +0.4216f,  -0.1485f,  -0.1302f,  +0.0000f,
     +0.1522f,  -0.2997f,  +0.1559f,  +0.2578f,  -0.4610f,  +0.3786f,  -0.2630f,  +0.5217f,  -0.2199f,
     -0.1568f,  -0.4941f,  +0.3530f,  +0.0291f,  -0.1383f,  -0.2527f,  -0.0034f,  +0.6639f,  -0.2239f,
     +0.4719f,  +0.1557f,  +0.0093f,  +0.5918f,  -0.1481f,  +0.1463f,  -0.5732f,  -0.1878f,  -0.0190f,
     +0.6972f,  -0.1761f,  -0.0001f,  -0.3864f,  -0.4242f,  +0.8052f,  +0.5217f,  +0.0664f,  -0.2821f,
     -0.0818f,  +0.0096f,  -0.2900f,  -0.2079f,  +0.3842f,  -0.2363f,  +0.1818f,  +0.1603f,  -0.2703f,
     +0.1972f,  +0.3784f,  +0.8499f,  +0.0509f,  +0.4445f,  -0.1279f,  +0.4612f,  +0.0217f,  -0.2557f,
     -0.4280f,  -0.0795f,  -0.1517f,  -0.1640f,  -0.5026f,  -0.2281f,  -0.2199f,  -0.2821f,  -0.0001f,
     -0.3795f,  -0.4866f,  -0.2055f,  -0.0759f,  +0.3347f,  -0.0507f,  +0.4829f,  +0.1412f,  -0.1613f,
     -0.4278f,  -0.1365f,  -0.0008f,  -0.2194f,  +0.3877f,  -0.4173f,  +0.3747f,  +0.0000f,  +0.0000f,
     +0.2053f,  -0.0589f,  +0.0283f,  -0.1864f,  +0.5034f,  +0.1295f,  -0.1568f,  -0.0818f,  -0.3795f,
     -0.0525f,  -0.0172f,  -0.2655f,  -0.0213f,  +0.0000f,  +0.3931f,  +0.3693f,  -0.0856f,  -0.1420f,
     -0.1276f,  -0.2866f,  +0.2971f,  -0.3927f,  -0.0460f,  +0.2911f,  -0.1461f,  -0.2695f,  +0.1837f,
     -0.2312f,  -0.1676f,  +0.2377f,  -0.0120f,  +0.1698f,  -0.1098f,  -0.4941f,  +0.0096f,  -0.4866f,
     -0.0172f,  -0.0076f,  -0.1553f,  +0.0000f,  +0.1923f,  -0.0498f,  -0.1919f,  -0.2841f,  -0.3891f,
     -0.3768f,  -0.1808f,  +0.5033f,  +0.0179f,  -0.1216f,  -0.0407f,  -0.5517f,  -0.3924f,  -0.3646f,
     +0.3072f,  -0.1196f,  +0.1874f,  -0.3104f,  -0.4500f,  +0.5748f,  +0.3530f,  -0.2900f,  -0.2055f,
     -0.2655f,  -0.1553f,  -0.0452f,  -0.1372f,  +0.1927f,  +0.1560f,  +0.3973f,  +0.3985f,  +0.1553f,
     -0.1465f,  -0.1157f,  -0.2528f,  -0.1799f,  +0.0000f,  +0.5678f,  -0.2258f,  +0.3813f,  +0.1561f,
     -0.3574f,  -0.1161f,  -0.3668f,  -0.0165f,  +0.0000f,  -0.0323f,  +0.0291f,  -0.2079f,  -0.0759f,
     -0.0213f,  +0.0000f,  -0.1372f,  -0.0000f,  +0.0000f,  -0.1230f,  -0.2517f,  -0.2859f,  -0.0887f,
     -0.0994f,  -0.1017f,  -0.2518f,  -0.1338f,  +0.0000f,  +0.3769f,  -0.6274f,  +0.3745f,  +0.0000f,
     -0.1990f,  +0.0000f,  -0.2186f,  -0.0016f,  +0.0000f,  -0.2407f,  -0.1383f,  +0.3842f,  +0.3347f,
     +0.0000f,  +0.1923f,  +0.1927f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,
     -0.1062f,  +0.0000f,  -0.2412f,  -0.1831f,  +0.0000f,  +0.3754f,  +0.1622f,  +0.0000f,  +0.0000f,
     -0.2913f,  -0.1493f,  +0.3841f,  -0.1446f,  +0.1389f,  +0.3054f,  -0.2527f,  -0.2363f,  -0.0507f,
     +0.3931f,  -0.0498f,  +0.1560f,  -0.1230f,  +0.0000f,  -0.1576f,  +0.2177f,  +0.1683f,  -0.0208f,
     -0.1731f,  +0.1951f,  -0.3821f,  -0.0576f,  +0.0000f,  +0.2411f,  +0.6239f,  +0.0000f,  +0.0000f,
     +0.7067f,  -0.4968f,  +0.4801f,  -0.5174f,  -0.1606f,  +0.5922f,  -0.0034f,  +0.1818f,  +0.4829f,
     +0.3693f,  -0.1919f,  +0.3973f,  -0.2517f,  +0.0000f,  +0.2177f,  -0.0393f,  +0.2542f,  -0.0380f,
     +0.6595f,  -0.2223f,  +0.2792f,  +0.2404f,  +0.1630f,  +0.1053f,  -0.4084f,  -0.3216f,  -0.4688f,
     +0.2380f,  +0.3018f,  +0.3631f,  -0.0334f,  -0.2280f,  +0.0666f,  +0.6639f,  +0.1603f,  +0.1412f,
     -0.0856f,  -0.2841f,  +0.3985f,  -0.2859f,  +0.0000f,  +0.1683f,  +0.2542f,  +0.3690f,  +0.2418f,
     -0.0697f,  +0.4006f,  -0.4281f,  +0.0644f,  +0.0227f,  -0.0796f,  +0.7278f,  -0.0747f,  -0.0112f,
     -0.4342f,  -0.1389f,  +0.4219f,  -0.1533f,  +0.6589f,  +0.1289f,  -0.2239f,  -0.2703f,  -0.1613f,
     -0.1420f,  -0.3891f,  +0.1553f,  -0.0887f,  +0.0000f,  -0.0208f,  -0.0380f,  +0.2418f,  +0.1559f,
     -0.1183f,  +0.1938f,  +0.0662f,  -0.1170f,  +0.0000f,  -0.2095f,  +0.1932f,  +0.0000f,  +0.1883f,
     +0.3904f,  +0.5983f,  +0.0454f,  -0.2380f,  -0.4465f,  -0.2493f,  +0.4719f,  +0.1972f,  -0.4278f,
     -0.1276f,  -0.3768f,  -0.1465f,  -0.0994f,  -0.1062f,  -0.1731f,  +0.6595f,  -0.0697f,  -0.1183f,
     +0.1181f,  +0.4966f,  -0.5402f,  -0.1369f,  +0.7312f,  +0.7491f,  -0.9876f,  +0.4541f,  +0.0000f,
     -0.6548f,  +0.1654f,  -0.1698f,  -0.4427f,  -0.1873f,  -0.3209f,  +0.1557f,  +0.3784f,  -0.1365f,
     -0.2866f,  -0.1808f,  -0.1157f,  -0.1017f,  +0.0000f,  +0.1951f,  -0.2223f,  +0.4006f,  +0.1938f,
     +0.4966f,  -0.2975f,  -0.3885f,  +0.6811f,  +0.1944f,  +0.2243f,  +0.1756f,  +0.3519f,  +0.0000f,
     +0.4099f,  +0.6396f,  -0.2206f,  +0.1885f,  -0.3981f,  -0.5010f,  +0.0093f,  +0.8499f,  -0.0008f,
     +0.2971f,  +0.5033f,  -0.2528f,  -0.2518f,  -0.2412f,  -0.3821f,  +0.2792f,  -0.4281f,  +0.0662f,
     -0.5402f,  -0.3885f,  -0.0087f,  -0.1144f,  -0.4075f,  +0.0945f,  -0.1023f,  -0.2044f,  +0.0000f,
     +0.1469f,  +0.5273f,  -0.1029f,  +0.4994f,  +0.0511f,  -0.1727f,  +0.5918f,  +0.0509f,  -0.2194f,
     -0.3927f,  +0.0179f,  -0.1799f,  -0.1338f,  -0.1831f,  -0.0576f,  +0.2404f,  +0.0644f,  -0.1170f,
     -0.1369f,  +0.6811f,  -0.1144f,  +0.1611f,  -0.2075f,  -0.1556f,  -0.1836f,  +0.5007f,  +0.3479f,
     -0.2814f,  +0.0548f,  -0.1683f,  -0.1927f,  -0.1861f,  -0.2975f,  -0.1481f,  +0.4445f,  +0.3877f,
     -0.0460f,  -0.1216f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.1630f,  +0.0227f,  +0.0000f,
     +0.7312f,  +0.1944f,  -0.4075f,  -0.2075f,  +0.1747f,  +0.1257f,  -0.3344f,  +0.1874f,  +0.0000f,
     +0.1712f,  +0.5859f,  +0.1442f,  +0.2189f,  +0.4548f,  +0.4216f,  +0.1463f,  -0.1279f,  -0.4173f,
     +0.2911f,  -0.0407f,  +0.5678f,  +0.3769f,  +0.3754f,  +0.2411f,  +0.1053f,  -0.0796f,  -0.2095f,
     +0.7491f,  +0.2243f,  +0.0945f,  -0.1556f,  +0.1257f,  -0.0453f,  -0.0812f,  -0.2441f,  +0.0000f,
     +0.1634f,  -0.3322f,  -0.3497f,  +0.0063f,  +0.0390f,  -0.1485f,  -0.5732f,  +0.4612f,  +0.3747f,
     -0.1461f,  -0.5517f,  -0.2258f,  -0.6274f,  +0.1622f,  +0.6239f,  -0.4084f,  +0.7278f,  +0.1932f,
     -0.9876f,  +0.1756f,  -0.1023f,  -0.1836f,  -0.3344f,  -0.0812f,  +0.1684f,  -0.1012f,  +0.0000f,
     -0.2662f,  -0.1316f,  -0.0830f,  -0.5479f,  -0.1600f,  -0.1302f,  -0.1878f,  +0.0217f,  +0.0000f,
     -0.2695f,  -0.3924f,  +0.3813f,  +0.3745f,  +0.0000f,  +0.0000f,  -0.3216f,  -0.0747f,  +0.0000f,
     +0.4541f,  +0.3519f,  -0.2044f,  +0.5007f,  +0.1874f,  -0.2441f,  -0.1012f,  +0.1303f,  +0.0000f,
     -0.1887f,  -0.0235f,  +0.0000f,  -0.3508f,  +0.1935f,  +0.0000f,  -0.0190f,  -0.2557f,  +0.0000f,
     +0.1837f,  -0.3646f,  +0.1561f,  +0.0000f,  +0.0000f,  +0.0000f,  -0.4688f,  -0.0112f,  +0.1883f,
     +0.0000f,  +0.0000f,  +0.0000f,  +0.3479f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f
};
constexpr std::array<float, 729> PAT18_BRIDGE6 = {
     -0.2401f,  +0.2196f,  -0.0878f,  -0.1342f,  -0.0164f,  +0.1674f,  -0.1763f,  +0.3495f,  -0.6931f,
     -0.0543f,  -0.0942f,  -0.1814f,  -0.1351f,  +0.3926f,  -0.0810f,  +0.1358f,  -0.0092f,  -0.3673f,
     -0.1656f,  +0.2614f,  +0.2276f,  +0.2292f,  -0.0464f,  +0.1586f,  -0.2456f,  -0.3427f,  +0.0673f,
     +0.2196f,  +0.1817f,  +0.3143f,  +0.1683f,  +0.2635f,  -0.1982f,  -0.1901f,  -0.5779f,  +0.4937f,
     -0.1867f,  -0.1989f,  -0.2553f,  -0.1080f,  -0.0341f,  -0.4236f,  +0.0296f,  -0.1660f,  -0.5318f,
     +0.4570f,  +0.0003f,  -0.2494f,  +0.3390f,  +0.0230f,  -0.6771f,  +0.1669f,  +0.3066f,  -0.4636f,
     -0.0878f,  +0.3143f,  +0.7787f,  -0.2415f,  -0.0796f,  +0.2007f,  +0.2101f,  -0.0241f,  +0.8212f,
     -0.1367f,  +0.0319f,  +0.1746f,  -0.6183f,  +0.4520f,  -0.3028f,  -0.2123f,  -0.2139f,  +0.1217f,
     -0.2166f,  +0.1471f,  +0.0398f,  +0.5017f,  -0.5670f,  -0.3374f,  -0.4036f,  +0.0137f,  +0.7261f,
     -0.1342f,  +0.1683f,  -0.2415f,  +0.3322f,  -0.1435f,  +0.5861f,  -0.4072f,  -0.0794f,  -0.2119f,
     +0.2778f,  +0.1180f,  -0.2918f,  -0.2576f,  -0.1077f,  +0.0325f,  +0.1596f,  -0.0886f,  -0.2976f,
     -0.3964f,  +0.1501f,  +0.0753f,  -0.0238f,  -0.1398f,  +0.1091f,  +0.3560f,  -0.1289f,  +0.2813f,
     -0.0164f,  +0.2635f,  -0.0796f,  -0.1435f,  -0.2121f,  -0.0987f,  -0.0497f,  -0.0769f,  -0.2631f,
     -0.4501f,  +0.2792f,  -0.1704f,  -0.3231f,  -0.0472f,  +0.2621f,  +0.0262f,  -0.4061f,  +0.0607f,
     -0.3580f,  -0.1469f,  -0.3803f,  +0.0158f,  -0.0233f,  +0.6118f,  +0.3705f,  -0.0198f,  -0.0468f,
     +0.1674f,  -0.1982f,  +0.2007f,  +0.5861f,  -0.0987f,  -0.3549f,  +0.2441f,  +0.1936f,  +0.1280f,
     +0.0496f,  -0.2296f,  +0.2370f,  +0.3767f,  +0.1290f,  +0.1408f,  +0.1862f,  +0.0394f,  +0.3050f,
     +0.3035f,  +0.4758f,  +0.0408f,  +0.0798f,  -0.0260f,  +0.2640f,  -0.4142f,  -0.4129f,  -0.2046f,
     -0.1763f,  -0.1901f,  +0.2101f,  -0.4072f,  -0.0497f,  +0.2441f,  +0.3977f,  -0.1082f,  -0.0651f,
     +0.2920f,  +0.0354f,  -0.0242f,  -0.1227f,  +0.3561f,  -0.3189f,  +0.0671f,  +0.0022f,  -0.1826f,
     +0.0793f,  +0.0123f,  +0.1872f,  -0.2144f,  -0.0777f,  -0.1997f,  -0.1160f,  -0.1625f,  -0.2531f,
     +0.3495f,  -0.5779f,  -0.0241f,  -0.0794f,  -0.0769f,  +0.1936f,  -0.1082f,  -0.1840f,  +0.0236f,
     -0.5565f,  +0.2997f,  -0.0291f,  -0.1924f,  +0.3007f,  -0.1999f,  +0.0480f,  +0.4287f,  -0.0239f,
     +0.3889f,  -0.0564f,  -0.2586f,  +0.3303f,  -0.0340f,  -0.3185f,  -0.1817f,  +0.0483f,  -0.1049f,
     -0.6931f,  +0.4937f,  +0.8212f,  -0.2119f,  -0.2631f,  +0.1280f,  -0.0651f,  +0.0236f,  -0.0514f,
     -0.0405f,  +0.2861f,  +0.0542f,  -0.0852f,  -0.0462f,  +0.0931f,  -0.0345f,  +0.3495f,  -0.1752f,
     -0.1535f,  +0.0006f,  -0.0788f,  +0.0756f,  +0.2954f,  -0.2213f,  +0.2152f,  -0.0485f,  +0.2651f,
     -0.0543f,  -0.1867f,  -0.1367f,  +0.2778f,  -0.4501f,  +0.0496f,  +0.2920f,  -0.5565f,  -0.0405f,
     -0.0769f,  -0.0473f,  +0.2788f,  +0.2786f,  +0.0101f,  +0.1105f,  -0.1066f,  -0.0635f,  -0.1599f,
     -0.5618f,  -0.2363f,  -0.0741f,  +0.2308f,  -0.6285f,  +0.0662f,  -0.2709f,  -0.0297f,  +0.0902f,
     -0.0942f,  -0.1989f,  +0.0319f,  +0.1180f,  +0.2792f,  -0.2296f,  +0.0354f,  +0.2997f,  +0.2861f,
     -0.0473f,  -0.1006f,  -0.0598f,  +0.1271f,  +0.1538f,  +0.2627f,  -0.1275f,  -0.3881f,  +0.2810f,
     +0.2858f,  +0.2088f,  -0.0934f,  +0.1255f,  +0.1289f,  +0.1297f,  -0.0112f,  +0.0712f,  +0.1384f,
     -0.1814f,  -0.2553f,  +0.1746f,  -0.2918f,  -0.1704f,  +0.2370f,  -0.0242f,  -0.0291f,  +0.0542f,
     +0.2788f,  -0.0598f,  +0.2718f,  -0.2236f,  -0.0231f,  +0.0795f,  +0.1049f,  +0.4275f,  -0.2920f,
     +0.0214f,  -0.3653f,  -0.2914f,  -0.0612f,  -0.1497f,  +0.4198f,  -0.2653f,  +0.0472f,  +0.4239f,
     -0.1351f,  -0.1080f,  -0.6183f,  -0.2576f,  -0.3231f,  +0.3767f,  -0.1227f,  -0.1924f,  -0.0852f,
     +0.2786f,  +0.1271f,  -0.2236f,  +0.0722f,  -0.1987f,  -0.1885f,  -0.2458f,  +0.0453f,  -0.0508f,
     -0.5344f,  +0.0808f,  +0.0737f,  -0.0655f,  -0.3929f,  +0.5056f,  +0.1064f,  -0.0160f,  +0.2024f,
     +0.3926f,  -0.0341f,  +0.4520f,  -0.1077f,  -0.0472f,  +0.1290f,  +0.3561f,  +0.3007f,  -0.0462f,
     +0.0101f,  +0.1538f,  -0.0231f,  -0.1987f,  -0.0501f,  -0.1641f,  -0.0044f,  +0.2244f,  -0.2586f,
     +0.1873f,  +0.1726f,  -0.1232f,  +0.2411f,  +0.0186f,  +0.3230f,  +0.1076f,  -0.0280f,  -0.2561f,
     -0.0810f,  -0.4236f,  -0.3028f,  +0.0325f,  +0.2621f,  +0.1408f,  -0.3189f,  -0.1999f,  +0.0931f,
     +0.1105f,  +0.2627f,  +0.0795f,  -0.1885f,  -0.1641f,  +0.2051f,  +0.1402f,  +0.3357f,  -0.1521f,
     +0.2001f,  -0.1420f,  -0.3357f,  -0.2519f,  -0.0703f,  -0.2577f,  -0.0556f,  +0.0953f,  -0.5518f,
     +0.1358f,  +0.0296f,  -0.2123f,  +0.1596f,  +0.0262f,  +0.1862f,  +0.0671f,  +0.0480f,  -0.0345f,
     -0.1066f,  -0.1275f,  +0.1049f,  -0.2458f,  -0.0044f,  +0.1402f,  -0.0388f,  +0.6045f,  +0.5218f,
     +0.0023f,  +0.0215f,  -0.4011f,  -0.3481f,  -0.1257f,  +0.1273f,  +0.4479f,  +0.1635f,  +0.0361f,
     -0.0092f,  -0.1660f,  -0.2139f,  -0.0886f,  -0.4061f,  +0.0394f,  +0.0022f,  +0.4287f,  +0.3495f,
     -0.0635f,  -0.3881f,  +0.4275f,  +0.0453f,  +0.2244f,  +0.3357f,  +0.6045f,  +0.2964f,  +0.4994f,
     +0.0523f,  -0.2374f,  -0.1460f,  -0.1126f,  +0.2618f,  -0.1733f,  +0.3951f,  +0.5200f,  -0.1549f,
     -0.3673f,  -0.5318f,  +0.1217f,  -0.2976f,  +0.0607f,  +0.3050f,  -0.1826f,  -0.0239f,  -0.1752f,
     -0.1599f,  +0.2810f,  -0.2920f,  -0.0508f,  -0.2586f,  -0.1521f,  +0.5218f,  +0.4994f,  -0.3033f,
     -0.3017f,  -0.1081f,  -0.2041f,  -0.3030f,  -0.0441f,  +0.3273f,  -0.1482f,  +0.1663f,  -0.0780f,
     -0.1656f,  +0.4570f,  -0.2166f,  -0.3964f,  -0.3580f,  +0.3035f,  +0.0793f,  +0.3889f,  -0.1535f,
     -0.5618f,  +0.2858f,  +0.0214f,  -0.5344f,  +0.1873f,  +0.2001f,  +0.0023f,  +0.0523f,  -0.3017f,
     +0.2877f,  +0.5623f,  +0.8004f,  +0.2810f,  +0.3443f,  +0.3928f,  -0.0746f,  +0.2937f,  -0.0863f,
     +0.2614f,  +0.0003f,  +0.1471f,  +0.1501f,  -0.1469f,  +0.4758f,  +0.0123f,  -0.0564f,  +0.0006f,
     -0.2363f,  +0.2088f,  -0.3653f,  +0.0808f,  +0.1726f,  -0.1420f,  +0.0215f,  -0.2374f,  -0.1081f,
     +0.5623f,  -0.2637f,  +0.0279f,  +0.2881f,  +0.1423f,  +0.0563f,  -0.0966f,  -0.1055f,  -0.3393f,
     +0.2276f,  -0.2494f,  +0.0398f,  +0.0753f,  -0.3803f,  +0.0408f,  +0.1872f,  -0.2586f,  -0.0788f,
     -0.0741f,  -0.0934f,  -0.2914f,  +0.0737f,  -0.1232f,  -0.3357f,  -0.4011f,  -0.1460f,  -0.2041f,
     +0.8004f,  +0.0279f,  -0.3613f,  +0.2099f,  -0.1459f,  -0.2693f,  +0.0113f,  +0.0280f,  +0.3455f,
     +0.2292f,  +0.3390f,  +0.5017f,  -0.0238f,  +0.0158f,  +0.0798f,  -0.2144f,  +0.3303f,  +0.0756f,
     +0.2308f,  +0.1255f,  -0.0612f,  -0.0655f,  +0.2411f,  -0.2519f,  -0.3481f,  -0.1126f,  -0.3030f,
     +0.2810f,  +0.2881f,  +0.2099f,  -0.0987f,  +0.0369f,  +0.1267f,  -0.4909f,  +0.1568f,  +0.0171f,
     -0.0464f,  +0.0230f,  -0.5670f,  -0.1398f,  -0.0233f,  -0.0260f,  -0.0777f,  -0.0340f,  +0.2954f,
     -0.6285f,  +0.1289f,  -0.1497f,  -0.3929f,  +0.0186f,  -0.0703f,  -0.1257f,  +0.2618f,  -0.0441f,
     +0.3443f,  +0.1423f,  -0.1459f,  +0.0369f,  +0.0757f,  -0.0479f,  +0.0207f,  -0.2799f,  -0.0317f,
     +0.1586f,  -0.6771f,  -0.3374f,  +0.1091f,  +0.6118f,  +0.2640f,  -0.1997f,  -0.3185f,  -0.2213f,
     +0.0662f,  +0.1297f,  +0.4198f,  +0.5056f,  +0.3230f,  -0.2577f,  +0.1273f,  -0.1733f,  +0.3273f,
     +0.3928f,  +0.0563f,  -0.2693f,  +0.1267f,  -0.0479f,  -0.0319f,  +0.1399f,  +0.0521f,  -0.1202f,
     -0.2456f,  +0.1669f,  -0.4036f,  +0.3560f,  +0.3705f,  -0.4142f,  -0.1160f,  -0.1817f,  +0.2152f,
     -0.2709f,  -0.0112f,  -0.2653f,  +0.1064f,  +0.1076f,  -0.0556f,  +0.4479f,  +0.3951f,  -0.1482f,
     -0.0746f,  -0.0966f,  +0.0113f,  -0.4909f,  +0.0207f,  +0.1399f,  -0.1037f,  -0.1696f,  -0.0397f,
     -0.3427f,  +0.3066f,  +0.0137f,  -0.1289f,  -0.0198f,  -0.4129f,  -0.1625f,  +0.0483f,  -0.0485f,
     -0.0297f,  +0.0712f,  +0.0472f,  -0.0160f,  -0.0280f,  +0.0953f,  +0.1635f,  +0.5200f,  +0.1663f,
     +0.2937f,  -0.1055f,  +0.0280f,  +0.1568f,  -0.2799f,  +0.0521f,  -0.1696f,  -0.0310f,  -0.3038f,
     +0.0673f,  -0.4636f,  +0.7261f,  +0.2813f,  -0.0468f,  -0.2046f,  -0.2531f,  -0.1049f,  +0.2651f,
     +0.0902f,  +0.1384f,  +0.4239f,  +0.2024f,  -0.2561f,  -0.5518f,  +0.0361f,  -0.1549f,  -0.0780f,
     -0.0863f,  -0.3393f,  +0.3455f,  +0.0171f,  -0.0317f,  -0.1202f,  -0.0397f,  -0.3038f,  +0.0610f
};
constexpr std::array<float, 729> PAT18_STRAIGHT6 = {
     +0.2004f,  -0.0844f,  -0.0591f,  +0.5440f,  -0.0516f,  -0.0577f,  +0.0210f,  +0.0493f,  -0.2259f,
     +0.2844f,  -0.0015f,  +0.1000f,  +0.0124f,  +0.3110f,  -0.1747f,  +0.2941f,  -0.1544f,  +0.1521f,
     +0.0958f,  -0.3711f,  -0.0348f,  +0.0351f,  +0.0762f,  +0.0603f,  -0.2065f,  -0.4330f,  +0.0979f,
     -0.0844f,  -0.4767f,  +0.1109f,  -0.0073f,  -0.0280f,  -0.0406f,  -0.0391f,  -0.4509f,  -0.8256f,
     +0.0488f,  -0.3752f,  -0.0806f,  -0.3297f,  -0.0856f,  -0.1134f,  +0.1534f,  -0.5094f,  -0.3488f,
     +0.2890f,  -0.3545f,  +0.0562f,  -0.4373f,  +0.5218f,  -0.0941f,  +0.3508f,  +0.1297f,  -0.0206f,
     -0.0591f,  +0.1109f,  +0.2815f,  -0.2829f,  +0.0148f,  +0.1447f,  +0.0881f,  +0.2311f,  +0.3993f,
     +0.2645f,  +0.1326f,  +0.0262f,  -0.3074f,  +0.3142f,  -0.2982f,  +0.1930f,  +0.0853f,  +0.3599f,
     +0.3035f,  -0.3483f,  +0.1360f,  +0.0157f,  +0.6824f,  -0.1178f,  +0.2089f,  -0.3429f,  -0.3119f,
     +0.5440f,  -0.0073f,  -0.2829f,  -0.3582f,  +0.3297f,  -0.6173f,  -0.4825f,  -0.5602f,  -0.7868f,
     +0.2310f,  -0.2780f,  -0.1236f,  -0.2768f,  -0.1306f,  -0.4501f,  -0.2427f,  -0.2580f,  -0.1742f,
     +0.1488f,  -0.0197f,  +0.0361f,  -0.2411f,  +0.2972f,  -0.5021f,  +0.1948f,  -0.4321f,  -0.1433f,
     -0.0516f,  -0.0280f,  +0.0148f,  +0.3297f,  +0.5403f,  +0.0669f,  +0.0312f,  +0.1374f,  -0.0882f,
     +0.3396f,  -0.0272f,  +0.2855f,  +0.0913f,  +0.2655f,  +0.3477f,  +0.2957f,  +0.3049f,  +0.3653f,
     +0.2627f,  +0.3200f,  +0.1984f,  +0.3146f,  +0.2784f,  +0.4394f,  +0.0133f,  +0.4970f,  +0.3521f,
     -0.0577f,  -0.0406f,  +0.1447f,  -0.6173f,  +0.0669f,  -0.0174f,  -0.0250f,  -0.0440f,  -0.2354f,
     +0.0495f,  -0.1514f,  +0.2861f,  -0.0327f,  +0.1166f,  +0.2205f,  -0.0974f,  +0.2065f,  -0.0569f,
     +0.2789f,  -0.3575f,  +0.5746f,  -0.3131f,  +0.5198f,  -0.3606f,  +0.3773f,  -0.0995f,  +0.0149f,
     +0.0210f,  -0.0391f,  +0.0881f,  -0.4825f,  +0.0312f,  -0.0250f,  +0.3196f,  +0.1413f,  -0.0378f,
     +0.3959f,  +0.2365f,  +0.2408f,  -0.3934f,  +0.1776f,  +0.0078f,  -0.1282f,  +0.1914f,  -0.2762f,
     -0.0709f,  -0.0865f,  +0.1131f,  -0.5457f,  +0.3195f,  -0.3200f,  +0.5115f,  -0.4637f,  +0.5107f,
     +0.0493f,  -0.4509f,  +0.2311f,  -0.5602f,  +0.1374f,  -0.0440f,  +0.1413f,  +0.1707f,  +0.0443f,
     +0.0900f,  +0.1814f,  +0.1146f,  +0.1865f,  +0.1616f,  +0.0420f,  -0.0994f,  -0.1467f,  +0.1147f,
     +0.1595f,  -0.1340f,  +0.0096f,  -0.3146f,  +0.2238f,  +0.0570f,  +0.3475f,  -0.0643f,  -0.0514f,
     -0.2259f,  -0.8256f,  +0.3993f,  -0.7868f,  -0.0882f,  -0.2354f,  -0.0378f,  +0.0443f,  -0.2292f,
     +0.0463f,  +0.1156f,  -0.2458f,  +0.0632f,  -0.0344f,  +0.2630f,  -0.0815f,  -0.0533f,  +0.2962f,
     -0.2031f,  -0.1579f,  -0.1175f,  -0.4924f,  +0.2042f,  -0.3592f,  +0.0934f,  -0.2265f,  +0.2424f,
     +0.2844f,  +0.0488f,  +0.2645f,  +0.2310f,  +0.3396f,  +0.0495f,  +0.3959f,  +0.0900f,  +0.0463f,
     +0.1246f,  +0.0862f,  -0.0717f,  +0.2790f,  -0.0375f,  -0.0134f,  +0.2417f,  +0.0372f,  -0.1613f,
     +0.0941f,  -0.1912f,  -0.1519f,  -0.1354f,  +0.2029f,  +0.1709f,  +0.0011f,  -0.3473f,  -0.0707f,
     -0.0015f,  -0.3752f,  +0.1326f,  -0.2780f,  -0.0272f,  -0.1514f,  +0.2365f,  +0.1814f,  +0.1156f,
     +0.0862f,  -0.1846f,  +0.6703f,  -0.6159f,  +0.5396f,  -0.2852f,  -0.2451f,  +0.0027f,  -0.0818f,
     +0.1764f,  -0.0736f,  +0.0171f,  -0.0110f,  +0.0969f,  +0.0445f,  +0.1146f,  +0.1348f,  +0.1669f,
     +0.1000f,  -0.0806f,  +0.0262f,  -0.1236f,  +0.2855f,  +0.2861f,  +0.2408f,  +0.1146f,  -0.2458f,
     -0.0717f,  +0.6703f,  -0.1030f,  +0.2963f,  +0.0004f,  -0.2737f,  -0.1940f,  +0.1555f,  -0.1671f,
     +0.1405f,  -0.3970f,  +0.2361f,  +0.2444f,  +0.0564f,  +0.0029f,  -0.2287f,  -0.4338f,  +0.0014f,
     +0.0124f,  -0.3297f,  -0.3074f,  -0.2768f,  +0.0913f,  -0.0327f,  -0.3934f,  +0.1865f,  +0.0632f,
     +0.2790f,  -0.6159f,  +0.2963f,  +0.0126f,  -0.2129f,  -0.0294f,  +0.0512f,  -0.3984f,  -0.2167f,
     -0.2306f,  -0.3844f,  +0.2267f,  -0.2814f,  -0.0659f,  +0.1168f,  +0.7594f,  -0.5175f,  -0.1747f,
     +0.3110f,  -0.0856f,  +0.3142f,  -0.1306f,  +0.2655f,  +0.1166f,  +0.1776f,  +0.1616f,  -0.0344f,
     -0.0375f,  +0.5396f,  +0.0004f,  -0.2129f,  -0.0953f,  +0.2557f,  +0.1902f,  +0.0445f,  -0.0532f,
     +0.2052f,  -0.3017f,  +0.5439f,  -0.4016f,  -0.3967f,  -0.2000f,  +0.5347f,  -0.0453f,  -0.1511f,
     -0.1747f,  -0.1134f,  -0.2982f,  -0.4501f,  +0.3477f,  +0.2205f,  +0.0078f,  +0.0420f,  +0.2630f,
     -0.0134f,  -0.2852f,  -0.2737f,  -0.0294f,  +0.2557f,  -0.0564f,  +0.0064f,  +0.0007f,  -0.2549f,
     -0.4762f,  -0.1704f,  +0.0108f,  -0.0569f,  +0.1238f,  +0.3422f,  -0.1994f,  +0.1999f,  -0.0594f,
     +0.2941f,  +0.1534f,  +0.1930f,  -0.2427f,  +0.2957f,  -0.0974f,  -0.1282f,  -0.0994f,  -0.0815f,
     +0.2417f,  -0.2451f,  -0.1940f,  +0.0512f,  +0.1902f,  +0.0064f,  -0.2421f,  +0.1117f,  -0.1908f,
     -0.1570f,  +0.7374f,  +0.1931f,  -0.0350f,  +0.6376f,  -0.0239f,  +0.5975f,  -0.8598f,  +0.1754f,
     -0.1544f,  -0.5094f,  +0.0853f,  -0.2580f,  +0.3049f,  +0.2065f,  +0.1914f,  -0.1467f,  -0.0533f,
     +0.0372f,  +0.0027f,  +0.1555f,  -0.3984f,  +0.0445f,  +0.0007f,  +0.1117f,  -0.0448f,  -0.0034f,
     -0.0482f,  +0.1326f,  +0.2471f,  -0.1378f,  +0.2441f,  -0.0644f,  +0.0376f,  -0.1687f,  -0.0417f,
     +0.1521f,  -0.3488f,  +0.3599f,  -0.1742f,  +0.3653f,  -0.0569f,  -0.2762f,  +0.1147f,  +0.2962f,
     -0.1613f,  -0.0818f,  -0.1671f,  -0.2167f,  -0.0532f,  -0.2549f,  -0.1908f,  -0.0034f,  +0.0392f,
     -0.2664f,  -0.3439f,  -0.6025f,  -0.4297f,  -0.3578f,  +0.0845f,  -0.0209f,  +0.1086f,  +0.1433f,
     +0.0958f,  +0.2890f,  +0.3035f,  +0.1488f,  +0.2627f,  +0.2789f,  -0.0709f,  +0.1595f,  -0.2031f,
     +0.0941f,  +0.1764f,  +0.1405f,  -0.2306f,  +0.2052f,  -0.4762f,  -0.1570f,  -0.0482f,  -0.2664f,
     -0.1427f,  -0.1110f,  -0.0415f,  +0.0929f,  +0.2163f,  +0.2254f,  +0.0918f,  -0.1464f,  +0.4335f,
     -0.3711f,  -0.3545f,  -0.3483f,  -0.0197f,  +0.3200f,  -0.3575f,  -0.0865f,  -0.1340f,  -0.1579f,
     -0.1912f,  -0.0736f,  -0.3970f,  -0.3844f,  -0.3017f,  -0.1704f,  +0.7374f,  +0.1326f,  -0.3439f,
     -0.1110f,  +0.0676f,  -0.0743f,  -0.1968f,  +0.2043f,  -0.3520f,  -0.1335f,  +0.0791f,  +0.2781f,
     -0.0348f,  +0.0562f,  +0.1360f,  +0.0361f,  +0.1984f,  +0.5746f,  +0.1131f,  +0.0096f,  -0.1175f,
     -0.1519f,  +0.0171f,  +0.2361f,  +0.2267f,  +0.5439f,  +0.0108f,  +0.1931f,  +0.2471f,  -0.6025f,
     -0.0415f,  -0.0743f,  +0.2952f,  -0.3411f,  -0.0229f,  +0.1204f,  -0.3099f,  +0.0006f,  -0.0958f,
     +0.0351f,  -0.4373f,  +0.0157f,  -0.2411f,  +0.3146f,  -0.3131f,  -0.5457f,  -0.3146f,  -0.4924f,
     -0.1354f,  -0.0110f,  +0.2444f,  -0.2814f,  -0.4016f,  -0.0569f,  -0.0350f,  -0.1378f,  -0.4297f,
     +0.0929f,  -0.1968f,  -0.3411f,  -0.0385f,  +0.0311f,  -0.0595f,  +0.2813f,  -0.2324f,  -0.5185f,
     +0.0762f,  +0.5218f,  +0.6824f,  +0.2972f,  +0.2784f,  +0.5198f,  +0.3195f,  +0.2238f,  +0.2042f,
     +0.2029f,  +0.0969f,  +0.0564f,  -0.0659f,  -0.3967f,  +0.1238f,  +0.6376f,  +0.2441f,  -0.3578f,
     +0.2163f,  +0.2043f,  -0.0229f,  +0.0311f,  -0.2476f,  -0.3768f,  +0.5640f,  +0.2127f,  +0.3089f,
     +0.0603f,  -0.0941f,  -0.1178f,  -0.5021f,  +0.4394f,  -0.3606f,  -0.3200f,  +0.0570f,  -0.3592f,
     +0.1709f,  +0.0445f,  +0.0029f,  +0.1168f,  -0.2000f,  +0.3422f,  -0.0239f,  -0.0644f,  +0.0845f,
     +0.2254f,  -0.3520f,  +0.1204f,  -0.0595f,  -0.3768f,  -0.1337f,  +0.0072f,  +0.1461f,  -0.1341f,
     -0.2065f,  +0.3508f,  +0.2089f,  +0.1948f,  +0.0133f,  +0.3773f,  +0.5115f,  +0.3475f,  +0.0934f,
     +0.0011f,  +0.1146f,  -0.2287f,  +0.7594f,  +0.5347f,  -0.1994f,  +0.5975f,  +0.0376f,  -0.0209f,
     +0.0918f,  -0.1335f,  -0.3099f,  +0.2813f,  +0.5640f,  +0.0072f,  +0.0180f,  +0.2682f,  +0.3344f,
     -0.4330f,  +0.1297f,  -0.3429f,  -0.4321f,  +0.4970f,  -0.0995f,  -0.4637f,  -0.0643f,  -0.2265f,
     -0.3473f,  +0.1348f,  -0.4338f,  -0.5175f,  -0.0453f,  +0.1999f,  -0.8598f,  -0.1687f,  +0.1086f,
     -0.1464f,  +0.0791f,  +0.0006f,  -0.2324f,  +0.2127f,  +0.1461f,  +0.2682f,  -0.1553f,  +0.0837f,
     +0.0979f,  -0.0206f,  -0.3119f,  -0.1433f,  +0.3521f,  +0.0149f,  +0.5107f,  -0.0514f,  +0.2424f,
     -0.0707f,  +0.1669f,  +0.0014f,  -0.1747f,  -0.1511f,  -0.0594f,  +0.1754f,  -0.0417f,  +0.1433f,
     +0.4335f,  +0.2781f,  -0.0958f,  -0.5185f,  +0.3089f,  -0.1341f,  +0.3344f,  +0.0837f,  -0.1036f
};
constexpr std::array<float, 729> PAT18_LOCAL_RING6 = {
     +0.6438f,  +0.5061f,  +0.3334f,  +0.2390f,  +0.3132f,  +0.0598f,  -0.0778f,  +1.5797f,  +0.0556f,
     -0.0218f,  +0.4794f,  +0.2397f,  +0.2573f,  +0.3497f,  +0.2151f,  -0.0477f,  +0.4882f,  +0.1875f,
     +0.1331f,  +0.4013f,  +0.5473f,  +0.8471f,  -0.3026f,  +0.8575f,  +0.8286f,  -0.2606f,  +0.0975f,
     +0.5061f,  +0.3891f,  +0.0973f,  +0.2684f,  +0.2852f,  +0.1173f,  -0.8050f,  +0.5613f,  +0.3021f,
     +0.4142f,  +0.3407f,  +0.3197f,  +0.3453f,  +0.3558f,  +0.3295f,  -0.3089f,  +0.3913f,  +0.2738f,
     +1.4070f,  +0.4091f,  +0.8310f,  +0.4740f,  +0.4842f,  +0.7078f,  -1.0487f,  +0.1590f,  +0.3711f,
     +0.3334f,  +0.0973f,  -0.1775f,  +0.1438f,  -0.1725f,  +0.8173f,  +0.5649f,  +0.3377f,  +0.2864f,
     +0.9834f,  +0.8246f,  +1.0522f,  +0.0066f,  +0.3038f,  +0.9656f,  +0.9666f,  +1.1713f,  +0.8593f,
     +0.2127f,  +0.2553f,  +0.2563f,  +0.4350f,  +0.2297f,  +0.3625f,  +0.1082f,  +0.2993f,  +0.3558f,
     +0.2390f,  +0.2684f,  +0.1438f,  +0.4096f,  +0.3380f,  +0.5117f,  +0.8042f,  +0.1503f,  +0.2688f,
     +0.3157f,  +0.3529f,  +0.3014f,  +0.3535f,  +0.3558f,  +0.3303f,  +0.1894f,  +0.3761f,  +0.2710f,
     +0.0792f,  +0.2727f,  +0.0521f,  -0.0213f,  +0.3241f,  +0.6402f,  -0.0427f,  +0.2072f,  +0.1243f,
     +0.3132f,  +0.2852f,  -0.1725f,  +0.3380f,  +0.3557f,  +0.3238f,  -0.2729f,  +0.2481f,  +0.0170f,
     +0.3358f,  +0.3558f,  +0.2661f,  +0.3558f,  +0.3558f,  +0.4947f,  +0.2959f,  +0.3142f,  +0.4426f,
     +0.1433f,  +0.3331f,  -0.0644f,  +0.3008f,  +0.3381f,  +0.9291f,  +0.2738f,  +0.3311f,  +0.3558f,
     +0.0598f,  +0.1173f,  +0.8173f,  +0.5117f,  +0.3238f,  +0.3787f,  +0.1943f,  +0.8673f,  +0.3075f,
     +0.6196f,  +0.3074f,  +0.6331f,  +0.2021f,  +0.3360f,  +1.0441f,  +1.2992f,  +0.3743f,  +0.2415f,
     +0.4609f,  +0.2502f,  -0.1150f,  +0.2680f,  +0.2672f,  +0.9269f,  +0.2742f,  +0.2729f,  +0.3558f,
     -0.0778f,  -0.8050f,  +0.5649f,  +0.8042f,  -0.2729f,  +0.1943f,  +0.0385f,  +0.4045f,  +0.2519f,
     +0.1050f,  +0.2683f,  +0.2090f,  +0.4549f,  +0.3226f,  +0.1912f,  +1.5782f,  +0.7179f,  +0.1794f,
     +0.2477f,  +0.3536f,  -0.1675f,  +0.2649f,  -0.0868f,  +1.3263f,  +0.0148f,  -0.3987f,  +0.3403f,
     +1.5797f,  +0.5613f,  +0.3377f,  +0.1503f,  +0.2481f,  +0.8673f,  +0.4045f,  +0.4924f,  +0.1981f,
     +0.3769f,  +0.4602f,  +0.2601f,  +0.3269f,  +0.3558f,  +0.3183f,  +0.8735f,  +0.4964f,  +0.2067f,
     +1.3748f,  +0.5400f,  +0.8106f,  +0.5902f,  +0.6591f,  +0.3993f,  +0.2365f,  +0.7789f,  +0.2257f,
     +0.0556f,  +0.3021f,  +0.2864f,  +0.2688f,  +0.0170f,  +0.3075f,  +0.2519f,  +0.1981f,  +0.3558f,
     +0.0901f,  +0.2003f,  +0.0479f,  +0.3261f,  +0.3558f,  +0.3882f,  +1.1315f,  +0.4701f,  +0.2762f,
     +0.1047f,  +0.2633f,  +0.3558f,  +0.2549f,  +0.3558f,  +0.2298f,  +0.5400f,  +0.3558f,  +0.3558f,
     -0.0218f,  +0.4142f,  +0.9834f,  +0.3157f,  +0.3358f,  +0.6196f,  +0.1050f,  +0.3769f,  +0.0901f,
     +0.3387f,  +0.3540f,  +0.1906f,  +0.3546f,  +0.3558f,  +0.4791f,  +0.2869f,  +0.1300f,  +0.3377f,
     +0.2967f,  +0.2807f,  +0.6547f,  +0.1298f,  +0.3533f,  +0.1183f,  -0.1399f,  +0.2619f,  +0.5010f,
     +0.4794f,  +0.3407f,  +0.8246f,  +0.3529f,  +0.3558f,  +0.3074f,  +0.2683f,  +0.4602f,  +0.2003f,
     +0.3540f,  +0.3554f,  +0.3368f,  +0.3558f,  +0.3558f,  +0.3548f,  +0.2886f,  +0.3069f,  +0.2038f,
     -0.0216f,  +0.3122f,  +0.2563f,  +0.4612f,  +0.3388f,  +0.3135f,  +0.1660f,  +0.1763f,  +0.1998f,
     +0.2397f,  +0.3197f,  +1.0522f,  +0.3014f,  +0.2661f,  +0.6331f,  +0.2090f,  +0.2601f,  +0.0479f,
     +0.1906f,  +0.3368f,  +0.7085f,  +0.3485f,  +0.3558f,  +1.1528f,  -0.0052f,  +0.8686f,  +0.4198f,
     +0.2841f,  +0.3040f,  +0.2857f,  +0.2817f,  +0.3558f,  -0.1908f,  +0.3337f,  +0.5426f,  +0.5119f,
     +0.2573f,  +0.3453f,  +0.0066f,  +0.3535f,  +0.3558f,  +0.2021f,  +0.4549f,  +0.3269f,  +0.3261f,
     +0.3546f,  +0.3558f,  +0.3485f,  +0.3558f,  +0.3558f,  +0.3096f,  +0.3215f,  +0.3404f,  +0.3152f,
     +0.3083f,  +0.3327f,  +0.2299f,  +0.3251f,  +0.3558f,  +0.4668f,  +0.3255f,  +0.3558f,  +0.3558f,
     +0.3497f,  +0.3558f,  +0.3038f,  +0.3558f,  +0.3558f,  +0.3360f,  +0.3226f,  +0.3558f,  +0.3558f,
     +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,
     +0.3115f,  +0.3558f,  +0.3197f,  +0.3424f,  +0.3558f,  +0.5176f,  +0.3558f,  +0.3558f,  +0.3558f,
     +0.2151f,  +0.3295f,  +0.9656f,  +0.3303f,  +0.4947f,  +1.0441f,  +0.1912f,  +0.3183f,  +0.3882f,
     +0.4791f,  +0.3548f,  +1.1528f,  +0.3096f,  +0.3558f,  +0.3300f,  +0.5823f,  +0.3143f,  +0.1876f,
     +0.2670f,  +0.3558f,  +0.0264f,  +0.3286f,  +0.3558f,  +0.6897f,  +0.9798f,  +0.3558f,  +0.3558f,
     -0.0477f,  -0.3089f,  +0.9666f,  +0.1894f,  +0.2959f,  +1.2992f,  +1.5782f,  +0.8735f,  +1.1315f,
     +0.2869f,  +0.2886f,  -0.0052f,  +0.3215f,  +0.3558f,  +0.5823f,  +0.5727f,  +0.8917f,  +0.8905f,
     +0.3995f,  -0.1123f,  +0.8452f,  +0.4798f,  +0.8465f,  +0.1958f,  +0.1176f,  +0.4046f,  -0.0038f,
     +0.4882f,  +0.3913f,  +1.1713f,  +0.3761f,  +0.3142f,  +0.3743f,  +0.7179f,  +0.4964f,  +0.4701f,
     +0.1300f,  +0.3069f,  +0.8686f,  +0.3404f,  +0.3558f,  +0.3143f,  +0.8917f,  +0.7355f,  +0.2746f,
     +0.6370f,  +0.7249f,  +0.5637f,  +0.4612f,  +0.4135f,  +0.2985f,  -0.1987f,  +0.1179f,  +0.2441f,
     +0.1875f,  +0.2738f,  +0.8593f,  +0.2710f,  +0.4426f,  +0.2415f,  +0.1794f,  +0.2067f,  +0.2762f,
     +0.3377f,  +0.2038f,  +0.4198f,  +0.3152f,  +0.3558f,  +0.1876f,  +0.8905f,  +0.2746f,  +0.2894f,
     +0.2888f,  +0.3558f,  +0.5491f,  +0.2908f,  +0.3558f,  +0.0658f,  +0.3558f,  +0.3558f,  +0.3558f,
     +0.1331f,  +1.4070f,  +0.2127f,  +0.0792f,  +0.1433f,  +0.4609f,  +0.2477f,  +1.3748f,  +0.1047f,
     +0.2967f,  -0.0216f,  +0.2841f,  +0.3083f,  +0.3115f,  +0.2670f,  +0.3995f,  +0.6370f,  +0.2888f,
     +0.2713f,  +0.5925f,  +0.0554f,  +1.6276f,  +0.7102f,  +1.1283f,  -0.4419f,  +0.7582f,  +0.3558f,
     +0.4013f,  +0.4091f,  +0.2553f,  +0.2727f,  +0.3331f,  +0.2502f,  +0.3536f,  +0.5400f,  +0.2633f,
     +0.2807f,  +0.3122f,  +0.3040f,  +0.3327f,  +0.3558f,  +0.3558f,  -0.1123f,  +0.7249f,  +0.3558f,
     +0.5925f,  +0.2153f,  +0.1300f,  +0.6483f,  +0.1629f,  +0.4191f,  -0.3584f,  +0.6431f,  +0.3558f,
     +0.5473f,  +0.8310f,  +0.2563f,  +0.0521f,  -0.0644f,  -0.1150f,  -0.1675f,  +0.8106f,  +0.3558f,
     +0.6547f,  +0.2563f,  +0.2857f,  +0.2299f,  +0.3197f,  +0.0264f,  +0.8452f,  +0.5637f,  +0.5491f,
     +0.0554f,  +0.1300f,  +0.3509f,  +0.0553f,  +0.1062f,  +0.3968f,  +0.2912f,  +0.2722f,  +0.3558f,
     +0.8471f,  +0.4740f,  +0.4350f,  -0.0213f,  +0.3008f,  +0.2680f,  +0.2649f,  +0.5902f,  +0.2549f,
     +0.1298f,  +0.4612f,  +0.2817f,  +0.3251f,  +0.3424f,  +0.3286f,  +0.4798f,  +0.4612f,  +0.2908f,
     +1.6276f,  +0.6483f,  +0.0553f,  +0.5403f,  +0.5247f,  -0.0630f,  -0.1662f,  +0.3372f,  +0.7038f,
     -0.3026f,  +0.4842f,  +0.2297f,  +0.3241f,  +0.3381f,  +0.2672f,  -0.0868f,  +0.6591f,  +0.3558f,
     +0.3533f,  +0.3388f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.8465f,  +0.4135f,  +0.3558f,
     +0.7102f,  +0.1629f,  +0.1062f,  +0.5247f,  +0.4723f,  +0.3583f,  +0.1708f,  +0.4094f,  +0.3558f,
     +0.8575f,  +0.7078f,  +0.3625f,  +0.6402f,  +0.9291f,  +0.9269f,  +1.3263f,  +0.3993f,  +0.2298f,
     +0.1183f,  +0.3135f,  -0.1908f,  +0.4668f,  +0.5176f,  +0.6897f,  +0.1958f,  +0.2985f,  +0.0658f,
     +1.1283f,  +0.4191f,  +0.3968f,  -0.0630f,  +0.3583f,  +0.1302f,  +0.2587f,  +0.0751f,  +0.3558f,
     +0.8286f,  -1.0487f,  +0.1082f,  -0.0427f,  +0.2738f,  +0.2742f,  +0.0148f,  +0.2365f,  +0.5400f,
     -0.1399f,  +0.1660f,  +0.3337f,  +0.3255f,  +0.3558f,  +0.9798f,  +0.1176f,  -0.1987f,  +0.3558f,
     -0.4419f,  -0.3584f,  +0.2912f,  -0.1662f,  +0.1708f,  +0.2587f,  +0.5272f,  -0.1258f,  +0.3558f,
     -0.2606f,  +0.1590f,  +0.2993f,  +0.2072f,  +0.3311f,  +0.2729f,  -0.3987f,  +0.7789f,  +0.3558f,
     +0.2619f,  +0.1763f,  +0.5426f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.4046f,  +0.1179f,  +0.3558f,
     +0.7582f,  +0.6431f,  +0.2722f,  +0.3372f,  +0.4094f,  +0.0751f,  -0.1258f,  +0.4453f,  +0.3558f,
     +0.0975f,  +0.3711f,  +0.3558f,  +0.1243f,  +0.3558f,  +0.3558f,  +0.3403f,  +0.2257f,  +0.3558f,
     +0.5010f,  +0.1998f,  +0.5119f,  +0.3558f,  +0.3558f,  +0.3558f,  -0.0038f,  +0.2441f,  +0.3558f,
     +0.3558f,  +0.3558f,  +0.3558f,  +0.7038f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f,  +0.3558f
};
constexpr std::array<float, 729> PAT18_LOCAL_BRIDGE6 = {
     +0.4972f,  -0.0174f,  +0.2069f,  +0.4193f,  +0.2954f,  +0.3552f,  +0.4556f,  -0.0547f,  +0.1510f,
     +0.9654f,  +0.1587f,  +0.3763f,  +0.0168f,  +0.2570f,  +0.5331f,  +0.5249f,  +0.0711f,  +0.2497f,
     +0.6238f,  +0.1858f,  -0.0407f,  +0.4804f,  +0.2732f,  +0.2011f,  +0.3883f,  +0.6072f,  +0.3805f,
     -0.0174f,  +0.1590f,  +0.0554f,  +0.1062f,  +0.3571f,  +0.2819f,  +0.2650f,  +0.4254f,  +0.3435f,
     +0.5089f,  +0.2009f,  +0.4289f,  -0.1302f,  +0.1594f,  +0.3021f,  +0.3607f,  +0.2812f,  +0.3550f,
     +0.6367f,  +0.3873f,  -0.2722f,  +0.6042f,  -0.0835f,  -0.1161f,  +0.0897f,  +0.3912f,  +0.1292f,
     +0.2069f,  +0.0554f,  +0.4861f,  +0.0586f,  +0.1963f,  +0.7064f,  +0.7582f,  +0.6840f,  +0.7084f,
     +0.9576f,  +0.8720f,  +1.1839f,  +0.7287f,  +0.3172f,  +0.6838f,  +1.1251f,  +0.2915f,  +0.2590f,
     +0.7172f,  +0.3865f,  +0.5370f,  -0.0374f,  +0.2944f,  +0.0585f,  +0.4508f,  +0.1696f,  +0.0286f,
     +0.4193f,  +0.1062f,  +0.0586f,  +0.3590f,  +0.0304f,  +0.0742f,  +0.6894f,  +0.7091f,  +0.2912f,
     -0.0046f,  +0.1231f,  +0.7389f,  +0.3616f,  +0.3162f,  +0.6467f,  +0.1886f,  +0.4078f,  +0.3975f,
     +0.2196f,  -0.2342f,  +0.5152f,  +0.2578f,  +0.5547f,  +0.4932f,  -0.1474f,  +0.2432f,  +0.6028f,
     +0.2954f,  +0.3571f,  +0.1963f,  +0.0304f,  +0.2135f,  +0.3589f,  +0.4935f,  +0.1188f,  +0.3156f,
     +0.5532f,  +0.0267f,  +0.2616f,  +0.1380f,  +0.2231f,  +0.3097f,  +0.5800f,  +0.4464f,  +0.1558f,
     +0.8864f,  +0.3953f,  +0.2368f,  +0.0878f,  +0.2745f,  +0.3988f,  +0.4037f,  +0.2577f,  +0.2427f,
     +0.3552f,  +0.2819f,  +0.7064f,  +0.0742f,  +0.3589f,  +0.2578f,  +0.7824f,  +0.3069f,  +0.3883f,
     +1.0869f,  +0.0845f,  +0.7568f,  +0.3801f,  +0.3775f,  +0.5645f,  +0.5517f,  +0.3190f,  +0.7015f,
     -0.3146f,  +0.2447f,  +0.5976f,  -0.0110f,  +0.4119f,  +0.6585f,  +0.9136f,  +0.4640f,  +0.0169f,
     +0.4556f,  +0.2650f,  +0.7582f,  +0.6894f,  +0.4935f,  +0.7824f,  +0.5545f,  +0.4298f,  +0.1567f,
     +0.5226f,  +0.3708f,  +0.6047f,  +0.4675f,  +0.2402f,  +0.1437f,  +0.6609f,  +0.6523f,  +0.1516f,
     +0.5204f,  -0.1927f,  +0.2102f,  +0.7782f,  +0.2750f,  +0.0031f,  +0.1044f,  +0.4375f,  +0.1845f,
     -0.0547f,  +0.4254f,  +0.6840f,  +0.7091f,  +0.1188f,  +0.3069f,  +0.4298f,  +0.2516f,  +0.5668f,
     +0.4012f,  +0.2642f,  +0.6130f,  +0.2734f,  +0.4560f,  +0.2755f,  +0.3261f,  +0.5651f,  +0.4804f,
     +0.4594f,  +0.1954f,  +0.4457f,  +0.6456f,  +0.2354f,  +0.3368f,  +0.1905f,  +0.4320f,  +0.3418f,
     +0.1510f,  +0.3435f,  +0.7084f,  +0.2912f,  +0.3156f,  +0.3883f,  +0.1567f,  +0.5668f,  +0.3307f,
     -0.1603f,  +0.4845f,  +0.5597f,  +0.1908f,  +0.0642f,  +0.2259f,  +0.5334f,  +0.7844f,  +0.4168f,
     +0.6966f,  +0.3460f,  +0.3550f,  +0.6150f,  +0.2397f,  +0.1605f,  +0.7963f,  +0.1655f,  +0.3121f,
     +0.9654f,  +0.5089f,  +0.9576f,  -0.0046f,  +0.5532f,  +1.0869f,  +0.5226f,  +0.4012f,  -0.1603f,
     +0.1193f,  +0.0706f,  +0.3556f,  +0.2703f,  +0.4059f,  +0.3291f,  +0.5429f,  +0.3642f,  +0.7387f,
     +0.8103f,  +0.2161f,  -0.1433f,  +0.1422f,  +0.3219f,  +0.8442f,  +0.2691f,  +0.2083f,  +0.0537f,
     +0.1587f,  +0.2009f,  +0.8720f,  +0.1231f,  +0.0267f,  +0.0845f,  +0.3708f,  +0.2642f,  +0.4845f,
     +0.0706f,  +0.3153f,  +0.1922f,  +0.2648f,  +0.3284f,  +0.5113f,  +0.1594f,  +0.2618f,  +0.6862f,
     +0.6536f,  +0.6160f,  +0.2459f,  +0.3602f,  +0.3217f,  +0.4416f,  +0.5139f,  +0.3492f,  +0.5174f,
     +0.3763f,  +0.4289f,  +1.1839f,  +0.7389f,  +0.2616f,  +0.7568f,  +0.6047f,  +0.6130f,  +0.5597f,
     +0.3556f,  +0.1922f,  +0.5685f,  +0.4207f,  +0.5610f,  +0.4964f,  +0.7818f,  +0.6387f,  +0.1591f,
     +0.5745f,  +0.2241f,  +0.2144f,  +0.2175f,  +0.2101f,  +0.4973f,  +0.5829f,  +0.2186f,  -0.3001f,
     +0.0168f,  -0.1302f,  +0.7287f,  +0.3616f,  +0.1380f,  +0.3801f,  +0.4675f,  +0.2734f,  +0.1908f,
     +0.2703f,  +0.2648f,  +0.4207f,  +0.4350f,  +0.2928f,  +0.1190f,  +0.2433f,  +0.3409f,  +0.3237f,
     +0.7296f,  +0.2538f,  -0.0900f,  +0.4016f,  -0.0122f,  +1.0191f,  +0.2673f,  +0.4541f,  +0.2495f,
     +0.2570f,  +0.1594f,  +0.3172f,  +0.3162f,  +0.2231f,  +0.3775f,  +0.2402f,  +0.4560f,  +0.0642f,
     +0.4059f,  +0.3284f,  +0.5610f,  +0.2928f,  +0.3557f,  +0.2133f,  +0.3030f,  +0.4737f,  +0.3020f,
     +0.4856f,  -0.1187f,  +0.1105f,  +0.5948f,  +0.3674f,  +1.1703f,  +0.3893f,  +0.1619f,  +0.2202f,
     +0.5331f,  +0.3021f,  +0.6838f,  +0.6467f,  +0.3097f,  +0.5645f,  +0.1437f,  +0.2755f,  +0.2259f,
     +0.3291f,  +0.5113f,  +0.4964f,  +0.1190f,  +0.2133f,  +0.3079f,  +0.2806f,  +0.5799f,  +0.2742f,
     +0.6539f,  +0.3367f,  +0.1884f,  +0.3777f,  +0.3461f,  +0.2097f,  +0.1995f,  +0.2298f,  +0.1334f,
     +0.5249f,  +0.3607f,  +1.1251f,  +0.1886f,  +0.5800f,  +0.5517f,  +0.6609f,  +0.3261f,  +0.5334f,
     +0.5429f,  +0.1594f,  +0.7818f,  +0.2433f,  +0.3030f,  +0.2806f,  +0.3235f,  +0.5667f,  +0.8780f,
     +0.5452f,  +0.4320f,  +0.0936f,  +0.1926f,  +0.3259f,  +0.0760f,  +0.7558f,  +0.0524f,  +0.5133f,
     +0.0711f,  +0.2812f,  +0.2915f,  +0.4078f,  +0.4464f,  +0.3190f,  +0.6523f,  +0.5651f,  +0.7844f,
     +0.3642f,  +0.2618f,  +0.6387f,  +0.3409f,  +0.4737f,  +0.5799f,  +0.5667f,  +0.5352f,  +0.5072f,
     +0.4371f,  +0.0985f,  +0.5328f,  +0.2235f,  +0.4699f,  +0.1000f,  +0.7205f,  +0.6184f,  +0.2826f,
     +0.2497f,  +0.3550f,  +0.2590f,  +0.3975f,  +0.1558f,  +0.7015f,  +0.1516f,  +0.4804f,  +0.4168f,
     +0.7387f,  +0.6862f,  +0.1591f,  +0.3237f,  +0.3020f,  +0.2742f,  +0.8780f,  +0.5072f,  +0.3224f,
     +0.6269f,  +0.4839f,  -0.1587f,  +0.5459f,  +0.3408f,  +0.2275f,  +0.5376f,  +0.5607f,  +0.3624f,
     +0.6238f,  +0.6367f,  +0.7172f,  +0.2196f,  +0.8864f,  -0.3146f,  +0.5204f,  +0.4594f,  +0.6966f,
     +0.8103f,  +0.6536f,  +0.5745f,  +0.7296f,  +0.4856f,  +0.6539f,  +0.5452f,  +0.4371f,  +0.6269f,
     +0.0399f,  +0.1933f,  +0.3839f,  -0.1630f,  +0.7004f,  +0.5851f,  +0.1078f,  +0.7641f,  +0.7453f,
     +0.1858f,  +0.3873f,  +0.3865f,  -0.2342f,  +0.3953f,  +0.2447f,  -0.1927f,  +0.1954f,  +0.3460f,
     +0.2161f,  +0.6160f,  +0.2241f,  +0.2538f,  -0.1187f,  +0.3367f,  +0.4320f,  +0.0985f,  +0.4839f,
     +0.1933f,  +0.1865f,  -0.0149f,  +0.4534f,  +0.2685f,  +0.5195f,  +0.1770f,  +0.3365f,  +0.2365f,
     -0.0407f,  -0.2722f,  +0.5370f,  +0.5152f,  +0.2368f,  +0.5976f,  +0.2102f,  +0.4457f,  +0.3550f,
     -0.1433f,  +0.2459f,  +0.2144f,  -0.0900f,  +0.1105f,  +0.1884f,  +0.0936f,  +0.5328f,  -0.1587f,
     +0.3839f,  -0.0149f,  +0.1225f,  +0.1314f,  +0.4097f,  +0.1558f,  +0.2859f,  -0.3681f,  +0.2121f,
     +0.4804f,  +0.6042f,  -0.0374f,  +0.2578f,  +0.0878f,  -0.0110f,  +0.7782f,  +0.6456f,  +0.6150f,
     +0.1422f,  +0.3602f,  +0.2175f,  +0.4016f,  +0.5948f,  +0.3777f,  +0.1926f,  +0.2235f,  +0.5459f,
     -0.1630f,  +0.4534f,  +0.1314f,  +0.9128f,  +0.3063f,  +0.1194f,  +0.1670f,  +0.6613f,  +0.6534f,
     +0.2732f,  -0.0835f,  +0.2944f,  +0.5547f,  +0.2745f,  +0.4119f,  +0.2750f,  +0.2354f,  +0.2397f,
     +0.3219f,  +0.3217f,  +0.2101f,  -0.0122f,  +0.3674f,  +0.3461f,  +0.3259f,  +0.4699f,  +0.3408f,
     +0.7004f,  +0.2685f,  +0.4097f,  +0.3063f,  +0.3025f,  +0.2592f,  +0.4437f,  +0.1437f,  +0.3993f,
     +0.2011f,  -0.1161f,  +0.0585f,  +0.4932f,  +0.3988f,  +0.6585f,  +0.0031f,  +0.3368f,  +0.1605f,
     +0.8442f,  +0.4416f,  +0.4973f,  +1.0191f,  +1.1703f,  +0.2097f,  +0.0760f,  +0.1000f,  +0.2275f,
     +0.5851f,  +0.5195f,  +0.1558f,  +0.1194f,  +0.2592f,  +0.3479f,  +0.8150f,  +0.2320f,  +0.2132f,
     +0.3883f,  +0.0897f,  +0.4508f,  -0.1474f,  +0.4037f,  +0.9136f,  +0.1044f,  +0.1905f,  +0.7963f,
     +0.2691f,  +0.5139f,  +0.5829f,  +0.2673f,  +0.3893f,  +0.1995f,  +0.7558f,  +0.7205f,  +0.5376f,
     +0.1078f,  +0.1770f,  +0.2859f,  +0.1670f,  +0.4437f,  +0.8150f,  +0.2909f,  +0.5137f,  +0.2675f,
     +0.6072f,  +0.3912f,  +0.1696f,  +0.2432f,  +0.2577f,  +0.4640f,  +0.4375f,  +0.4320f,  +0.1655f,
     +0.2083f,  +0.3492f,  +0.2186f,  +0.4541f,  +0.1619f,  +0.2298f,  +0.0524f,  +0.6184f,  +0.5607f,
     +0.7641f,  +0.3365f,  -0.3681f,  +0.6613f,  +0.1437f,  +0.2320f,  +0.5137f,  +0.2849f,  +0.2485f,
     +0.3805f,  +0.1292f,  +0.0286f,  +0.6028f,  +0.2427f,  +0.0169f,  +0.1845f,  +0.3418f,  +0.3121f,
     +0.0537f,  +0.5174f,  -0.3001f,  +0.2495f,  +0.2202f,  +0.1334f,  +0.5133f,  +0.2826f,  +0.3624f,
     +0.7453f,  +0.2365f,  +0.2121f,  +0.6534f,  +0.3993f,  +0.2132f,  +0.2675f,  +0.2485f,  +0.4705f
};
constexpr std::array<float, 243> PAT18_WEDGE0 = {
     +0.2323f,  -0.4742f,  +0.2140f,  +0.0789f,  -0.4627f,  +1.2978f,  -0.0143f,  +0.0263f,  -0.4801f,
     +0.3809f,  -0.5966f,  +0.6184f,  -0.3396f,  -0.4836f,  +0.2125f,  +0.2893f,  +0.3724f,  -0.0571f,
     -0.3757f,  +1.0149f,  -0.9416f,  -0.6291f,  +0.0008f,  +0.5738f,  -0.3418f,  +1.1186f,  -0.3676f,
     -0.2411f,  -0.5380f,  +0.2052f,  +0.0284f,  -0.0751f,  -0.2746f,  +0.2210f,  +0.5513f,  -0.7083f,
     -0.6266f,  -0.3217f,  -0.6153f,  -1.2461f,  +0.6998f,  -0.0321f,  +0.9355f,  +0.4082f,  -0.1731f,
     +0.3844f,  -0.5159f,  -0.4487f,  -0.7458f,  +0.0076f,  -0.3330f,  -0.1797f,  +0.4550f,  -0.5170f,
     +0.3672f,  -0.2569f,  +0.0843f,  +0.3978f,  -0.0444f,  +0.5780f,  -0.2864f,  -0.2479f,  +0.0420f,
     -0.1785f,  +0.1845f,  +0.0792f,  +0.6810f,  -0.1596f,  +0.6931f,  -1.6299f,  -0.2759f,  -0.4585f,
     -0.2292f,  -0.1509f,  +0.2833f,  -0.1908f,  -0.1463f,  +0.7492f,  -0.1399f,  +0.1230f,  -0.0229f,
     -0.6778f,  -0.0319f,  -0.2652f,  -0.5404f,  -0.4842f,  -0.1624f,  +0.0257f,  +0.4036f,  +0.1859f,
     -0.3907f,  -0.7518f,  -0.2603f,  -0.6831f,  -0.2421f,  -0.5038f,  +0.2545f,  -0.0362f,  +0.2289f,
     +1.0715f,  +0.9093f,  +0.0289f,  +0.1394f,  -0.1840f,  -0.8412f,  -0.2333f,  +0.2839f,  -0.2303f,
     -0.3983f,  -0.3828f,  -0.2978f,  -0.1312f,  +0.0000f,  -0.0648f,  -0.3459f,  +0.0336f,  +0.0094f,
     -0.5346f,  -0.1668f,  -0.2915f,  +0.1068f,  +0.1927f,  +0.1438f,  -0.4138f,  +0.1325f,  +0.1755f,
     -0.2109f,  -0.3584f,  +0.1266f,  -0.0550f,  +0.1923f,  -0.0719f,  +0.4631f,  +0.2603f,  +0.2625f,
     +0.3339f,  +0.3723f,  -0.2062f,  +0.8231f,  +0.5513f,  +0.1474f,  -0.2252f,  +0.1117f,  +0.1074f,
     +0.4767f,  +0.1980f,  -0.3077f,  +0.2538f,  +0.5622f,  +0.2047f,  +0.4125f,  -0.2408f,  +0.0764f,
     +0.4551f,  +0.1080f,  +0.5403f,  +0.5966f,  +0.0317f,  +0.2001f,  -0.3595f,  +0.1594f,  +0.0128f,
     +0.4949f,  -0.5633f,  +0.8117f,  -0.3599f,  +0.1642f,  +0.5712f,  +0.4374f,  -0.0244f,  -0.5488f,
     +0.3619f,  +0.0612f,  +0.5353f,  -0.3918f,  -0.3012f,  +0.3966f,  +0.5042f,  -0.2216f,  -0.4065f,
     -0.5151f,  -0.0561f,  -0.3446f,  -0.4608f,  +0.0194f,  +0.1725f,  +0.0352f,  -0.1641f,  -0.7249f,
     +0.5279f,  -0.1622f,  +0.5604f,  -0.1891f,  +0.0219f,  +0.0866f,  +0.5510f,  +0.4627f,  +0.2004f,
     +0.3921f,  -0.3980f,  +0.1743f,  +0.0477f,  +0.0310f,  +0.2058f,  +0.6376f,  +0.2180f,  +0.5016f,
     +0.4525f,  -0.1812f,  +0.3192f,  -0.2458f,  -0.0348f,  +0.3463f,  +0.4093f,  +0.9472f,  -0.0799f,
     -0.0768f,  -0.2335f,  -0.5100f,  -0.9289f,  -0.0464f,  +0.1349f,  -0.3030f,  -0.0492f,  +0.0000f,
     +0.5691f,  +0.2981f,  -0.2744f,  -0.0664f,  -0.4319f,  +0.6561f,  -0.1737f,  -0.1740f,  +0.0000f,
     -0.8513f,  -0.3167f,  -0.4935f,  -0.4899f,  +0.1759f,  +0.4139f,  -0.1675f,  -0.0933f,  +0.3479f
};
constexpr std::array<float, 243> PAT18_WEDGE1 = {
     +0.2260f,  -0.7607f,  -0.4669f,  -0.3454f,  -0.4561f,  +0.3679f,  +0.5166f,  +1.0796f,  -0.7111f,
     +0.2178f,  -0.1195f,  +0.3194f,  -0.6019f,  -0.2552f,  +0.1525f,  -0.3082f,  +0.1597f,  -0.2107f,
     +0.3242f,  +0.6498f,  +0.1921f,  +0.1897f,  -0.1433f,  +0.6033f,  +0.0126f,  -0.0068f,  -0.1350f,
     -0.0277f,  -0.6548f,  -0.1968f,  -0.2086f,  +0.1674f,  -0.4043f,  -0.0952f,  +0.5820f,  -0.6984f,
     -0.4866f,  -0.3282f,  -0.6429f,  -0.1037f,  -0.0107f,  -0.0112f,  +0.3739f,  +0.6415f,  +0.0236f,
     -0.1139f,  -0.4466f,  -0.2890f,  -0.8046f,  -0.1864f,  -0.4112f,  +0.5835f,  +0.8998f,  -0.5938f,
     +0.1893f,  +0.3947f,  +0.5834f,  -0.2103f,  -0.4449f,  +0.6685f,  -0.3413f,  +0.1631f,  -0.0302f,
     +0.1078f,  +0.0373f,  +0.1676f,  +0.1607f,  -0.3777f,  +0.6952f,  -1.1541f,  -0.4639f,  +0.0752f,
     +0.0637f,  -0.5560f,  -0.0310f,  +0.5394f,  -0.0422f,  +0.7699f,  -0.3108f,  +0.1344f,  -0.4728f,
     -0.6427f,  -0.6393f,  -0.5239f,  -0.4677f,  -0.3269f,  -0.3218f,  -0.3082f,  +0.1166f,  -0.1648f,
     -0.2053f,  -0.4380f,  +0.9801f,  -0.4159f,  -0.1487f,  -0.4373f,  -0.1462f,  +0.2184f,  +0.1377f,
     +0.5105f,  +1.2841f,  -0.5802f,  -0.3385f,  -0.1847f,  -0.3836f,  -0.0609f,  +0.3929f,  -0.4531f,
     -0.3075f,  -0.5850f,  -0.2070f,  -0.0663f,  +0.0000f,  +0.0109f,  -0.1890f,  +0.4481f,  +0.2345f,
     -0.3974f,  -0.8515f,  -0.3721f,  +0.5490f,  +0.1389f,  +0.2619f,  -0.2906f,  +0.1276f,  -0.1608f,
     -0.1439f,  -0.0214f,  +0.4559f,  -0.0422f,  +0.0000f,  +0.1832f,  -0.3817f,  +0.2041f,  +0.0139f,
     +0.1702f,  +0.6173f,  -0.3173f,  +0.2760f,  +0.0947f,  +0.0385f,  -0.0294f,  +0.0584f,  -0.0432f,
     +0.7395f,  +0.1638f,  +0.3413f,  +0.9330f,  +0.2467f,  +0.6702f,  -0.2936f,  -0.2277f,  -0.4491f,
     +0.5425f,  +0.0277f,  -0.0070f,  +0.7030f,  +0.2461f,  +0.2605f,  -0.0404f,  +0.1838f,  +0.5122f,
     +0.1682f,  -0.0628f,  +1.0252f,  +0.2408f,  -0.0266f,  +0.8005f,  +0.0374f,  -0.0327f,  -0.4848f,
     +0.7783f,  +0.1111f,  +0.5663f,  -0.4314f,  -0.0605f,  +0.0569f,  +0.3038f,  +0.1190f,  -0.1291f,
     -0.7666f,  -0.0619f,  -0.8917f,  -0.4562f,  -0.1502f,  +0.2294f,  +0.0979f,  +0.4132f,  -1.1294f,
     +1.0968f,  -0.6462f,  +0.4816f,  -0.0725f,  +0.0088f,  +0.7769f,  +0.6211f,  +0.3387f,  +0.1908f,
     -0.1588f,  -0.2272f,  +0.4725f,  +0.0468f,  +0.0244f,  +0.0092f,  +0.5406f,  +0.3671f,  +0.3808f,
     +0.0051f,  -0.1649f,  +0.2174f,  -0.5883f,  +0.1638f,  +0.1235f,  +0.7682f,  +0.1133f,  +0.4569f,
     -0.3261f,  -0.1855f,  -0.4271f,  -0.8906f,  -0.0246f,  +0.2692f,  -0.0873f,  -0.0702f,  +0.0000f,
     -0.3332f,  +0.1008f,  -0.4576f,  -0.4395f,  -0.0098f,  +0.5820f,  -0.3943f,  -0.1497f,  +0.5720f,
     -0.3634f,  -0.3329f,  -0.5479f,  -0.1421f,  +0.1330f,  -0.1644f,  +0.0582f,  -0.0076f,  +0.1842f
};
constexpr std::array<float, 243> PAT18_WEDGE2 = {
     +0.5417f,  -0.3425f,  +0.1040f,  +0.0922f,  -0.3181f,  +0.4147f,  +0.0794f,  +0.2452f,  -0.1676f,
     -0.5394f,  -0.5649f,  +0.6515f,  -0.5898f,  -0.1886f,  +0.1245f,  +0.3808f,  +0.8470f,  -0.2480f,
     +0.8313f,  +0.7502f,  -0.8214f,  +0.2820f,  -0.1290f,  +0.2749f,  -0.2168f,  +0.3417f,  -0.6413f,
     -0.2229f,  -0.8897f,  -0.2548f,  -0.1673f,  -0.1585f,  +0.0712f,  +0.4183f,  +0.5545f,  -0.4437f,
     -0.3230f,  -0.4550f,  +0.0646f,  -0.0239f,  +0.0142f,  +0.0811f,  -0.4072f,  +0.4319f,  -0.0437f,
     -0.0155f,  -0.5124f,  -0.0176f,  -1.2874f,  -0.3217f,  +0.0401f,  +0.7053f,  +0.4873f,  -0.6349f,
     +0.3055f,  -0.2171f,  +0.2036f,  +0.4150f,  +0.3887f,  +0.9711f,  -0.6170f,  -0.3221f,  +0.0711f,
     +0.0877f,  -0.1565f,  +0.0496f,  +0.0364f,  -0.6292f,  -0.0331f,  -0.9099f,  -0.1754f,  -0.3130f,
     -0.2248f,  +0.1745f,  -0.0777f,  +0.5022f,  -0.0753f,  +0.8839f,  -0.8928f,  +0.1325f,  -0.2538f,
     -0.5971f,  -0.1241f,  -0.1458f,  -1.1138f,  -0.6282f,  -0.1921f,  -0.0197f,  +0.2726f,  -0.3325f,
     -0.8713f,  -0.2971f,  +0.2477f,  -0.2997f,  -0.0692f,  -0.3685f,  -0.7951f,  +0.6575f,  -0.2624f,
     +0.9170f,  +0.9803f,  -0.6436f,  -0.4893f,  -0.3200f,  -0.4451f,  +0.4270f,  +0.0012f,  -0.0290f,
     -0.4949f,  -0.4336f,  -0.2240f,  -0.1909f,  +0.0000f,  -0.0334f,  +0.0340f,  +0.5411f,  +0.5966f,
     -0.2611f,  -0.2843f,  -0.0620f,  -0.0027f,  +0.0000f,  -0.0205f,  -0.9414f,  +0.1827f,  -0.1116f,
     +0.4137f,  -0.0721f,  +0.1279f,  -0.1434f,  +0.5764f,  +0.1208f,  +0.1133f,  +0.3128f,  -0.1887f,
     +0.8131f,  +0.1700f,  +0.1705f,  +0.5383f,  +0.2052f,  +0.0867f,  -0.4101f,  -0.3502f,  -0.0599f,
     +1.1557f,  +0.0482f,  +0.2061f,  +0.5000f,  +0.1721f,  +0.9135f,  -0.0574f,  +0.3856f,  -0.4752f,
     -0.4906f,  +0.3094f,  -0.4515f,  +0.4645f,  +0.5683f,  +0.2735f,  +0.7138f,  +0.0274f,  +0.0736f,
     -0.1923f,  -0.7339f,  +0.9935f,  +0.0975f,  -0.0736f,  +0.2910f,  +0.4116f,  +0.1664f,  -0.2232f,
     +0.1897f,  +1.0949f,  +0.6306f,  -0.3692f,  -0.1859f,  +0.5771f,  -0.0277f,  +0.0485f,  -0.4767f,
     -0.2074f,  -0.5142f,  -0.4707f,  -0.3278f,  -0.0582f,  +0.3162f,  -0.0564f,  -0.0221f,  -0.5159f,
     +0.2967f,  -0.1604f,  +0.4178f,  -0.2090f,  +0.2778f,  +0.2686f,  +0.4406f,  -0.3987f,  +0.4169f,
     -0.0748f,  -0.2695f,  +0.3163f,  -0.0809f,  +0.1305f,  -0.0348f,  +0.5811f,  +1.2333f,  +0.4015f,
     +0.3137f,  -0.4249f,  +0.5146f,  -0.4089f,  -0.2062f,  +0.0841f,  +1.0264f,  +0.0260f,  +0.0625f,
     -0.3271f,  -0.0642f,  -0.2227f,  -0.3912f,  -0.3123f,  -0.1473f,  +0.1385f,  +0.0234f,  +0.0000f,
     -0.3050f,  -0.0734f,  -0.3241f,  -0.0402f,  -0.0206f,  +0.5314f,  -0.2420f,  -0.1622f,  +0.3444f,
     -0.2286f,  -0.3807f,  -0.6673f,  -0.3402f,  -0.0271f,  +0.3680f,  +0.3879f,  -0.1417f,  +0.0000f
};
constexpr std::array<float, 81> PAT18_SPOKE0 = {
     -0.3585f,  -0.5115f,  -0.2330f,  -0.2334f,  -0.8743f,  +0.4977f,  -0.2420f,  +0.3801f,  -1.3942f,
     -0.5263f,  -0.3903f,  +0.8812f,  -0.7003f,  -0.5330f,  +0.2033f,  +0.0728f,  +0.1001f,  +0.9115f,
     -0.0630f,  +0.3550f,  -1.1779f,  +0.8942f,  +0.4873f,  +0.3437f,  -0.3380f,  +0.2829f,  -0.8185f,
     -0.0950f,  -0.0700f,  -0.0231f,  +0.5640f,  +0.1118f,  +0.2011f,  -0.0535f,  +0.6737f,  -0.2373f,
     +0.0388f,  +0.0714f,  +0.7765f,  +0.3052f,  -0.0436f,  +0.1714f,  -0.0143f,  +0.2274f,  +0.5941f,
     -0.6600f,  -0.4722f,  -0.1130f,  +0.0105f,  -0.2245f,  +0.1281f,  -0.0434f,  -0.2333f,  -0.8067f,
     +0.5165f,  +0.0422f,  +0.1636f,  +0.3653f,  -0.3084f,  +0.2110f,  +0.3491f,  +0.2792f,  +0.1348f,
     -0.7806f,  -0.9315f,  +0.0586f,  -1.1095f,  -0.5659f,  -0.3007f,  +0.5402f,  +0.2752f,  -0.3872f,
     +0.6846f,  +0.9186f,  +0.4291f,  +0.5649f,  +0.6828f,  +0.1231f,  -0.0710f,  +0.1213f,  +0.1951f
};
constexpr std::array<float, 81> PAT18_SPOKE1 = {
     -0.0908f,  +0.2657f,  -0.1413f,  -0.0038f,  -0.8092f,  +0.4862f,  +0.1100f,  +0.3582f,  -1.2682f,
     -0.0208f,  -1.7485f,  +0.1456f,  +0.1521f,  -0.3212f,  -0.1846f,  +1.2705f,  -0.4346f,  +0.4769f,
     -0.3616f,  +0.7064f,  -0.3854f,  +0.0944f,  +0.0712f,  +0.3961f,  -1.2959f,  +0.4620f,  -0.5676f,
     +0.1559f,  +0.4815f,  +0.0505f,  +0.1657f,  +0.0607f,  +0.5720f,  +0.1163f,  -0.0256f,  +0.0995f,
     -0.1318f,  -0.0676f,  +0.1377f,  -0.1962f,  -0.2207f,  +0.1194f,  +0.3802f,  -0.2293f,  +0.3971f,
     -0.0351f,  +0.0021f,  -0.4108f,  -0.5136f,  -0.0266f,  +0.1632f,  -0.2907f,  +0.2086f,  -0.4806f,
     +0.1307f,  +0.1336f,  +0.1628f,  +0.0255f,  -0.2784f,  +0.1638f,  +0.2460f,  +0.5310f,  +0.2606f,
     -0.4008f,  -0.0913f,  -0.1399f,  -0.4320f,  -0.4395f,  +0.0005f,  +0.0080f,  +0.4971f,  -0.1386f,
     +0.4083f,  +0.5661f,  +0.2960f,  +0.2758f,  +0.4901f,  +0.0394f,  +0.3748f,  -0.4346f,  -0.0992f
};
constexpr std::array<float, 81> PAT18_SPOKE2 = {
     -0.0678f,  +0.1351f,  -0.2065f,  +0.0357f,  -0.5797f,  +0.5276f,  -0.1696f,  +0.3167f,  -1.2265f,
     -0.1884f,  -0.0145f,  +0.3289f,  -1.2424f,  +0.0432f,  +0.1789f,  +0.2864f,  +0.2125f,  +0.6131f,
     -0.5714f,  -0.0314f,  -0.4958f,  -0.0509f,  -0.1137f,  -0.1837f,  -0.1950f,  +0.2448f,  -0.3786f,
     +0.4180f,  +0.2697f,  -0.0236f,  +0.1681f,  -0.3905f,  +0.4523f,  -0.3377f,  +0.0579f,  -0.5947f,
     +0.3112f,  +0.2624f,  +0.7851f,  +0.3891f,  -0.5575f,  +0.3328f,  +0.8999f,  +0.2299f,  +0.3504f,
     -0.3168f,  +0.1955f,  -0.7842f,  +0.0714f,  -0.1243f,  -0.1351f,  -1.0050f,  -0.0272f,  -0.3825f,
     -0.0867f,  -0.1696f,  +0.6101f,  -0.3667f,  -0.2019f,  -0.2536f,  +0.2506f,  -0.0045f,  +0.1035f,
     -0.4390f,  -0.3012f,  +0.1822f,  -0.1813f,  -0.0064f,  +0.5265f,  -0.1452f,  +0.3707f,  +0.1793f,
     +0.1450f,  +0.2975f,  -0.1026f,  +0.6045f,  +0.5664f,  +0.1986f,  +0.3141f,  +0.2918f,  -0.1038f
};
constexpr std::array<float, 19> PAT18_RELVEC = {
     -0.1699f,  +0.4428f,  +0.2168f,  -0.4869f,  -0.5363f,  -0.1531f,  +0.4360f,  +0.5555f,  +0.4119f,  -1.5510f,
     -0.9647f,  -0.2243f,  -0.9597f,  +0.4820f,  -0.0521f,  +1.3190f,  +1.1179f,  +0.5795f,  -0.4635f
};
constexpr std::array<float, 7> PAT18_DIST = {
     +0.4897f,  -0.1339f,  +0.3610f,  -0.2534f,  -0.0096f,  -0.4539f,  +0.0000f
};
constexpr std::array<float, 72> PAT18_ZONE = {
     +0.2847f,  +0.4281f,  -0.1358f,  +0.1331f,  -0.5526f,  -0.1106f,  +0.4045f,  +1.2638f,  +0.2777f,
     +0.2837f,  +0.4080f,  +0.3528f,  -0.7067f,  +0.5707f,  -1.0406f,  -0.9511f,  -0.9195f,  -0.9344f,
     -0.2884f,  +0.2777f,  -0.5444f,  -0.5256f,  -0.5027f,  -0.5343f,  -0.0106f,  +0.3357f,  -0.5985f,
     -0.3404f,  -0.1987f,  +0.1660f,  +0.1333f,  +0.4371f,  -0.6123f,  -0.4541f,  +0.1853f,  +0.6465f,
     -0.1130f,  -0.0475f,  -0.2410f,  -0.1103f,  +0.0482f,  +0.0000f,  +0.2165f,  +0.6607f,  +1.0150f,
     +0.7111f,  +0.5307f,  +0.0000f,  +0.1129f,  +0.3393f,  +0.3214f,  -0.5910f,  -0.8440f,  +0.0000f,
     +0.2046f,  +0.6062f,  -0.2007f,  +0.4455f,  -0.1177f,  +0.0000f,  +0.0487f,  +0.4357f,  -0.4297f,
     -0.1013f,  +0.4725f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f,  +0.0000f
};
constexpr std::array<float, 16> PAT18_BRIDGE_PAIR = {
     -0.4064f,  -0.3538f,  -0.1440f,  -0.6350f,  -0.3928f,  +0.0642f,  +0.4352f,  +0.4810f,
     -0.3823f,  +0.3983f,  +0.5409f,  +0.0774f,  -0.1796f,  +0.3923f,  +0.1044f,  +0.0000f
};
constexpr float PAT18_BSAVE_BONUS = +2.0438f;
constexpr std::uint8_t PAT18_RELVEC_LUT[7][7] = {
    {18, 18, 18, 17, 16, 15, 14},
    {18, 18, 13,  8,  7,  6, 12},
    {18, 11,  5,  2,  1,  4, 10},
    { 9,  3,  0, 18,  0,  3,  9},
    {10,  4,  1,  2,  5, 11, 18},
    {12,  6,  7,  8, 13, 18, 18},
    {14, 15, 16, 17, 18, 18, 18},
};

inline int ring6_pattern_code(const Board& board, int cell, Colour player) {
    const auto& ring = board.topo->ring6[cell];
    const auto* col = board.colour.data();
    const int red_edge_st = (player == RED) ? 1 : 2;
    const int blue_edge_st = 3 - red_edge_st;
    auto state_at = [&](std::int16_t nb) -> int {
        if (nb >= 0) {
            const Colour c = col[nb];
            return (c == EMPTY) ? 0 : ((c == player) ? 1 : 2);
        }
        if (nb == RING_RED_EDGE) return red_edge_st;
        if (nb == RING_BLUE_EDGE) return blue_edge_st;
        return 0;
    };
    if (player == RED) {
        int code = state_at(ring[5]);
        code = code * 3 + state_at(ring[4]);
        code = code * 3 + state_at(ring[3]);
        code = code * 3 + state_at(ring[2]);
        code = code * 3 + state_at(ring[1]);
        code = code * 3 + state_at(ring[0]);
        return code;
    }
    int code = state_at(ring[0]);
    code = code * 3 + state_at(ring[1]);
    code = code * 3 + state_at(ring[2]);
    code = code * 3 + state_at(ring[3]);
    code = code * 3 + state_at(ring[4]);
    code = code * 3 + state_at(ring[5]);
    return code;
}

inline std::array<float, 729> build_pattern_weights(double temp) {
    std::array<float, 729> w{};
    const double t = temp < 0.0 ? 0.0 : (temp > 2.0 ? 2.0 : temp);
    for (int i = 0; i < 729; ++i) w[i] = static_cast<float>(std::exp(t * PAT_LOGIT[i]));
    return w;
}

// Fast MoHex 2.0-style local-neighborhood + 2-choice global pattern rollout move selector.
inline int pattern_rollout_move(const Board& board, int last_move, Colour player,
                                const std::array<float, 729>& pat_w, FastRng& rng,
                                float local_denom = 10.0f) {
    if (last_move >= 0) {
        const auto& topo = *board.topo;
        const auto deg = topo.deg[last_move];
        const auto& nbs = topo.neighbors[last_move];
        int cand[6];
        float cw[6];
        int cnt = 0;
        float local_sum = 0.0f;
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (board.colour[nb] == EMPTY) {
                const float w = pat_w[ring6_pattern_code(board, nb, player)];
                cand[cnt] = nb;
                cw[cnt] = w;
                local_sum += w;
                ++cnt;
            }
        }
        // Respond locally around last_move with probability local_sum / (local_sum + local_denom).
        if (cnt > 0) {
            float pick = static_cast<float>(rng.next_uniform()) * (local_sum + local_denom);
            if (pick < local_sum) {
                for (int i = 0; i < cnt; ++i) {
                    pick -= cw[i];
                    if (pick <= 0.0f) return cand[i];
                }
                return cand[cnt - 1];
            }
        }
    }
    // Global 2-choice pattern-weighted selection (O(1), avoids dead/redundant shapes).
    const int m1 = board.empty[rng.next_bounded(board.empty_count)];
    if (board.empty_count == 1) return m1;
    const int m2 = board.empty[rng.next_bounded(board.empty_count)];
    if (m1 == m2) return m1;
    const float w1 = pat_w[ring6_pattern_code(board, m1, player)];
    const float w2 = pat_w[ring6_pattern_code(board, m2, player)];
    return (static_cast<float>(rng.next_uniform()) * (w1 + w2) < w1) ? m1 : m2;
}

#if defined(__SIZEOF_INT128__)
// 128-bit parallel Hex flood-fill specialized for 11x11 constant shifts (general n <= 11 for self-test).
inline bool bitboard128_wins(U128 stones, Colour player, const BoardTopology& topo) {
    U128 visited = stones & topo.bb_edge_start[player];
    U128 frontier = visited;
    const U128 target = topo.bb_edge_end[player];
    const U128 not_r = topo.bb_not_right;
    const U128 not_l = topo.bb_not_left;
    if (topo.n == 11) {
        while (frontier) {
            if (frontier & target) return true;
            const U128 nr = frontier & not_r;
            const U128 nl = frontier & not_l;
            const U128 adj = (frontier << 11) | (frontier >> 11) |
                             (nr << 1) | (nr >> 10) |
                             (nl >> 1) | (nl << 10);
            frontier = adj & stones & ~visited;
            visited |= frontier;
        }
        return false;
    }
    const int n = topo.n;
    const int nm1 = n - 1;
    while (frontier) {
        if (frontier & target) return true;
        const U128 nr = frontier & not_r;
        const U128 nl = frontier & not_l;
        const U128 adj = (frontier << n) | (frontier >> n) |
                         (nr << 1) | (nr >> nm1) |
                         (nl >> 1) | (nl << nm1);
        frontier = adj & stones & ~visited;
        visited |= frontier;
    }
    return false;
}

// Compact Union-Find-free rollout board for n <= 11 (~340 B copy vs ~1,089 B Board).
struct RolloutBoard128 {
    int n = 11, cells = 121, empty_count = 121;
    int counts[2]{0, 0};
    U128 bb[2]{0, 0};
    const BoardTopology* topo = nullptr;
    std::array<std::uint8_t, 132> colour{};
    std::array<std::uint8_t, 121> empty{};
    std::array<std::uint8_t, 121> pos{};

    RolloutBoard128() {
        colour[BB_SENTINEL_RED] = RED;
        colour[BB_SENTINEL_BLUE] = BLUE;
        colour[BB_SENTINEL_EMPTY] = EMPTY;
    }

    void init_from(const Board& src) {
        n = src.n;
        cells = src.cells;
        empty_count = src.empty_count;
        topo = src.topo;
        bb[0] = bb[1] = 0;
        counts[0] = counts[1] = 0;
        for (int i = 0; i < cells; ++i) {
            const Colour c = src.colour[i];
            colour[i] = static_cast<std::uint8_t>(c);
            if (c == RED || c == BLUE) {
                bb[c] |= (static_cast<U128>(1) << i);
                ++counts[c];
                pos[i] = 255;
            }
        }
        for (int i = 0; i < empty_count; ++i) {
            const auto cell = static_cast<std::uint8_t>(src.empty[i]);
            empty[i] = cell;
            pos[cell] = static_cast<std::uint8_t>(i);
        }
        colour[BB_SENTINEL_RED] = RED;
        colour[BB_SENTINEL_BLUE] = BLUE;
        colour[BB_SENTINEL_EMPTY] = EMPTY;
    }

    inline void copy_from(const RolloutBoard128& src) {
        n = src.n;
        cells = src.cells;
        empty_count = src.empty_count;
        counts[0] = src.counts[0];
        counts[1] = src.counts[1];
        bb[0] = src.bb[0];
        bb[1] = src.bb[1];
        topo = src.topo;
        std::memcpy(colour.data(), src.colour.data(), static_cast<std::size_t>(cells));
        std::memcpy(empty.data(), src.empty.data(), static_cast<std::size_t>(empty_count));
        std::memcpy(pos.data(), src.pos.data(), static_cast<std::size_t>(cells));
    }

    inline void play_unchecked(int move, Colour player) {
        colour[move] = static_cast<std::uint8_t>(player);
        bb[player] |= (static_cast<U128>(1) << move);
        ++counts[player];
        const int old_pos = pos[move];
        const std::uint8_t tail = empty[--empty_count];
        empty[old_pos] = tail;
        pos[tail] = static_cast<std::uint8_t>(old_pos);
        pos[move] = 255;
    }

    // Safe tree-descent play when root_rb was pre-filled by ICE; returns true if a pre-filled cell was touched.
    inline bool play_tree_move(int move, Colour player) {
        const std::uint8_t prev = colour[move];
        if (prev == EMPTY) {
            play_unchecked(move, player);
            return false;
        }
        if (prev != static_cast<std::uint8_t>(player)) {
            bb[prev] &= ~(static_cast<U128>(1) << move);
            --counts[prev];
            colour[move] = static_cast<std::uint8_t>(player);
            bb[player] |= (static_cast<U128>(1) << move);
            ++counts[player];
        }
        return true;
    }

    inline Colour check_win_after(Colour player) const {
        if (counts[player] < n) return EMPTY;
        const U128 s = bb[player];
        if ((s & topo->bb_edge_start[player]) == 0 || (s & topo->bb_edge_end[player]) == 0) return EMPTY;
        return bitboard128_wins(s, player, *topo) ? player : EMPTY;
    }

    inline Colour check_any_winner() const {
        if (check_win_after(RED) != EMPTY) return RED;
        if (check_win_after(BLUE) != EMPTY) return BLUE;
        return EMPTY;
    }
};

inline int ring6_pattern_code_bb(const std::uint8_t* col, const BoardTopology& topo, int cell, Colour player) {
    static constexpr std::uint8_t MAP[2][3] = {{1, 2, 0}, {2, 1, 0}};
    const auto& r = topo.ring6_bb[player][cell];
    const std::uint8_t* mp = MAP[player];
    int code = mp[col[r[0]]];
    code = code * 3 + mp[col[r[1]]];
    code = code * 3 + mp[col[r[2]]];
    code = code * 3 + mp[col[r[3]]];
    code = code * 3 + mp[col[r[4]]];
    code = code * 3 + mp[col[r[5]]];
    return code;
}

inline int bridge_save_bb(const RolloutBoard128& rb, int last, Colour player) {
    if (last < 0 || rb.colour[last] != static_cast<std::uint8_t>(opposite(player))) return -1;
    const auto& topo = *rb.topo;
    const auto count = topo.bridge_count[player][last];
    const auto& checks = topo.bridges_bb[player][last];
    const std::uint8_t* col = rb.colour.data();
    const auto p_col = static_cast<std::uint8_t>(player);
    for (int i = 0; i < count; ++i) {
        const auto& b = checks[i];
        if (col[b.save] == EMPTY && col[b.ep1] == p_col && col[b.ep2] == p_col) return b.save;
    }
    return -1;
}

inline int pattern_rollout_move_bb(const RolloutBoard128& rb, int last_move, Colour player,
                                   const std::array<float, 729>& pat_w, FastRng& rng,
                                   float local_denom = 10.0f) {
    const auto& topo = *rb.topo;
    const std::uint8_t* col = rb.colour.data();
    if (last_move >= 0) {
        const auto deg = topo.deg[last_move];
        const auto& nbs = topo.neighbors[last_move];
        int cand[6];
        float cw[6];
        int cnt = 0;
        float local_sum = 0.0f;
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            if (col[nb] == EMPTY) {
                const float w = pat_w[ring6_pattern_code_bb(col, topo, nb, player)];
                cand[cnt] = nb;
                cw[cnt] = w;
                local_sum += w;
                ++cnt;
            }
        }
        if (cnt > 0) {
            float pick = static_cast<float>(rng.next_uniform()) * (local_sum + local_denom);
            if (pick < local_sum) {
                for (int i = 0; i < cnt; ++i) {
                    pick -= cw[i];
                    if (pick <= 0.0f) return cand[i];
                }
                return cand[cnt - 1];
            }
        }
    }
    const std::uint64_t ec = static_cast<std::uint64_t>(rb.empty_count);
    const std::uint64_t r64 = rng.next_u64();
    const int m1 = rb.empty[static_cast<int>((static_cast<std::uint64_t>(static_cast<std::uint32_t>(r64)) * ec) >> 32)];
    if (ec == 1) return m1;
    const int m2 = rb.empty[static_cast<int>(((r64 >> 32) * ec) >> 32)];
    if (m1 == m2) return m1;
    const float w1 = pat_w[ring6_pattern_code_bb(col, topo, m1, player)];
    const float w2 = pat_w[ring6_pattern_code_bb(col, topo, m2, player)];
    return (static_cast<float>(rng.next_uniform()) * (w1 + w2) < w1) ? m1 : m2;
}
#endif

// Fast bucket-queue Two-Distance (2-distance connectivity) potential on the Hex component graph.
// For player P connecting edge_bit 1 to edge_bit 2, d2[e] is the minimum number of stones
// needed so that P has TWO independent paths from the target edge to empty cell e.
constexpr int TWO_DIST_INF = 24;

inline void compute_two_distance_from_edge(const Board& board, Colour player, std::uint8_t edge_bit,
                                           std::array<std::uint8_t, MAX_CELLS>& out_dist) {
    const auto& topo = *board.topo;
    const int cells = board.cells;
    std::array<std::int16_t, MAX_CELLS> group_head{};
    std::array<std::int16_t, MAX_CELLS> group_next{};
    std::array<std::int16_t, MAX_CELLS> cell_root{};
    group_head.fill(-1);
    for (int i = 0; i < cells; ++i) {
        if (board.colour[i] == player) {
            const int r = board.find(i);
            cell_root[i] = static_cast<std::int16_t>(r);
            group_next[i] = group_head[r];
            group_head[r] = static_cast<std::int16_t>(i);
        } else {
            cell_root[i] = -1;
        }
    }

    // Vertex space: empty cells (0..cells-1) and friendly group roots (0..cells-1, disjoint indices).
    std::array<std::uint8_t, MAX_CELLS> best1{}, best2{}, dist{};
    best1.fill(TWO_DIST_INF);
    best2.fill(TWO_DIST_INF);
    dist.fill(TWO_DIST_INF);

    // Fixed-size flat buckets with append-only entries (zero linked-list aliasing).
    struct QEntry { std::int16_t v; std::int16_t next; };
    std::array<QEntry, MAX_CELLS * 6> q_pool{};
    int q_size = 0;
    std::array<std::int16_t, TWO_DIST_INF + 1> bucket_head{};
    bucket_head.fill(-1);
    std::array<std::uint8_t, MAX_CELLS> finalized{};
    auto push_bucket = [&](int v, int d) {
        if (d >= TWO_DIST_INF || finalized[v]) return;
        if (d < dist[v] && q_size < static_cast<int>(q_pool.size())) {
            dist[v] = static_cast<std::uint8_t>(d);
            q_pool[q_size] = {static_cast<std::int16_t>(v), bucket_head[d]};
            bucket_head[d] = static_cast<std::int16_t>(q_size++);
        }
    };

    // Seed distance 0 on friendly groups touching `edge_bit`, and distance 1 on empty cells
    // directly touching `edge_bit` or a distance-0 friendly group.
    for (int i = 0; i < cells; ++i) {
        const Colour c = board.colour[i];
        if (c == player) {
            const int r = cell_root[i];
            if (i == r && (board.edge_flags[r] & edge_bit) != 0) {
                dist[r] = 0;
            }
        } else if (c == EMPTY) {
            bool touches_zero = (topo.edge_mask[player][i] & edge_bit) != 0;
            if (!touches_zero) {
                const auto deg = topo.deg[i];
                const auto& nbs = topo.neighbors[i];
                for (int k = 0; k < deg; ++k) {
                    const int nb = nbs[k];
                    if (board.colour[nb] == player && (board.edge_flags[cell_root[nb]] & edge_bit) != 0) {
                        touches_zero = true;
                        break;
                    }
                }
            }
            if (touches_zero) {
                push_bucket(i, 1);
            }
        }
    }

    // Track deduplication stamps so a friendly group only relaxes each adjacent empty cell once
    // and an empty cell only relaxes each adjacent friendly group once.
    std::array<std::uint16_t, MAX_CELLS> stamp{};
    std::uint16_t cur_stamp = 0;

    auto relax = [&](int target, int d, bool is_empty_target) {
        if (d < best1[target]) {
            best2[target] = best1[target];
            best1[target] = static_cast<std::uint8_t>(d);
        } else if (d < best2[target]) {
            best2[target] = static_cast<std::uint8_t>(d);
        } else {
            return;
        }
        if (best2[target] < TWO_DIST_INF) {
            const int cand = static_cast<int>(best2[target]) + (is_empty_target ? 1 : 0);
            if (cand < dist[target]) push_bucket(target, cand);
        }
    };

    for (int d = 1; d < TWO_DIST_INF; ++d) {
        while (bucket_head[d] >= 0) {
            const int entry_id = bucket_head[d];
            const int u = q_pool[entry_id].v;
            bucket_head[d] = q_pool[entry_id].next;
            if (dist[u] != d || finalized[u]) continue;
            finalized[u] = 1;

            if (board.colour[u] == EMPTY) {
                ++cur_stamp;
                const auto deg = topo.deg[u];
                const auto& nbs = topo.neighbors[u];
                for (int k = 0; k < deg; ++k) {
                    const int nb = nbs[k];
                    const Colour nc = board.colour[nb];
                    if (nc == EMPTY) {
                        if (dist[nb] > d + 1) relax(nb, d, true);
                    } else if (nc == player) {
                        const int r = cell_root[nb];
                        if (dist[r] > d && stamp[r] != cur_stamp) {
                            stamp[r] = cur_stamp;
                            relax(r, d, false);
                        }
                    }
                }
            } else {
                // Friendly group root `u` finalized at distance `d`: relax every unique adjacent empty cell.
                ++cur_stamp;
                for (int stone = group_head[u]; stone >= 0; stone = group_next[stone]) {
                    const auto deg = topo.deg[stone];
                    const auto& nbs = topo.neighbors[stone];
                    for (int k = 0; k < deg; ++k) {
                        const int nb = nbs[k];
                        if (board.colour[nb] == EMPTY && dist[nb] > d + 1 && stamp[nb] != cur_stamp) {
                            stamp[nb] = cur_stamp;
                            relax(nb, d, true);
                        }
                    }
                }
            }
        }
    }

    for (int i = 0; i < cells; ++i) out_dist[i] = dist[i];
}

struct TwoDistPotential {
    std::array<std::uint8_t, MAX_CELLS> pot_red{};
    std::array<std::uint8_t, MAX_CELLS> pot_blue{};
    int min_red = TWO_DIST_INF * 2;
    int min_blue = TWO_DIST_INF * 2;
    int min_comb = TWO_DIST_INF * 4;
};

inline TwoDistPotential compute_two_distance_potential(const Board& board) {
    std::array<std::uint8_t, MAX_CELLS> rt, rb, bl, br;
    compute_two_distance_from_edge(board, RED, 1U, rt);
    compute_two_distance_from_edge(board, RED, 2U, rb);
    compute_two_distance_from_edge(board, BLUE, 1U, bl);
    compute_two_distance_from_edge(board, BLUE, 2U, br);

    TwoDistPotential res;
    for (int i = 0; i < board.empty_count; ++i) {
        const int m = board.empty[i];
        const int pr = std::min(TWO_DIST_INF * 2, static_cast<int>(rt[m]) + static_cast<int>(rb[m]) - 1);
        const int pb = std::min(TWO_DIST_INF * 2, static_cast<int>(bl[m]) + static_cast<int>(br[m]) - 1);
        res.pot_red[m] = static_cast<std::uint8_t>(pr);
        res.pot_blue[m] = static_cast<std::uint8_t>(pb);
        if (pr < res.min_red) res.min_red = pr;
        if (pb < res.min_blue) res.min_blue = pb;
        if (pr + pb < res.min_comb) res.min_comb = pr + pb;
    }
    return res;
}

// Root 2-ply unstoppable Double-VC attack finder:
// returns a move m such that opponent has no immediate VC win after m AND opponent's
// VC-mustplay against `player` becomes empty (-1), guaranteeing a forced proven win.
inline int find_double_vc_win_move(const Board& board, Colour player, int root_vc_mp_count,
                                   const CellBitSet& root_vc_mustplay, bool use_edge3, bool use_semi = false) {
    if (root_vc_mp_count < 0 || board.empty_count > 65) return -1;
    int p_stones = 0;
    for (int i = 0; i < board.cells; ++i) if (board.colour[i] == player) ++p_stones;
    const int min_stones = std::max(1, (board.n - 3) / 2 - 1);
    if (p_stones < min_stones) return -1;

    const Colour opp = opposite(player);
    std::array<std::pair<int, int>, MAX_CELLS> cands;
    int cand_cnt = 0;
    if (root_vc_mp_count > 0) {
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            if (root_vc_mustplay.test(m)) cands[cand_cnt++] = {0, m};
        }
    } else {
        const TwoDistPotential td = compute_two_distance_potential(board);
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            if (is_dead_cell(board, m)) continue;
            const int my_p = (player == RED) ? td.pot_red[m] : td.pot_blue[m];
            const int op_p = (player == RED) ? td.pot_blue[m] : td.pot_red[m];
            cands[cand_cnt++] = {my_p * 2 + op_p, m};
        }
        std::sort(cands.begin(), cands.begin() + cand_cnt,
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        if (cand_cnt > 12) cand_cnt = 12;
    }

    Board trial(board.n);
    CellBitSet tmp_mp;
    for (int i = 0; i < cand_cnt; ++i) {
        const int m = cands[i].second;
        trial.copy_from(board);
        trial.play_unchecked(m, player);
        if (root_vc_mp_count > 0) {
            // Ensure m neutralizes ALL opponent 1-move VC threats before checking our fork.
            if (compute_vc_mustplay(trial, opp, tmp_mp, use_edge3, use_semi) != 0) continue;
        }
        if (compute_vc_mustplay(trial, player, tmp_mp, use_edge3, use_semi) == -1) {
            return m;
        }
    }
    return -1;
}

struct ElectricalPotential {
    std::array<std::array<float, MAX_CELLS>, 2> power{};
    std::array<float, 2> conductance{};
};

// Anshelevich electrical resistor-network solver (SOR on contracted component graph).
// By Rayleigh sensitivity, cell power P(e) = sum_{nb} (V[e] - V[nb])^2 is proportional to
// both the resistance drop when occupying e and the resistance jump when blocking e.
inline void compute_electrical_for_player(const Board& board, Colour player,
                                          std::array<float, MAX_CELLS>& out_power,
                                          float& out_conductance) {
    const auto& topo = *board.topo;
    const int n = board.n;
    const int cells = board.cells;
    const int ec = board.empty_count;

    std::array<std::int16_t, MAX_CELLS> group_head{};
    std::array<std::int16_t, MAX_CELLS> group_next{};
    std::array<std::int16_t, MAX_CELLS> cell_root{};
    group_head.fill(-1);
    std::array<float, MAX_CELLS> V{};

    std::array<int, MAX_CELLS> internal_groups{};
    int num_ig = 0;
    for (int i = 0; i < cells; ++i) {
        if (board.colour[i] == player) {
            const int r = board.find(i);
            cell_root[i] = static_cast<std::int16_t>(r);
            group_next[i] = group_head[r];
            group_head[r] = static_cast<std::int16_t>(i);
            if (i == r) {
                const std::uint8_t ef = board.edge_flags[r];
                if (ef & 1U) V[r] = 1.0f;
                else if (ef & 2U) V[r] = 0.0f;
                else {
                    V[r] = 0.5f;
                    internal_groups[num_ig++] = r;
                }
            }
        } else {
            cell_root[i] = -1;
        }
    }

    // Build flat neighbor lists for empty cells (deduplicating friendly group roots).
    std::array<std::array<std::int16_t, 6>, MAX_CELLS> nb_id{};
    std::array<std::uint8_t, MAX_CELLS> nb_cnt{};
    std::array<std::uint8_t, MAX_CELLS> start_cnt{};
    std::array<std::uint8_t, MAX_CELLS> end_cnt{};
    std::array<float, MAX_CELLS> inv_deg{};
    const float inv_n = 1.0f / static_cast<float>(n);

    for (int i = 0; i < ec; ++i) {
        const int e = board.empty[i];
        const int x = e / n, y = e % n;
        V[e] = 1.0f - (static_cast<float>((player == RED) ? x : y) + 0.5f) * inv_n;
        std::uint8_t sc = 0, ecnt = 0, nc = 0;
        const std::uint8_t em = topo.edge_mask[player][e];
        if (em & 1U) ++sc;
        if (em & 2U) ++ecnt;
        const auto deg = topo.deg[e];
        const auto& nbs = topo.neighbors[e];
        std::int16_t seen_r[6];
        int seen_cnt = 0;
        for (int k = 0; k < deg; ++k) {
            const int nb = nbs[k];
            const Colour col = board.colour[nb];
            if (col == EMPTY) {
                nb_id[e][nc++] = static_cast<std::int16_t>(nb);
            } else if (col == player) {
                const auto r = cell_root[nb];
                bool dup = false;
                for (int j = 0; j < seen_cnt; ++j) if (seen_r[j] == r) { dup = true; break; }
                if (dup) continue;
                seen_r[seen_cnt++] = r;
                const std::uint8_t ef = board.edge_flags[r];
                if (ef & 1U) ++sc;
                else if (ef & 2U) ++ecnt;
                else nb_id[e][nc++] = r;
            }
        }
        start_cnt[e] = sc;
        end_cnt[e] = ecnt;
        nb_cnt[e] = nc;
        const int total_d = static_cast<int>(sc) + static_cast<int>(ecnt) + static_cast<int>(nc);
        inv_deg[e] = total_d > 0 ? (1.0f / static_cast<float>(total_d)) : 0.0f;
    }

    // Build flat adjacent-empty lists for internal friendly groups.
    std::array<std::int16_t, MAX_CELLS * 4> g_pool{};
    std::array<int, MAX_CELLS> g_start{}, g_end{};
    std::array<float, MAX_CELLS> g_inv_deg{};
    std::array<std::uint16_t, MAX_CELLS> stamp{};
    std::uint16_t cur_stamp = 0;
    int g_used = 0;
    for (int gi = 0; gi < num_ig; ++gi) {
        const int r = internal_groups[gi];
        g_start[gi] = g_used;
        ++cur_stamp;
        for (int stone = group_head[r]; stone >= 0; stone = group_next[stone]) {
            const auto deg = topo.deg[stone];
            const auto& nbs = topo.neighbors[stone];
            for (int k = 0; k < deg; ++k) {
                const int nb = nbs[k];
                if (board.colour[nb] == EMPTY && stamp[nb] != cur_stamp && g_used < static_cast<int>(g_pool.size())) {
                    stamp[nb] = cur_stamp;
                    g_pool[g_used++] = static_cast<std::int16_t>(nb);
                }
            }
        }
        g_end[gi] = g_used;
        const int gd = g_end[gi] - g_start[gi];
        g_inv_deg[gi] = gd > 0 ? (1.0f / static_cast<float>(gd)) : 0.0f;
    }

    // 18 SOR iterations (omega = 1.45) converge smoothly on <= 121-node Hex graph in ~8 us.
    constexpr float OMEGA = 1.45f;
    for (int iter = 0; iter < 18; ++iter) {
        for (int i = 0; i < ec; ++i) {
            const int e = board.empty[i];
            const float id = inv_deg[e];
            if (id == 0.0f) continue;
            float sum = static_cast<float>(start_cnt[e]);
            const int nc = nb_cnt[e];
            for (int k = 0; k < nc; ++k) sum += V[nb_id[e][k]];
            const float target = sum * id;
            V[e] += OMEGA * (target - V[e]);
        }
        for (int gi = 0; gi < num_ig; ++gi) {
            const float id = g_inv_deg[gi];
            if (id == 0.0f) continue;
            const int r = internal_groups[gi];
            float sum = 0.0f;
            for (int k = g_start[gi]; k < g_end[gi]; ++k) sum += V[g_pool[k]];
            const float target = sum * id;
            V[r] += OMEGA * (target - V[r]);
        }
    }

    float max_p = 0.0f;
    float g_src = 0.0f, g_snk = 0.0f;
    out_power.fill(0.0f);
    for (int i = 0; i < ec; ++i) {
        const int e = board.empty[i];
        if (inv_deg[e] == 0.0f) continue;
        const float ve = V[e];
        const float sc_f = static_cast<float>(start_cnt[e]);
        const float ec_f = static_cast<float>(end_cnt[e]);
        g_src += sc_f * (1.0f - ve);
        g_snk += ec_f * ve;
        float pwr = sc_f * (1.0f - ve) * (1.0f - ve) +
                    ec_f * ve * ve;
        const int nc = nb_cnt[e];
        for (int k = 0; k < nc; ++k) {
            const float dv = ve - V[nb_id[e][k]];
            pwr += dv * dv;
        }
        out_power[e] = pwr;
        if (pwr > max_p) max_p = pwr;
    }
    out_conductance = 0.5f * (g_src + g_snk);
    if (max_p > 1e-6f) {
        const float inv_max = 1.0f / max_p;
        for (int i = 0; i < ec; ++i) out_power[board.empty[i]] *= inv_max;
    }
}

inline ElectricalPotential compute_electrical_potential(const Board& board) {
    ElectricalPotential ep;
    compute_electrical_for_player(board, RED, ep.power[RED], ep.conductance[RED]);
    compute_electrical_for_player(board, BLUE, ep.power[BLUE], ep.conductance[BLUE]);
    return ep;
}

inline int hex_grid_dist(int a, int b, int n) {
    const int dx = (a / n) - (b / n);
    const int dy = (a % n) - (b % n);
    return (std::abs(dx) + std::abs(dy) + std::abs(dx + dy)) / 2;
}

// Heuristic prior score quantized into [0, 1000] for move ordering & progressive bias.
inline std::uint16_t compute_prior_bonus(const Board& board, int move, Colour player, int last_move, int save_move,
                                         const TwoDistPotential* td = nullptr, bool use_pat_prior = true,
                                         const ElectricalPotential* elec = nullptr) {
    if (move == save_move) return 960;
    const auto& topo = *board.topo;
    const int n = board.n;
    const int x = move / n, y = move % n;
    const Colour opp = opposite(player);
    const double pat_l = use_pat_prior ? static_cast<double>(PAT_LOGIT[ring6_pattern_code(board, move, player)]) : 0.0;
    double score = 0.0;
    if (td != nullptr) {
        const int my_pot = (player == RED) ? td->pot_red[move] : td->pot_blue[move];
        const int opp_pot = (player == RED) ? td->pot_blue[move] : td->pot_red[move];
        const int my_min = (player == RED) ? td->min_red : td->min_blue;
        const int opp_min = (player == RED) ? td->min_blue : td->min_red;
        const int comb_gap = (my_pot + opp_pot) - td->min_comb;
        const int my_gap = my_pot - my_min;
        const int opp_gap = opp_pot - opp_min;
        score = 7.5 - 1.5 * comb_gap - 0.85 * my_gap - 0.75 * opp_gap + 1.2 * pat_l;
        if (elec != nullptr) {
            const double p_my = static_cast<double>(elec->power[player][move]);
            const double p_opp = static_cast<double>(elec->power[opp][move]);
            score += 3.2 * (p_my + p_opp);
        }
        if (last_move >= 0) {
            const int dx = x - last_move / n, dy = y - last_move % n;
            const int dist = (std::abs(dx) + std::abs(dy) + std::abs(dx + dy)) / 2;
            if (dist == 2) score += 2.4;
            else if (dist == 1) score += 1.4;
        }
        const double norm = (score + 10.0) / (elec != nullptr ? 26.0 : 22.0);
        const double clamped = norm < 0.05 ? 0.05 : (norm > 0.94 ? 0.94 : norm);
        return static_cast<std::uint16_t>(clamped * 1000.0);
    }
    if (use_pat_prior) {
        // Fast O(1) learned MoHex 2.0 local pattern prior for deep nodes (depth > 4).
        score = 2.2 * pat_l + topo.center_score[move] * 0.45;
        if (last_move >= 0) {
            const int dx = x - last_move / n, dy = y - last_move % n;
            const int dist = (std::abs(dx) + std::abs(dy) + std::abs(dx + dy)) / 2;
            if (dist == 1) score += 2.6;
            else if (dist == 2) score += 2.2;
        }
        const double norm = (score + 7.0) / 18.0;
        const double clamped = norm < 0.05 ? 0.05 : (norm > 0.93 ? 0.93 : norm);
        return static_cast<std::uint16_t>(clamped * 1000.0);
    }
    score = topo.center_score[move] * 1.2;
    if (last_move >= 0) {
        const int dx = x - last_move / n, dy = y - last_move % n;
        const int dist = (std::abs(dx) + std::abs(dy) + std::abs(dx + dy)) / 2;
        if (dist == 2) score += 4.0;
        else if (dist == 1) score += 1.5;
    }
    int friendly = 0, enemy = 0;
    const auto deg = topo.deg[move];
    const auto& nbs = topo.neighbors[move];
    for (int k = 0; k < deg; ++k) {
        const Colour c = board.colour[nbs[k]];
        if (c == player) ++friendly;
        else if (c != EMPTY) ++enemy;
    }
    score += friendly * 1.4 + enemy * 0.6;
    if (player == RED && (x == 1 || x == n - 2)) score += 1.0;
    if (player == BLUE && (y == 1 || y == n - 2)) score += 1.0;
    const double norm = (score + 12.0) / 22.0;
    const double clamped = norm < 0.05 ? 0.05 : (norm > 0.90 ? 0.90 : norm);
    return static_cast<std::uint16_t>(clamped * 1000.0);
}

// Zero-sqrt lookup table for MoHex 2.0 Progressive Bias denominator 1 / (sqrt(n) + 1).
inline const float* inv_sqrt_p1_lut() {
    static std::array<float, 4096> lut = [] {
        std::array<float, 4096> t{};
        for (int i = 0; i < 4096; ++i) t[i] = 1.0f / (std::sqrt(static_cast<float>(i)) + 1.0f);
        return t;
    }();
    return lut.data();
}

// Fast branchless Generation-3 full 18-cell radius-2 + local-response + 3x-spoke + relvec + zone72 logit.
inline float pat12_logit_from_col(const std::uint8_t* col_s, const BoardTopology& topo,
                                  int cell, Colour player, int last_move, bool is_bsave) {
    const int n = topo.n;
    int r[6], b[6], s6[6];
#if defined(__SIZEOF_INT128__)
    if (n <= 11) {
        static constexpr std::uint8_t MAP[2][3] = {{1, 2, 0}, {2, 1, 0}};
        const std::uint8_t* mp = MAP[player];
        const auto& r6 = topo.ring6_bb[player][cell];
        const auto& b6 = topo.bridge6_bb[player][cell];
        const auto& st6 = topo.straight6_bb[player][cell];
        for (int d = 0; d < 6; ++d) {
            r[d] = mp[col_s[r6[d]]];
            b[d] = mp[col_s[b6[d]]];
            s6[d] = mp[col_s[st6[d]]];
        }
    } else
#endif
    {
        const int red_st = (player == RED) ? 1 : 2;
        const int blue_st = 3 - red_st;
        auto st = [&](std::int16_t idx) -> int {
            if (idx >= 0) {
                const std::uint8_t c = col_s[idx];
                return (c == EMPTY) ? 0 : ((c == static_cast<std::uint8_t>(player)) ? 1 : 2);
            }
            if (idx == RING_RED_EDGE) return red_st;
            if (idx == RING_BLUE_EDGE) return blue_st;
            return 0;
        };
        const auto& r6 = topo.ring6[cell];
        const auto& b6 = topo.bridge6[cell];
        const auto& st6 = topo.straight6[cell];
        if (player == RED) {
            for (int d = 0; d < 6; ++d) {
                r[d] = st(r6[5 - d]);
                b[d] = st(b6[(4 - d + 6) % 6]);
                s6[d] = st(st6[5 - d]);
            }
        } else {
            for (int d = 0; d < 6; ++d) {
                r[d] = st(r6[d]);
                b[d] = st(b6[d]);
                s6[d] = st(st6[d]);
            }
        }
    }
    const int rc = ((((r[0] * 3 + r[1]) * 3 + r[2]) * 3 + r[3]) * 3 + r[4]) * 3 + r[5];
    const int bc = ((((b[0] * 3 + b[1]) * 3 + b[2]) * 3 + b[3]) * 3 + b[4]) * 3 + b[5];
    const int sc = ((((s6[0] * 3 + s6[1]) * 3 + s6[2]) * 3 + s6[3]) * 3 + s6[4]) * 3 + s6[5];
    auto wcode = [&](int k) -> int {
        return (((r[(k + 5) % 6] * 3 + r[k]) * 3 + b[k]) * 3 + r[(k + 1) % 6]) * 3 + r[(k + 2) % 6];
    };
    auto spcode = [&](int k) -> int {
        return ((r[k] * 3 + s6[k]) * 3 + b[(k + 5) % 6]) * 3 + b[k];
    };
    int db = 6, rv = 18;
    if (last_move >= 0) {
        const int dx = (cell / n) - (last_move / n);
        const int dy = (cell % n) - (last_move % n);
        const int du = (player == RED) ? dy : dx;
        const int dv = (player == RED) ? dx : dy;
        const int dist = (std::abs(du) + std::abs(dv) + std::abs(du + dv)) / 2;
        if (dist == 1) db = 0;
        else if (dist == 2) db = (du != 0 && dv != 0 && du + dv != 0) ? 1 : 2;
        else if (dist == 3) db = 3;
        else if (dist == 4) db = 4;
        else db = 5;
        if (dist >= 1 && dist <= 3) rv = PAT18_RELVEC_LUT[du + 3][dv + 3];
    }
    const int x = cell / n, y = cell % n;
    const int u = (player == RED) ? y : x;
    const int v = (player == RED) ? x : y;
    const int my_ed = std::min(5, std::min(v, n - 1 - v));
    const int opp_ed = std::min(5, std::min(u, n - 1 - u));
    const int half = n / 2;
    const int is_acute = ((u - half) * (v - half) < 0) ? 1 : 0;
    const int zone = is_acute * 36 + my_ed * 6 + opp_ed;
    int my_br = 0, op_br = 0;
    for (int k = 0; k < 6; ++k) {
        if (r[k] == 0 && r[(k + 1) % 6] == 0) {
            if (b[k] == 1) ++my_br;
            else if (b[k] == 2) ++op_br;
        }
    }
    if (my_br > 3) my_br = 3;
    if (op_br > 3) op_br = 3;
    float s = PAT18_RING6[rc] + PAT18_BRIDGE6[bc] + PAT18_STRAIGHT6[sc]
            + PAT18_WEDGE0[wcode(1)] + PAT18_WEDGE0[wcode(4)]
            + PAT18_WEDGE1[wcode(2)] + PAT18_WEDGE1[wcode(5)]
            + PAT18_WEDGE2[wcode(0)] + PAT18_WEDGE2[wcode(3)]
            + PAT18_SPOKE0[spcode(0)] + PAT18_SPOKE0[spcode(3)]
            + PAT18_SPOKE1[spcode(1)] + PAT18_SPOKE1[spcode(4)]
            + PAT18_SPOKE2[spcode(2)] + PAT18_SPOKE2[spcode(5)]
            + PAT18_RELVEC[rv] + PAT18_DIST[db]
            + PAT18_ZONE[zone] + PAT18_BRIDGE_PAIR[my_br * 4 + op_br];
    if (db <= 1) s += PAT18_LOCAL_RING6[rc] + PAT18_LOCAL_BRIDGE6[bc];
    if (is_bsave) s += PAT18_BSAVE_BONUS;
    return s;
}

// Pack [0..1000] linear prior into high 8 bits + learned 18-cell softmax sqrt(rho) into low 8 bits.
inline void pack_pat12_priors(const Board& board, std::array<std::pair<std::uint16_t, int>, MAX_CELLS>& cands,
                              int cnt, Colour player, int last_move, int save_move, double temp) {
    if (cnt <= 0) return;
    std::array<std::uint8_t, 132> col_s{};
    for (int i = 0; i < board.cells; ++i) col_s[i] = static_cast<std::uint8_t>(board.colour[i]);
#if defined(__SIZEOF_INT128__)
    col_s[BB_SENTINEL_RED] = RED;
    col_s[BB_SENTINEL_BLUE] = BLUE;
    col_s[BB_SENTINEL_EMPTY] = EMPTY;
#endif
    const auto& topo = *board.topo;
    std::array<float, MAX_CELLS> logits{};
    float mx = -1e9f;
    for (int i = 0; i < cnt; ++i) {
        const int mv = cands[i].second;
        const float s = pat12_logit_from_col(col_s.data(), topo, mv, player, last_move, mv == save_move);
        logits[i] = s;
        if (s > mx) mx = s;
    }
    const float tf = static_cast<float>(temp);
    float sum = 0.0f;
    std::array<float, MAX_CELLS> ex{};
    for (int i = 0; i < cnt; ++i) {
        const float d = tf * (logits[i] - mx);
        const float e = (d > -11.5f) ? std::expf(d) : 0.0f;
        ex[i] = e;
        sum += e;
    }
    const float inv_sum = sum > 0.0f ? (1.0f / sum) : (1.0f / static_cast<float>(cnt));
    for (int i = 0; i < cnt; ++i) {
        const float p = std::min(1.0f, std::max(0.0f, static_cast<float>(cands[i].first) * 0.001f));
        const int hi = std::min(255, std::max(0, static_cast<int>(p * 255.0f + 0.5f)));
        const int lo = (ex[i] > 0.0f) ? std::min(255, static_cast<int>(std::sqrtf(ex[i] * inv_sum) * 255.0f + 0.5f)) : 0;
        cands[i].first = static_cast<std::uint16_t>((hi << 8) | lo);
    }
}

// Expand a node full-width (with MCTS-Solver exact threat/mustplay pruning,
// proven dead-cell pruning, and node-cap safety).
bool expand_node(SearchTree& tree, int node_id, const Board& board, int last_move, const Config& cfg,
                 int node_cap, int max_amaf_tables, FastRng& rng, bool& cap_reached, int depth = 0) {
    Node& node = tree.arena[node_id];
    if (node.expanded()) return true;
    const Colour w = board.winner();
    if (w != EMPTY || board.empty_count == 0) {
        node.state |= NODE_TERMINAL;
        if (cfg.solver && w != EMPTY) {
            node.state |= (w == node.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
        }
        return false;
    }
    const int avail = node_cap - static_cast<int>(tree.arena.size());
    if (avail <= 0) {
        cap_reached = true;
        return false;
    }

    const Colour player = node.to_play;
    const Colour opp = opposite(player);
    IceFillIn node_ice;
    const bool use_node_ice = cfg.ice && cfg.prune_dead && (depth <= cfg.ice_depth || board.empty_count <= 40);
    if (use_node_ice) {
        compute_ice_fillin(board, node_ice);
        if (cfg.solver && node_id > 0 && node_ice.any_filled) {
            const Colour iw = node_ice.filled.winner();
            if (iw == opp) {
                node.state |= (NODE_TERMINAL | NODE_PROVEN_LOSS);
                return false;
            }
            if (iw == player) {
                node.state |= (NODE_TERMINAL | NODE_PROVEN_WIN);
                return false;
            }
        }
    }
    const Board& eboard = (use_node_ice && node_ice.any_filled) ? node_ice.filled : board;
    // Exact Disjoint-Carrier VC-Solver inside the tree (proves wins/losses 10-15 plies early).
    if (cfg.solver && node_id > 0 &&
        (eboard.cells - eboard.empty_count >= eboard.n) &&
        (depth <= 3 || eboard.empty_count <= 32)) {
        if (has_disjoint_vc_win(eboard, opp, nullptr, cfg.vc_edge3, cfg.vc_semi)) {
            node.state |= (NODE_TERMINAL | NODE_PROVEN_LOSS);
            return false;
        }
        if (has_disjoint_vc_win(eboard, player, nullptr, cfg.vc_edge3, cfg.vc_semi)) {
            node.state |= (NODE_TERMINAL | NODE_PROVEN_WIN);
            return false;
        }
    }
    // MCTS-Solver tactical expansion:
    //   1) If to_play has a 1-ply win -> expand ONLY that winning move & prove NODE_PROVEN_WIN.
    //   2) Else if opponent has >= 2 simultaneous 1-ply wins -> prove NODE_PROVEN_LOSS immediately.
    //   3) Else if opponent has exactly 1 immediate win -> mustplay (expand ONLY that blocking move).
    // Respect --tactics 0 at root (node_id == 0) so benchmark/ablation tests stay clean.
    if (cfg.solver && (node_id > 0 || cfg.tactics) &&
        (eboard.cells - eboard.empty_count >= 2 * eboard.n - 3)) {
        const int win_move = tactical(eboard, player);
        if (win_move >= 0) {
            const auto first = static_cast<std::int32_t>(tree.arena.size());
            Node child;
            child.move = static_cast<std::int16_t>(win_move);
            child.to_play = opp;
            child.prior_bonus = 1000;
            child.state = NODE_TERMINAL | NODE_PROVEN_LOSS; // opp loses immediately
            tree.arena.push_back(child);
            Node& updated = tree.arena[node_id];
            updated.first_child = first;
            updated.child_count = 1;
            updated.state |= (NODE_EXPANDED | NODE_PROVEN_WIN);
            if (cfg.rave() && updated.amaf_offset < 0) updated.amaf_offset = tree.allocate_amaf(max_amaf_tables);
            return true;
        }
        int block_move = -1;
        const int opp_threats = count_threats(eboard, opp, block_move);
        if (opp_threats >= 2) {
            node.state |= NODE_PROVEN_LOSS;
            return false;
        }
        if (opp_threats == 1) {
            const auto first = static_cast<std::int32_t>(tree.arena.size());
            Node child;
            child.move = static_cast<std::int16_t>(block_move);
            child.to_play = opp;
            child.prior_bonus = 990;
            tree.arena.push_back(child);
            Node& updated = tree.arena[node_id];
            updated.first_child = first;
            updated.child_count = 1;
            updated.state |= NODE_EXPANDED;
            if (cfg.rave() && updated.amaf_offset < 0) updated.amaf_offset = tree.allocate_amaf(max_amaf_tables);
            return true;
        }
    }

    std::array<std::pair<std::uint16_t, int>, MAX_CELLS> candidates;
    int cand_count = 0;
    const int save_move = cfg.bridge ? bridge_save(eboard, last_move, player) : -1;
    TwoDistPotential td_storage;
    const TwoDistPotential* td_ptr = nullptr;
    ElectricalPotential elec_storage;
    const ElectricalPotential* elec_ptr = nullptr;
    if (cfg.ordering && cfg.two_dist && depth <= 4) {
        td_storage = compute_two_distance_potential(eboard);
        td_ptr = &td_storage;
        if (cfg.elec && depth <= 2) {
            elec_storage = compute_electrical_potential(eboard);
            elec_ptr = &elec_storage;
        }
    }
    bool elec_behind = false;
    if (cfg.elec_val && elec_ptr != nullptr) {
        const double g_my = static_cast<double>(elec_ptr->conductance[player]);
        const double g_opp = static_cast<double>(elec_ptr->conductance[opp]);
        if (std::log((g_my + 1e-4) / (g_opp + 1e-4)) < -0.35) elec_behind = true;
    }
    if (cfg.prune_dead) {
        CellBitSet vuln_mask;
        vuln_mask.clear();
        if (use_node_ice && cfg.ice_vuln) compute_ice_vulnerable(eboard, player, vuln_mask);
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            if (use_node_ice) {
                if (eboard.colour[m] != EMPTY || vuln_mask.test(m)) {
                    ++tree.dead_pruned;
                    continue;
                }
            } else if (is_dead_cell(board, m)) {
                ++tree.dead_pruned;
                continue;
            }
            const std::uint16_t prior = cfg.ordering ? compute_prior_bonus(eboard, m, player, last_move, save_move, td_ptr, cfg.pat_prior, elec_ptr) : 500;
            candidates[cand_count++] = {prior, m};
        }
    }
    // Safety fallback if every empty cell was pruned (never leave a nonterminal node without children).
    if (cand_count == 0) {
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            const std::uint16_t prior = cfg.ordering ? compute_prior_bonus(board, m, player, last_move, save_move, td_ptr, cfg.pat_prior, elec_ptr) : 500;
            candidates[cand_count++] = {prior, m};
        }
    }
    // Deterministic Fisher-Yates shuffle for tie-breaking.
    for (int i = cand_count - 1; i > 0; --i) {
        const int j = rng.next_bounded(i + 1);
        std::swap(candidates[i], candidates[j]);
    }
    int to_add = cand_count;
    bool truncated = false;
    if (to_add > avail) {
        cap_reached = true;
        truncated = true;
        to_add = avail;
    }
    if ((truncated || cfg.prog_widen) && cfg.ordering) {
        std::stable_sort(candidates.begin(), candidates.begin() + cand_count,
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        // Global Tenuki Reservation: guarantee far-field strategic moves inside pw_min.
        if (cfg.tenuki && cfg.prog_widen && last_move >= 0 && depth <= 2 && to_add > cfg.pw_min && cfg.pw_min >= 8) {
            const int target_far = elec_behind ? std::min(6, cfg.pw_min / 2) : 4;
            int far_in_top = 0;
            for (int i = 0; i < cfg.pw_min; ++i) {
                if (hex_grid_dist(candidates[i].second, last_move, board.n) >= 3) ++far_in_top;
            }
            int dst = cfg.pw_min - 1;
            const int min_dst = cfg.pw_min - target_far;
            for (int src = cfg.pw_min; src < to_add && far_in_top < target_far && dst >= min_dst; ++src) {
                if (hex_grid_dist(candidates[src].second, last_move, board.n) >= 3) {
                    while (dst >= min_dst && hex_grid_dist(candidates[dst].second, last_move, board.n) >= 3) --dst;
                    if (dst < min_dst) break;
                    std::swap(candidates[dst--], candidates[src]);
                    ++far_in_top;
                }
            }
        }
    }
    const auto first = static_cast<std::int32_t>(tree.arena.size());
    if (cfg.pat12_pb) pack_pat12_priors(eboard, candidates, to_add, player, last_move, save_move, cfg.pat12_temp);
    for (int i = 0; i < to_add; ++i) {
        Node child;
        child.move = static_cast<std::int16_t>(candidates[i].second);
        child.to_play = opp;
        child.prior_bonus = candidates[i].first;
        tree.arena.push_back(child);
    }
    // Re-fetch reference after push_back in case vector reallocated.
    Node& updated = tree.arena[node_id];
    updated.first_child = first;
    updated.child_count = static_cast<std::uint16_t>(to_add);
    updated.state |= NODE_EXPANDED;
    if (truncated) updated.state |= NODE_TRUNCATED;
    if (elec_behind) updated.state |= NODE_ELEC_BEHIND;
    if (cfg.rave() && updated.amaf_offset < 0) {
        updated.amaf_offset = tree.allocate_amaf(max_amaf_tables);
    }
    return true;
}

inline double classic_rave_beta(std::uint32_t parent_visits, const Config& cfg) {
    return cfg.rave_k == 0.0 ? 0.0 : std::sqrt(cfg.rave_k / (3.0 * parent_visits + cfg.rave_k));
}

int select_child(const SearchTree& tree, int parent_id, std::int32_t amaf_base,
                 const Config& cfg, FastRng& rng) {
    const Node& parent = tree.arena[parent_id];
    if (parent.child_count == 0) throw std::logic_error("Selection on an empty node.");
    const bool use_rave = cfg.rave() && amaf_base >= 0;
    const std::uint32_t* av = use_rave ? &tree.amaf_visits[amaf_base] : nullptr;
    const std::uint32_t* aw = use_rave ? &tree.amaf_wins[amaf_base] : nullptr;
    const bool use_grave_formula = cfg.rave_bias > 0.0;
    const double log_parent = (cfg.thompson() || cfg.exploration <= 0.0) ? 0.0 : std::log(static_cast<double>(parent.visits) + 1.0);
    const double classic_beta_val = use_rave && !use_grave_formula ? classic_rave_beta(parent.visits, cfg) : 0.0;
    const double pw = cfg.prior_weight;

    int best = -1;
    double best_score = -std::numeric_limits<double>::infinity();
    int fallback_loss = -1;
    std::uint32_t fallback_visits = 0;
    const int first = parent.first_child;
    const int end = first + parent.child_count;
    int limit = end;
    if (cfg.prog_widen && static_cast<int>(parent.child_count) > cfg.pw_min) {
        double mult = 1.0;
        if (cfg.swindle && parent.visits >= 32U) {
            const double pq = static_cast<double>(parent.wins) / static_cast<double>(parent.visits);
            if (pq < 0.30) mult = 1.5;
        }
        if (cfg.elec_val && (parent.state & NODE_ELEC_BEHIND) != 0) mult = 1.5;
        const double k_val = mult * cfg.pw_c * std::sqrt(static_cast<double>(parent.visits) + 1.0);
        const int k = std::max(static_cast<int>(cfg.pw_min * mult), static_cast<int>(k_val));
        if (k < static_cast<int>(parent.child_count)) limit = first + k;
    }

    if (!cfg.thompson() && use_grave_formula && cfg.exploration <= 0.0) {
        const double prior_base = pw * (0.5 - 0.5 * cfg.prior_span);
        const bool packed_pb = cfg.pat12_pb;
        const bool use_pb = (packed_pb && cfg.pb_c > 0.0);
        const double prior_scale = pw * cfg.prior_span * (packed_pb ? (1.0 / 255.0) : 0.001);
        const double rb = cfg.rave_bias;
        const double pb_scale = cfg.pb_c * (1.0 / (255.0 * 255.0));
        const float* isq = use_pb ? inv_sqrt_p1_lut() : nullptr;
        for (int id = first; id < end; ++id) {
            if (id == limit && best >= 0) break;
            const Node& child = tree.arena[id];
            if (cfg.solver) {
                if (child.proven_loss()) return id;
                if (child.proven_win()) {
                    if (limit < end) ++limit;
                    if (fallback_loss < 0 || child.visits > fallback_visits) {
                        fallback_loss = id;
                        fallback_visits = child.visits;
                    }
                    continue;
                }
            }
            const double n_mc = static_cast<double>(child.visits);
            const double w_mc = static_cast<double>(child.visits - child.wins);
            double n_tot = n_mc + pw;
            const double pb_hi = packed_pb ? static_cast<double>(child.prior_bonus >> 8) : static_cast<double>(child.prior_bonus);
            double w_tot = w_mc + prior_base + prior_scale * pb_hi;
            if (use_rave) {
                const double an_v = static_cast<double>(av[child.move]);
                const double aw_v = static_cast<double>(aw[child.move]);
                const double inv = 1.0 / (1.0 + rb * an_v);
                n_tot += an_v * inv;
                w_tot += aw_v * inv;
            }
            double score = n_tot > 0.0 ? (w_tot / n_tot) : 0.5;
            if (use_pb) {
                const double lo = static_cast<double>(child.prior_bonus & 255U);
                const double denom_inv = (child.visits < 4096U)
                    ? static_cast<double>(isq[child.visits])
                    : (1.0 / (std::sqrt(n_mc) + 1.0));
                score += (lo * lo * pb_scale) * denom_inv;
            }
            if (score > best_score) {
                best_score = score;
                best = id;
            }
        }
        if (best < 0 && fallback_loss >= 0) return fallback_loss;
        if (best < 0) throw std::logic_error("Selection failed to choose a child.");
        return best;
    }

    for (int id = first; id < end; ++id) {
        if (id == limit && best >= 0) break;
        const Node& child = tree.arena[id];
        if (cfg.solver) {
            // Child is PROVEN_LOSS for opponent => immediate PROVEN_WIN for parent.
            if (child.proven_loss()) return id;
            // Child is PROVEN_WIN for opponent => proven losing move for parent; skip unless all lose.
            if (child.proven_win()) {
                if (limit < end) ++limit;
                if (fallback_loss < 0 || child.visits > fallback_visits) {
                    fallback_loss = id;
                    fallback_visits = child.visits;
                }
                continue;
            }
        }
        const double n_mc = static_cast<double>(child.visits);
        const double w_mc = static_cast<double>(child.visits - child.wins); // parent's wins
        const double amaf_n = use_rave ? static_cast<double>(av[child.move]) : 0.0;
        const double amaf_w = use_rave ? static_cast<double>(aw[child.move]) : 0.0;
        const bool has_amaf = use_rave && amaf_n > 0.0;
        double beta = 0.0;
        if (has_amaf) {
            beta = use_grave_formula
                ? amaf_n / (n_mc + amaf_n + cfg.rave_bias * n_mc * amaf_n)
                : classic_beta_val;
        }
        double score;
        if (cfg.thompson()) {
            if (cfg.policy == "legacy_ts") {
                const double mc_weight = n_mc / (1000.0 + n_mc);
                score = rng.sample_beta(mc_weight * w_mc + 1.0, mc_weight * child.wins + 1.0);
            } else if (use_grave_formula) {
                const double prior_p = (0.5 - 0.5 * cfg.prior_span) + cfg.prior_span * (child.prior_bonus * 0.001);
                const double n_eff_mc = n_mc + pw;
                const double w_eff_mc = w_mc + pw * prior_p;
                const bool from_ancestor = (amaf_base != parent.amaf_offset);
                const double amaf_cap = from_ancestor ? 32.0 : cfg.rave_k;
                const double q_amaf = has_amaf ? (amaf_w / amaf_n) : 0.5;
                const double k_amaf = has_amaf ? std::min(amaf_n / (1.0 + cfg.rave_bias * amaf_n), amaf_cap) : 0.0;
                const double eff_w = w_eff_mc + k_amaf * q_amaf;
                const double eff_l = (n_eff_mc - w_eff_mc) + k_amaf * (1.0 - q_amaf);
                score = rng.sample_beta(1.0 + eff_w, 1.0 + eff_l, cfg.fast_beta);
            } else {
                const double mc_weight = 1.0 - beta;
                const double eff_w = mc_weight * w_mc + (has_amaf ? beta * amaf_w : 0.0);
                const double eff_l = mc_weight * child.wins + (has_amaf ? beta * (amaf_n - amaf_w) : 0.0);
                score = rng.sample_beta(eff_w + 1.0, eff_l + 1.0);
            }
        } else {
            if (use_grave_formula) {
                const double prior_p = (0.5 - 0.5 * cfg.prior_span) + cfg.prior_span * (child.prior_bonus * 0.001);
                const double n_eff_mc = n_mc + pw;
                const double w_eff_mc = w_mc + pw * prior_p;
                const double q_amaf = has_amaf ? (amaf_w / amaf_n) : 0.5;
                const double k_amaf = has_amaf ? (amaf_n / (1.0 + cfg.rave_bias * amaf_n)) : 0.0;
                const double denom = n_eff_mc + k_amaf;
                const double q = denom > 0.0 ? (w_eff_mc + k_amaf * q_amaf) / denom : 0.5;
                score = (cfg.exploration > 0.0) ? (q + cfg.exploration * std::sqrt(log_parent / (n_mc + 1.0))) : q;
            } else if (child.visits == 0) {
                // Classic UCB / RAVE-UCB explores every unvisited child first (ordered by prior).
                score = 1e9 + child.prior_bonus;
            } else {
                double q = w_mc / n_mc;
                if (has_amaf) q = (1.0 - beta) * q + beta * (amaf_w / amaf_n);
                score = q + cfg.exploration * std::sqrt(log_parent / n_mc);
            }
        }
        if (score > best_score) {
            best_score = score;
            best = id;
        }
    }
    if (best < 0 && fallback_loss >= 0) return fallback_loss;
    if (best < 0) throw std::logic_error("Selection failed to choose a child.");
    return best;
}

std::uint64_t backpropagate(SearchTree& tree, const std::vector<Path>& path,
                            const std::vector<Action>& history, Colour winner, bool use_amaf,
                            bool use_solver = false) {
    std::uint64_t updates = 0;
    bool child_proven = false;
    const std::size_t last_idx = path.empty() ? 0 : path.size() - 1;
    for (std::size_t idx = path.size(); idx-- > 0;) {
        const auto& entry = path[idx];
        Node& node = tree.arena[entry.node];
        ++node.visits;
        if (winner == node.to_play) ++node.wins;
        if (use_amaf && node.amaf_offset >= 0) {
            std::uint32_t* av = &tree.amaf_visits[node.amaf_offset];
            std::uint32_t* aw = &tree.amaf_wins[node.amaf_offset];
            const bool won = (winner == node.to_play);
            for (std::size_t i = entry.start; i < history.size(); ++i) {
                if (history[i].player != node.to_play) continue;
                const int move = history[i].move;
                ++av[move];
                if (won) ++aw[move];
                ++updates;
            }
        }
        // Bottom-up MCTS-Solver propagation: skip parent child-scan unless child is proven.
        if (use_solver) {
            if (idx == last_idx) {
                child_proven = node.proven();
            } else if (child_proven) {
                if (node.proven()) {
                    child_proven = true;
                } else if (node.expanded() && node.child_count > 0) {
                    bool any_child_loss = false;
                    bool all_children_win = !node.truncated();
                    const int first = node.first_child;
                    const int end = first + node.child_count;
                    for (int cid = first; cid < end; ++cid) {
                        const Node& c = tree.arena[cid];
                        if (c.proven_loss()) {
                            any_child_loss = true;
                            break;
                        }
                        if (!c.proven_win()) all_children_win = false;
                    }
                    if (any_child_loss) {
                        node.state |= NODE_PROVEN_WIN;
                        child_proven = true;
                    } else if (all_children_win) {
                        node.state |= NODE_PROVEN_LOSS;
                        child_proven = true;
                    } else {
                        child_proven = false;
                    }
                } else {
                    child_proven = false;
                }
            }
        }
    }
    return updates;
}

struct WorkerResult {
    int id = 0;
    std::uint64_t seed = 0, iterations = 0, rave_updates = 0;
    std::uint64_t reused_nodes = 0, reused_visits = 0, dead_cells_pruned = 0, solver_cutoffs = 0;
    int nodes = 0, amaf_tables = 0;
    double seconds = 0;
    bool cap_reached = false, root_proven_win = false, root_proven_loss = false;
    std::array<std::uint64_t, MAX_CELLS> visits{}, wins{};
    std::array<std::int8_t, MAX_CELLS> proven{}; // +1: proven win for root, -1: proven loss for root
};

// Attempt to reuse the worker's previous search tree by matching 1 or 2 plies forward.
void prepare_worker_tree(SearchTree& tree, const Request& req, const Config& cfg,
                         int node_cap, int max_amaf_tables, WorkerResult& out) {
    if (cfg.tree_reuse && tree.valid && req.command == "CHANGE" &&
        tree.root_board.n == req.board.n && !tree.arena.empty()) {
        // Case A: 2 plies forward (our last move + opponent's reply).
        if (tree.last_decision_move >= 0 && req.last_move >= 0) {
            Board expected(req.board.n);
            expected.copy_from(tree.root_board);
            if (expected.colour[tree.last_decision_move] == EMPTY) {
                expected.play_unchecked(tree.last_decision_move, tree.root_player);
                if (expected.colour[req.last_move] == EMPTY) {
                    expected.play_unchecked(req.last_move, opposite(tree.root_player));
                    if (expected.same_stones(req.board)) {
                        const int c1 = tree.find_child(0, tree.last_decision_move);
                        const int c2 = c1 >= 0 ? tree.find_child(c1, req.last_move) : -1;
                        if (c2 >= 0 && tree.rebase_subtree(c2, req.board, req.player, node_cap, max_amaf_tables)) {
                            out.reused_nodes = tree.arena.size();
                            out.reused_visits = tree.arena[0].visits;
                            return;
                        }
                    }
                }
            }
        }
        // Case B: 1 ply forward (e.g. opponent moved right after a forced state).
        if (req.last_move >= 0) {
            Board expected(req.board.n);
            expected.copy_from(tree.root_board);
            if (expected.colour[req.last_move] == EMPTY) {
                expected.play_unchecked(req.last_move, tree.root_player);
                if (expected.same_stones(req.board)) {
                    const int c1 = tree.find_child(0, req.last_move);
                    if (c1 >= 0 && tree.rebase_subtree(c1, req.board, req.player, node_cap, max_amaf_tables)) {
                        out.reused_nodes = tree.arena.size();
                        out.reused_visits = tree.arena[0].visits;
                        return;
                    }
                }
            }
        }
    }
    tree.reset(req.board.cells);
    tree.arena.reserve(std::min(node_cap, 65536));
    Node root;
    root.move = -1;
    root.to_play = req.player;
    tree.arena.push_back(root);
    tree.root_board.copy_from(req.board);
    tree.root_player = req.player;
    tree.valid = true;
}

inline std::uint32_t adaptive_expand_threshold(int base_et, int used_nodes, int cap_nodes) {
    if (base_et <= 0 || cap_nodes <= 1024) return static_cast<std::uint32_t>(std::max(0, base_et));
    const std::int64_t u = used_nodes;
    const std::int64_t c = cap_nodes;
    if (u * 5 < c * 2) return static_cast<std::uint32_t>(base_et);
    if (u * 20 < c * 13) return static_cast<std::uint32_t>(base_et * 2);
    if (u * 5 < c * 4) return static_cast<std::uint32_t>(base_et * 4);
    if (u * 10 < c * 9) return static_cast<std::uint32_t>(base_et * 8);
    if (u * 25 < c * 24) return static_cast<std::uint32_t>(base_et * 16);
    return static_cast<std::uint32_t>(base_et * 32);
}

#if defined(__GNUC__) || defined(__clang__)
#define HEX_NOINLINE __attribute__((noinline))
#else
#define HEX_NOINLINE
#endif

HEX_NOINLINE bool compute_node_knowledge_local(SearchTree& tree, int node_id, const Request& req,
                                               const std::vector<Action>& history, Board& board,
                                               const Config& cfg, Clock::time_point deadline,
                                               HSearchWorkspace* ws) {
    Node& mnode = tree.arena[node_id];
    mnode.state |= NODE_KNOWLEDGE;
    board.copy_from(req.board);
    for (const auto& act : history) board.play_unchecked(act.move, act.player);
    IceFillIn kn_ice;
    if (cfg.ice) compute_ice_fillin(board, kn_ice);
    const Board& kboard = (cfg.ice && kn_ice.any_filled) ? kn_ice.filled : board;
    const Colour kp = mnode.to_play;
    const Colour ko = opposite(kp);
    const Colour kiw = (cfg.ice && kn_ice.any_filled) ? kboard.winner() : EMPTY;
    if (kiw == ko) {
        mnode.state |= (NODE_TERMINAL | NODE_PROVEN_LOSS);
        return true;
    }
    if (kiw == kp) {
        mnode.state |= (NODE_TERMINAL | NODE_PROVEN_WIN);
        return true;
    }
    int my_st = 0, opp_st = 0;
    for (int ci = 0; ci < kboard.cells; ++ci) {
        if (kboard.colour[ci] == kp) ++my_st;
        else if (kboard.colour[ci] == ko) ++opp_st;
    }
    const int min_s = std::max(2, (kboard.n - 3) / 2);
    const auto kn_dl = std::min(deadline, Clock::now() + std::chrono::microseconds(1200));
    if (opp_st >= min_s) {
        const auto op_hs = hsearch_analyze(kboard, ko, kn_dl, cfg.vc_edge3, cfg.kn_ops, ws, cfg.hs_empty_edge3);
        if (op_hs.has_vc || op_hs.mp_count < 0) {
            mnode.state |= NODE_PROVEN_LOSS;
            return true;
        }
        if (op_hs.mp_count > 0) {
            const int f0 = mnode.first_child;
            const int cc = mnode.child_count;
            int kept = 0;
            for (int ci = 0; ci < cc; ++ci) {
                if (op_hs.mustplay.test(tree.arena[f0 + ci].move)) ++kept;
            }
            if (kept == 0 && !mnode.truncated()) {
                mnode.state |= NODE_PROVEN_LOSS;
                return true;
            }
            if (kept > 0 && kept < cc) {
                for (int ci = 0; ci < cc; ++ci) {
                    if (!op_hs.mustplay.test(tree.arena[f0 + ci].move)) {
                        tree.arena[f0 + ci].state |= NODE_PROVEN_WIN;
                    }
                }
            }
        }
    }
    if (my_st >= min_s && Clock::now() < kn_dl) {
        const auto my_hs = hsearch_analyze(kboard, kp, kn_dl, cfg.vc_edge3, cfg.kn_ops, ws, cfg.hs_empty_edge3);
        if (my_hs.has_vc || my_hs.win_move >= 0) {
            if (my_hs.win_move >= 0) {
                const int f0 = mnode.first_child;
                const int cc = mnode.child_count;
                for (int ci = 0; ci < cc; ++ci) {
                    if (tree.arena[f0 + ci].move == my_hs.win_move) {
                        tree.arena[f0 + ci].state |= NODE_PROVEN_LOSS;
                        break;
                    }
                }
            }
            mnode.state |= NODE_PROVEN_WIN;
            return true;
        }
    }
    return false;
}

WorkerResult search_worker(SearchTree& tree, const Request& req, const Config& cfg, int worker,
                           std::uint64_t count, int node_cap, int max_amaf_tables,
                           Clock::time_point deadline,
                           int root_vc_mp_count = 0,
                           const CellBitSet* root_vc_mustplay = nullptr,
                           const CellBitSet* ab_losing = nullptr,
                           const Board* rollout_init_board = nullptr) {
    const auto begin = Clock::now();
    std::uint64_t position_hash = mixed(static_cast<std::uint64_t>(req.board.n));
    for (int m = 0; m < req.board.cells; ++m)
        position_hash = mixed(position_hash ^ (static_cast<std::uint64_t>(req.board.colour[m] + 1) * (m + 1)));
    WorkerResult result;
    result.id = worker;
    result.seed = mixed(cfg.seed ^ position_hash ^ mixed(static_cast<std::uint64_t>(req.turn)) ^
                        mixed(worker + 1) ^ mixed(static_cast<std::uint64_t>(req.player) + 123));
    FastRng rng(result.seed);

    prepare_worker_tree(tree, req, cfg, node_cap, max_amaf_tables, result);
    const std::uint64_t dead_before = tree.dead_pruned;

    // Expand root immediately if budget permits (so even 1 iteration uses root children).
    if (!tree.arena[0].expanded() && count > 0) {
        expand_node(tree, 0, req.board, req.last_move, cfg, node_cap, max_amaf_tables, rng, result.cap_reached);
    }
    // Apply proven VC-Mustplay & Alpha-Beta losing-move pruning at root (parity with shared-tree).
    if (tree.arena[0].expanded() &&
        ((root_vc_mp_count > 1 && root_vc_mustplay != nullptr) || (ab_losing != nullptr && ab_losing->any()))) {
        const int first = tree.arena[0].first_child;
        const int cnt = tree.arena[0].child_count;
        auto is_pruned = [&](int mv) -> bool {
            if (root_vc_mp_count > 1 && root_vc_mustplay != nullptr && !root_vc_mustplay->test(mv)) return true;
            if (ab_losing != nullptr && ab_losing->test(mv)) return true;
            return false;
        };
        int kept = 0;
        for (int i = 0; i < cnt; ++i) {
            if (!is_pruned(tree.arena[first + i].move)) ++kept;
        }
        if (kept > 0) {
            for (int i = 0; i < cnt; ++i) {
                if (is_pruned(tree.arena[first + i].move)) {
                    tree.arena[first + i].state |= NODE_PROVEN_WIN;
                }
            }
        }
    }

    std::vector<Action> history;
    std::vector<Path> path;
    history.reserve(static_cast<std::size_t>(req.board.cells));
    path.reserve(static_cast<std::size_t>(req.board.cells) + 1);
    Board board(req.board.n);

    const bool use_grave = cfg.grave();
    const bool use_rave = cfg.rave();
    const bool use_lgr = cfg.lgr;
    const bool use_bridge = cfg.bridge;
    const bool use_solver = cfg.solver;
    const bool use_pat_rollout = cfg.pat_rollout;
    const bool use_knowledge = cfg.knowledge && cfg.hsearch && cfg.solver && cfg.kn_thresh > 0;
    const int root_stones = req.board.cells - req.board.empty_count;
    const int min_kn_stones = std::max(4, req.board.n - 1);
    std::unique_ptr<HSearchWorkspace> kn_ws = use_knowledge ? std::make_unique<HSearchWorkspace>() : nullptr;
    const auto pat_w = use_pat_rollout ? build_pattern_weights(cfg.pat_temp) : std::array<float, 729>{};
    const Colour root_winner = req.board.winner();
#if defined(__SIZEOF_INT128__)
    const bool use_bb = cfg.bitboard && req.board.n <= 11;
    RolloutBoard128 root_rb, rb;
    if (use_bb) root_rb.init_from(rollout_init_board != nullptr ? *rollout_init_board : req.board);
#else
    const bool use_bb = false;
#endif
    const int check_stride = cfg.rollout_check;

    for (std::uint64_t iteration = 0; iteration < count; ++iteration) {
        if (use_solver && !cfg.explicit_iterations && tree.arena[0].proven()) break;
        if ((iteration & 63ULL) == 0ULL || iteration < 64ULL) {
            if (Clock::now() >= deadline) break;
        }
        const std::uint32_t cur_et = adaptive_expand_threshold(cfg.expand_threshold, static_cast<int>(tree.arena.size()), node_cap);
        history.clear();
        path.clear();
        path.push_back({0, 0});
        int current = 0;
        int last_move = req.last_move;
        Colour winner = root_winner;
        std::int32_t ref_amaf[2] = {-1, -1};

#if defined(__SIZEOF_INT128__)
        if (use_bb) {
            rb.copy_from(root_rb);
            bool ice_touched = false;
            while (winner == EMPTY) {
                const Node& node = tree.arena[current];
                if (current > 0 && use_solver && node.proven()) break;
                if (use_rave && node.amaf_offset >= 0) {
                    if (!use_grave || node.visits >= static_cast<std::uint32_t>(cfg.grave_ref) ||
                        ref_amaf[node.to_play] < 0) {
                        ref_amaf[node.to_play] = node.amaf_offset;
                    }
                }
                if (!node.expanded()) {
                    if (!node.terminal() && node.visits >= cur_et) {
                        board.copy_from(req.board);
                        for (const auto& act : history) board.play_unchecked(act.move, act.player);
                        if (expand_node(tree, current, board, last_move, cfg, node_cap, max_amaf_tables, rng, result.cap_reached,
                                        static_cast<int>(path.size()) - 1)) {
                            const Node& expanded_node = tree.arena[current];
                            if (use_rave && expanded_node.amaf_offset >= 0 &&
                                (!use_grave || ref_amaf[expanded_node.to_play] < 0)) {
                                ref_amaf[expanded_node.to_play] = expanded_node.amaf_offset;
                            }
                            if (expanded_node.child_count > 0) {
                                const std::int32_t amaf_src = use_grave ? ref_amaf[expanded_node.to_play] : expanded_node.amaf_offset;
                                const int child = select_child(tree, current, amaf_src, cfg, rng);
                                const Colour player = expanded_node.to_play;
                                const int move = tree.arena[child].move;
                                if (rb.play_tree_move(move, player)) ice_touched = true;
                                history.push_back({move, player});
                                last_move = move;
                                current = child;
                                path.push_back({current, history.size()});
                                winner = rb.check_win_after(player);
                            }
                        }
                    }
                    break;
                }
                if (node.child_count == 0) break;
                if (current > 0 && use_knowledge && (node.state & NODE_KNOWLEDGE) == 0 &&
                    node.child_count > 1 && node.visits >= static_cast<std::uint32_t>(cfg.kn_thresh) &&
                    (root_stones + static_cast<int>(history.size())) >= min_kn_stones) {
                    if (compute_node_knowledge_local(tree, current, req, history, board, cfg, deadline, kn_ws.get())) break;
                }
                const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
                const int child = select_child(tree, current, amaf_src, cfg, rng);
                const Colour player = node.to_play;
                const int move = tree.arena[child].move;
                if (rb.play_tree_move(move, player)) ice_touched = true;
                history.push_back({move, player});
                last_move = move;
                current = child;
                path.push_back({current, history.size()});
                winner = rb.check_win_after(player);
            }

            if (winner != EMPTY) {
                if (!ice_touched) {
                    Node& leaf = tree.arena[current];
                    leaf.state |= NODE_TERMINAL;
                    if (use_solver) leaf.state |= (winner == leaf.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
                }
            } else if (use_solver && tree.arena[current].proven()) {
                const Node& leaf = tree.arena[current];
                winner = leaf.proven_win() ? leaf.to_play : opposite(leaf.to_play);
                ++result.solver_cutoffs;
            }

            const std::size_t rollout_start = history.size();
            Colour player = tree.arena[current].to_play;
            int plies_since_check = 0;
            while (winner == EMPTY && rb.empty_count > 0) {
                int move = use_bridge ? bridge_save_bb(rb, last_move, player) : -1;
                if (move < 0 && use_lgr && last_move >= 0) {
                    const std::int16_t reply = tree.lgr[player][last_move];
                    if (reply >= 0 && rb.colour[reply] == EMPTY &&
                        (cfg.lgr_prob >= 1.0 || (cfg.lgr_prob == 0.75 ? ((rng.next_u64() & 3U) != 0) : (rng.next_uniform() < cfg.lgr_prob)))) {
                        move = reply;
                    }
                }
                if (move < 0 && use_pat_rollout) move = pattern_rollout_move_bb(rb, last_move, player, pat_w, rng);
                if (move < 0) move = rb.empty[rng.next_bounded(rb.empty_count)];
                rb.play_unchecked(move, player);
                history.push_back({move, player});
                last_move = move;
                const Colour moved = player;
                player = opposite(player);
                if (check_stride == 1) {
                    winner = rb.check_win_after(moved);
                } else if (check_stride > 1 && ++plies_since_check >= check_stride) {
                    plies_since_check = 0;
                    winner = rb.check_any_winner();
                }
            }
            if (winner == EMPTY) {
                winner = bitboard128_wins(rb.bb[RED], RED, *rb.topo) ? RED : BLUE;
            }
            if (use_lgr) {
                for (std::size_t i = rollout_start; i < history.size(); ++i) {
                    const int prev = (i > 0) ? history[i - 1].move : req.last_move;
                    if (prev < 0) continue;
                    const Colour p = history[i].player;
                    const auto m = static_cast<std::int16_t>(history[i].move);
                    if (p == winner) tree.lgr[p][prev] = m;
                    else if (tree.lgr[p][prev] == m) tree.lgr[p][prev] = -1;
                }
            }
            result.rave_updates += backpropagate(tree, path, history, winner, use_rave, use_solver);
            ++result.iterations;
            continue;
        }
#endif
        board.copy_from(req.board);
        while (winner == EMPTY) {
            const Node& node = tree.arena[current];
            // Never short-circuit at root (current == 0); always descend so root children accumulate stats.
            if (current > 0 && use_solver && node.proven()) break;
            if (use_rave && node.amaf_offset >= 0) {
                if (!use_grave || node.visits >= static_cast<std::uint32_t>(cfg.grave_ref) ||
                    ref_amaf[node.to_play] < 0) {
                    ref_amaf[node.to_play] = node.amaf_offset;
                }
            }
            if (!node.expanded()) {
                if (!node.terminal() && node.visits >= cur_et) {
                    if (expand_node(tree, current, board, last_move, cfg, node_cap, max_amaf_tables, rng, result.cap_reached,
                                    static_cast<int>(path.size()) - 1)) {
                        const Node& expanded_node = tree.arena[current];
                        if (use_rave && expanded_node.amaf_offset >= 0 &&
                            (!use_grave || ref_amaf[expanded_node.to_play] < 0)) {
                            ref_amaf[expanded_node.to_play] = expanded_node.amaf_offset;
                        }
                        if (expanded_node.child_count > 0) {
                            const std::int32_t amaf_src = use_grave ? ref_amaf[expanded_node.to_play] : expanded_node.amaf_offset;
                            const int child = select_child(tree, current, amaf_src, cfg, rng);
                            const Colour player = expanded_node.to_play;
                            const int move = tree.arena[child].move;
                            board.play_unchecked(move, player);
                            history.push_back({move, player});
                            last_move = move;
                            current = child;
                            path.push_back({current, history.size()});
                            winner = board.winner();
                        }
                    }
                }
                break;
            }
            if (node.child_count == 0) break;
            const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
            const int child = select_child(tree, current, amaf_src, cfg, rng);
            const Colour player = node.to_play;
            const int move = tree.arena[child].move;
            board.play_unchecked(move, player);
            history.push_back({move, player});
            last_move = move;
            current = child;
            path.push_back({current, history.size()});
            winner = board.winner();
        }

        if (winner != EMPTY) {
            Node& leaf = tree.arena[current];
            leaf.state |= NODE_TERMINAL;
            if (use_solver) {
                leaf.state |= (winner == leaf.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
            }
        } else if (use_solver && tree.arena[current].proven()) {
            const Node& leaf = tree.arena[current];
            winner = leaf.proven_win() ? leaf.to_play : opposite(leaf.to_play);
            ++result.solver_cutoffs;
        }

        const std::size_t rollout_start = history.size();
        Colour player = tree.arena[current].to_play;
        while (winner == EMPTY && board.empty_count > 0) {
            int move = use_bridge ? bridge_save(board, last_move, player) : -1;
            if (move < 0 && use_lgr && last_move >= 0) {
                const std::int16_t reply = tree.lgr[player][last_move];
                if (reply >= 0 && board.colour[reply] == EMPTY &&
                    (cfg.lgr_prob >= 1.0 || (cfg.lgr_prob == 0.75 ? ((rng.next_u64() & 3U) != 0) : (rng.next_uniform() < cfg.lgr_prob)))) {
                    move = reply;
                }
            }
            if (move < 0 && use_pat_rollout) move = pattern_rollout_move(board, last_move, player, pat_w, rng);
            if (move < 0) move = board.empty[rng.next_bounded(board.empty_count)];
            board.play_unchecked(move, player);
            history.push_back({move, player});
            winner = board.winner();
            last_move = move;
            player = opposite(player);
        }
        if (winner == EMPTY) throw std::logic_error("A full Hex board must have a winner.");

        // Update LGRF (Last-Good-Reply with Forgetting) from rollout continuations.
        if (use_lgr) {
            for (std::size_t i = rollout_start; i < history.size(); ++i) {
                const int prev = (i > 0) ? history[i - 1].move : req.last_move;
                if (prev < 0) continue;
                const Colour p = history[i].player;
                const auto m = static_cast<std::int16_t>(history[i].move);
                if (p == winner) {
                    tree.lgr[p][prev] = m;
                } else if (tree.lgr[p][prev] == m) {
                    tree.lgr[p][prev] = -1; // forget bad reply
                }
            }
        }

        result.rave_updates += backpropagate(tree, path, history, winner, use_rave, use_solver);
        ++result.iterations;
    }

    result.nodes = static_cast<int>(tree.arena.size());
    result.amaf_tables = tree.amaf_tables();
    result.dead_cells_pruned = tree.dead_pruned - dead_before;
    result.cap_reached = result.cap_reached || result.nodes >= node_cap;
    const Node& root = tree.arena[0];
    result.root_proven_win = root.proven_win();
    result.root_proven_loss = root.proven_loss();
    if (root.expanded() && root.first_child >= 0) {
        for (int i = 0; i < root.child_count; ++i) {
            const Node& child = tree.arena[root.first_child + i];
            result.visits[child.move] = child.visits;
            result.wins[child.move] = child.visits - child.wins;
            if (child.proven_loss()) result.proven[child.move] = 1;
            else if (child.proven_win()) result.proven[child.move] = -1;
        }
    }
    result.seconds = elapsed(begin);
    return result;
}

// Lock-free compact 24-byte shared MCTS node with packed 64-bit torn-free atomic stats.
struct SharedNode {
    static constexpr std::uint64_t STAT_MASK = (1ULL << 27) - 1ULL;
    static constexpr int WINS_SHIFT = 27;
    static constexpr int VLOSS_SHIFT = 54;
    static constexpr std::uint64_t VLOSS_ONE = 1ULL << VLOSS_SHIFT;

    std::atomic<std::uint64_t> stats{0}; // [0..26]=visits, [27..53]=wins, [54..63]=vloss
    std::int32_t first_child = -1;
    std::int32_t amaf_offset = -1;
    std::int16_t move = -1;
    std::uint16_t child_count = 0;
    std::uint16_t prior_bonus = 500;
    Colour to_play = RED;
    std::atomic<std::uint8_t> state{0};

    static inline std::uint64_t pack_stats(std::uint32_t v, std::uint32_t w, std::uint32_t vl = 0) {
        return (static_cast<std::uint64_t>(v) & STAT_MASK) |
               ((static_cast<std::uint64_t>(w) & STAT_MASK) << WINS_SHIFT) |
               (static_cast<std::uint64_t>(vl) << VLOSS_SHIFT);
    }
    inline std::uint32_t load_visits() const { return static_cast<std::uint32_t>(stats.load(std::memory_order_relaxed) & STAT_MASK); }
    inline std::uint32_t load_wins() const { return static_cast<std::uint32_t>((stats.load(std::memory_order_relaxed) >> WINS_SHIFT) & STAT_MASK); }
    inline std::uint32_t load_vloss() const { return static_cast<std::uint32_t>(stats.load(std::memory_order_relaxed) >> VLOSS_SHIFT); }
    inline void add_vloss() { stats.fetch_add(VLOSS_ONE, std::memory_order_relaxed); }
    inline void backprop_one(bool won, bool release_vloss) {
        const std::uint64_t inc = 1ULL + (won ? (1ULL << WINS_SHIFT) : 0ULL);
        const std::uint64_t delta = release_vloss ? (inc - VLOSS_ONE) : inc;
        stats.fetch_add(delta, std::memory_order_relaxed);
    }
    inline void add_batch(std::uint32_t dv, std::uint32_t dw) {
        const std::uint64_t delta = static_cast<std::uint64_t>(dv) | (static_cast<std::uint64_t>(dw) << WINS_SHIFT);
        stats.fetch_add(delta, std::memory_order_relaxed);
    }

    inline void init(std::int16_t mv, Colour tp, std::uint16_t prior, std::uint8_t st = 0) {
        move = mv;
        to_play = tp;
        prior_bonus = prior;
        first_child = -1;
        child_count = 0;
        amaf_offset = -1;
        stats.store(0, std::memory_order_relaxed);
        state.store(st, std::memory_order_relaxed);
    }
};
static_assert(sizeof(SharedNode) == 24, "Compact packed SharedNode must be 24 bytes.");

// Packed 64-bit atomic AMAF entry: low 32 bits = visits, high 32 bits = wins.
using AtomicAmaf = std::atomic<std::uint64_t>;

struct SharedSearchTree {
    int board_cells = 0;
    int amaf_stride = 0;
    int node_cap = 0;
    int max_amaf_tables = 0;
    std::size_t amaf_allocated = 0;
    std::unique_ptr<SharedNode[]> nodes;
    std::unique_ptr<AtomicAmaf[]> amaf;
    std::atomic<int> node_count{0};
    std::atomic<int> amaf_count{0};
    std::atomic<std::uint64_t> dead_pruned{0};
    std::atomic<bool> cap_reached{false};
    bool valid = false;
    Board root_board;
    Colour root_player = RED;
    int last_decision_move = -1;

    static inline int aligned_amaf_stride(int cells) {
        return (cells + 7) & ~7; // multiple of 8 uint64_t entries = 64-byte cache line boundary
    }

    void ensure_capacity(int want_nodes, int want_amaf_tables, int cells) {
        if (want_nodes > node_cap) {
            nodes.reset(new SharedNode[static_cast<std::size_t>(want_nodes)]);
            node_cap = want_nodes;
        }
        const int stride = aligned_amaf_stride(cells);
        const std::size_t need_amaf = static_cast<std::size_t>(want_amaf_tables) * static_cast<std::size_t>(stride);
        if (need_amaf > amaf_allocated && need_amaf > 0) {
            amaf.reset(new AtomicAmaf[need_amaf]);
            amaf_allocated = need_amaf;
        }
        max_amaf_tables = want_amaf_tables;
        board_cells = cells;
        amaf_stride = stride;
    }

    void reset(const Board& board, Colour player, int want_nodes, int want_amaf_tables) {
        ensure_capacity(want_nodes, want_amaf_tables, board.cells);
        node_count.store(1, std::memory_order_relaxed);
        amaf_count.store(0, std::memory_order_relaxed);
        dead_pruned.store(0, std::memory_order_relaxed);
        cap_reached.store(false, std::memory_order_relaxed);
        nodes[0].init(-1, player, 500, 0);
        root_board.copy_from(board);
        root_player = player;
        last_decision_move = -1;
        valid = true;
    }

    // Lock-free contiguous node range reservation (guaranteed <= active_node_cap).
    inline bool reserve_nodes(int want, int active_node_cap, int& first_out, int& got_out) {
        int cur = node_count.load(std::memory_order_relaxed);
        for (;;) {
            const int avail = active_node_cap - cur;
            if (avail <= 0) {
                cap_reached.store(true, std::memory_order_relaxed);
                return false;
            }
            const int take = std::min(want, avail);
            if (node_count.compare_exchange_weak(cur, cur + take, std::memory_order_relaxed)) {
                first_out = cur;
                got_out = take;
                if (take < want) cap_reached.store(true, std::memory_order_relaxed);
                return true;
            }
        }
    }

    // Lock-free cache-line-aligned AMAF slice allocation.
    inline std::int32_t allocate_amaf(int active_amaf_cap) {
        if (active_amaf_cap <= 0 || !amaf) return -1;
        int cur = amaf_count.load(std::memory_order_relaxed);
        for (;;) {
            if (cur >= active_amaf_cap) return -1;
            if (amaf_count.compare_exchange_weak(cur, cur + 1, std::memory_order_relaxed)) {
                const std::int32_t off = static_cast<std::int32_t>(cur * amaf_stride);
                for (int i = 0; i < board_cells; ++i) {
                    amaf[off + i].store(0ULL, std::memory_order_relaxed);
                }
                return off;
            }
        }
    }

    int find_child(int parent_id, int move) const {
        if (parent_id < 0 || parent_id >= node_count.load(std::memory_order_relaxed)) return -1;
        const SharedNode& p = nodes[parent_id];
        if ((p.state.load(std::memory_order_relaxed) & NODE_EXPANDED) == 0 || p.first_child < 0) return -1;
        for (int i = 0; i < p.child_count; ++i) {
            if (nodes[p.first_child + i].move == move) return p.first_child + i;
        }
        return -1;
    }

    // Single-threaded subtree compaction across turns (called before worker threads spawn).
    bool rebase_subtree(int sub_root, const Board& new_board, Colour new_player, int active_node_cap, int active_amaf_cap) {
        const int cur_nodes = node_count.load(std::memory_order_relaxed);
        if (sub_root < 0 || sub_root >= cur_nodes) return false;
        struct SnapNode {
            std::int16_t move;
            Colour to_play;
            std::uint8_t state;
            std::uint32_t visits, wins;
            std::int32_t first_child;
            std::uint16_t child_count, prior_bonus;
            std::int32_t amaf_offset;
        };
        std::vector<SnapNode> compacted;
        std::vector<std::uint64_t> new_amaf;
        std::vector<int> old_queue;
        compacted.reserve(std::min(cur_nodes, active_node_cap));
        old_queue.reserve(1024);

        auto snapshot_of = [&](int id) -> SnapNode {
            const SharedNode& s = nodes[id];
            std::uint8_t st = static_cast<std::uint8_t>(s.state.load(std::memory_order_relaxed) & (~(NODE_EXPANDING | NODE_KNOWLEDGE)));
            const std::uint64_t packed = s.stats.load(std::memory_order_relaxed);
            const auto v = static_cast<std::uint32_t>(packed & SharedNode::STAT_MASK);
            const auto w = static_cast<std::uint32_t>((packed >> SharedNode::WINS_SHIFT) & SharedNode::STAT_MASK);
            return {s.move, s.to_play, st, v, w, -1, 0, s.prior_bonus, -1};
        };

        SnapNode root_snap = snapshot_of(sub_root);
        // Never reuse a truncated root that may be missing legal children.
        if ((root_snap.state & NODE_TRUNCATED) != 0) return false;
        root_snap.move = -1;
        if ((root_snap.state & NODE_TERMINAL) == 0) {
            root_snap.state &= static_cast<std::uint8_t>(~(NODE_EXPANDED | NODE_PROVEN_WIN | NODE_PROVEN_LOSS | NODE_TRUNCATED));
        } else {
            root_snap.state &= static_cast<std::uint8_t>(~NODE_EXPANDED);
        }
        compacted.push_back(root_snap);
        old_queue.push_back(sub_root);
        int amaf_used = 0;
        const int stride = aligned_amaf_stride(new_board.cells);
        const bool collapse_cold = (cur_nodes * 2 > active_node_cap);

        for (std::size_t qi = 0; qi < old_queue.size(); ++qi) {
            const int old_id = old_queue[qi];
            const SharedNode& old_n = nodes[old_id];
            const std::uint8_t old_st = old_n.state.load(std::memory_order_relaxed);
            if (old_n.amaf_offset >= 0 && amaf_used < active_amaf_cap && amaf) {
                const auto off = static_cast<std::int32_t>(amaf_used * stride);
                new_amaf.resize(static_cast<std::size_t>(off + stride), 0ULL);
                for (int k = 0; k < board_cells; ++k) {
                    new_amaf[off + k] = amaf[old_n.amaf_offset + k].load(std::memory_order_relaxed);
                }
                compacted[qi].amaf_offset = off;
                ++amaf_used;
            }
            const bool is_cold_internal = collapse_cold && qi > 0 &&
                (old_st & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) == 0 &&
                compacted[qi].visits <= 4U;
            if (!is_cold_internal && (old_st & NODE_EXPANDED) != 0 && old_n.child_count > 0 &&
                static_cast<int>(compacted.size()) + old_n.child_count <= active_node_cap) {
                const auto first = static_cast<std::int32_t>(compacted.size());
                compacted[qi].first_child = first;
                compacted[qi].child_count = old_n.child_count;
                compacted[qi].state |= NODE_EXPANDED;
                if ((old_st & NODE_TRUNCATED) != 0) compacted[qi].state |= NODE_TRUNCATED;
                for (int c = 0; c < old_n.child_count; ++c) {
                    const int old_child = old_n.first_child + c;
                    SnapNode ch = snapshot_of(old_child);
                    if ((ch.state & NODE_EXPANDED) != 0) {
                        ch.state &= static_cast<std::uint8_t>(~(NODE_EXPANDED | NODE_PROVEN_WIN | NODE_PROVEN_LOSS | NODE_TRUNCATED));
                    }
                    compacted.push_back(ch);
                    old_queue.push_back(old_child);
                }
            } else if ((old_st & NODE_EXPANDED) == 0 && (old_st & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) {
                compacted[qi].state = static_cast<std::uint8_t>(old_st & (~NODE_EXPANDING));
            }
        }
        // Bottom-up proven-flag recomputation for 100% parent-child consistency.
        for (std::size_t idx = compacted.size(); idx-- > 0;) {
            auto& nd = compacted[idx];
            if ((nd.state & NODE_EXPANDED) == 0 || nd.child_count == 0) continue;
            bool any_child_loss = false;
            bool all_children_win = (nd.state & NODE_TRUNCATED) == 0;
            for (int c = 0; c < nd.child_count; ++c) {
                const std::uint8_t cst = compacted[nd.first_child + c].state;
                if ((cst & NODE_PROVEN_LOSS) != 0) { any_child_loss = true; break; }
                if ((cst & NODE_PROVEN_WIN) == 0) all_children_win = false;
            }
            if (any_child_loss) nd.state |= NODE_PROVEN_WIN;
            else if (all_children_win) nd.state |= NODE_PROVEN_LOSS;
        }

        ensure_capacity(active_node_cap, active_amaf_cap, new_board.cells);
        for (std::size_t i = 0; i < compacted.size(); ++i) {
            const auto& s = compacted[i];
            nodes[i].move = s.move;
            nodes[i].to_play = s.to_play;
            nodes[i].first_child = s.first_child;
            nodes[i].child_count = s.child_count;
            nodes[i].prior_bonus = s.prior_bonus;
            nodes[i].amaf_offset = s.amaf_offset;
            nodes[i].stats.store(SharedNode::pack_stats(s.visits, s.wins, 0U), std::memory_order_relaxed);
            nodes[i].state.store(s.state, std::memory_order_relaxed);
        }
        for (std::size_t k = 0; k < new_amaf.size(); ++k) {
            amaf[k].store(new_amaf[k], std::memory_order_relaxed);
        }
        node_count.store(static_cast<int>(compacted.size()), std::memory_order_relaxed);
        amaf_count.store(amaf_used, std::memory_order_relaxed);
        cap_reached.store(false, std::memory_order_relaxed);
        root_board.copy_from(new_board);
        root_player = new_player;
        valid = true;
        return true;
    }
};

// Lock-free expansion of a SharedNode via atomic NODE_EXPANDING claim & release-store publish.
bool expand_node_shared(SharedSearchTree& tree, int node_id, const Board& board, int last_move,
                        const Config& cfg, int active_node_cap, int active_amaf_cap,
                        FastRng& rng, int depth = 0) {
    SharedNode& node = tree.nodes[node_id];
    const std::uint8_t cur_st = node.state.load(std::memory_order_acquire);
    if ((cur_st & NODE_EXPANDED) != 0) return true;
    if ((cur_st & (NODE_EXPANDING | NODE_TERMINAL | NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) return false;

    const Colour w = board.winner();
    if (w != EMPTY || board.empty_count == 0) {
        std::uint8_t flags = NODE_TERMINAL;
        if (cfg.solver && w != EMPTY) flags |= (w == node.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
        node.state.fetch_or(flags, std::memory_order_release);
        return false;
    }
    // Atomically claim exclusive right to expand this node (other threads proceed directly to rollout).
    const std::uint8_t prev = node.state.fetch_or(NODE_EXPANDING, std::memory_order_acq_rel);
    if ((prev & (NODE_EXPANDED | NODE_EXPANDING | NODE_TERMINAL | NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) {
        return (prev & NODE_EXPANDED) != 0;
    }

    const Colour player = node.to_play;
    const Colour opp = opposite(player);
    IceFillIn node_ice;
    const bool use_node_ice = cfg.ice && cfg.prune_dead && (depth <= cfg.ice_depth || board.empty_count <= 40);
    if (use_node_ice) {
        compute_ice_fillin(board, node_ice);
        if (cfg.solver && node_id > 0 && node_ice.any_filled) {
            const Colour iw = node_ice.filled.winner();
            if (iw == opp) {
                node.state.store(NODE_TERMINAL | NODE_PROVEN_LOSS, std::memory_order_release);
                return false;
            }
            if (iw == player) {
                node.state.store(NODE_TERMINAL | NODE_PROVEN_WIN, std::memory_order_release);
                return false;
            }
        }
    }
    const Board& eboard = (use_node_ice && node_ice.any_filled) ? node_ice.filled : board;
    // Exact Disjoint-Carrier VC-Solver inside the shared tree (proves wins/losses 10-15 plies early).
    if (cfg.solver && node_id > 0 &&
        (eboard.cells - eboard.empty_count >= eboard.n) &&
        (depth <= 3 || eboard.empty_count <= 32)) {
        if (has_disjoint_vc_win(eboard, opp, nullptr, cfg.vc_edge3, cfg.vc_semi)) {
            node.state.store(NODE_TERMINAL | NODE_PROVEN_LOSS, std::memory_order_release);
            return false;
        }
        if (has_disjoint_vc_win(eboard, player, nullptr, cfg.vc_edge3, cfg.vc_semi)) {
            node.state.store(NODE_TERMINAL | NODE_PROVEN_WIN, std::memory_order_release);
            return false;
        }
    }
    // MCTS-Solver tactical expansion (1-ply win, >=2 opp threats loss, 1 opp threat mustplay).
    if (cfg.solver && (node_id > 0 || cfg.tactics) &&
        (eboard.cells - eboard.empty_count >= 2 * eboard.n - 3)) {
        const int win_move = tactical(eboard, player);
        if (win_move >= 0) {
            int first = -1, got = 0;
            if (tree.reserve_nodes(1, active_node_cap, first, got)) {
                tree.nodes[first].init(static_cast<std::int16_t>(win_move), opp, 1000, NODE_TERMINAL | NODE_PROVEN_LOSS);
                node.first_child = first;
                node.child_count = 1;
                if (cfg.rave() && node.amaf_offset < 0) node.amaf_offset = tree.allocate_amaf(active_amaf_cap);
                node.state.store(NODE_EXPANDED | NODE_PROVEN_WIN, std::memory_order_release);
                return true;
            }
            node.state.store(NODE_PROVEN_WIN, std::memory_order_release);
            return false;
        }
        int block_move = -1;
        const int opp_threats = count_threats(eboard, opp, block_move);
        if (opp_threats >= 2) {
            node.state.store(NODE_PROVEN_LOSS, std::memory_order_release);
            return false;
        }
        if (opp_threats == 1) {
            int first = -1, got = 0;
            if (tree.reserve_nodes(1, active_node_cap, first, got)) {
                tree.nodes[first].init(static_cast<std::int16_t>(block_move), opp, 990, 0);
                node.first_child = first;
                node.child_count = 1;
                if (cfg.rave() && node.amaf_offset < 0) node.amaf_offset = tree.allocate_amaf(active_amaf_cap);
                node.state.store(NODE_EXPANDED, std::memory_order_release);
                return true;
            }
            node.state.fetch_and(static_cast<std::uint8_t>(~NODE_EXPANDING), std::memory_order_release);
            return false;
        }
    }

    std::array<std::pair<std::uint16_t, int>, MAX_CELLS> candidates;
    int cand_count = 0;
    const int save_move = cfg.bridge ? bridge_save(eboard, last_move, player) : -1;
    TwoDistPotential td_storage;
    const TwoDistPotential* td_ptr = nullptr;
    ElectricalPotential elec_storage;
    const ElectricalPotential* elec_ptr = nullptr;
    if (cfg.ordering && cfg.two_dist && depth <= 4) {
        td_storage = compute_two_distance_potential(eboard);
        td_ptr = &td_storage;
        if (cfg.elec && depth <= 2) {
            elec_storage = compute_electrical_potential(eboard);
            elec_ptr = &elec_storage;
        }
    }
    bool elec_behind = false;
    if (cfg.elec_val && elec_ptr != nullptr) {
        const double g_my = static_cast<double>(elec_ptr->conductance[player]);
        const double g_opp = static_cast<double>(elec_ptr->conductance[opp]);
        if (std::log((g_my + 1e-4) / (g_opp + 1e-4)) < -0.35) elec_behind = true;
    }
    std::uint64_t local_dead = 0;
    if (cfg.prune_dead) {
        CellBitSet vuln_mask;
        vuln_mask.clear();
        if (use_node_ice && cfg.ice_vuln) compute_ice_vulnerable(eboard, player, vuln_mask);
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            if (use_node_ice) {
                if (eboard.colour[m] != EMPTY || vuln_mask.test(m)) {
                    ++local_dead;
                    continue;
                }
            } else if (is_dead_cell(board, m)) {
                ++local_dead;
                continue;
            }
            const std::uint16_t prior = cfg.ordering ? compute_prior_bonus(eboard, m, player, last_move, save_move, td_ptr, cfg.pat_prior, elec_ptr) : 500;
            candidates[cand_count++] = {prior, m};
        }
    }
    if (local_dead > 0) tree.dead_pruned.fetch_add(local_dead, std::memory_order_relaxed);
    if (cand_count == 0) {
        for (int i = 0; i < board.empty_count; ++i) {
            const int m = board.empty[i];
            const std::uint16_t prior = cfg.ordering ? compute_prior_bonus(board, m, player, last_move, save_move, td_ptr, cfg.pat_prior, elec_ptr) : 500;
            candidates[cand_count++] = {prior, m};
        }
    }
    for (int i = cand_count - 1; i > 0; --i) {
        const int j = rng.next_bounded(i + 1);
        std::swap(candidates[i], candidates[j]);
    }
    int first = -1, got = 0;
    if (!tree.reserve_nodes(cand_count, active_node_cap, first, got)) {
        node.state.fetch_and(static_cast<std::uint8_t>(~NODE_EXPANDING), std::memory_order_release);
        return false;
    }
    const bool truncated = got < cand_count;
    if ((truncated || cfg.prog_widen) && cfg.ordering) {
        std::stable_sort(candidates.begin(), candidates.begin() + cand_count,
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        if (cfg.tenuki && cfg.prog_widen && last_move >= 0 && depth <= 2 && got > cfg.pw_min && cfg.pw_min >= 8) {
            const int target_far = elec_behind ? std::min(6, cfg.pw_min / 2) : 4;
            int far_in_top = 0;
            for (int i = 0; i < cfg.pw_min; ++i) {
                if (hex_grid_dist(candidates[i].second, last_move, board.n) >= 3) ++far_in_top;
            }
            int dst = cfg.pw_min - 1;
            const int min_dst = cfg.pw_min - target_far;
            for (int src = cfg.pw_min; src < got && far_in_top < target_far && dst >= min_dst; ++src) {
                if (hex_grid_dist(candidates[src].second, last_move, board.n) >= 3) {
                    while (dst >= min_dst && hex_grid_dist(candidates[dst].second, last_move, board.n) >= 3) --dst;
                    if (dst < min_dst) break;
                    std::swap(candidates[dst--], candidates[src]);
                    ++far_in_top;
                }
            }
        }
    }
    if (cfg.pat12_pb) pack_pat12_priors(eboard, candidates, got, player, last_move, save_move, cfg.pat12_temp);
    for (int i = 0; i < got; ++i) {
        tree.nodes[first + i].init(static_cast<std::int16_t>(candidates[i].second), opp, candidates[i].first, 0);
    }
    node.first_child = first;
    node.child_count = static_cast<std::uint16_t>(got);
    if (cfg.rave() && node.amaf_offset < 0) node.amaf_offset = tree.allocate_amaf(active_amaf_cap);
    std::uint8_t pub = NODE_EXPANDED | (truncated ? NODE_TRUNCATED : 0U) | (elec_behind ? NODE_ELEC_BEHIND : 0U);
    node.state.store(pub, std::memory_order_release);
    return true;
}

int select_child_shared(const SharedSearchTree& tree, int parent_id, std::int32_t amaf_base,
                        const Config& cfg, FastRng& rng) {
    const SharedNode& parent = tree.nodes[parent_id];
    if (parent.child_count == 0) throw std::logic_error("Selection on an empty shared node.");
    const bool use_rave = cfg.rave() && amaf_base >= 0 && tree.amaf;
    const AtomicAmaf* amaf_tbl = use_rave ? &tree.amaf[amaf_base] : nullptr;
    const bool use_grave_formula = cfg.rave_bias > 0.0;
    const std::uint64_t parent_st64 = (cfg.thompson() && use_grave_formula && !cfg.prog_widen) ? 0ULL : parent.stats.load(std::memory_order_relaxed);
    const std::uint32_t parent_v = static_cast<std::uint32_t>(parent_st64 & SharedNode::STAT_MASK);
    const double log_parent = (cfg.thompson() || cfg.exploration <= 0.0) ? 0.0 : std::log(static_cast<double>(parent_v) + 1.0);
    const double classic_beta_val = use_rave && !use_grave_formula ? classic_rave_beta(parent_v, cfg) : 0.0;
    const double pw = cfg.prior_weight;
    const bool from_ancestor = use_rave && (amaf_base != parent.amaf_offset);
    const double amaf_cap = from_ancestor ? 32.0 : cfg.rave_k;

    int best = -1;
    double best_score = -std::numeric_limits<double>::infinity();
    int fallback_loss = -1;
    std::uint32_t fallback_visits = 0;
    const int first = parent.first_child;
    const int end = first + parent.child_count;
    int limit = end;
    if (cfg.prog_widen && static_cast<int>(parent.child_count) > cfg.pw_min) {
        double mult = 1.0;
        if (cfg.swindle && parent_v >= 32U) {
            const std::uint32_t parent_w = static_cast<std::uint32_t>((parent_st64 >> SharedNode::WINS_SHIFT) & SharedNode::STAT_MASK);
            if (static_cast<double>(parent_w) < 0.30 * static_cast<double>(parent_v)) mult = 1.5;
        }
        if (cfg.elec_val && (parent.state.load(std::memory_order_relaxed) & NODE_ELEC_BEHIND) != 0) mult = 1.5;
        const double k_val = mult * cfg.pw_c * std::sqrt(static_cast<double>(parent_v) + 1.0);
        const int k = std::max(static_cast<int>(cfg.pw_min * mult), static_cast<int>(k_val));
        if (k < static_cast<int>(parent.child_count)) limit = first + k;
    }

    if (!cfg.thompson() && use_grave_formula && cfg.exploration <= 0.0) {
        const double prior_base = pw * (0.5 - 0.5 * cfg.prior_span);
        const bool packed_pb = cfg.pat12_pb;
        const bool use_pb = (packed_pb && cfg.pb_c > 0.0);
        const double prior_scale = pw * cfg.prior_span * (packed_pb ? (1.0 / 255.0) : 0.001);
        const double rb = cfg.rave_bias;
        const double pb_scale = cfg.pb_c * (1.0 / (255.0 * 255.0));
        const float* isq = use_pb ? inv_sqrt_p1_lut() : nullptr;
        for (int id = first; id < end; ++id) {
            if (id == limit && best >= 0) break;
            const SharedNode& child = tree.nodes[id];
            const std::uint64_t st64 = child.stats.load(std::memory_order_relaxed);
            const std::uint32_t n_raw = static_cast<std::uint32_t>(st64 & SharedNode::STAT_MASK);
            if (cfg.solver) {
                const std::uint8_t cst = child.state.load(std::memory_order_relaxed);
                if ((cst & NODE_PROVEN_LOSS) != 0) return id;
                if ((cst & NODE_PROVEN_WIN) != 0) {
                    if (limit < end) ++limit;
                    if (fallback_loss < 0 || n_raw > fallback_visits) {
                        fallback_loss = id;
                        fallback_visits = n_raw;
                    }
                    continue;
                }
            }
            const std::uint32_t w_child = static_cast<std::uint32_t>((st64 >> SharedNode::WINS_SHIFT) & SharedNode::STAT_MASK);
            const std::uint32_t vl = static_cast<std::uint32_t>(st64 >> SharedNode::VLOSS_SHIFT);
            const std::uint32_t w_parent_raw = (n_raw >= w_child) ? (n_raw - w_child) : 0U;
            const double n_mc = static_cast<double>(n_raw) + 2.0 * static_cast<double>(vl);
            const double w_mc = static_cast<double>(w_parent_raw);
            double n_tot = n_mc + pw;
            const double pb_hi = packed_pb ? static_cast<double>(child.prior_bonus >> 8) : static_cast<double>(child.prior_bonus);
            double w_tot = w_mc + prior_base + prior_scale * pb_hi;
            if (use_rave) {
                const std::uint64_t ae = amaf_tbl[child.move].load(std::memory_order_relaxed);
                const double an = static_cast<double>(static_cast<std::uint32_t>(ae));
                const double aw = static_cast<double>(static_cast<std::uint32_t>(ae >> 32));
                const double inv = 1.0 / (1.0 + rb * an);
                n_tot += an * inv;
                w_tot += aw * inv;
            }
            double score = n_tot > 0.0 ? (w_tot / n_tot) : 0.5;
            if (use_pb) {
                const double lo = static_cast<double>(child.prior_bonus & 255U);
                const std::uint32_t nv = n_raw + 2U * vl;
                const double denom_inv = (nv < 4096U)
                    ? static_cast<double>(isq[nv])
                    : (1.0 / (std::sqrt(n_mc) + 1.0));
                score += (lo * lo * pb_scale) * denom_inv;
            }
            if (score > best_score) {
                best_score = score;
                best = id;
            }
        }
        if (best < 0 && fallback_loss >= 0) return fallback_loss;
        if (best < 0) throw std::logic_error("Selection failed to choose a shared child.");
        return best;
    }

    for (int id = first; id < end; ++id) {
        if (id == limit && best >= 0) break;
        const SharedNode& child = tree.nodes[id];
        const std::uint64_t st64 = child.stats.load(std::memory_order_relaxed);
        const std::uint32_t n_raw = static_cast<std::uint32_t>(st64 & SharedNode::STAT_MASK);
        if (cfg.solver) {
            const std::uint8_t cst = child.state.load(std::memory_order_relaxed);
            if ((cst & NODE_PROVEN_LOSS) != 0) return id;
            if ((cst & NODE_PROVEN_WIN) != 0) {
                if (limit < end) ++limit;
                if (fallback_loss < 0 || n_raw > fallback_visits) {
                    fallback_loss = id;
                    fallback_visits = n_raw;
                }
                continue;
            }
        }
        const std::uint32_t w_child = static_cast<std::uint32_t>((st64 >> SharedNode::WINS_SHIFT) & SharedNode::STAT_MASK);
        const std::uint32_t vl = static_cast<std::uint32_t>(st64 >> SharedNode::VLOSS_SHIFT);
        const std::uint32_t w_parent_raw = (n_raw >= w_child) ? (n_raw - w_child) : 0U;
        // Virtual loss penalizes in-flight branches so threads diversify across distinct moves.
        const double n_mc = static_cast<double>(n_raw) + 2.0 * static_cast<double>(vl);
        const double w_mc = static_cast<double>(w_parent_raw);
        std::uint32_t an_raw = 0, aw_raw = 0;
        if (use_rave) {
            const std::uint64_t ae = amaf_tbl[child.move].load(std::memory_order_relaxed);
            an_raw = static_cast<std::uint32_t>(ae);
            aw_raw = static_cast<std::uint32_t>(ae >> 32);
        }
        const double amaf_n = static_cast<double>(an_raw);
        const double amaf_w = static_cast<double>(aw_raw);
        const bool has_amaf = use_rave && an_raw > 0U;
        double beta = 0.0;
        if (has_amaf) {
            beta = use_grave_formula
                ? amaf_n / (n_mc + amaf_n + cfg.rave_bias * n_mc * amaf_n)
                : classic_beta_val;
        }
        double score;
        if (cfg.thompson()) {
            if (cfg.policy == "legacy_ts") {
                const double mc_weight = n_mc / (1000.0 + n_mc);
                score = rng.sample_beta(mc_weight * w_mc + 1.0, mc_weight * (n_mc - w_mc) + 1.0);
            } else if (use_grave_formula) {
                const double prior_p = (0.5 - 0.5 * cfg.prior_span) + cfg.prior_span * (child.prior_bonus * 0.001);
                const double n_eff_mc = n_mc + pw;
                const double w_eff_mc = w_mc + pw * prior_p;
                const double q_amaf = has_amaf ? (amaf_w / amaf_n) : 0.5;
                const double k_amaf = has_amaf ? std::min(amaf_n / (1.0 + cfg.rave_bias * amaf_n), amaf_cap) : 0.0;
                const double eff_w = w_eff_mc + k_amaf * q_amaf;
                const double eff_l = (n_eff_mc - w_eff_mc) + k_amaf * (1.0 - q_amaf);
                score = rng.sample_beta(1.0 + eff_w, 1.0 + eff_l, cfg.fast_beta);
            } else {
                const double mc_weight = 1.0 - beta;
                const double eff_w = mc_weight * w_mc + (has_amaf ? beta * amaf_w : 0.0);
                const double eff_l = mc_weight * (n_mc - w_mc) + (has_amaf ? beta * (amaf_n - amaf_w) : 0.0);
                score = rng.sample_beta(eff_w + 1.0, eff_l + 1.0);
            }
        } else {
            if (use_grave_formula) {
                const double prior_p = (0.5 - 0.5 * cfg.prior_span) + cfg.prior_span * (child.prior_bonus * 0.001);
                const double n_eff_mc = n_mc + pw;
                const double w_eff_mc = w_mc + pw * prior_p;
                const double q_amaf = has_amaf ? (amaf_w / amaf_n) : 0.5;
                const double k_amaf = has_amaf ? (amaf_n / (1.0 + cfg.rave_bias * amaf_n)) : 0.0;
                const double denom = n_eff_mc + k_amaf;
                const double q = denom > 0.0 ? (w_eff_mc + k_amaf * q_amaf) / denom : 0.5;
                score = (cfg.exploration > 0.0) ? (q + cfg.exploration * std::sqrt(log_parent / (n_mc + 1.0))) : q;
            } else if (n_raw == 0 && vl == 0) {
                score = 1e9 + child.prior_bonus;
            } else {
                const double denom = n_mc > 0.0 ? n_mc : 1.0;
                double q = w_mc / denom;
                if (has_amaf) q = (1.0 - beta) * q + beta * (amaf_w / amaf_n);
                score = q + cfg.exploration * std::sqrt(log_parent / denom);
            }
        }
        if (score > best_score) {
            best_score = score;
            best = id;
        }
    }
    if (best < 0 && fallback_loss >= 0) return fallback_loss;
    if (best < 0) throw std::logic_error("Selection failed to choose a shared child.");
    return best;
}

#if defined(__SIZEOF_INT128__)
// Worker-private L1 batch buffer (~17 KB) for root + all-depth hot AMAF and root visit counters.
struct LocalSharedBatch {
    static constexpr int NUM_SLOTS = 32; // slot 0 dedicated to root; slots 1..31 direct-mapped for all depths >= 1
    static constexpr std::uint16_t FLUSH_THRESH = 16;

    struct Slot {
        std::int32_t amaf_offset = -1;
        std::uint16_t pending = 0;
        U128 dirty = 0;
        std::array<std::uint16_t, 128> dv{};
        std::array<std::uint16_t, 128> dw{};
    };

    std::uint32_t root_dv = 0;
    std::uint32_t root_dw = 0;
    std::array<Slot, NUM_SLOTS> slots{};

    inline void flush_root(SharedSearchTree& tree) {
        if (root_dv > 0) {
            tree.nodes[0].add_batch(root_dv, root_dw);
            root_dv = 0;
            root_dw = 0;
        }
    }

    inline void flush_slot(Slot& s, SharedSearchTree& tree) {
        if (s.amaf_offset < 0 || s.dirty == 0 || !tree.amaf) {
            s.pending = 0;
            s.dirty = 0;
            return;
        }
        AtomicAmaf* tbl = &tree.amaf[s.amaf_offset];
        std::uint64_t lo = static_cast<std::uint64_t>(s.dirty);
        while (lo) {
            const int c = __builtin_ctzll(lo);
            lo &= lo - 1ULL;
            const std::uint64_t delta = static_cast<std::uint64_t>(s.dv[c]) | (static_cast<std::uint64_t>(s.dw[c]) << 32);
            tbl[c].fetch_add(delta, std::memory_order_relaxed);
            s.dv[c] = 0;
            s.dw[c] = 0;
        }
        std::uint64_t hi = static_cast<std::uint64_t>(s.dirty >> 64);
        while (hi) {
            const int c = 64 + __builtin_ctzll(hi);
            hi &= hi - 1ULL;
            const std::uint64_t delta = static_cast<std::uint64_t>(s.dv[c]) | (static_cast<std::uint64_t>(s.dw[c]) << 32);
            tbl[c].fetch_add(delta, std::memory_order_relaxed);
            s.dv[c] = 0;
            s.dw[c] = 0;
        }
        s.dirty = 0;
        s.pending = 0;
    }

    inline std::uint64_t accumulate(int slot_idx, std::int32_t offset, U128 mask, bool won, SharedSearchTree& tree) {
        Slot& s = slots[slot_idx];
        if (s.amaf_offset != offset) {
            if (s.amaf_offset >= 0 && s.dirty != 0) flush_slot(s, tree);
            s.amaf_offset = offset;
        }
        const std::uint16_t w_inc = won ? 1U : 0U;
        std::uint64_t cnt = 0;
        std::uint64_t lo = static_cast<std::uint64_t>(mask);
        while (lo) {
            const int c = __builtin_ctzll(lo);
            lo &= lo - 1ULL;
            ++s.dv[c];
            s.dw[c] += w_inc;
            ++cnt;
        }
        std::uint64_t hi = static_cast<std::uint64_t>(mask >> 64);
        while (hi) {
            const int c = 64 + __builtin_ctzll(hi);
            hi &= hi - 1ULL;
            ++s.dv[c];
            s.dw[c] += w_inc;
            ++cnt;
        }
        s.dirty |= mask;
        if (++s.pending >= FLUSH_THRESH) flush_slot(s, tree);
        return cnt;
    }

    inline void flush_all(SharedSearchTree& tree) {
        flush_root(tree);
        for (auto& s : slots) {
            if (s.amaf_offset >= 0 && s.dirty != 0) flush_slot(s, tree);
        }
    }
};
#endif

std::uint64_t backpropagate_shared(SharedSearchTree& tree, const std::vector<Path>& path,
                                   const std::vector<Action>& history, Colour winner,
                                   bool use_amaf, bool use_solver
#if defined(__SIZEOF_INT128__)
                                   , LocalSharedBatch* batch = nullptr
#endif
) {
    std::uint64_t updates = 0;
    bool child_proven = false;
    const std::size_t last_idx = path.empty() ? 0 : path.size() - 1;
#if defined(__SIZEOF_INT128__)
    const bool use_mask = use_amaf && tree.board_cells <= 121 && tree.amaf != nullptr;
    U128 suffix_mask[2] = {0, 0};
    std::size_t covered_from = history.size();
#endif
    for (std::size_t idx = path.size(); idx-- > 0;) {
        const auto& entry = path[idx];
        SharedNode& node = tree.nodes[entry.node];
        const bool won = (winner == node.to_play);
        if (idx > 0) {
            node.backprop_one(won, true);
        } else {
#if defined(__SIZEOF_INT128__)
            if (batch != nullptr) {
                ++batch->root_dv;
                if (won) ++batch->root_dw;
                if (batch->root_dv >= LocalSharedBatch::FLUSH_THRESH) batch->flush_root(tree);
            } else {
                node.backprop_one(won, false);
            }
#else
            node.backprop_one(won, false);
#endif
        }
#if defined(__SIZEOF_INT128__)
        if (use_mask) {
            while (covered_from > entry.start) {
                --covered_from;
                const auto& act = history[covered_from];
                suffix_mask[act.player] |= (static_cast<U128>(1) << act.move);
            }
            if (node.amaf_offset >= 0) {
                const U128 m = suffix_mask[node.to_play];
                if (batch != nullptr) {
                    const int slot_idx = (idx == 0) ? 0
                        : (1 + static_cast<int>((static_cast<std::uint32_t>(entry.node) * 2654435761U) % 31U));
                    updates += batch->accumulate(slot_idx, node.amaf_offset, m, won, tree);
                } else {
                    AtomicAmaf* tbl = &tree.amaf[node.amaf_offset];
                    const std::uint64_t delta = 1ULL | (won ? (1ULL << 32) : 0ULL);
                    std::uint64_t lo = static_cast<std::uint64_t>(m);
                    while (lo) {
                        const int c = __builtin_ctzll(lo);
                        lo &= lo - 1ULL;
                        tbl[c].fetch_add(delta, std::memory_order_relaxed);
                        ++updates;
                    }
                    std::uint64_t hi = static_cast<std::uint64_t>(m >> 64);
                    while (hi) {
                        const int c = 64 + __builtin_ctzll(hi);
                        hi &= hi - 1ULL;
                        tbl[c].fetch_add(delta, std::memory_order_relaxed);
                        ++updates;
                    }
                }
            }
        } else
#endif
        if (use_amaf && node.amaf_offset >= 0 && tree.amaf) {
            AtomicAmaf* tbl = &tree.amaf[node.amaf_offset];
            const std::uint64_t delta = 1ULL | (won ? (1ULL << 32) : 0ULL);
            for (std::size_t i = entry.start; i < history.size(); ++i) {
                if (history[i].player != node.to_play) continue;
                tbl[history[i].move].fetch_add(delta, std::memory_order_relaxed);
                ++updates;
            }
        }
        if (use_solver) {
            if (idx == last_idx) {
                const std::uint8_t lst = node.state.load(std::memory_order_relaxed);
                child_proven = (lst & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0;
            } else if (child_proven) {
                const std::uint8_t st = node.state.load(std::memory_order_acquire);
                if ((st & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) {
                    child_proven = true;
                } else if ((st & NODE_EXPANDED) != 0 && node.child_count > 0) {
                    bool any_child_loss = false;
                    bool all_children_win = (st & NODE_TRUNCATED) == 0;
                    const int first = node.first_child;
                    const int end = first + node.child_count;
                    for (int cid = first; cid < end; ++cid) {
                        const std::uint8_t cst = tree.nodes[cid].state.load(std::memory_order_acquire);
                        if ((cst & NODE_PROVEN_LOSS) != 0) {
                            any_child_loss = true;
                            break;
                        }
                        if ((cst & NODE_PROVEN_WIN) == 0) all_children_win = false;
                    }
                    if (any_child_loss) {
                        node.state.fetch_or(NODE_PROVEN_WIN, std::memory_order_release);
                        child_proven = true;
                    } else if (all_children_win) {
                        node.state.fetch_or(NODE_PROVEN_LOSS, std::memory_order_release);
                        child_proven = true;
                    } else {
                        child_proven = false;
                    }
                } else {
                    child_proven = false;
                }
            }
        }
    }
    return updates;
}

// Lock-free MoHex 2.0-style Knowledge Computation on an internal shared-tree node:
// runs ICE Fill-In + bounded H-Search to prove internal VC wins/losses and prune children to mustplay.
HEX_NOINLINE bool compute_node_knowledge_shared(SharedSearchTree& tree, int node_id, const Request& req,
                                                const std::vector<Action>& history, Board& board,
                                                const Config& cfg, Clock::time_point search_deadline,
                                                HSearchWorkspace* ws) {
    SharedNode& node = tree.nodes[node_id];
    const std::uint8_t prev = node.state.fetch_or(NODE_KNOWLEDGE, std::memory_order_acq_rel);
    if ((prev & (NODE_KNOWLEDGE | NODE_TERMINAL | NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) return false;

    board.copy_from(req.board);
    for (const auto& act : history) board.play_unchecked(act.move, act.player);
    const Colour player = node.to_play;
    const Colour opp = opposite(player);
    IceFillIn kn_ice;
    if (cfg.ice) compute_ice_fillin(board, kn_ice);
    const Board& kboard = (cfg.ice && kn_ice.any_filled) ? kn_ice.filled : board;
    if (cfg.ice && kn_ice.any_filled) {
        const Colour iw = kboard.winner();
        if (iw == opp) {
            node.state.fetch_or(NODE_TERMINAL | NODE_PROVEN_LOSS, std::memory_order_release);
            return true;
        }
        if (iw == player) {
            node.state.fetch_or(NODE_TERMINAL | NODE_PROVEN_WIN, std::memory_order_release);
            return true;
        }
    }
    int my_st = 0, opp_st = 0;
    for (int i = 0; i < kboard.cells; ++i) {
        if (kboard.colour[i] == player) ++my_st;
        else if (kboard.colour[i] == opp) ++opp_st;
    }
    const int min_s = std::max(2, (kboard.n - 3) / 2);
    const auto kn_dl = std::min(search_deadline, Clock::now() + std::chrono::microseconds(1200));

    if (opp_st >= min_s) {
        const auto op_hs = hsearch_analyze(kboard, opp, kn_dl, cfg.vc_edge3, cfg.kn_ops, ws, cfg.hs_empty_edge3);
        if (op_hs.has_vc || op_hs.mp_count < 0) {
            node.state.fetch_or(NODE_PROVEN_LOSS, std::memory_order_release);
            return true;
        }
        if (op_hs.mp_count > 0) {
            const int f0 = node.first_child;
            const int cc = node.child_count;
            int kept = 0;
            for (int ci = 0; ci < cc; ++ci) {
                if (op_hs.mustplay.test(tree.nodes[f0 + ci].move)) ++kept;
            }
            if (kept == 0 && (prev & NODE_TRUNCATED) == 0) {
                node.state.fetch_or(NODE_PROVEN_LOSS, std::memory_order_release);
                return true;
            }
            if (kept > 0 && kept < cc) {
                for (int ci = 0; ci < cc; ++ci) {
                    if (!op_hs.mustplay.test(tree.nodes[f0 + ci].move)) {
                        tree.nodes[f0 + ci].state.fetch_or(NODE_PROVEN_WIN, std::memory_order_release);
                    }
                }
            }
        }
    }
    if (my_st >= min_s && Clock::now() < kn_dl) {
        const auto my_hs = hsearch_analyze(kboard, player, kn_dl, cfg.vc_edge3, cfg.kn_ops, ws, cfg.hs_empty_edge3);
        if (my_hs.has_vc || my_hs.win_move >= 0) {
            if (my_hs.win_move >= 0) {
                const int f0 = node.first_child;
                const int cc = node.child_count;
                for (int ci = 0; ci < cc; ++ci) {
                    if (tree.nodes[f0 + ci].move == my_hs.win_move) {
                        tree.nodes[f0 + ci].state.fetch_or(NODE_PROVEN_LOSS, std::memory_order_release);
                        break;
                    }
                }
            }
            node.state.fetch_or(NODE_PROVEN_WIN, std::memory_order_release);
            return true;
        }
    }
    return false;
}

// Conservative mathematical-impossibility early stop for adaptive V3 game_time mode (worker 0 only).
// Only fires after 65% of the move allowance once #2 cannot overtake #1 even with a 25% speed margin,
// preserving tree-reuse depth and full clock utilization while still banking time on locked moves.
HEX_NOINLINE bool check_v3_early_stop(const SharedSearchTree& tree, int workers, std::uint64_t w0_iters,
                                      Clock::time_point begin, Clock::time_point deadline) {
    const auto now = Clock::now();
    if (now >= deadline) return true;
    const double el = std::chrono::duration<double>(now - begin).count();
    const double total = std::chrono::duration<double>(deadline - begin).count();
    if (total <= 0.15 || el < total * 0.65) return false;
    const SharedNode& root = tree.nodes[0];
    const std::uint8_t rst = root.state.load(std::memory_order_relaxed);
    if ((rst & NODE_EXPANDED) == 0 || root.first_child < 0 || root.child_count <= 1) return false;
    std::uint32_t v1 = 0, v2 = 0;
    const int f0 = root.first_child;
    const int cc = root.child_count;
    for (int i = 0; i < cc; ++i) {
        const std::uint64_t st64 = tree.nodes[f0 + i].stats.load(std::memory_order_relaxed);
        const std::uint32_t cv = static_cast<std::uint32_t>(st64 & SharedNode::STAT_MASK);
        if (cv > v1) { v2 = v1; v1 = cv; }
        else if (cv > v2) { v2 = cv; }
    }
    if (v1 < 15000U) return false;
    const double rem_s = std::max(0.0, total - el);
    const double est_rate = (static_cast<double>(w0_iters) * static_cast<double>(workers)) / std::max(el, 1e-4);
    const double rem_iters = est_rate * rem_s;
    return static_cast<double>(v1) > static_cast<double>(v2) + rem_iters * 1.25;
}

WorkerResult search_worker_shared(SharedSearchTree& tree, const Request& req, const Config& cfg, int worker,
                                  std::uint64_t count, int active_node_cap, int active_amaf_cap,
                                  Clock::time_point deadline,
                                  const std::atomic<bool>* external_stop = nullptr,
                                  const Board* rollout_init_board = nullptr,
                                  std::atomic<bool>* early_stop_flag = nullptr) {
    const auto begin = Clock::now();
    std::uint64_t position_hash = mixed(static_cast<std::uint64_t>(req.board.n));
    for (int m = 0; m < req.board.cells; ++m)
        position_hash = mixed(position_hash ^ (static_cast<std::uint64_t>(req.board.colour[m] + 1) * (m + 1)));
    WorkerResult result;
    result.id = worker;
    result.seed = mixed(cfg.seed ^ position_hash ^ mixed(static_cast<std::uint64_t>(req.turn)) ^
                        mixed(worker + 1) ^ mixed(static_cast<std::uint64_t>(req.player) + 123));
    FastRng rng(result.seed);

    std::vector<Action> history;
    std::vector<Path> path;
    history.reserve(static_cast<std::size_t>(req.board.cells));
    path.reserve(static_cast<std::size_t>(req.board.cells) + 1);
    Board board(req.board.n);
    std::array<std::array<std::int16_t, MAX_CELLS>, 2> local_lgr{};
    local_lgr[0].fill(-1);
    local_lgr[1].fill(-1);

    const bool use_grave = cfg.grave();
    const bool use_rave = cfg.rave();
    const bool use_lgr = cfg.lgr;
    const bool use_bridge = cfg.bridge;
    const bool use_solver = cfg.solver;
    const bool use_pat_rollout = cfg.pat_rollout;
    const bool use_knowledge = cfg.knowledge && cfg.hsearch && cfg.solver && cfg.kn_thresh > 0;
    const int root_stones = req.board.cells - req.board.empty_count;
    const int min_kn_stones = std::max(4, req.board.n - 1);
    std::unique_ptr<HSearchWorkspace> kn_ws = use_knowledge ? std::make_unique<HSearchWorkspace>() : nullptr;
    const auto pat_w = use_pat_rollout ? build_pattern_weights(cfg.pat_temp) : std::array<float, 729>{};
    const Colour root_winner = req.board.winner();
#if defined(__SIZEOF_INT128__)
    const bool use_bb = cfg.bitboard && req.board.n <= 11;
    RolloutBoard128 root_rb, rb;
    if (use_bb) root_rb.init_from(rollout_init_board != nullptr ? *rollout_init_board : req.board);
    LocalSharedBatch local_batch;
    LocalSharedBatch* batch_ptr = (cfg.batched_amaf && req.board.n <= 11) ? &local_batch : nullptr;
#else
    const bool use_bb = false;
#endif
    const int check_stride = cfg.rollout_check;

    std::uint32_t cur_et = static_cast<std::uint32_t>(std::max(0, cfg.expand_threshold));
    for (std::uint64_t iteration = 0; iteration < count; ++iteration) {
        if (use_solver && !cfg.explicit_iterations &&
            (tree.nodes[0].state.load(std::memory_order_relaxed) & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) break;
        if ((iteration & 63ULL) == 0ULL || iteration < 64ULL) {
            const int cur_nodes = tree.node_count.load(std::memory_order_relaxed);
            cur_et = adaptive_expand_threshold(cfg.expand_threshold, cur_nodes, active_node_cap);
            if (external_stop != nullptr) {
                if (external_stop->load(std::memory_order_acquire)) break;
                if (cur_nodes >= active_node_cap - 256) break;
            }
            if (early_stop_flag != nullptr) {
                if (early_stop_flag->load(std::memory_order_relaxed)) break;
                if (worker == 0 && (iteration & 4095ULL) == 0ULL && iteration >= 4096ULL) {
                    if (check_v3_early_stop(tree, cfg.workers, iteration, begin, deadline)) {
                        early_stop_flag->store(true, std::memory_order_relaxed);
                        break;
                    }
                }
            }
            if (Clock::now() >= deadline) break;
        }
        history.clear();
        path.clear();
        path.push_back({0, 0});
        int current = 0;
        int last_move = req.last_move;
        Colour winner = root_winner;
        std::int32_t ref_amaf[2] = {-1, -1};

#if defined(__SIZEOF_INT128__)
        if (use_bb) {
            rb.copy_from(root_rb);
            bool ice_touched = false;
            while (winner == EMPTY) {
                SharedNode& node = tree.nodes[current];
                const std::uint8_t st = node.state.load(std::memory_order_acquire);
                if (current > 0 && use_solver && (st & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) break;
                if ((st & NODE_EXPANDED) != 0 && use_rave && node.amaf_offset >= 0) {
                    if (!use_grave || node.load_visits() >= static_cast<std::uint32_t>(cfg.grave_ref) ||
                        ref_amaf[node.to_play] < 0) {
                        ref_amaf[node.to_play] = node.amaf_offset;
                    }
                }
                if ((st & NODE_EXPANDED) == 0) {
                    if ((st & (NODE_TERMINAL | NODE_EXPANDING | NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) == 0 &&
                        node.load_visits() >= cur_et) {
                        board.copy_from(req.board);
                        for (const auto& act : history) board.play_unchecked(act.move, act.player);
                        if (expand_node_shared(tree, current, board, last_move, cfg, active_node_cap, active_amaf_cap,
                                               rng, static_cast<int>(path.size()) - 1)) {
                            const std::uint8_t est = node.state.load(std::memory_order_acquire);
                            if ((est & NODE_EXPANDED) != 0 && node.child_count > 0) {
                                if (use_rave && node.amaf_offset >= 0 && (!use_grave || ref_amaf[node.to_play] < 0)) {
                                    ref_amaf[node.to_play] = node.amaf_offset;
                                }
                                const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
                                const int child = select_child_shared(tree, current, amaf_src, cfg, rng);
                                tree.nodes[child].add_vloss();
                                const Colour player = node.to_play;
                                const int move = tree.nodes[child].move;
                                if (rb.play_tree_move(move, player)) ice_touched = true;
                                history.push_back({move, player});
                                last_move = move;
                                current = child;
                                path.push_back({current, history.size()});
                                winner = rb.check_win_after(player);
                            }
                        }
                    }
                    break;
                }
                if (node.child_count == 0) break;
                if (current > 0 && use_knowledge && (st & NODE_KNOWLEDGE) == 0 &&
                    node.child_count > 1 && node.load_visits() >= static_cast<std::uint32_t>(cfg.kn_thresh) &&
                    (root_stones + static_cast<int>(history.size())) >= min_kn_stones) {
                    if (compute_node_knowledge_shared(tree, current, req, history, board, cfg, deadline, kn_ws.get())) break;
                }
                const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
                const int child = select_child_shared(tree, current, amaf_src, cfg, rng);
                tree.nodes[child].add_vloss();
                const Colour player = node.to_play;
                const int move = tree.nodes[child].move;
                if (rb.play_tree_move(move, player)) ice_touched = true;
                history.push_back({move, player});
                last_move = move;
                current = child;
                path.push_back({current, history.size()});
                winner = rb.check_win_after(player);
            }

            if (winner != EMPTY) {
                if (!ice_touched) {
                    SharedNode& leaf = tree.nodes[current];
                    std::uint8_t flags = NODE_TERMINAL;
                    if (use_solver) flags |= (winner == leaf.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
                    leaf.state.fetch_or(flags, std::memory_order_release);
                }
            } else if (use_solver) {
                const SharedNode& leaf = tree.nodes[current];
                const std::uint8_t lst = leaf.state.load(std::memory_order_relaxed);
                if ((lst & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) {
                    winner = ((lst & NODE_PROVEN_WIN) != 0) ? leaf.to_play : opposite(leaf.to_play);
                    ++result.solver_cutoffs;
                }
            }

            const std::size_t rollout_start = history.size();
            Colour player = tree.nodes[current].to_play;
            int plies_since_check = 0;
            while (winner == EMPTY && rb.empty_count > 0) {
                int move = use_bridge ? bridge_save_bb(rb, last_move, player) : -1;
                if (move < 0 && use_lgr && last_move >= 0) {
                    const std::int16_t reply = local_lgr[player][last_move];
                    if (reply >= 0 && rb.colour[reply] == EMPTY &&
                        (cfg.lgr_prob >= 1.0 || (cfg.lgr_prob == 0.75 ? ((rng.next_u64() & 3U) != 0) : (rng.next_uniform() < cfg.lgr_prob)))) {
                        move = reply;
                    }
                }
                if (move < 0 && use_pat_rollout) move = pattern_rollout_move_bb(rb, last_move, player, pat_w, rng);
                if (move < 0) move = rb.empty[rng.next_bounded(rb.empty_count)];
                rb.play_unchecked(move, player);
                history.push_back({move, player});
                last_move = move;
                const Colour moved = player;
                player = opposite(player);
                if (check_stride == 1) {
                    winner = rb.check_win_after(moved);
                } else if (check_stride > 1 && ++plies_since_check >= check_stride) {
                    plies_since_check = 0;
                    winner = rb.check_any_winner();
                }
            }
            if (winner == EMPTY) {
                winner = bitboard128_wins(rb.bb[RED], RED, *rb.topo) ? RED : BLUE;
            }
            if (use_lgr) {
                for (std::size_t i = rollout_start; i < history.size(); ++i) {
                    const int prev = (i > 0) ? history[i - 1].move : req.last_move;
                    if (prev < 0) continue;
                    const Colour p = history[i].player;
                    const auto m = static_cast<std::int16_t>(history[i].move);
                    if (p == winner) local_lgr[p][prev] = m;
                    else if (local_lgr[p][prev] == m) local_lgr[p][prev] = -1;
                }
            }
            result.rave_updates += backpropagate_shared(tree, path, history, winner, use_rave, use_solver, batch_ptr);
            ++result.iterations;
            continue;
        }
#endif
        board.copy_from(req.board);
        while (winner == EMPTY) {
            SharedNode& node = tree.nodes[current];
            const std::uint8_t st = node.state.load(std::memory_order_acquire);
            if (current > 0 && use_solver && (st & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) break;
            if ((st & NODE_EXPANDED) != 0 && use_rave && node.amaf_offset >= 0) {
                if (!use_grave || node.load_visits() >= static_cast<std::uint32_t>(cfg.grave_ref) ||
                    ref_amaf[node.to_play] < 0) {
                    ref_amaf[node.to_play] = node.amaf_offset;
                }
            }
            if ((st & NODE_EXPANDED) == 0) {
                if ((st & (NODE_TERMINAL | NODE_EXPANDING | NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) == 0 &&
                    node.load_visits() >= cur_et) {
                    if (expand_node_shared(tree, current, board, last_move, cfg, active_node_cap, active_amaf_cap,
                                           rng, static_cast<int>(path.size()) - 1)) {
                        const std::uint8_t est = node.state.load(std::memory_order_acquire);
                        if ((est & NODE_EXPANDED) != 0 && node.child_count > 0) {
                            if (use_rave && node.amaf_offset >= 0 && (!use_grave || ref_amaf[node.to_play] < 0)) {
                                ref_amaf[node.to_play] = node.amaf_offset;
                            }
                            const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
                            const int child = select_child_shared(tree, current, amaf_src, cfg, rng);
                            tree.nodes[child].add_vloss();
                            const Colour player = node.to_play;
                            const int move = tree.nodes[child].move;
                            board.play_unchecked(move, player);
                            history.push_back({move, player});
                            last_move = move;
                            current = child;
                            path.push_back({current, history.size()});
                            winner = board.winner();
                        }
                    }
                }
                break;
            }
            if (node.child_count == 0) break;
            const std::int32_t amaf_src = use_grave ? ref_amaf[node.to_play] : node.amaf_offset;
            const int child = select_child_shared(tree, current, amaf_src, cfg, rng);
            tree.nodes[child].add_vloss();
            const Colour player = node.to_play;
            const int move = tree.nodes[child].move;
            board.play_unchecked(move, player);
            history.push_back({move, player});
            last_move = move;
            current = child;
            path.push_back({current, history.size()});
            winner = board.winner();
        }

        if (winner != EMPTY) {
            SharedNode& leaf = tree.nodes[current];
            std::uint8_t flags = NODE_TERMINAL;
            if (use_solver) flags |= (winner == leaf.to_play) ? NODE_PROVEN_WIN : NODE_PROVEN_LOSS;
            leaf.state.fetch_or(flags, std::memory_order_release);
        } else if (use_solver) {
            const SharedNode& leaf = tree.nodes[current];
            const std::uint8_t lst = leaf.state.load(std::memory_order_relaxed);
            if ((lst & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) {
                winner = ((lst & NODE_PROVEN_WIN) != 0) ? leaf.to_play : opposite(leaf.to_play);
                ++result.solver_cutoffs;
            }
        }

        const std::size_t rollout_start = history.size();
        Colour player = tree.nodes[current].to_play;
        while (winner == EMPTY && board.empty_count > 0) {
            int move = use_bridge ? bridge_save(board, last_move, player) : -1;
            if (move < 0 && use_lgr && last_move >= 0) {
                const std::int16_t reply = local_lgr[player][last_move];
                if (reply >= 0 && board.colour[reply] == EMPTY &&
                    (cfg.lgr_prob >= 1.0 || (cfg.lgr_prob == 0.75 ? ((rng.next_u64() & 3U) != 0) : (rng.next_uniform() < cfg.lgr_prob)))) {
                    move = reply;
                }
            }
            if (move < 0 && use_pat_rollout) move = pattern_rollout_move(board, last_move, player, pat_w, rng);
            if (move < 0) move = board.empty[rng.next_bounded(board.empty_count)];
            board.play_unchecked(move, player);
            history.push_back({move, player});
            winner = board.winner();
            last_move = move;
            player = opposite(player);
        }
        if (winner == EMPTY) throw std::logic_error("A full Hex board must have a winner.");

        if (use_lgr) {
            for (std::size_t i = rollout_start; i < history.size(); ++i) {
                const int prev = (i > 0) ? history[i - 1].move : req.last_move;
                if (prev < 0) continue;
                const Colour p = history[i].player;
                const auto m = static_cast<std::int16_t>(history[i].move);
                if (p == winner) local_lgr[p][prev] = m;
                else if (local_lgr[p][prev] == m) local_lgr[p][prev] = -1;
            }
        }

#if defined(__SIZEOF_INT128__)
        result.rave_updates += backpropagate_shared(tree, path, history, winner, use_rave, use_solver, batch_ptr);
#else
        result.rave_updates += backpropagate_shared(tree, path, history, winner, use_rave, use_solver);
#endif
        ++result.iterations;
    }

#if defined(__SIZEOF_INT128__)
    if (batch_ptr != nullptr) batch_ptr->flush_all(tree);
#endif
    result.seconds = elapsed(begin);
    return result;
}

void prepare_shared_tree(SharedSearchTree& tree, const Request& req, const Config& cfg,
                         int active_node_cap, int active_amaf_cap,
                         std::uint64_t& reused_nodes, std::uint64_t& reused_visits) {
    reused_nodes = 0;
    reused_visits = 0;
    if (cfg.tree_reuse && tree.valid && req.command == "CHANGE" &&
        tree.root_board.n == req.board.n && tree.node_count.load(std::memory_order_relaxed) > 0) {
        if (tree.last_decision_move >= 0 && req.last_move >= 0) {
            Board expected(req.board.n);
            expected.copy_from(tree.root_board);
            if (expected.colour[tree.last_decision_move] == EMPTY) {
                expected.play_unchecked(tree.last_decision_move, tree.root_player);
                if (expected.colour[req.last_move] == EMPTY) {
                    expected.play_unchecked(req.last_move, opposite(tree.root_player));
                    if (expected.same_stones(req.board)) {
                        const int c1 = tree.find_child(0, tree.last_decision_move);
                        const int c2 = c1 >= 0 ? tree.find_child(c1, req.last_move) : -1;
                        if (c2 >= 0 && tree.rebase_subtree(c2, req.board, req.player, active_node_cap, active_amaf_cap)) {
                            reused_nodes = static_cast<std::uint64_t>(tree.node_count.load(std::memory_order_relaxed));
                            reused_visits = tree.nodes[0].load_visits();
                            return;
                        }
                    }
                }
            }
        }
        if (req.last_move >= 0) {
            Board expected(req.board.n);
            expected.copy_from(tree.root_board);
            if (expected.colour[req.last_move] == EMPTY) {
                expected.play_unchecked(req.last_move, tree.root_player);
                if (expected.same_stones(req.board)) {
                    const int c1 = tree.find_child(0, req.last_move);
                    if (c1 >= 0 && tree.rebase_subtree(c1, req.board, req.player, active_node_cap, active_amaf_cap)) {
                        reused_nodes = static_cast<std::uint64_t>(tree.node_count.load(std::memory_order_relaxed));
                        reused_visits = tree.nodes[0].load_visits();
                        return;
                    }
                }
            }
        }
    }
    tree.reset(req.board, req.player, active_node_cap, active_amaf_cap);
}

struct Decision {
    int move = -1;
    std::string reason;
    std::string solver_status = "none";
    bool used_shared_tree = false;
    std::uint64_t iterations = 0, rave_updates = 0, chosen_visits = 0, chosen_wins = 0;
    std::uint64_t reused_nodes = 0, reused_visits = 0, dead_cells_pruned = 0, solver_cutoffs = 0;
    int nodes = 0, amaf_tables = 0, effective_node_cap = 0;
    double seconds = 0;
    double effective_allowance = 0;
    std::vector<WorkerResult> workers;
};

struct EngineSession {
    std::vector<SearchTree> trees;
    SharedSearchTree shared_tree;
    void reset() {
        for (auto& t : trees) t.valid = false;
        shared_tree.valid = false;
    }
};

struct PonderController {
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> iterations{0};
    std::vector<std::thread> threads;
    bool active = false;

    ~PonderController() { stop_and_join(); }

    std::uint64_t stop_and_join() {
        if (!active) return 0;
        stop.store(true, std::memory_order_release);
        for (auto& t : threads) {
            if (t.joinable()) t.join();
        }
        threads.clear();
        active = false;
        return iterations.load(std::memory_order_relaxed);
    }

    void start(EngineSession& session, const Request& req, const Config& cfg) {
        stop_and_join();
        if (!cfg.tree_reuse || req.board.winner() != EMPTY || req.board.empty_count <= 1) return;
        const double total_bytes = cfg.memory_mb * 1024.0 * 1024.0;
        const double node_bytes_share = cfg.rave() ? 0.60 * total_bytes : 0.90 * total_bytes;
        const int memory_nodes = static_cast<int>(std::min(32000000.0, node_bytes_share / static_cast<double>(sizeof(SharedNode))));
        const int full_node_cap = std::max(cfg.workers, std::min(cfg.node_cap, memory_nodes));
        const int ponder_node_cap = std::max(4096, (full_node_cap * 85) / 100);
        const std::size_t amaf_table_bytes = static_cast<std::size_t>(SharedSearchTree::aligned_amaf_stride(req.board.cells)) * sizeof(AtomicAmaf);
        const int total_amaf_tables = cfg.rave()
            ? std::max(cfg.workers, static_cast<int>((0.40 * total_bytes) / static_cast<double>(amaf_table_bytes)))
            : 0;

        SharedSearchTree& stree = session.shared_tree;
        std::uint64_t reused_n = 0, reused_v = 0;
        prepare_shared_tree(stree, req, cfg, full_node_cap, total_amaf_tables, reused_n, reused_v);
        if ((stree.nodes[0].state.load(std::memory_order_relaxed) & NODE_EXPANDED) == 0) {
            FastRng root_rng(mixed(cfg.seed ^ 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint64_t>(req.turn)));
            expand_node_shared(stree, 0, req.board, req.last_move, cfg, full_node_cap, total_amaf_tables, root_rng, 0);
        }
        if ((stree.nodes[0].state.load(std::memory_order_relaxed) & (NODE_PROVEN_WIN | NODE_PROVEN_LOSS)) != 0) return;

        // Clear last_decision_move because the tree is now already rooted at the opponent's turn;
        // on the next V3 request, prepare_shared_tree's 1-ply rebase matches the opponent's reply directly.
        stree.last_decision_move = -1;
        stree.valid = true;

        stop.store(false, std::memory_order_release);
        iterations.store(0, std::memory_order_relaxed);
        const int n_threads = std::max(1, cfg.workers > 2 ? cfg.workers - 2 : cfg.workers);
        const auto deadline = Clock::now() + std::chrono::hours(1);
        Config ponder_cfg = cfg;
        ponder_cfg.explicit_iterations = false;
        ponder_cfg.iterations = 1000000000ULL;
        const Request req_copy = req;

        threads.reserve(static_cast<std::size_t>(n_threads));
        for (int w = 0; w < n_threads; ++w) {
            threads.emplace_back([&, w, req_copy, ponder_cfg, ponder_node_cap, total_amaf_tables, deadline]() {
                try {
                    auto r = search_worker_shared(stree, req_copy, ponder_cfg, w + 100, 1000000000ULL,
                                                  ponder_node_cap, total_amaf_tables, deadline, &stop);
                    iterations.fetch_add(r.iterations, std::memory_order_relaxed);
                } catch (...) {}
            });
        }
        active = true;
    }
};

Decision decide(const Request& req, const Config& cfg, double already_used, EngineSession* session = nullptr) {
    const auto begin = Clock::now();
    if (req.board.winner() != EMPTY) throw std::invalid_argument("Terminal board: no move is legal after the game ends.");
    if (req.board.empty_count == 0) throw std::invalid_argument("Full board: no legal move remains.");
    Decision result;
    if (cfg.opening_book && cfg.swap && !cfg.explicit_iterations &&
        req.turn == 1 && req.player == RED && req.board.n == 11 &&
        req.board.empty_count == req.board.cells) {
        if (session) session->reset();
        result.move = pie_rule_opening_11x11(cfg.seed);
        result.reason = "pie_rule_opening_book";
        result.seconds = elapsed(begin);
        return result;
    }
    if (cfg.swap && req.turn == 2 && req.player == BLUE && req.board.empty_count == req.board.cells - 1 && req.last_move >= 0) {
        if (should_swap(req.board, req.last_move)) {
            if (session) session->reset();
            result.reason = "pie_rule_swap";
            result.seconds = elapsed(begin);
            return result;
        }
    }
    CellBitSet root_vc_mustplay;
    CellBitSet ab_losing;
    ab_losing.clear();
    int root_vc_mp_count = 0;
    bool ab_root_proven_loss = false;
    IceFillIn root_ice;
    Colour root_ice_winner = EMPTY;
    const bool swap_turn1_root = cfg.swap && req.turn == 1 && req.board.empty_count == req.board.cells;
    if (cfg.ice && cfg.prune_dead && !swap_turn1_root) {
        compute_ice_fillin(req.board, root_ice);
        if (root_ice.any_filled) root_ice_winner = root_ice.filled.winner();
    }
    const Board* rollout_init_board = (cfg.ice && root_ice.any_filled && root_ice_winner == EMPTY) ? &root_ice.filled : nullptr;
    if (cfg.tactics) {
        result.move = cfg.win_check ? tactical(req.board, req.player) : -1;
        if (result.move >= 0) {
            if (session) session->reset();
            result.reason = "tactical_win";
            result.solver_status = "proven_win";
            result.seconds = elapsed(begin);
            return result;
        }
        result.move = cfg.block_check ? tactical(req.board, opposite(req.player)) : -1;
        if (result.move >= 0) {
            if (session) session->reset();
            result.reason = "tactical_block";
            result.seconds = elapsed(begin);
            return result;
        }
        if (cfg.solver) {
            const bool swap_turn1 = swap_turn1_root;
            if (cfg.ice && !swap_turn1 && root_ice.any_filled) {
                if (root_ice_winner == req.player && cfg.win_check) {
                    int win_m = -1;
                    for (int i = 0; i < req.board.empty_count; ++i) {
                        const int m = req.board.empty[i];
                        if (root_ice.cap[req.player].test(m)) { win_m = m; break; }
                    }
                    if (win_m < 0 && req.board.empty_count > 0) win_m = req.board.empty[0];
                    if (win_m >= 0) {
                        if (session) session->reset();
                        result.move = win_m;
                        result.reason = "ice_proven_win";
                        result.solver_status = "proven_win";
                        result.seconds = elapsed(begin);
                        return result;
                    }
                } else if (root_ice_winner == opposite(req.player) && cfg.block_check) {
                    root_vc_mp_count = -1;
                }
            }
            const Board& sboard = (cfg.ice && root_ice.any_filled && root_ice_winner == EMPTY) ? root_ice.filled : req.board;
            if (cfg.win_check && !swap_turn1 && root_vc_mp_count >= 0) {
                const int vc_win = find_vc_win_move(sboard, req.player, cfg.vc_edge3, cfg.vc_semi);
                if (vc_win >= 0) {
                    if (session) session->reset();
                    result.move = vc_win;
                    result.reason = "vc_proven_win";
                    result.solver_status = "proven_win";
                    result.seconds = elapsed(begin);
                    return result;
                }
            }
            if (cfg.block_check && root_vc_mp_count >= 0) {
                root_vc_mp_count = compute_vc_mustplay(sboard, opposite(req.player), root_vc_mustplay, cfg.vc_edge3, cfg.vc_semi);
                if (root_vc_mp_count == 1) {
                    for (int i = 0; i < sboard.empty_count; ++i) {
                        const int m = sboard.empty[i];
                        if (root_vc_mustplay.test(m)) {
                            if (session) session->reset();
                            result.move = m;
                            result.reason = "vc_mustplay_forced";
                            result.seconds = elapsed(begin);
                            return result;
                        }
                    }
                }
            }
            if (cfg.hsearch && !swap_turn1 && root_vc_mp_count >= 0 &&
                (sboard.cells - sboard.empty_count) >= 8) {
                double rem_hs = std::max(0.0, cfg.game_seconds - already_used);
                if (req.external_remaining >= 0) rem_hs = std::min(rem_hs, req.external_remaining);
                double allow_hs = cfg.seconds > 0 ? std::min(cfg.seconds, rem_hs) : rem_hs;
                if (req.move_allowance >= 0) allow_hs = std::min(allow_hs, req.move_allowance);
                const double hs_cap = (allow_hs >= 2.0) ? 0.080 : 0.024;
                const int hs_ops = (allow_hs >= 2.0) ? 600000 : 250000;
                const double hs_sec = std::min(hs_cap, std::max(0.0015, allow_hs * 0.015));
                const auto hs_half = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(hs_sec * 0.5));
                int my_stones = 0, opp_stones = 0;
                for (int i = 0; i < sboard.cells; ++i) {
                    if (sboard.colour[i] == req.player) ++my_stones;
                    else if (sboard.colour[i] == opposite(req.player)) ++opp_stones;
                }
                const int min_hs_stones = std::max(2, (sboard.n - 3) / 2);
                if (cfg.win_check && my_stones >= min_hs_stones) {
                    const auto my_hs = hsearch_analyze(sboard, req.player, Clock::now() + hs_half, cfg.vc_edge3, hs_ops, nullptr, cfg.hs_empty_edge3);
                    int hs_win = my_hs.win_move;
                    if (hs_win < 0 && my_hs.has_vc) {
                        for (int i = 0; i < req.board.empty_count; ++i) {
                            const int m = req.board.empty[i];
                            if (root_ice.cap[req.player].test(m)) { hs_win = m; break; }
                        }
                        if (hs_win < 0 && sboard.empty_count > 0) hs_win = sboard.empty[0];
                        if (hs_win < 0 && req.board.empty_count > 0) hs_win = req.board.empty[0];
                    }
                    if (hs_win >= 0) {
                        if (session) session->reset();
                        result.move = hs_win;
                        result.reason = "hsearch_proven_win";
                        result.solver_status = "proven_win";
                        result.seconds = elapsed(begin);
                        return result;
                    }
                }
                if (cfg.block_check && opp_stones >= min_hs_stones) {
                    const auto op_hs = hsearch_analyze(sboard, opposite(req.player), Clock::now() + hs_half, cfg.vc_edge3, hs_ops, nullptr, cfg.hs_empty_edge3);
                    if (op_hs.has_vc || op_hs.mp_count < 0) {
                        root_vc_mp_count = -1;
                    } else if (op_hs.mp_count > 0) {
                        if (root_vc_mp_count > 0) {
                            root_vc_mustplay.intersect_with(op_hs.mustplay);
                            root_vc_mp_count = root_vc_mustplay.any() ? root_vc_mustplay.count() : -1;
                        } else {
                            root_vc_mustplay = op_hs.mustplay;
                            root_vc_mp_count = op_hs.mp_count;
                        }
                        if (root_vc_mp_count == 1) {
                            for (int i = 0; i < sboard.empty_count; ++i) {
                                const int m = sboard.empty[i];
                                if (root_vc_mustplay.test(m)) {
                                    if (session) session->reset();
                                    result.move = m;
                                    result.reason = "hsearch_mustplay_forced";
                                    result.seconds = elapsed(begin);
                                    return result;
                                }
                            }
                        }
                    }
                }
            }
            if (cfg.double_vc && cfg.win_check && !swap_turn1 && root_vc_mp_count >= 0) {
                const int dvc_win = find_double_vc_win_move(sboard, req.player, root_vc_mp_count,
                                                            root_vc_mustplay, cfg.vc_edge3, cfg.vc_semi);
                if (dvc_win >= 0) {
                    if (session) session->reset();
                    result.move = dvc_win;
                    result.reason = "vc_double_attack";
                    result.solver_status = "proven_win";
                    result.seconds = elapsed(begin);
                    return result;
                }
            }
            const int ab_endgame_lim = cfg.ab_tt ? 22 : 18;
            if (cfg.ab_solver && !swap_turn1 && root_vc_mp_count >= 0 &&
                ((root_vc_mp_count >= 2 && root_vc_mp_count <= 12) || sboard.empty_count <= ab_endgame_lim)) {
                double rem_ab = std::max(0.0, cfg.game_seconds - already_used);
                if (req.external_remaining >= 0) rem_ab = std::min(rem_ab, req.external_remaining);
                double allow_ab = cfg.seconds > 0 ? std::min(cfg.seconds, rem_ab) : rem_ab;
                if (req.move_allowance >= 0) allow_ab = std::min(allow_ab, req.move_allowance);
                const double ab_sec = cfg.ab_tt
                    ? std::min(0.010, std::max(0.001, allow_ab * 0.07))
                    : std::min(0.008, std::max(0.001, allow_ab * 0.06));
                const auto ab_deadline = Clock::now() +
                    std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(ab_sec));
                const bool sharp_mp = (root_vc_mp_count >= 2 && root_vc_mp_count <= 12);
                const int ab_depth = cfg.ab_tt ? (sharp_mp ? 6 : 7) : (sharp_mp ? 5 : 6);
                int ab_budget = cfg.ab_tt ? (sharp_mp ? 900 : 1500) : (sharp_mp ? 600 : 1000);
                std::unique_ptr<AbProofTT> tt_holder;
                AbProofTT* tt_ptr = nullptr;
                std::uint64_t r_lo = 0, r_hi = 0, b_lo = 0, b_hi = 0;
                if (cfg.ab_tt) {
                    tt_holder = std::make_unique<AbProofTT>();
                    tt_ptr = tt_holder.get();
                    AbProofTT::board_masks(sboard, r_lo, r_hi, b_lo, b_hi);
                }
                const Colour opp = opposite(req.player);
                const auto& topo = *sboard.topo;
                std::array<std::pair<int, int>, MAX_CELLS> cands{};
                int cand_cnt = 0;
                for (int i = 0; i < sboard.empty_count; ++i) {
                    const int m = sboard.empty[i];
                    if (root_vc_mp_count > 0) {
                        if (!root_vc_mustplay.test(m)) continue;
                    } else if (is_dead_cell(sboard, m)) {
                        continue;
                    }
                    int sc = static_cast<int>(topo.center_score[m] * 2.0);
                    const auto deg = topo.deg[m];
                    const auto& nbs = topo.neighbors[m];
                    for (int k = 0; k < deg; ++k) {
                        const Colour c = sboard.colour[nbs[k]];
                        if (c == req.player) sc += 4;
                        else if (c == opp) sc += 3;
                    }
                    cands[cand_cnt++] = {sc, m};
                }
                std::sort(cands.begin(), cands.begin() + cand_cnt,
                          [](const auto& a, const auto& b) { return a.first > b.first; });
                Board trial(sboard.n);
                int surviving_cnt = 0;
                int last_surviving = -1;
                bool ab_incomplete = false;
                for (int i = 0; i < cand_cnt; ++i) {
                    const int m = cands[i].second;
                    if (ab_budget <= 0 || Clock::now() >= ab_deadline) {
                        ab_incomplete = true;
                        ++surviving_cnt;
                        last_surviving = m;
                        continue;
                    }
                    trial.copy_from(sboard);
                    trial.play_unchecked(m, req.player);
                    std::uint64_t nr_lo = r_lo, nr_hi = r_hi, nb_lo = b_lo, nb_hi = b_hi;
                    if (tt_ptr != nullptr) {
                        if (req.player == RED) {
                            if (m < 64) nr_lo |= (1ULL << m); else nr_hi |= (1ULL << (m - 64));
                        } else {
                            if (m < 64) nb_lo |= (1ULL << m); else nb_hi |= (1ULL << (m - 64));
                        }
                    }
                    const int res = -static_cast<int>(ab_prove_position(trial, opp, ab_depth, ab_budget,
                                                                        cfg.vc_edge3, ab_deadline, cfg.vc_semi,
                                                                        tt_ptr, nr_lo, nr_hi, nb_lo, nb_hi, ab_endgame_lim));
                    if (res == 1 && cfg.win_check) {
                        if (session) session->reset();
                        result.move = m;
                        result.reason = "ab_proven_win";
                        result.solver_status = "proven_win";
                        result.seconds = elapsed(begin);
                        return result;
                    }
                    if (res == -1) {
                        ab_losing.set(m);
                    } else {
                        if (res == 0) ab_incomplete = true;
                        ++surviving_cnt;
                        last_surviving = m;
                    }
                }
                if (cfg.block_check && surviving_cnt == 1 && last_surviving >= 0 && cand_cnt > 1) {
                    if (session) session->reset();
                    result.move = last_surviving;
                    result.reason = "ab_mustplay_forced";
                    result.seconds = elapsed(begin);
                    return result;
                }
                if (!ab_incomplete && surviving_cnt == 0 && cand_cnt > 0) {
                    ab_root_proven_loss = true;
                }
            }
        }
    }
    double remaining = std::max(0.0, cfg.game_seconds - already_used);
    if (req.external_remaining >= 0) remaining = std::min(remaining, req.external_remaining);
    double allowance = cfg.seconds > 0 ? std::min(cfg.seconds, remaining) : remaining;
    if (req.move_allowance >= 0) allowance = std::min(allowance, req.move_allowance);
    const bool v3_adaptive = cfg.early_stop && req.move_allowance >= 0.0 && req.external_remaining > 0.0 && !cfg.explicit_iterations;
    if (v3_adaptive && (root_vc_mp_count < 0 || ab_root_proven_loss)) {
        allowance = std::min(allowance, 0.35);
    }
    result.effective_allowance = allowance;
    // Reserve a small part of a finite wall-clock budget for aggregation and serialization.
    const double margin = std::min(0.010, allowance * 0.05);
    auto deadline = begin + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::max(0.0, allowance - margin)));

    // Compact 11x11 memory budget: 60% for 24B nodes and 40% for 1KB cache-aligned AMAF tables.
    const bool use_shared = cfg.use_shared_tree(req);
    const double total_bytes = cfg.memory_mb * 1024.0 * 1024.0;
    const double node_bytes_share = cfg.rave() ? 0.60 * total_bytes : 0.90 * total_bytes;
    const std::size_t node_sz = use_shared ? sizeof(SharedNode) : sizeof(Node);
    const int memory_nodes = static_cast<int>(std::min(32000000.0, node_bytes_share / static_cast<double>(node_sz)));
    result.effective_node_cap = std::max(cfg.workers, std::min(cfg.node_cap, memory_nodes));
    result.used_shared_tree = use_shared;

    const std::size_t amaf_table_bytes = use_shared
        ? static_cast<std::size_t>(SharedSearchTree::aligned_amaf_stride(req.board.cells)) * sizeof(AtomicAmaf)
        : static_cast<std::size_t>(req.board.cells) * 2 * sizeof(std::uint32_t);
    const int total_amaf_tables = cfg.rave()
        ? std::max(cfg.workers, static_cast<int>((0.40 * total_bytes) / static_cast<double>(amaf_table_bytes)))
        : 0;

    EngineSession local_session;
    EngineSession& active = session ? *session : local_session;

    result.workers.resize(cfg.workers);
    std::vector<std::thread> threads;
    std::vector<std::exception_ptr> failures(cfg.workers);
    threads.reserve(cfg.workers);

    std::array<std::uint64_t, MAX_CELLS> visits{}, wins{};
    std::array<std::int8_t, MAX_CELLS> proven{};
    bool any_root_win = false, any_root_loss = false;

    if (use_shared) {
        SharedSearchTree& stree = active.shared_tree;
        prepare_shared_tree(stree, req, cfg, result.effective_node_cap, total_amaf_tables,
                            result.reused_nodes, result.reused_visits);
        const std::uint64_t dead_before = stree.dead_pruned.load(std::memory_order_relaxed);
        // Expand root single-threaded before launching parallel workers, or refresh depth-0 priors on rebased root.
        if ((stree.nodes[0].state.load(std::memory_order_relaxed) & NODE_EXPANDED) == 0 && cfg.iterations > 0) {
            FastRng root_rng(mixed(cfg.seed ^ static_cast<std::uint64_t>(req.turn) ^ 0x51a7eULL));
            expand_node_shared(stree, 0, req.board, req.last_move, cfg, result.effective_node_cap, total_amaf_tables, root_rng, 0);
        } else if (result.reused_nodes > 0 && cfg.ordering &&
                   (stree.nodes[0].state.load(std::memory_order_relaxed) & NODE_EXPANDED) != 0) {
            const Board& pboard = (rollout_init_board != nullptr) ? *rollout_init_board : req.board;
            const int save_move = cfg.bridge ? bridge_save(pboard, req.last_move, req.player) : -1;
            TwoDistPotential td_storage;
            const TwoDistPotential* td_ptr = nullptr;
            ElectricalPotential elec_storage;
            const ElectricalPotential* elec_ptr = nullptr;
            if (cfg.two_dist) {
                td_storage = compute_two_distance_potential(pboard);
                td_ptr = &td_storage;
                if (cfg.elec) {
                    elec_storage = compute_electrical_potential(pboard);
                    elec_ptr = &elec_storage;
                }
            }
            if (cfg.elec_val && elec_ptr != nullptr) {
                const double g_my = static_cast<double>(elec_ptr->conductance[req.player]);
                const double g_opp = static_cast<double>(elec_ptr->conductance[opposite(req.player)]);
                if (std::log((g_my + 1e-4) / (g_opp + 1e-4)) < -0.35) {
                    stree.nodes[0].state.fetch_or(NODE_ELEC_BEHIND, std::memory_order_relaxed);
                } else {
                    stree.nodes[0].state.fetch_and(static_cast<std::uint8_t>(~NODE_ELEC_BEHIND), std::memory_order_relaxed);
                }
            }
            const int first = stree.nodes[0].first_child;
            const int cnt = stree.nodes[0].child_count;
            std::array<std::pair<std::uint16_t, int>, MAX_CELLS> rcands{};
            for (int i = 0; i < cnt; ++i) {
                const int mv = stree.nodes[first + i].move;
                rcands[i] = {compute_prior_bonus(pboard, mv, req.player, req.last_move, save_move,
                                                 td_ptr, cfg.pat_prior, elec_ptr), mv};
            }
            if (cfg.pat12_pb) pack_pat12_priors(pboard, rcands, cnt, req.player, req.last_move, save_move, cfg.pat12_temp);
            for (int i = 0; i < cnt; ++i) {
                stree.nodes[first + i].prior_bonus = rcands[i].first;
            }
        }
        // Apply proven VC-Mustplay & Alpha-Beta losing-move pruning at root.
        if ((root_vc_mp_count > 1 || ab_losing.any()) &&
            (stree.nodes[0].state.load(std::memory_order_relaxed) & NODE_EXPANDED) != 0) {
            const int first = stree.nodes[0].first_child;
            const int cnt = stree.nodes[0].child_count;
            auto is_pruned = [&](int mv) -> bool {
                if (root_vc_mp_count > 1 && !root_vc_mustplay.test(mv)) return true;
                if (ab_losing.test(mv)) return true;
                return false;
            };
            int kept = 0;
            for (int i = 0; i < cnt; ++i) {
                if (!is_pruned(stree.nodes[first + i].move)) ++kept;
            }
            if (kept > 0) {
                for (int i = 0; i < cnt; ++i) {
                    if (is_pruned(stree.nodes[first + i].move)) {
                        stree.nodes[first + i].state.fetch_or(NODE_PROVEN_WIN, std::memory_order_release);
                    }
                }
            }
        }
        std::atomic<bool> early_stop_flag{false};
        std::atomic<bool>* es_ptr = v3_adaptive ? &early_stop_flag : nullptr;
        try {
            for (int worker = 0; worker < cfg.workers; ++worker) {
                const std::uint64_t count = cfg.iterations / cfg.workers +
                    (static_cast<std::uint64_t>(worker) < cfg.iterations % cfg.workers ? 1 : 0);
                threads.emplace_back([&, worker, count] {
                    try {
                        result.workers[worker] = search_worker_shared(stree, req, cfg, worker, count,
                                                                      result.effective_node_cap, total_amaf_tables, deadline,
                                                                      nullptr, rollout_init_board, es_ptr);
                    } catch (...) {
                        failures[worker] = std::current_exception();
                    }
                });
            }
        } catch (...) {
            for (auto& t : threads) if (t.joinable()) t.join();
            throw;
        }
        for (auto& t : threads) t.join();
        for (const auto& failure : failures) if (failure) std::rethrow_exception(failure);

        const int total_nodes = stree.node_count.load(std::memory_order_relaxed);
        const int total_amaf = stree.amaf_count.load(std::memory_order_relaxed);
        const bool shared_cap = stree.cap_reached.load(std::memory_order_relaxed) || total_nodes >= result.effective_node_cap;
        for (auto& worker : result.workers) {
            worker.nodes = total_nodes;
            worker.amaf_tables = total_amaf;
            worker.cap_reached = shared_cap;
            result.iterations += worker.iterations;
            result.rave_updates += worker.rave_updates;
            result.solver_cutoffs += worker.solver_cutoffs;
        }
        result.nodes = total_nodes;
        result.amaf_tables = total_amaf;
        result.dead_cells_pruned = stree.dead_pruned.load(std::memory_order_relaxed) - dead_before;
        const SharedNode& root = stree.nodes[0];
        const std::uint8_t rst = root.state.load(std::memory_order_relaxed);
        any_root_win = (rst & NODE_PROVEN_WIN) != 0;
        any_root_loss = (rst & NODE_PROVEN_LOSS) != 0;
        if ((rst & NODE_EXPANDED) != 0 && root.first_child >= 0) {
            for (int i = 0; i < root.child_count; ++i) {
                const SharedNode& ch = stree.nodes[root.first_child + i];
                const std::uint32_t cv = ch.load_visits();
                const std::uint32_t cw = ch.load_wins();
                visits[ch.move] = cv;
                wins[ch.move] = (cv >= cw) ? (cv - cw) : 0U;
                const std::uint8_t cst = ch.state.load(std::memory_order_relaxed);
                if ((cst & NODE_PROVEN_LOSS) != 0) proven[ch.move] = 1;
                else if ((cst & NODE_PROVEN_WIN) != 0) proven[ch.move] = -1;
            }
        }
    } else {
        if (static_cast<int>(active.trees.size()) != cfg.workers) {
            active.trees.clear();
            active.trees.resize(cfg.workers);
        }
        try {
            for (int worker = 0; worker < cfg.workers; ++worker) {
                const std::uint64_t count = cfg.iterations / cfg.workers +
                    (static_cast<std::uint64_t>(worker) < cfg.iterations % cfg.workers ? 1 : 0);
                const int cap = result.effective_node_cap / cfg.workers +
                    (worker < result.effective_node_cap % cfg.workers ? 1 : 0);
                const int amaf_cap = total_amaf_tables / cfg.workers +
                    (worker < total_amaf_tables % cfg.workers ? 1 : 0);
                if (cfg.workers == 1) {
                    result.workers[0] = search_worker(active.trees[0], req, cfg, 0, count, cap, amaf_cap, deadline,
                                                      root_vc_mp_count, &root_vc_mustplay, &ab_losing, rollout_init_board);
                } else {
                    threads.emplace_back([&, worker, count, cap, amaf_cap] {
                        try {
                            result.workers[worker] = search_worker(active.trees[worker], req, cfg, worker, count, cap, amaf_cap, deadline,
                                                                   root_vc_mp_count, &root_vc_mustplay, &ab_losing, rollout_init_board);
                        } catch (...) {
                            failures[worker] = std::current_exception();
                        }
                    });
                }
            }
        } catch (...) {
            for (auto& t : threads) if (t.joinable()) t.join();
            throw;
        }
        for (auto& t : threads) t.join();
        for (const auto& failure : failures) if (failure) std::rethrow_exception(failure);

        for (const auto& worker : result.workers) {
            result.iterations += worker.iterations;
            result.nodes += worker.nodes;
            result.amaf_tables += worker.amaf_tables;
            result.rave_updates += worker.rave_updates;
            result.reused_nodes += worker.reused_nodes;
            result.reused_visits += worker.reused_visits;
            result.dead_cells_pruned += worker.dead_cells_pruned;
            result.solver_cutoffs += worker.solver_cutoffs;
            any_root_win = any_root_win || worker.root_proven_win;
            any_root_loss = any_root_loss || worker.root_proven_loss;
            for (int move = 0; move < req.board.cells; ++move) {
                visits[move] += worker.visits[move];
                wins[move] += worker.wins[move];
                if (worker.proven[move] > 0) proven[move] = 1;
                else if (worker.proven[move] < 0 && proven[move] == 0) proven[move] = -1;
            }
        }
    }
    if (any_root_win) result.solver_status = "proven_win";
    else if (any_root_loss || ab_root_proven_loss || root_vc_mp_count < 0) result.solver_status = "proven_loss";
    result.move = -1;
    for (int move = 0; move < req.board.cells; ++move) {
        if (req.board.colour[move] != EMPTY) continue;
        if (result.move < 0) { result.move = move; continue; }
        const int pm = cfg.solver ? proven[move] : 0;
        const int pb = cfg.solver ? proven[result.move] : 0;
        if (pm != pb) {
            if (pm > pb) result.move = move;
            continue;
        }
        if (visits[move] > visits[result.move] ||
            (visits[move] == visits[result.move] && wins[move] > wins[result.move])) result.move = move;
    }
    if (result.move < 0) throw std::logic_error("Search did not produce a legal action.");
    if (use_shared) active.shared_tree.last_decision_move = result.move;
    else for (auto& t : active.trees) t.last_decision_move = result.move;
    result.chosen_visits = visits[result.move];
    result.chosen_wins = wins[result.move];
    result.reason = (result.iterations == 0 && result.solver_status == "none") ? "budget_exhausted_fallback" :
        ((result.chosen_visits == 0 && result.solver_status == "none") ? "node_cap_fallback" : "search");
    result.seconds = elapsed(begin);
    return result;
}

std::string json_quote(const std::string& value) {
    std::ostringstream out;
    out << '"';
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') out << '\\' << c;
        else if (c < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c) << std::dec;
        else out << c;
    }
    out << '"';
    return out.str();
}

void diagnostics(const Request& req, const Config& cfg, const Decision& d, double game_used) {
    std::cerr << std::setprecision(10) << "{\"kind\":\"hex_search_move\",\"version\":\"2.0\",\"policy\":" << json_quote(cfg.policy)
              << ",\"turn\":" << req.turn << ",\"colour\":\"" << (req.player == RED ? 'R' : 'B')
              << "\",\"seed\":" << cfg.seed << ",\"move\":[" << (d.move < 0 ? -1 : d.move / req.board.n)
              << ',' << (d.move < 0 ? -1 : d.move % req.board.n) << "],\"reason\":" << json_quote(d.reason)
              << ",\"iterations\":" << d.iterations << ",\"nodes\":" << d.nodes
              << ",\"amaf_tables\":" << d.amaf_tables << ",\"rave_updates\":" << d.rave_updates
              << ",\"reused_nodes\":" << d.reused_nodes << ",\"reused_visits\":" << d.reused_visits
              << ",\"dead_cells_pruned\":" << d.dead_cells_pruned
              << ",\"solver_status\":" << json_quote(d.solver_status)
              << ",\"solver_cutoffs\":" << d.solver_cutoffs
              << ",\"shared_tree\":" << (d.used_shared_tree ? "true" : "false")
              << ",\"seconds\":" << d.seconds << ",\"game_seconds_used\":" << game_used
              << ",\"protocol\":" << json_quote(req.move_allowance >= 0 ? "V3" : "V2")
              << ",\"requested_allowance_seconds\":" << req.move_allowance
              << ",\"external_remaining_seconds\":" << req.external_remaining
              << ",\"effective_search_allowance_seconds\":" << d.effective_allowance
              << ",\"node_cap\":" << d.effective_node_cap << ",\"chosen_visits\":" << d.chosen_visits
              << ",\"chosen_wins\":" << d.chosen_wins << ",\"workers\":[";
    bool first = true;
    for (const auto& w : d.workers) {
        if (!first) std::cerr << ',';
        first = false;
        std::cerr << "{\"id\":" << w.id << ",\"seed\":" << w.seed << ",\"iterations\":" << w.iterations
                  << ",\"nodes\":" << w.nodes << ",\"amaf_tables\":" << w.amaf_tables
                  << ",\"rave_updates\":" << w.rave_updates << ",\"reused_nodes\":" << w.reused_nodes
                  << ",\"seconds\":" << w.seconds
                  << ",\"node_cap_reached\":" << (w.cap_reached ? "true" : "false") << '}';
    }
    std::cerr << "]}" << std::endl;
}

bool oracle_win(const Board& board, Colour player) {
    std::array<bool, MAX_CELLS> seen{};
    std::queue<int> queue;
    for (int a = 0; a < board.n; ++a) {
        int move = player == RED ? a : a * board.n;
        if (board.colour[move] == player) { queue.push(move); seen[move] = true; }
    }
    while (!queue.empty()) {
        int move = queue.front(); queue.pop();
        int x = move / board.n, y = move % board.n;
        if ((player == RED && x == board.n - 1) || (player == BLUE && y == board.n - 1)) return true;
        for (int k = 0; k < 6; ++k) {
            int ax = x + RING_DX[k], ay = y + RING_DY[k], next = ax * board.n + ay;
            if (board.inside(ax, ay) && !seen[next] && board.colour[next] == player) { seen[next] = true; queue.push(next); }
        }
    }
    return false;
}

void require(bool value, const std::string& message) {
    if (!value) throw std::logic_error("Self-test: " + message);
}

void self_test() {
    int checks = 0;
    // 1. Exhaustive connectivity oracle on all 3^9 = 19,683 3x3 boards.
    // 2. Formal soundness proof of is_dead_cell() across all nonterminal 3x3 boards & all completions.
    std::uint64_t dead_cell_verifications = 0;
    for (int encoded = 0; encoded < 19683; ++encoded) {
        Board board(3);
        int value = encoded;
        for (int move = 0; move < 9; ++move) {
            int col = value % 3;
            value /= 3;
            if (col != 2) board.play(move, static_cast<Colour>(col));
        }
        require(board.wins(RED) == oracle_win(board, RED), "red connectivity oracle");
        require(board.wins(BLUE) == oracle_win(board, BLUE), "blue connectivity oracle");
        if (board.winner() == EMPTY) {
            for (int c = 0; c < 9; ++c) {
                if (board.colour[c] == EMPTY && is_dead_cell(board, c)) {
                    // Verify EVERY completion of remaining empty cells yields the identical winner
                    // regardless of whether cell c is RED or BLUE.
                    std::vector<int> others;
                    for (int m = 0; m < 9; ++m) if (m != c && board.colour[m] == EMPTY) others.push_back(m);
                    const int combos = 1 << static_cast<int>(others.size());
                    for (int mask = 0; mask < combos; ++mask) {
                        Board as_red(3), as_blue(3);
                        as_red.copy_from(board);
                        as_blue.copy_from(board);
                        as_red.play(c, RED);
                        as_blue.play(c, BLUE);
                        for (std::size_t bit = 0; bit < others.size(); ++bit) {
                            const Colour col = ((mask >> bit) & 1) ? BLUE : RED;
                            as_red.play(others[bit], col);
                            as_blue.play(others[bit], col);
                        }
                        require(as_red.winner() == as_blue.winner(), "dead cell altered completion winner");
                    }
                    ++dead_cell_verifications;
                }
            }
        }
    }
    require(dead_cell_verifications > 0, "dead cell detector must identify dead cells on 3x3");
    checks += 2;

    // 3. AMAF backpropagation perspective & same-player suffix check.
    Config cfg;
    cfg.policy = "rave_ts";
    cfg.finalize_defaults();
    cfg.ordering = false;
    cfg.swap = false;
    FastRng rng(42);
    SearchTree tree;
    tree.reset(9);
    Node n0; n0.to_play = RED; n0.amaf_offset = tree.allocate_amaf(10);
    Node n1; n1.to_play = BLUE; n1.move = 0; n1.amaf_offset = tree.allocate_amaf(10);
    tree.arena = {n0, n1};
    std::vector<Path> path{{0, 0}, {1, 1}};
    std::vector<Action> history{{0, RED}, {1, BLUE}, {2, RED}, {3, BLUE}};
    require(backpropagate(tree, path, history, BLUE, true) == 4, "AMAF update count");
    require(tree.amaf_visits[tree.arena[0].amaf_offset + 0] == 1 &&
            tree.amaf_visits[tree.arena[0].amaf_offset + 2] == 1 &&
            tree.amaf_visits[tree.arena[0].amaf_offset + 1] == 0, "AMAF same-player suffix");
    require(tree.amaf_wins[tree.arena[0].amaf_offset + 0] == 0 &&
            tree.amaf_wins[tree.arena[1].amaf_offset + 1] == 1 &&
            tree.amaf_wins[tree.arena[1].amaf_offset + 3] == 1, "AMAF winner perspective");
    require(tree.arena[0].wins == 0 && tree.arena[1].wins == 1, "node-to-play reward perspective");
    ++checks;

    // 4. Parent-child reward inversion (both Red and Blue maximize own win rate).
    Config ucb = cfg;
    ucb.policy = "ucb";
    ucb.finalize_defaults();
    ucb.exploration = 0;
    tree.reset(9);
    Node root; root.to_play = RED; root.visits = 20; root.first_child = 1; root.child_count = 2; root.state = NODE_EXPANDED;
    Node c1; c1.move = 0; c1.to_play = BLUE; c1.visits = 10; c1.wins = 10;
    Node c2; c2.move = 1; c2.to_play = BLUE; c2.visits = 10; c2.wins = 0;
    tree.arena = {root, c1, c2};
    require(select_child(tree, 0, -1, ucb, rng) == 2, "parent must invert child's rewards");
    tree.arena[0].to_play = BLUE; tree.arena[1].to_play = tree.arena[2].to_play = RED;
    require(select_child(tree, 0, -1, ucb, rng) == 2, "opponent also maximizes its own reward");
    ++checks;

    // 5. GRAVE ancestor AMAF inheritance check.
    Config grave_cfg;
    grave_cfg.policy = "grave_ucb";
    grave_cfg.finalize_defaults();
    grave_cfg.exploration = 0.0;
    grave_cfg.prior_weight = 0.0;
    tree.reset(9);
    const auto anc_amaf = tree.allocate_amaf(10);
    tree.amaf_visits[anc_amaf + 0] = 50; tree.amaf_wins[anc_amaf + 0] = 5;
    tree.amaf_visits[anc_amaf + 1] = 50; tree.amaf_wins[anc_amaf + 1] = 48;
    Node g_parent; g_parent.to_play = RED; g_parent.visits = 1; g_parent.first_child = 1; g_parent.child_count = 2;
    g_parent.state = NODE_EXPANDED; g_parent.amaf_offset = -1; // no local AMAF yet
    Node gc1; gc1.move = 0; gc1.to_play = BLUE; gc1.visits = 0;
    Node gc2; gc2.move = 1; gc2.to_play = BLUE; gc2.visits = 0;
    tree.arena = {g_parent, gc1, gc2};
    require(select_child(tree, 0, anc_amaf, grave_cfg, rng) == 2, "GRAVE must use ancestor AMAF for unvisited children");
    ++checks;

    // 6. Fast Beta/Gamma sampler statistical accuracy check across small and large regimes.
    FastRng stat_rng(12345);
    for (const auto& params : std::array<std::pair<double, double>, 3>{{{1.5, 4.5}, {8.0, 2.0}, {40.0, 60.0}}}) {
        const double a = params.first, b = params.second;
        double sum = 0.0, sq = 0.0;
        constexpr int N = 20000;
        for (int i = 0; i < N; ++i) {
            const double x = stat_rng.sample_beta(a, b);
            require(x > 0.0 && x < 1.0, "Beta sample must stay in (0, 1)");
            sum += x;
            sq += x * x;
        }
        const double mean = sum / N;
        const double var = sq / N - mean * mean;
        const double exp_mean = a / (a + b);
        const double exp_var = (a * b) / ((a + b) * (a + b) * (a + b + 1.0));
        require(std::abs(mean - exp_mean) < 0.015, "Beta sampler mean within tolerance");
        require(std::abs(var - exp_var) < 0.01, "Beta sampler variance within tolerance");
    }
    ++checks;

    // 7. Immediate tactical win and single-threat block + individual switches.
    Board win(3); win.play(0, RED); win.play(3, RED);
    require(tactical(win, RED) == 6, "immediate winning move");
    ++checks;
    Request winning{RED, win, -1, 5, "CHANGE"};
    require(decide(winning, cfg, 0).reason == "tactical_win", "root tactical win");
    winning.player = BLUE; require(decide(winning, cfg, 0).move == 6, "root tactical block");
    ++checks;
    Config no_win = cfg; no_win.win_check = false; no_win.iterations = 1;
    winning.player = RED;
    require(decide(winning, no_win, 0).reason != "tactical_win", "individual win-check switch");
    Config no_block = cfg; no_block.block_check = false; no_block.iterations = 1;
    winning.player = BLUE;
    require(decide(winning, no_block, 0).reason != "tactical_block", "individual block-check switch");
    ++checks;

    // 8. Terminal board rejection.
    win.play(6, RED);
    bool terminal_rejected = false;
    try { decide({BLUE, win, 6, 6, "CHANGE"}, cfg, 0); } catch (const std::invalid_argument&) { terminal_rejected = true; }
    require(terminal_rejected, "terminal board must not expand or return a move");
    ++checks;

    // 9. Bridge saves (interior + goal edge).
    Board bridge(5); bridge.play(1 * 5 + 2, RED); bridge.play(3 * 5 + 1, RED); bridge.play(2 * 5 + 2, BLUE);
    require(bridge_save(bridge, 2 * 5 + 2, RED) == 2 * 5 + 1, "interior bridge save");
    ++checks;
    Board wall(5); wall.play(1 * 5 + 1, RED); wall.play(0 * 5 + 2, BLUE);
    require(bridge_save(wall, 2, RED) == 1, "goal-edge bridge save");
    ++checks;

    // 10. Fixed-seed repeatability across all policies (including grave_ucb and grave_ts).
    for (const std::string policy : {"ucb", "ts", "rave_ucb", "rave_ts", "grave_ucb", "grave_ts"}) {
        Config pcfg;
        pcfg.policy = policy;
        pcfg.finalize_defaults();
        pcfg.workers = 3;
        pcfg.iterations = 301;
        pcfg.tactics = false;
        pcfg.node_cap = 2000;
        Request req{RED, Board(5), -1, 1, "START"};
        auto first = decide(req, pcfg, 0), second = decide(req, pcfg, 0);
        require(first.iterations == 301 && first.workers[0].iterations == 101 && first.workers[1].iterations == 100,
                "total worker iteration split");
        require(first.move == second.move && first.chosen_visits == second.chosen_visits && first.chosen_wins == second.chosen_wins,
                "fixed-seed repeatability");
        require((first.rave_updates > 0) == pcfg.rave(), "RAVE enabled counters must update");
        for (int i = 0; i < 3; ++i)
            require(first.workers[i].seed == second.workers[i].seed && first.workers[i].rave_updates == second.workers[i].rave_updates,
                    "worker repeatability");
    }
    ++checks;

    // 11. Tree reuse verification across 2 plies (and clean reset on mismatched state).
    {
        Config reuse_cfg;
        reuse_cfg.policy = "grave_ts";
        reuse_cfg.finalize_defaults();
        reuse_cfg.workers = 1;
        reuse_cfg.iterations = 600;
        reuse_cfg.tactics = false;
        reuse_cfg.swap = false;
        reuse_cfg.tree_reuse = true;
        EngineSession session;
        Board b5(5);
        auto d1 = decide({RED, b5, -1, 1, "START"}, reuse_cfg, 0, &session);
        require(d1.reused_nodes == 0, "fresh START must not reuse");
        b5.play(d1.move, RED);
        // Pick an opponent reply that is in the expanded tree.
        int opp_reply = -1;
        const int c1_id = session.trees[0].find_child(0, d1.move);
        if (c1_id >= 0 && session.trees[0].arena[c1_id].expanded() && session.trees[0].arena[c1_id].child_count > 0) {
            opp_reply = session.trees[0].arena[session.trees[0].arena[c1_id].first_child].move;
        }
        if (opp_reply < 0) {
            for (int m = 6; m < 25; ++m) if (b5.colour[m] == EMPTY) { opp_reply = m; break; }
        }
        b5.play(opp_reply, BLUE);
        auto d2 = decide({RED, b5, opp_reply, 3, "CHANGE"}, reuse_cfg, 0, &session);
        require(d2.reused_nodes >= 1, "tree reuse should carry subtree across 2 plies");
        // Now send an unrelated board; reuse must safely reset.
        Board unrelated(5); unrelated.play(0, RED); unrelated.play(24, BLUE);
        auto d3 = decide({RED, unrelated, 24, 3, "CHANGE"}, reuse_cfg, 0, &session);
        require(d3.reused_nodes == 0, "unrelated board must reset tree reuse");
    }
    ++checks;

    // 12. Node cap bounds allocation without cancelling rollouts, and root-only fallback.
    cfg.node_cap = 3; cfg.iterations = 100; cfg.workers = 1; cfg.tactics = false;
    auto capped = decide({RED, Board(5), -1, 1, "START"}, cfg, 0);
    require(capped.nodes <= 3 && capped.workers[0].cap_reached && capped.iterations == 100,
            "node cap bounds allocation without cancelling rollouts");
    ++checks;
    cfg.node_cap = 1;
    auto root_only = decide({RED, Board(5), -1, 1, "START"}, cfg, 0);
    require(root_only.nodes == 1 && root_only.reason == "node_cap_fallback", "root-only cap must be labelled as fallback");
    ++checks;

    // 13. Monotonic deadline & game budget exhaustion.
    cfg.node_cap = 10000; cfg.seconds = 0.005; cfg.iterations = 10000000;
    auto timed = decide({RED, Board(11), -1, 1, "START"}, cfg, 0);
    require(timed.seconds < 1 && timed.iterations < cfg.iterations, "monotonic deadline completes promptly");
    ++checks;
    auto exhausted = decide({RED, Board(11), -1, 1, "START"}, cfg, cfg.game_seconds);
    require(exhausted.iterations == 0 && exhausted.reason == "budget_exhausted_fallback", "game budget exhaustion");
    ++checks;

    // 14. Protocol V2/V3 parsing and strict 11x11 validation.
    std::string empty11;
    for (int r = 0; r < 11; ++r) {
        if (r > 0) empty11 += ',';
        empty11 += "00000000000";
    }
    auto parsed = parse_request("V2;B;11;SWAP;;" + empty11 + ";3\r");
    require(parsed.player == BLUE && parsed.last_move == -1 && parsed.turn == 3, "explicit swap colour");
    bool malformed_rejected = false;
    try { parse_request("V2;R;11;START;;" + empty11 + ",;1"); } catch (const std::exception&) { malformed_rejected = true; }
    require(malformed_rejected, "malformed board rejection");
    bool non11_rejected = false;
    try { parse_request("V2;R;5;START;;00000,00000,00000,00000,00000;1"); } catch (const std::exception&) { non11_rejected = true; }
    require(non11_rejected, "non-11x11 board rejection");
    ++checks;
    auto external = parse_request("V3;R;11;START;;" + empty11 + ";1;0.004;0.002");
    require(external.move_allowance == .004 && external.external_remaining == .002, "V3 independent referee budgets");
    cfg.tactics = false; cfg.swap = false; cfg.seconds = 0; cfg.iterations = 10000000;
    auto external_limited = decide(external, cfg, 0);
    require(external_limited.effective_allowance == .002 && external_limited.iterations < cfg.iterations,
            "V3 allowance cannot exceed external remaining game time");
    external.move_allowance = 0;
    auto external_exhausted = decide(external, cfg, 0);
    require(external_exhausted.iterations == 0 && external_exhausted.move >= 0,
            "zero V3 allocation produces a legal fallback");
    external.move_allowance = 1; external.external_remaining = 1;
    auto own_exhausted = decide(external, cfg, cfg.game_seconds);
    require(own_exhausted.iterations == 0, "external request cannot bypass configured game ceiling");
    bool invalid_external = false;
    try { parse_request("V3;R;11;START;;" + empty11 + ";1;nan;2"); } catch (const std::exception&) { invalid_external = true; }
    require(invalid_external, "nonfinite external allocation rejection");
    ++checks;

    // 15. MCTS-Solver: 2-ply double-threat forced win on 5x5 (no 1-ply win for either side).
    {
        Board b5(5);
        b5.play(0 * 5 + 2, RED);
        b5.play(1 * 5 + 2, RED);
        b5.play(2 * 5 + 2, RED);
        b5.play(3 * 5 + 2, BLUE);
        b5.play(2 * 5 + 3, BLUE);
        require(tactical(b5, RED) < 0 && tactical(b5, BLUE) < 0, "no 1-ply win in 2-ply solver test");
        Config scfg;
        scfg.policy = "grave_ts";
        scfg.finalize_defaults();
        scfg.workers = 1;
        scfg.iterations = 400;
        scfg.explicit_iterations = false; // allow early stop on proven win
        scfg.tactics = true;
        scfg.swap = false;
        scfg.solver = true;
        auto solved = decide({RED, b5, 2 * 5 + 3, 6, "CHANGE"}, scfg, 0);
        require(solved.solver_status == "proven_win", "solver must prove 2-ply double-threat win");
        Board after(5); after.copy_from(b5); after.play(solved.move, RED);
        int t = -1;
        require(count_threats(after, RED, t) >= 2, "chosen proven winning move must create double threat");
    }
    ++checks;

    // 16. MCTS-Solver exact soundness proof against independent 3x3 minimax oracle.
    {
        auto oracle_minimax = [](auto&& self, const Board& b, Colour to_play) -> Colour {
            const Colour w = b.winner();
            if (w != EMPTY) return w;
            for (int i = 0; i < b.empty_count; ++i) {
                Board next(b.n); next.copy_from(b);
                next.play_unchecked(b.empty[i], to_play);
                if (self(self, next, opposite(to_play)) == to_play) return to_play;
            }
            return opposite(to_play);
        };
        Config scfg;
        scfg.policy = "grave_ts";
        scfg.finalize_defaults();
        scfg.workers = 1;
        scfg.iterations = 1500;
        scfg.explicit_iterations = true;
        scfg.tactics = false;
        scfg.swap = false;
        scfg.solver = true;
        FastRng test_rng(98765);
        int proven_checked = 0;
        for (int trial = 0; trial < 40; ++trial) {
            Board b3(3);
            int plies = 2 + test_rng.next_bounded(4);
            Colour turn_c = RED;
            for (int p = 0; p < plies && b3.winner() == EMPTY; ++p) {
                b3.play_unchecked(b3.empty[test_rng.next_bounded(b3.empty_count)], turn_c);
                turn_c = opposite(turn_c);
            }
            if (b3.winner() != EMPTY) continue;
            const Colour exact = oracle_minimax(oracle_minimax, b3, turn_c);
            auto d = decide({turn_c, b3, -1, plies + 1, "START"}, scfg, 0);
            if (d.solver_status == "proven_win") {
                require(exact == turn_c, "proven_win contradicted exact 3x3 minimax");
                Board after(3); after.copy_from(b3); after.play_unchecked(d.move, turn_c);
                require(oracle_minimax(oracle_minimax, after, opposite(turn_c)) == turn_c,
                        "proven_win move did not preserve exact minimax win");
                ++proven_checked;
            } else if (d.solver_status == "proven_loss") {
                require(exact == opposite(turn_c), "proven_loss contradicted exact 3x3 minimax");
                ++proven_checked;
            }
        }
        require(proven_checked >= 15, "solver should solve nonterminal 3x3 positions");

        // Exhaustive 3x3 soundness proof for Disjoint-Carrier VC-Solver across all 19,683 boards:
        // whenever has_disjoint_vc_win(b, p) is true on a nonterminal board, exact minimax MUST
        // prove p wins even when opposite(p) moves first (zero false positives).
        int vc_verified = 0;
        for (int mask = 0; mask < 19683; ++mask) {
            Board b3(3);
            int tmp = mask;
            for (int c = 0; c < 9; ++c, tmp /= 3) {
                const int v = tmp % 3;
                if (v == 1) b3.play(c, RED);
                else if (v == 2) b3.play(c, BLUE);
            }
            if (b3.winner() != EMPTY) continue;
            for (Colour p : {RED, BLUE}) {
                if (has_disjoint_vc_win(b3, p, nullptr, true, true)) {
                    require(oracle_minimax(oracle_minimax, b3, opposite(p)) == p,
                            "VC-Solver (edge3+semi) false positive contradicted exact 3x3 minimax");
                    ++vc_verified;
                }
            }
        }
        require(vc_verified >= 500, "VC-Solver must detect nonterminal 3x3 virtual connections");

        // 11x11 5-stone disjoint-carrier bridge chain VC-win and VC-mustplay verification.
        Board b11(11);
        b11.play(1 * 11 + 5, RED);
        b11.play(3 * 11 + 4, RED);
        // Leave (5, 3) empty.
        b11.play(7 * 11 + 2, RED);
        b11.play(9 * 11 + 1, RED);
        require(!has_disjoint_vc_win(b11, RED), "incomplete 11x11 VC chain must not trigger");
        require(find_vc_win_move(b11, RED) == 5 * 11 + 3, "find_vc_win_move must find 11x11 bridge completion");
        CellBitSet mp;
        const int mp_cnt = compute_vc_mustplay(b11, RED, mp);
        require(mp_cnt >= 1 && mp_cnt <= 15 && mp.test(5 * 11 + 3),
                "compute_vc_mustplay must prune >85% of 11x11 board and include winning move");
    }
    ++checks;

    // 17. Two-Distance connectivity verification (edge bridges, choke points, transpose symmetry).
    {
        Board e5(5);
        std::array<std::uint8_t, MAX_CELLS> rt{};
        compute_two_distance_from_edge(e5, RED, 1U, rt);
        // Row 0 touches top edge directly (d2=1); row 1 cells (1,0..3) have 2-cell bridge to row 0 (d2=2);
        // (1,4) has only one row-0 neighbour (0,4), so d2 must be 3.
        for (int y = 0; y < 5; ++y) require(rt[0 * 5 + y] == 1, "two-distance row 0 must be 1");
        for (int y = 0; y < 4; ++y) require(rt[1 * 5 + y] == 2, "two-distance row 1 interior bridge must be 2");
        require(rt[1 * 5 + 4] == 3, "two-distance obtuse side (1,4) without bridge must be 3");
        // Transpose + colour-swap symmetry test on a nontrivial 5x5 position.
        Board a5(5), b5(5);
        a5.play(0 * 5 + 2, RED); a5.play(1 * 5 + 2, RED); a5.play(3 * 5 + 1, RED);
        a5.play(2 * 5 + 3, BLUE); a5.play(2 * 5 + 0, BLUE);
        b5.play(2 * 5 + 0, BLUE); b5.play(2 * 5 + 1, BLUE); b5.play(1 * 5 + 3, BLUE);
        b5.play(3 * 5 + 2, RED); b5.play(0 * 5 + 2, RED);
        auto pa = compute_two_distance_potential(a5);
        auto pb = compute_two_distance_potential(b5);
        require(pa.min_red == pb.min_blue && pa.min_blue == pb.min_red, "two-distance transpose symmetry");
        // Bridging choke point (2,1) or (2,2) must have strictly lower RED potential than far corner (4,4).
        require(pa.pot_red[2 * 5 + 2] < pa.pot_red[4 * 5 + 4], "two-distance must highlight critical choke cell");
    }
    ++checks;

    // 18. Lock-Free Shared-Tree Parallel MCTS: 4 threads, exact visit & batched-AMAF conservation, zero vloss leak.
    {
        Config stcfg;
        stcfg.policy = "grave_ts";
        stcfg.finalize_defaults();
        stcfg.workers = 4;
        stcfg.iterations = 4000;
        stcfg.explicit_iterations = true;
        stcfg.shared_tree_mode = 1;
        stcfg.batched_amaf = true;
        stcfg.tactics = false;
        stcfg.swap = false;
        stcfg.tree_reuse = true;
        stcfg.solver = true;
        EngineSession s_sess;
        Board b5(5);
        auto d1 = decide({RED, b5, -1, 1, "START"}, stcfg, 0, &s_sess);
        require(d1.used_shared_tree && d1.iterations == 4000 && d1.nodes > 1, "shared tree must execute 4 threads");
        require(s_sess.shared_tree.nodes[0].load_visits() == 4000,
                "batched shared root visits must conserve exact iteration total");
        const auto& sroot = s_sess.shared_tree.nodes[0];
        std::uint64_t child_v_sum = 0;
        for (int i = 0; i < static_cast<int>(sroot.child_count); ++i) {
            child_v_sum += s_sess.shared_tree.nodes[sroot.first_child + i].load_visits();
        }
        require(child_v_sum == 4000, "shared root children visits must sum to exact total");
        require(sroot.amaf_offset >= 0 && s_sess.shared_tree.amaf != nullptr, "shared root must have AMAF table");
        std::uint64_t root_amaf_sum = 0;
        for (int c = 0; c < 25; ++c) {
            const auto ae = s_sess.shared_tree.amaf[sroot.amaf_offset + c].load(std::memory_order_relaxed);
            const auto av = static_cast<std::uint32_t>(ae);
            const auto aw = static_cast<std::uint32_t>(ae >> 32);
            require(aw <= av, "batched AMAF wins cannot exceed visits");
            root_amaf_sum += av;
        }
        require(root_amaf_sum > 0, "batched AMAF must flush non-zero updates");
        // Verify virtual loss returned to exact 0 on every allocated node.
        const int ncnt = s_sess.shared_tree.node_count.load(std::memory_order_relaxed);
        for (int i = 0; i < ncnt; ++i) {
            require(s_sess.shared_tree.nodes[i].load_vloss() == 0,
                    "shared tree virtual loss leaked");
        }
        b5.play(d1.move, RED);
        int opp_m = -1;
        const int sc1 = s_sess.shared_tree.find_child(0, d1.move);
        if (sc1 >= 0 && (s_sess.shared_tree.nodes[sc1].state.load(std::memory_order_relaxed) & NODE_EXPANDED) != 0 &&
            s_sess.shared_tree.nodes[sc1].child_count > 0) {
            opp_m = s_sess.shared_tree.nodes[s_sess.shared_tree.nodes[sc1].first_child].move;
        }
        if (opp_m < 0) {
            for (int m = 6; m < 25; ++m) if (b5.colour[m] == EMPTY) { opp_m = m; break; }
        }
        b5.play(opp_m, BLUE);
        auto d2 = decide({RED, b5, opp_m, 3, "CHANGE"}, stcfg, 0, &s_sess);
        require(d2.reused_nodes >= 1, "shared tree reuse must carry subtree across 2 plies");
    }
    ++checks;

    // 19. MoHex 2.0 6-ring pattern code RED/BLUE transpose symmetry & pattern-rollout legality.
    {
        Board a5(5), b5(5);
        a5.play(0 * 5 + 2, RED); a5.play(1 * 5 + 3, RED); a5.play(2 * 5 + 1, RED);
        a5.play(2 * 5 + 2, BLUE); a5.play(3 * 5 + 0, BLUE);
        b5.play(2 * 5 + 0, BLUE); b5.play(3 * 5 + 1, BLUE); b5.play(1 * 5 + 2, BLUE);
        b5.play(2 * 5 + 2, RED); b5.play(0 * 5 + 3, RED);
        for (int x = 0; x < 5; ++x) {
            for (int y = 0; y < 5; ++y) {
                const int cr = ring6_pattern_code(a5, x * 5 + y, RED);
                const int cb = ring6_pattern_code(b5, y * 5 + x, BLUE);
                require(cr == cb, "6-ring pattern code must match under transpose + colour swap");
            }
        }
        auto pw = build_pattern_weights(0.45);
        FastRng prng(2026);
        for (int trial = 0; trial < 50; ++trial) {
            int mv = pattern_rollout_move(a5, 2 * 5 + 2, RED, pw, prng);
            require(mv >= 0 && mv < 25 && a5.colour[mv] == EMPTY, "pattern rollout must return legal empty cell");
        }
    }
    ++checks;

    // 20. Pie-rule opening book, calibrated 11x11 swap map, and lock-free Pondering zero-vloss + subtree reuse.
    {
        Board b11(11);
        require(!should_swap(b11, 0 * 11 + 5), "row 0 should not be swapped");
        require(!should_swap(b11, 1 * 11 + 8), "weak i2 should not be swapped");
        require(!should_swap(b11, 2 * 11 + 9), "weak j3 should not be swapped");
        require(should_swap(b11, 5 * 11 + 5), "center f6 must be swapped");
        require(should_swap(b11, 1 * 11 + 9), "acute-side j2 must be swapped");
        require(should_swap(b11, 2 * 11 + 2), "3rd-row c3 must be swapped");
        Config bkcfg;
        bkcfg.policy = "grave_ts";
        bkcfg.finalize_defaults();
        bkcfg.opening_book = true;
        bkcfg.swap = true;
        bkcfg.seconds = 1.0;
        auto dbk = decide({RED, b11, -1, 1, "START"}, bkcfg, 0, nullptr);
        require(dbk.reason == "pie_rule_opening_book" && dbk.move >= 0 && dbk.move < 121,
                "opening book must return balanced 11x11 opening");

        // Pondering start/stop + 1-ply subtree inheritance + zero virtual-loss leak.
        Config pcfg;
        pcfg.policy = "grave_ts";
        pcfg.finalize_defaults();
        pcfg.workers = 4;
        pcfg.seconds = 0.05;
        pcfg.iterations = 1000000ULL;
        pcfg.shared_tree_mode = 1;
        pcfg.tactics = false;
        pcfg.swap = false;
        pcfg.tree_reuse = true;
        EngineSession psess;
        PonderController pctrl;
        Board b5(5);
        b5.play(2 * 5 + 2, RED);
        Request preq{BLUE, b5, 2 * 5 + 2, 2, "CHANGE"};
        pctrl.start(psess, preq, pcfg);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const std::uint64_t piters = pctrl.stop_and_join();
        require(piters > 0, "pondering must accumulate background iterations");
        const int pncnt = psess.shared_tree.node_count.load(std::memory_order_relaxed);
        for (int i = 0; i < pncnt; ++i) {
            require(psess.shared_tree.nodes[i].load_vloss() == 0,
                    "pondering virtual loss leaked");
        }
        // Pick the most-visited child under pondered root as opponent's reply and verify 1-ply inheritance.
        int best_opp = -1;
        std::uint32_t best_v = 0;
        const auto& proot = psess.shared_tree.nodes[0];
        for (int i = 0; i < static_cast<int>(proot.child_count); ++i) {
            const auto& ch = psess.shared_tree.nodes[proot.first_child + i];
            const auto cv = ch.load_visits();
            if (cv > best_v) { best_v = cv; best_opp = ch.move; }
        }
        require(best_opp >= 0 && best_v > 0, "pondered root must have visited children");
        b5.play(best_opp, BLUE);
        auto dafter = decide({RED, b5, best_opp, 3, "CHANGE"}, pcfg, 0, &psess);
        require(dafter.reused_visits >= best_v, "decide must inherit pondered subtree visits");
    }
    ++checks;

    // 21. 128-strip Ziggurat Normal Sampler mathematical & statistical verification.
    {
        const auto& zig = ZigguratNormal::instance();
        const double top_err = std::abs(zig.f[127] + ZigguratNormal::V / zig.x[127] - 1.0);
        require(top_err < 1e-12, "Ziggurat top strip area mismatch");
        FastRng zrng(314159);
        double s1 = 0.0, s2 = 0.0, s4 = 0.0;
        int tails = 0;
        constexpr int ZN = 200000;
        for (int i = 0; i < ZN; ++i) {
            const double z = zrng.next_normal();
            const double z2 = z * z;
            s1 += z;
            s2 += z2;
            s4 += z2 * z2;
            if (std::abs(z) > ZigguratNormal::R) ++tails;
        }
        const double mean = s1 / ZN;
        const double var = s2 / ZN - mean * mean;
        const double kurt = (s4 / ZN) / (var * var);
        require(std::abs(mean) < 0.01, "Ziggurat mean out of bounds");
        require(std::abs(var - 1.0) < 0.015, "Ziggurat variance out of bounds");
        require(std::abs(kurt - 3.0) < 0.1, "Ziggurat kurtosis out of bounds");
        require(tails >= 60 && tails <= 200, "Ziggurat tail frequency out of bounds");
    }
    ++checks;

    // 22. BitBoard128 flood-fill and branchless ring6_pattern_code_bb exact equivalence.
#if defined(__SIZEOF_INT128__)
    {
        // Exhaustive 3x3 check across all 19,683 states.
        for (int encoded = 0; encoded < 19683; ++encoded) {
            Board b3(3);
            int val = encoded;
            for (int m = 0; m < 9; ++m, val /= 3) {
                const int c = val % 3;
                if (c != 2) b3.play(m, static_cast<Colour>(c));
            }
            RolloutBoard128 rb;
            rb.init_from(b3);
            require(bitboard128_wins(rb.bb[RED], RED, *rb.topo) == b3.wins(RED), "BB128 3x3 red mismatch");
            require(bitboard128_wins(rb.bb[BLUE], BLUE, *rb.topo) == b3.wins(BLUE), "BB128 3x3 blue mismatch");
        }
        // 10,000 random complete & partial 11x11 boards + branchless ring6 code parity.
        FastRng brng(20261226);
        for (int trial = 0; trial < 10000; ++trial) {
            Board b11(11);
            const int target_stones = (trial < 5000) ? 121 : (20 + brng.next_bounded(95));
            Colour turn_c = RED;
            for (int s = 0; s < target_stones; ++s) {
                const int mv = b11.empty[brng.next_bounded(b11.empty_count)];
                b11.play_unchecked(mv, turn_c);
                turn_c = opposite(turn_c);
            }
            RolloutBoard128 rb;
            rb.init_from(b11);
            require(bitboard128_wins(rb.bb[RED], RED, *rb.topo) == b11.wins(RED), "BB128 11x11 red mismatch");
            require(bitboard128_wins(rb.bb[BLUE], BLUE, *rb.topo) == b11.wins(BLUE), "BB128 11x11 blue mismatch");
            if (trial < 200) {
                for (int i = 0; i < b11.empty_count; ++i) {
                    const int c = b11.empty[i];
                    require(ring6_pattern_code_bb(rb.colour.data(), *rb.topo, c, RED) ==
                            ring6_pattern_code(b11, c, RED), "ring6_bb RED mismatch");
                    require(ring6_pattern_code_bb(rb.colour.data(), *rb.topo, c, BLUE) ==
                            ring6_pattern_code(b11, c, BLUE), "ring6_bb BLUE mismatch");
                }
            }
        }
    }
    ++checks;
#endif

    // 23. Progressive Widening prior-order preservation and MCTS-Solver soundness check.
    {
        Config pwcfg;
        pwcfg.policy = "grave_ts";
        pwcfg.finalize_defaults();
        pwcfg.workers = 4;
        pwcfg.iterations = 3000;
        pwcfg.explicit_iterations = true;
        pwcfg.shared_tree_mode = 1;
        pwcfg.prog_widen = true;
        pwcfg.pw_min = 4;
        pwcfg.pw_c = 1.5;
        pwcfg.solver = true;
        pwcfg.tactics = false;
        pwcfg.swap = false;
        Board b5(5);
        b5.play(0 * 5 + 2, RED);
        b5.play(1 * 5 + 2, RED);
        b5.play(2 * 5 + 2, RED);
        b5.play(3 * 5 + 2, BLUE);
        b5.play(2 * 5 + 3, BLUE);
        auto dp = decide({RED, b5, 2 * 5 + 3, 6, "CHANGE"}, pwcfg, 0);
        require(dp.solver_status == "proven_win", "progressive widening must preserve 5x5 solver proven_win");
        // Verify narrow pw_min still expands beyond limit if all open moves are proven-losing.
        pwcfg.tenuki = false;
        EngineSession pw_sess;
        Board b11(11);
        b11.play(5 * 11 + 5, RED);
        auto d11 = decide({BLUE, b11, 5 * 11 + 5, 2, "CHANGE"}, pwcfg, 0, &pw_sess);
        require(d11.move >= 0 && d11.move < 121 && b11.colour[d11.move] == EMPTY, "progressive widening must return legal move");
        const auto& prt = pw_sess.shared_tree.nodes[0];
        for (int i = 1; i < static_cast<int>(prt.child_count); ++i) {
            const auto prev_p = pwcfg.pat12_pb ? (pw_sess.shared_tree.nodes[prt.first_child + i - 1].prior_bonus >> 8)
                                               : pw_sess.shared_tree.nodes[prt.first_child + i - 1].prior_bonus;
            const auto curr_p = pwcfg.pat12_pb ? (pw_sess.shared_tree.nodes[prt.first_child + i].prior_bonus >> 8)
                                               : pw_sess.shared_tree.nodes[prt.first_child + i].prior_bonus;
            require(prev_p >= curr_p,
                    "progressive widening children must stay sorted by descending prior");
        }
        // Verify tenuki reservation preserves >= 4 far-field moves inside pw_min.
        pwcfg.tenuki = true;
        pwcfg.pw_min = 16;
        EngineSession tk_sess;
        auto dt11 = decide({BLUE, b11, 5 * 11 + 5, 2, "CHANGE"}, pwcfg, 0, &tk_sess);
        require(dt11.move >= 0 && dt11.move < 121 && b11.colour[dt11.move] == EMPTY, "tenuki reservation must return legal move");
        const auto& trt = tk_sess.shared_tree.nodes[0];
        int far_cnt = 0;
        for (int i = 0; i < 16 && i < static_cast<int>(trt.child_count); ++i) {
            if (hex_grid_dist(tk_sess.shared_tree.nodes[trt.first_child + i].move, 5 * 11 + 5, 11) >= 3) ++far_cnt;
        }
        require(far_cnt >= 4, "tenuki reservation must include at least 4 far-field candidates in pw_min");
    }
    ++checks;

    // 24. Anshelevich electrical resistor-network solver symmetry & choke-point detection.
    {
        Board a5(5), b5(5);
        a5.play(0 * 5 + 2, RED); a5.play(1 * 5 + 2, RED); a5.play(3 * 5 + 1, RED);
        a5.play(2 * 5 + 3, BLUE); a5.play(2 * 5 + 0, BLUE);
        b5.play(2 * 5 + 0, BLUE); b5.play(2 * 5 + 1, BLUE); b5.play(1 * 5 + 3, BLUE);
        b5.play(3 * 5 + 2, RED); b5.play(0 * 5 + 2, RED);
        auto ea = compute_electrical_potential(a5);
        auto eb = compute_electrical_potential(b5);
        for (int x = 0; x < 5; ++x) {
            for (int y = 0; y < 5; ++y) {
                if (a5.colour[x * 5 + y] != EMPTY) continue;
                require(std::abs(ea.power[RED][x * 5 + y] - eb.power[BLUE][y * 5 + x]) < 0.03f,
                        "electrical power transpose symmetry RED->BLUE");
                require(std::abs(ea.power[BLUE][x * 5 + y] - eb.power[RED][y * 5 + x]) < 0.03f,
                        "electrical power transpose symmetry BLUE->RED");
            }
        }
        require(ea.power[RED][2 * 5 + 2] > ea.power[RED][4 * 5 + 4],
                "electrical power must highlight critical choke cell over far corner");
        require(ea.conductance[RED] > 0.0f && ea.conductance[BLUE] > 0.0f,
                "electrical conductance must be strictly positive on open 5x5");
        require(std::abs(ea.conductance[RED] - eb.conductance[BLUE]) < 0.05f &&
                std::abs(ea.conductance[BLUE] - eb.conductance[RED]) < 0.05f,
                "electrical conductance must match under transpose + colour swap");
    }
    ++checks;

    // 25. Exact 3rd-row Edge Template IIIa (8-cell Ziggurat) soundness & 5x5 center proof.
    {
        Board e5(5);
        require(find_vc_win_move(e5, RED, true) == 2 * 5 + 2,
                "3rd-row Template IIIa must prove 5x5 center (2,2) as instant 1-stone win");
        Board r6(6), b6(6);
        r6.play(2 * 6 + 2, RED); r6.play(3 * 6 + 2, RED);
        b6.play(2 * 6 + 2, BLUE); b6.play(2 * 6 + 3, BLUE);
        require(has_disjoint_vc_win(r6, RED, nullptr, true), "6x6 RED double Template IIIa must prove win");
        require(has_disjoint_vc_win(b6, BLUE, nullptr, true), "6x6 BLUE transposed Template IIIa must prove win");
        r6.play(0 * 6 + 2, BLUE); r6.play(0 * 6 + 3, BLUE);
        require(!has_disjoint_vc_win(r6, RED, nullptr, true), "blocking both L/R 3rd-row templates must invalidate VC win");

        // Verify 0 false positives on 4x4 against exact minimax for both vc_edge3 and ab_prove_position.
        auto exact_mm = [](auto&& self, const Board& b, Colour to_play) -> Colour {
            const Colour w = b.winner();
            if (w != EMPTY) return w;
            Board next(b.n);
            for (int i = 0; i < b.empty_count; ++i) {
                next.copy_from(b);
                next.play_unchecked(b.empty[i], to_play);
                if (self(self, next, opposite(to_play)) == to_play) return to_play;
            }
            return opposite(to_play);
        };
        FastRng mrng(424242);
        int edge3_hits = 0, ab_hits = 0;
        for (int t = 0; t < 250; ++t) {
            Board b4(4);
            const int plies = 7 + mrng.next_bounded(4); // 6..9 empty cells -> instant exact minimax
            Colour tc = RED;
            for (int p = 0; p < plies && b4.winner() == EMPTY; ++p) {
                b4.play_unchecked(b4.empty[mrng.next_bounded(b4.empty_count)], tc);
                tc = opposite(tc);
            }
            if (b4.winner() != EMPTY) continue;
            for (Colour p : {RED, BLUE}) {
                if (has_disjoint_vc_win(b4, p, nullptr, true, true)) {
                    require(exact_mm(exact_mm, b4, opposite(p)) == p,
                            "vc_edge3/vc_semi false positive contradicted exact 4x4 minimax");
                    ++edge3_hits;
                }
            }
            int bud = 400;
            const auto test_dl = Clock::now() + std::chrono::seconds(5);
            AbProofTT test_tt;
            std::uint64_t trl = 0, trh = 0, tbl = 0, tbh = 0;
            AbProofTT::board_masks(b4, trl, trh, tbl, tbh);
            const std::int8_t abv = ab_prove_position(b4, tc, 5, bud, true, test_dl, true, &test_tt, trl, trh, tbl, tbh, 22);
            if (abv != 0) {
                const Colour ex = exact_mm(exact_mm, b4, tc);
                require((abv == 1 && ex == tc) || (abv == -1 && ex == opposite(tc)),
                        "ab_prove_position with TT contradicted exact 4x4 minimax");
                ++ab_hits;
            }
            CellBitSet mp;
            const int mpc = compute_vc_mustplay(b4, opposite(tc), mp, true);
            if (mpc >= 0 && find_vc_win_move(b4, tc, true) < 0) {
                const int dv = find_double_vc_win_move(b4, tc, mpc, mp, true);
                if (dv >= 0) {
                    Board after(4); after.copy_from(b4); after.play_unchecked(dv, tc);
                    require(exact_mm(exact_mm, after, opposite(tc)) == tc,
                            "find_double_vc_win_move contradicted exact 4x4 minimax");
                }
            }
        }
        require(edge3_hits >= 5 && ab_hits >= 40, "4x4 soundness harness must exercise vc_edge3 and ab_prove_position");

        // 26. Multi-pass AND/OR H-Search exhaustive 3x3 + 4x4 exact minimax soundness proof.
        const auto hs_dl = Clock::now() + std::chrono::seconds(10);
        int hs3_vc = 0, hs3_win = 0, hs3_mp = 0;
        for (int encoded = 0; encoded < 19683; ++encoded) {
            Board b3(3);
            int val = encoded;
            for (int m = 0; m < 9; ++m, val /= 3) {
                const int c = val % 3;
                if (c != 2) b3.play(m, static_cast<Colour>(c));
            }
            if (b3.winner() != EMPTY || b3.empty_count < 2) continue;
            for (Colour p : {RED, BLUE}) {
                const auto hr = hsearch_analyze(b3, p, hs_dl, true, 5000);
                if (hr.has_vc) {
                    require(exact_mm(exact_mm, b3, opposite(p)) == p,
                            "hsearch_analyze has_vc false positive on 3x3");
                    ++hs3_vc;
                }
                if (hr.win_move >= 0) {
                    Board after(3); after.copy_from(b3); after.play_unchecked(hr.win_move, p);
                    require(exact_mm(exact_mm, after, opposite(p)) == p,
                            "hsearch_analyze win_move false positive on 3x3");
                    ++hs3_win;
                }
                if (hr.mp_count > 0) {
                    // Verify EVERY empty move outside mustplay loses for opposite(p)!
                    for (int i = 0; i < b3.empty_count; ++i) {
                        const int m = b3.empty[i];
                        if (hr.mustplay.test(m)) continue;
                        Board after(3); after.copy_from(b3); after.play_unchecked(m, opposite(p));
                        require(exact_mm(exact_mm, after, p) == p,
                                "hsearch_analyze mustplay pruned a winning/defending move on 3x3");
                    }
                    ++hs3_mp;
                }
            }
        }
        int hs4_vc = 0, hs4_win = 0, hs4_mp = 0;
        for (int t = 0; t < 300; ++t) {
            Board b4(4);
            const int plies = 7 + mrng.next_bounded(4);
            Colour tc = RED;
            for (int p = 0; p < plies && b4.winner() == EMPTY; ++p) {
                b4.play_unchecked(b4.empty[mrng.next_bounded(b4.empty_count)], tc);
                tc = opposite(tc);
            }
            if (b4.winner() != EMPTY) continue;
            for (Colour p : {RED, BLUE}) {
                const auto hr = hsearch_analyze(b4, p, hs_dl, true, 12000);
                if (hr.has_vc) {
                    require(exact_mm(exact_mm, b4, opposite(p)) == p,
                            "hsearch_analyze has_vc false positive on 4x4");
                    ++hs4_vc;
                }
                if (hr.win_move >= 0) {
                    Board after(4); after.copy_from(b4); after.play_unchecked(hr.win_move, p);
                    require(exact_mm(exact_mm, after, opposite(p)) == p,
                            "hsearch_analyze win_move false positive on 4x4");
                    ++hs4_win;
                }
                if (hr.mp_count > 0) {
                    for (int i = 0; i < b4.empty_count; ++i) {
                        const int m = b4.empty[i];
                        if (hr.mustplay.test(m)) continue;
                        Board after(4); after.copy_from(b4); after.play_unchecked(m, opposite(p));
                        require(exact_mm(exact_mm, after, p) == p,
                                "hsearch_analyze mustplay pruned a defending move on 4x4");
                    }
                    ++hs4_mp;
                }
            }
        }
        require(hs3_vc >= 50 && hs3_win >= 50 && hs3_mp >= 50 && hs4_vc >= 10 && hs4_win >= 20,
                "H-Search soundness harness must exercise VC, win_move, and mustplay on 3x3 and 4x4");

        // 27. ICE Fill-In (D1+ dead + C1 2-cell captured) & Acyclic 1-Vulnerable exhaustive 3x3 + 4x4 minimax proof.
        int ice3_filled = 0, ice3_vuln = 0, ice4_filled = 0;
        for (int encoded = 0; encoded < 19683; ++encoded) {
            Board b3(3);
            int val = encoded;
            for (int m = 0; m < 9; ++m, val /= 3) {
                const int c = val % 3;
                if (c != 2) b3.play(m, static_cast<Colour>(c));
            }
            if (b3.winner() != EMPTY) continue;
            IceFillIn fi;
            compute_ice_fillin(b3, fi);
            if (fi.any_filled) {
                ++ice3_filled;
                for (Colour tp : {RED, BLUE}) {
                    require(exact_mm(exact_mm, b3, tp) == exact_mm(exact_mm, fi.filled, tp),
                            "compute_ice_fillin altered 3x3 exact minimax winner");
                }
            }
            if (fi.filled.winner() == EMPTY) {
                for (Colour tp : {RED, BLUE}) {
                    CellBitSet vm;
                    compute_ice_vulnerable(fi.filled, tp, vm);
                    if (vm.any()) {
                        ++ice3_vuln;
                        const Colour orig_w = exact_mm(exact_mm, fi.filled, tp);
                        if (orig_w == tp) {
                            bool surv_wins = false;
                            for (int i = 0; i < fi.filled.empty_count; ++i) {
                                const int m = fi.filled.empty[i];
                                if (vm.test(m)) continue;
                                Board after(3); after.copy_from(fi.filled); after.play_unchecked(m, tp);
                                if (exact_mm(exact_mm, after, opposite(tp)) == tp) { surv_wins = true; break; }
                            }
                            require(surv_wins, "compute_ice_vulnerable pruned all winning moves on 3x3");
                        }
                    }
                }
            }
        }
        for (int t = 0; t < 250; ++t) {
            Board b4(4);
            const int plies = 7 + mrng.next_bounded(4);
            Colour tc = RED;
            for (int p = 0; p < plies && b4.winner() == EMPTY; ++p) {
                b4.play_unchecked(b4.empty[mrng.next_bounded(b4.empty_count)], tc);
                tc = opposite(tc);
            }
            if (b4.winner() != EMPTY) continue;
            IceFillIn fi;
            compute_ice_fillin(b4, fi);
            if (fi.any_filled) {
                ++ice4_filled;
                for (Colour tp : {RED, BLUE}) {
                    require(exact_mm(exact_mm, b4, tp) == exact_mm(exact_mm, fi.filled, tp),
                            "compute_ice_fillin altered 4x4 exact minimax winner");
                }
                if (fi.filled.winner() == EMPTY) {
                    for (Colour p : {RED, BLUE}) {
                        const auto hr = hsearch_analyze(fi.filled, p, hs_dl, true, 12000);
                        if (hr.has_vc) {
                            require(exact_mm(exact_mm, b4, opposite(p)) == p,
                                    "hsearch on ICE-filled 4x4 produced false has_vc");
                        }
                        if (hr.win_move >= 0) {
                            Board after(4); after.copy_from(b4); after.play_unchecked(hr.win_move, p);
                            require(exact_mm(exact_mm, after, opposite(p)) == p,
                                    "hsearch on ICE-filled 4x4 produced false win_move");
                        }
                    }
                }
            }
        }
        require(ice3_filled >= 5000 && ice3_vuln >= 500 && ice4_filled >= 150,
                "ICE soundness harness must exercise dead/captured fill-in and 1-vulnerable domination");

        // 28. Lock-free In-Tree Knowledge Computation (ICE + bounded H-Search mustplay inside shared tree).
        {
            Config kcfg;
            kcfg.policy = "grave_ucb";
            kcfg.finalize_defaults();
            kcfg.workers = 4;
            kcfg.iterations = 4000;
            kcfg.explicit_iterations = true;
            kcfg.shared_tree_mode = 1;
            kcfg.solver = true;
            kcfg.hsearch = true;
            kcfg.ice = true;
            kcfg.knowledge = true;
            kcfg.kn_thresh = 32;
            kcfg.kn_ops = 20000;
            kcfg.tactics = false;
            kcfg.swap = false;
            EngineSession ksess;
            Board b11k(11);
            b11k.play(5 * 11 + 5, RED);  b11k.play(4 * 11 + 6, BLUE);
            b11k.play(3 * 11 + 4, RED);  b11k.play(6 * 11 + 4, BLUE);
            b11k.play(7 * 11 + 6, RED);  b11k.play(3 * 11 + 7, BLUE);
            b11k.play(2 * 11 + 5, RED);  b11k.play(7 * 11 + 3, BLUE);
            b11k.play(8 * 11 + 5, RED);  b11k.play(5 * 11 + 2, BLUE);
            auto dk = decide({RED, b11k, 5 * 11 + 2, 11, "CHANGE"}, kcfg, 0, &ksess);
            require(dk.move >= 0 && dk.move < 121 && b11k.colour[dk.move] == EMPTY,
                    "in-tree knowledge search must return legal move");
            const int kcnt = ksess.shared_tree.node_count.load(std::memory_order_relaxed);
            int kn_nodes = 0;
            for (int i = 0; i < kcnt; ++i) {
                require(ksess.shared_tree.nodes[i].load_vloss() == 0,
                        "in-tree knowledge leaked virtual loss");
                if ((ksess.shared_tree.nodes[i].state.load(std::memory_order_relaxed) & NODE_KNOWLEDGE) != 0) ++kn_nodes;
            }
            require(kn_nodes >= 1, "in-tree knowledge must fire on internal shared-tree nodes");
        }
        // 29. Gen-2 12-cell Progressive Bias policy color-transpose symmetry & bridge-save dominance.
        {
            Board br(11), bb(11);
            const std::array<std::pair<int, int>, 6> rstones = {{{5,5},{4,5},{6,4},{3,6},{7,3},{5,4}}};
            for (std::size_t i = 0; i < rstones.size(); ++i) {
                const Colour c = (i % 2 == 0) ? RED : BLUE;
                br.play(rstones[i].first * 11 + rstones[i].second, c);
                bb.play(rstones[i].second * 11 + rstones[i].first, opposite(c));
            }
            std::array<std::uint8_t, 132> cr{}, cb{};
            for (int i = 0; i < 121; ++i) {
                cr[i] = static_cast<std::uint8_t>(br.colour[i]);
                cb[i] = static_cast<std::uint8_t>(bb.colour[i]);
            }
#if defined(__SIZEOF_INT128__)
            cr[BB_SENTINEL_RED] = cb[BB_SENTINEL_RED] = RED;
            cr[BB_SENTINEL_BLUE] = cb[BB_SENTINEL_BLUE] = BLUE;
            cr[BB_SENTINEL_EMPTY] = cb[BB_SENTINEL_EMPTY] = EMPTY;
#endif
            const int lm_r = 5 * 11 + 4, lm_b = 4 * 11 + 5;
            for (int x = 0; x < 11; ++x) {
                for (int y = 0; y < 11; ++y) {
                    const int mr = x * 11 + y, mb = y * 11 + x;
                    if (br.colour[mr] != EMPTY) continue;
                    const float sr = pat12_logit_from_col(cr.data(), *br.topo, mr, RED, lm_r, false);
                    const float sb = pat12_logit_from_col(cb.data(), *bb.topo, mb, BLUE, lm_b, false);
                    require(std::isfinite(sr) && std::abs(sr - sb) < 1e-4f,
                            "Gen-2 pat12 RED/BLUE transpose symmetry mismatch");
                }
            }
            // Verify intruded 2-bridge save gets high softmax mass in pack_pat12_priors.
            Board bbr(11);
            bbr.play(5 * 11 + 5, RED);
            bbr.play(4 * 11 + 7, BLUE);
            bbr.play(7 * 11 + 4, RED);
            bbr.play(6 * 11 + 4, BLUE); // intrudes on RED 2-bridge (5,5)-(7,4), save = (6,5)
            const int smv = bridge_save(bbr, 6 * 11 + 4, RED);
            require(smv == 6 * 11 + 5, "expected bridge save at (6,5)");
            std::array<std::pair<std::uint16_t, int>, MAX_CELLS> pc{};
            int pcnt = 0;
            for (int i = 0; i < bbr.empty_count; ++i) pc[pcnt++] = {500, bbr.empty[i]};
            pack_pat12_priors(bbr, pc, pcnt, RED, 6 * 11 + 4, smv, 1.0);
            int best_lo = -1, save_lo = -1;
            for (int i = 0; i < pcnt; ++i) {
                const int lo = static_cast<int>(pc[i].first & 255U);
                if (lo > best_lo) best_lo = lo;
                if (pc[i].second == smv) save_lo = lo;
            }
            require(save_lo == best_lo && save_lo >= 120, "Gen-2 pat12 must rank intruded bridge save #1");
        }
        ++checks;
    }
    checks += 4;

    std::cout << "{\"kind\":\"hex_search_self_test\",\"status\":\"passed\",\"checks\":" << checks
              << ",\"exhaustive_connectivity_positions\":19683,\"dead_cell_verifications\":"
              << dead_cell_verifications << "}" << std::endl;
}

// Standard Hex GTP (Go Text Protocol) interface (--gtp),
// compatible with HexGui, Benzene/MoHex, twogtp, and Little Golem:
// columns a..s (including 'i'), rows 1..n top-to-bottom,
// black/red connects top-to-bottom, white/blue connects left-to-right.
inline std::string to_lower_ascii(std::string s) {
    for (char& ch : s) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return s;
}
inline std::string gtp_format_move(int move, int n) {
    if (move < 0) return "swap-pieces";
    const int row = move / n, col = move % n;
    return std::string(1, static_cast<char>('a' + col)) + std::to_string(row + 1);
}
inline bool gtp_parse_move(const std::string& tok, int n, int& move_out, bool& is_swap_pieces, bool& is_swap_sides) {
    is_swap_pieces = false;
    is_swap_sides = false;
    const std::string t = to_lower_ascii(tok);
    if (t == "swap-pieces") { is_swap_pieces = true; move_out = -1; return true; }
    if (t == "swap" || t == "swap-sides") { is_swap_sides = true; move_out = -1; return true; }
    if (t.size() < 2 || t[0] < 'a' || t[0] >= 'a' + n) return false;
    const int col = t[0] - 'a';
    const std::string num = t.substr(1);
    if (num.find_first_not_of("0123456789") != std::string::npos) return false;
    const int row = std::stoi(num) - 1;
    if (row < 0 || row >= n) return false;
    move_out = row * n + col;
    return true;
}
inline bool gtp_parse_colour(const std::string& tok, Colour& out) {
    const std::string t = to_lower_ascii(tok);
    if (t == "b" || t == "black" || t == "r" || t == "red") { out = RED; return true; }
    if (t == "w" || t == "white" || t == "blue") { out = BLUE; return true; }
    return false;
}
inline std::string gtp_showboard(const Board& board) {
    std::ostringstream out;
    out << "\n  ";
    for (int y = 0; y < board.n; ++y) out << ' ' << static_cast<char>('a' + y);
    out << "\n";
    for (int x = 0; x < board.n; ++x) {
        out << std::setw(2) << (x + 1) << std::string(static_cast<std::size_t>(x + 1), ' ');
        for (int y = 0; y < board.n; ++y) {
            const Colour c = board.colour[x * board.n + y];
            out << (c == RED ? 'B' : (c == BLUE ? 'W' : '.'));
            if (y + 1 < board.n) out << ' ';
        }
        out << " " << (x + 1) << "\n";
    }
    return out.str();
}

void run_gtp_loop(Config cfg) {
    Board board(11);
    EngineSession session;
    int last_move = -1;
    int turn = 1;
    double remaining[2] = {cfg.game_seconds, cfg.game_seconds};
    bool has_clock = false;

    auto reply = [](const std::string& id, bool ok, const std::string& body) {
        std::cout << (ok ? '=' : '?') << id;
        if (!body.empty()) std::cout << ' ' << body;
        std::cout << "\n\n" << std::flush;
    };

    std::string line;
    while (std::getline(std::cin, line)) {
        const auto hash_pos = line.find('#');
        if (hash_pos != std::string::npos) line.erase(hash_pos);
        std::istringstream iss(line);
        std::vector<std::string> tokens;
        std::string tok;
        while (iss >> tok) tokens.push_back(tok);
        if (tokens.empty()) continue;

        std::string id;
        std::size_t idx = 0;
        if (tokens[0].find_first_not_of("0123456789") == std::string::npos) {
            id = tokens[0];
            idx = 1;
        }
        if (idx >= tokens.size()) continue;
        const std::string cmd = to_lower_ascii(tokens[idx++]);

        if (cmd == "protocol_version") { reply(id, true, "2"); }
        else if (cmd == "name") { reply(id, true, "hex-search"); }
        else if (cmd == "version") { reply(id, true, "2.0"); }
        else if (cmd == "list_commands") {
            reply(id, true, "protocol_version\nname\nversion\nlist_commands\nknown_command\nboardsize\nclear_board\nplay\ngenmove\nshowboard\nfinal_score\ntime_settings\ntime_left\nquit");
        } else if (cmd == "known_command") {
            if (idx >= tokens.size()) { reply(id, false, "missing command"); continue; }
            const std::string q = to_lower_ascii(tokens[idx]);
            const bool known = (q == "protocol_version" || q == "name" || q == "version" || q == "list_commands" ||
                                q == "known_command" || q == "boardsize" || q == "clear_board" || q == "play" ||
                                q == "genmove" || q == "showboard" || q == "final_score" || q == "time_settings" ||
                                q == "time_left" || q == "quit");
            reply(id, true, known ? "true" : "false");
        } else if (cmd == "boardsize") {
            if (idx >= tokens.size()) { reply(id, false, "missing boardsize"); continue; }
            try {
                const int sz = bounded_integer(tokens[idx], 11, 11);
                board = Board(sz);
                session.reset();
                last_move = -1;
                turn = 1;
                remaining[0] = remaining[1] = cfg.game_seconds;
                reply(id, true, "");
            } catch (const std::exception& e) { reply(id, false, e.what()); }
        } else if (cmd == "clear_board") {
            board = Board(board.n);
            session.reset();
            last_move = -1;
            turn = 1;
            remaining[0] = remaining[1] = cfg.game_seconds;
            reply(id, true, "");
        } else if (cmd == "showboard") {
            reply(id, true, gtp_showboard(board));
        } else if (cmd == "final_score") {
            const Colour w = board.winner();
            reply(id, true, w == RED ? "B+" : (w == BLUE ? "W+" : "?"));
        } else if (cmd == "time_settings") {
            if (idx >= tokens.size()) { reply(id, false, "missing time_settings"); continue; }
            try {
                const double main_t = nonnegative_number(tokens[idx]);
                cfg.game_seconds = main_t;
                remaining[0] = remaining[1] = main_t;
                has_clock = main_t > 0.0;
                reply(id, true, "");
            } catch (const std::exception& e) { reply(id, false, e.what()); }
        } else if (cmd == "time_left") {
            Colour c = RED;
            if (idx + 1 >= tokens.size() || !gtp_parse_colour(tokens[idx], c)) {
                reply(id, false, "invalid time_left");
                continue;
            }
            try {
                remaining[c] = nonnegative_number(tokens[idx + 1]);
                has_clock = true;
                reply(id, true, "");
            } catch (const std::exception& e) { reply(id, false, e.what()); }
        } else if (cmd == "play") {
            Colour c = RED;
            if (idx + 1 >= tokens.size() || !gtp_parse_colour(tokens[idx], c)) {
                reply(id, false, "invalid colour");
                continue;
            }
            int mv = -1;
            bool is_swap_pieces = false, is_swap_sides = false;
            if (!gtp_parse_move(tokens[idx + 1], board.n, mv, is_swap_pieces, is_swap_sides)) {
                reply(id, false, "invalid move");
                continue;
            }
            if (is_swap_pieces) {
                if (turn != 2 || last_move < 0) { reply(id, false, "illegal swap"); continue; }
                const int ox = last_move / board.n, oy = last_move % board.n;
                board = Board(board.n);
                const int swapped = oy * board.n + ox;
                board.play(swapped, c);
                last_move = swapped;
                ++turn;
                session.reset();
                reply(id, true, "");
            } else if (is_swap_sides) {
                if (turn != 2 || last_move < 0) { reply(id, false, "illegal swap"); continue; }
                ++turn;
                session.reset();
                reply(id, true, "");
            } else {
                if (board.colour[mv] != EMPTY || board.winner() != EMPTY) {
                    reply(id, false, "illegal move");
                    continue;
                }
                board.play(mv, c);
                last_move = mv;
                ++turn;
                reply(id, true, "");
            }
        } else if (cmd == "genmove") {
            Colour c = RED;
            if (idx >= tokens.size() || !gtp_parse_colour(tokens[idx], c)) {
                reply(id, false, "invalid colour");
                continue;
            }
            if (board.winner() != EMPTY || board.empty_count == 0) {
                reply(id, true, "resign");
                continue;
            }
            Request req{c, board, last_move, turn, last_move < 0 ? "START" : "CHANGE"};
            Config move_cfg = cfg;
            if (has_clock && cfg.seconds == 0.0 && !cfg.explicit_iterations) {
                const int est_left = std::max(8, 24 - (turn / 2));
                req.external_remaining = remaining[c];
                req.move_allowance = std::max(0.05, (remaining[c] - 0.1) / est_left);
                move_cfg.iterations = 1000000000ULL;
            } else if (cfg.seconds == 0.0 && !cfg.explicit_iterations) {
                move_cfg.seconds = 2.0;
                move_cfg.iterations = 1000000000ULL;
            }
            auto decision = decide(req, move_cfg, 0.0, &session);
            if (decision.reason == "pie_rule_swap" && turn == 2 && last_move >= 0) {
                const int ox = last_move / board.n, oy = last_move % board.n;
                board = Board(board.n);
                const int swapped = oy * board.n + ox;
                board.play(swapped, c);
                last_move = swapped;
                ++turn;
                session.reset();
                diagnostics(req, move_cfg, decision, 0.0);
                reply(id, true, "swap-pieces");
            } else {
                board.play(decision.move, c);
                last_move = decision.move;
                ++turn;
                diagnostics(req, move_cfg, decision, 0.0);
                reply(id, true, gtp_format_move(decision.move, board.n));
            }
        } else if (cmd == "quit") {
            reply(id, true, "");
            break;
        } else {
            reply(id, false, "unknown command: " + cmd);
        }
    }
}

Config arguments(int argc, char** argv) {
    Config cfg;
    bool explicit_policy = false;
    cfg.policy = "rave_ts"; // Default policy preserves CLI backward compatibility unless specified.
    int first = 1;
    if (argc >= 3 && (std::string(argv[1]) == "R" || std::string(argv[1]) == "B")) {
        bounded_integer(argv[2], 11, 11);
        first = 3;
    }
    for (int i = first; i < argc; ++i) {
        std::string key = argv[i];
        if (key == "--gtp") {
            cfg.gtp_mode = true;
            continue;
        }
        if (i + 1 >= argc) throw std::invalid_argument("Option requires a value: " + key);
        std::string value = argv[++i];
        if (key == "--policy") {
            if (value != "ucb" && value != "ts" && value != "rave_ucb" && value != "rave_ts" &&
                value != "legacy_ts" && value != "grave_ucb" && value != "grave_ts")
                throw std::invalid_argument("Unknown search policy.");
            cfg.policy = value;
            explicit_policy = true;
        } else if (key == "--seed") cfg.seed = unsigned_integer(value);
        else if (key == "--workers") cfg.workers = bounded_integer(value, 1, 64);
        else if (key == "--iterations") { cfg.iterations = unsigned_integer(value); cfg.explicit_iterations = true; }
        else if (key == "--seconds") cfg.seconds = nonnegative_number(value);
        else if (key == "--game-seconds") cfg.game_seconds = nonnegative_number(value);
        else if (key == "--memory-mb") cfg.memory_mb = nonnegative_number(value);
        else if (key == "--node-cap") cfg.node_cap = bounded_integer(value, 1, 32000000);
        else if (key == "--rave-k") cfg.rave_k = nonnegative_number(value);
        else if (key == "--rave-bias") { cfg.rave_bias = nonnegative_number(value); cfg.explicit_rave_bias = true; }
        else if (key == "--grave-ref") { cfg.grave_ref = bounded_integer(value, 0, 1000000); cfg.explicit_grave_ref = true; }
        else if (key == "--exploration") { cfg.exploration = nonnegative_number(value); cfg.explicit_exploration = true; }
        else if (key == "--expand-threshold") { cfg.expand_threshold = bounded_integer(value, 0, 10000); cfg.explicit_expand_threshold = true; }
        else if (key == "--prior-weight") { cfg.prior_weight = nonnegative_number(value); cfg.explicit_prior_weight = true; }
        else if (key == "--bridge") cfg.bridge = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ordering") cfg.ordering = bounded_integer(value, 0, 1) != 0;
        else if (key == "--swap") cfg.swap = bounded_integer(value, 0, 1) != 0;
        else if (key == "--tactics") cfg.tactics = bounded_integer(value, 0, 1) != 0;
        else if (key == "--win-check") cfg.win_check = bounded_integer(value, 0, 1) != 0;
        else if (key == "--block-check") cfg.block_check = bounded_integer(value, 0, 1) != 0;
        else if (key == "--lgr") cfg.lgr = bounded_integer(value, 0, 1) != 0;
        else if (key == "--prune-dead") cfg.prune_dead = bounded_integer(value, 0, 1) != 0;
        else if (key == "--tree-reuse") cfg.tree_reuse = bounded_integer(value, 0, 1) != 0;
        else if (key == "--solver") cfg.solver = bounded_integer(value, 0, 1) != 0;
        else if (key == "--two-dist") cfg.two_dist = bounded_integer(value, 0, 1) != 0;
        else if (key == "--shared-tree") cfg.shared_tree_mode = bounded_integer(value, 0, 1);
        else if (key == "--pat-prior") cfg.pat_prior = bounded_integer(value, 0, 1) != 0;
        else if (key == "--pat-rollout") cfg.pat_rollout = bounded_integer(value, 0, 1) != 0;
        else if (key == "--pat12-pb") cfg.pat12_pb = bounded_integer(value, 0, 1) != 0;
        else if (key == "--pat12-temp") cfg.pat12_temp = nonnegative_number(value);
        else if (key == "--pat-temp") cfg.pat_temp = nonnegative_number(value);
        else if (key == "--bitboard") cfg.bitboard = bounded_integer(value, 0, 1) != 0;
        else if (key == "--rollout-check") cfg.rollout_check = bounded_integer(value, 0, 121);
        else if (key == "--batched-amaf") cfg.batched_amaf = bounded_integer(value, 0, 1) != 0;
        else if (key == "--prog-widen") cfg.prog_widen = bounded_integer(value, 0, 1) != 0;
        else if (key == "--pw-min") cfg.pw_min = bounded_integer(value, 1, MAX_CELLS);
        else if (key == "--pw-c") cfg.pw_c = nonnegative_number(value);
        else if (key == "--fast-beta") cfg.fast_beta = bounded_integer(value, 0, 1);
        else if (key == "--swindle") cfg.swindle = bounded_integer(value, 0, 1) != 0;
        else if (key == "--elec") cfg.elec = bounded_integer(value, 0, 1) != 0;
        else if (key == "--tenuki") cfg.tenuki = bounded_integer(value, 0, 1) != 0;
        else if (key == "--lgr-prob") cfg.lgr_prob = nonnegative_number(value);
        else if (key == "--vc-edge3") cfg.vc_edge3 = bounded_integer(value, 0, 1) != 0;
        else if (key == "--double-vc") cfg.double_vc = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ab-solver") cfg.ab_solver = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ab-tt") cfg.ab_tt = bounded_integer(value, 0, 1) != 0;
        else if (key == "--vc-semi") cfg.vc_semi = bounded_integer(value, 0, 1) != 0;
        else if (key == "--elec-val") cfg.elec_val = bounded_integer(value, 0, 1) != 0;
        else if (key == "--hsearch") cfg.hsearch = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ice") cfg.ice = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ice-vuln") cfg.ice_vuln = bounded_integer(value, 0, 1) != 0;
        else if (key == "--ice-depth") cfg.ice_depth = bounded_integer(value, 0, 121);
        else if (key == "--hs-empty-edge3") cfg.hs_empty_edge3 = bounded_integer(value, 0, 1) != 0;
        else if (key == "--early-stop") cfg.early_stop = bounded_integer(value, 0, 1) != 0;
        else if (key == "--pb-c") cfg.pb_c = nonnegative_number(value);
        else if (key == "--knowledge") cfg.knowledge = bounded_integer(value, 0, 1) != 0;
        else if (key == "--kn-thresh") cfg.kn_thresh = bounded_integer(value, 0, 1000000);
        else if (key == "--kn-ops") cfg.kn_ops = bounded_integer(value, 1000, 1000000);
        else if (key == "--prior-span") cfg.prior_span = nonnegative_number(value);
        else if (key == "--opening-book") cfg.opening_book = bounded_integer(value, 0, 1) != 0;
        else throw std::invalid_argument("Unknown option: " + key);
    }
    if (cfg.gtp_mode && !explicit_policy) cfg.policy = "grave_ucb";
    if (cfg.gtp_mode && cfg.swap) cfg.opening_book = true;
    cfg.finalize_defaults();
    if (cfg.iterations == 0 || cfg.iterations > 1000000000ULL) throw std::invalid_argument("Iteration limit must be 1 through 1000000000.");
    if (cfg.node_cap < cfg.workers) throw std::invalid_argument("Node cap must allow at least one root per worker.");
    if (cfg.memory_mb < 1 || cfg.memory_mb > 4096) throw std::invalid_argument("Memory allowance must be 1 through 4096 MiB.");
    if (cfg.seconds > 0 && !cfg.explicit_iterations) cfg.iterations = 1000000000ULL;
    return cfg;
}
} // namespace hex

int main(int argc, char** argv) {
    std::locale::global(std::locale::classic());
    try {
        if (argc == 2 && std::string(argv[1]) == "--version") { std::cout << "hex-search 2.0 C++17\n"; return 0; }
        if (argc == 2 && std::string(argv[1]) == "--self-test") { hex::self_test(); return 0; }
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << "Usage: hex-search [R|B BOARD_SIZE] [options]\n"
                "Reads V2/V3 protocol lines from stdin (plus PONDER;/STOP_PONDER), or runs standard Hex GTP with --gtp.\n"
                "Options: --gtp --policy ucb|ts|rave_ucb|rave_ts|grave_ucb|grave_ts|legacy_ts\n"
                " --seed UINT --workers 1..64 --iterations TOTAL --seconds SEC --game-seconds SEC\n"
                " --node-cap TOTAL --memory-mb MIB --rave-k NUMBER --rave-bias NUMBER\n"
                " --grave-ref INT --exploration NUMBER --expand-threshold INT --prior-weight NUMBER\n"
                " --bridge 0|1 --ordering 0|1 --lgr 0|1 --prune-dead 0|1 --tree-reuse 0|1\n"
                " --solver 0|1 --two-dist 0|1 --shared-tree 0|1 --pat-prior 0|1 --pat-rollout 0|1\n"
                " --pat-temp NUMBER --bitboard 0|1 --batched-amaf 0|1 --prog-widen 0|1 --pw-min INT --pw-c NUMBER\n"
                " --fast-beta 0|1 --swindle 0|1 --elec 0|1 --tenuki 0|1 --lgr-prob NUMBER\n"
                " --vc-edge3 0|1 --double-vc 0|1 --ab-solver 0|1 --ab-tt 0|1 --vc-semi 0|1 --elec-val 0|1\n"
                " --hsearch 0|1 --ice 0|1 --ice-vuln 0|1 --ice-depth INT --hs-empty-edge3 0|1 --early-stop 0|1 --knowledge 0|1 --kn-thresh INT --kn-ops INT --prior-span NUMBER\n"
                " --opening-book 0|1 --swap 0|1 --tactics 0|1 --win-check 0|1 --block-check 0|1\n"
                "Use --self-test for exhaustive connectivity, dead-cell, solver, pondering, and search checks.\n";
            return 0;
        }
        auto cfg = hex::arguments(argc, argv);
        if (cfg.gtp_mode) {
            hex::run_gtp_loop(cfg);
            return 0;
        }
        hex::EngineSession session;
        hex::PonderController ponder;
        double game_used = 0;
        int last_turn = 0;
        std::string line;
        while (std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            if (line == "STOP_PONDER") {
                const auto piters = ponder.stop_and_join();
                std::cerr << "{\"kind\":\"hex_search_ponder_stopped\",\"iterations\":" << piters << "}" << std::endl;
                continue;
            }
            if (line.rfind("PONDER;", 0) == 0) {
                ponder.stop_and_join();
                auto preq = hex::parse_request("V2" + line.substr(6));
                ponder.start(session, preq, cfg);
                std::cerr << "{\"kind\":\"hex_search_ponder_started\",\"turn\":" << preq.turn << "}" << std::endl;
                continue;
            }
            const auto ponder_iters = ponder.stop_and_join();
            if (ponder_iters > 0) {
                std::cerr << "{\"kind\":\"hex_search_ponder_stopped\",\"iterations\":" << ponder_iters << "}" << std::endl;
            }
            const auto request_start = hex::Clock::now();
            auto request = hex::parse_request(line);
            if (request.command == "START" || request.command == "SWAP" || request.turn <= last_turn) {
                game_used = 0;
                if (request.command == "START" || request.command == "SWAP") session.reset();
            }
            const double parse_seconds = hex::elapsed(request_start);
            auto request_cfg = cfg;
            if (request.move_allowance >= 0 && !cfg.explicit_iterations) request_cfg.iterations = 1000000000ULL;
            const double used = request.external_remaining >= 0 ?
                std::max(0.0, cfg.game_seconds - request.external_remaining) : game_used;
            auto result = hex::decide(request, request_cfg, used + parse_seconds, &session);
            result.seconds = hex::elapsed(request_start);
            game_used += result.seconds;
            last_turn = request.turn;
            hex::diagnostics(request, cfg, result, game_used);
            std::cout << (result.move < 0 ? -1 : result.move / request.board.n) << ','
                      << (result.move < 0 ? -1 : result.move % request.board.n) << std::endl;
        }
        ponder.stop_and_join();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "{\"kind\":\"hex_search_error\",\"error\":" << hex::json_quote(error.what()) << '}' << std::endl;
        return 2;
    }
}
