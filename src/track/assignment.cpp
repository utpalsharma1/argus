#include "argus/track/assignment.hpp"

#include <algorithm>
#include <numeric>

namespace argus::track {
namespace {
constexpr double kInf = std::numeric_limits<double>::max() / 4.0;
}

Assignment solve_assignment(const std::vector<std::vector<double>>& cost) {
    Assignment result;

    const std::size_t n_rows = cost.size();
    if (n_rows == 0) {
        return result;
    }
    const std::size_t n_cols = cost[0].size();
    if (n_cols == 0) {
        result.row_to_col.assign(n_rows, -1);
        return result;
    }

    result.row_to_col.assign(n_rows, -1);
    result.col_to_row.assign(n_cols, -1);

    // The classical formulation requires rows <= columns. When there are more
    // rows than columns we pad with zero-cost dummy columns; rows that end up
    // matched to a dummy are reported as unassigned.
    const std::size_t n = n_rows;
    const std::size_t m = std::max(n_rows, n_cols);

    // 1-indexed internally, which is what the standard formulation assumes and
    // keeps the potential updates readable.
    std::vector<std::vector<double>> a(n + 1, std::vector<double>(m + 1, 0.0));
    for (std::size_t i = 1; i <= n; ++i) {
        for (std::size_t j = 1; j <= m; ++j) {
            a[i][j] = (j <= n_cols) ? cost[i - 1][j - 1] : 0.0;
        }
    }

    // u and v are the dual potentials. The invariant maintained throughout is
    // u[i] + v[j] <= a[i][j] for every cell, with equality on the cells of the
    // current matching. That invariant is what makes the final matching
    // provably optimal rather than merely good.
    std::vector<double> u(n + 1, 0.0);
    std::vector<double> v(m + 1, 0.0);
    std::vector<std::size_t> p(m + 1, 0);    ///< p[j] = row matched to column j
    std::vector<std::size_t> way(m + 1, 0);  ///< predecessor, to walk the path back

    for (std::size_t i = 1; i <= n; ++i) {
        p[0] = i;
        std::size_t j0 = 0;  // column 0 is a virtual "not yet placed" slot

        std::vector<double> minv(m + 1, kInf);
        std::vector<char>   used(m + 1, 0);

        // Grow a shortest augmenting path from row i until it reaches a free
        // column.
        do {
            used[j0] = 1;
            const std::size_t i0 = p[j0];

            double      delta = kInf;
            std::size_t j1    = 0;

            for (std::size_t j = 1; j <= m; ++j) {
                if (used[j] != 0) {
                    continue;
                }
                // Reduced cost under the current potentials.
                const double cur = a[i0][j] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j]  = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1    = j;
                }
            }

            // Shift the potentials by delta. This keeps the invariant intact
            // while making at least one more cell "tight" (equality), which is
            // what extends the path.
            for (std::size_t j = 0; j <= m; ++j) {
                if (used[j] != 0) {
                    u[p[j]] += delta;
                    v[j]    -= delta;
                } else {
                    minv[j] -= delta;
                }
            }

            j0 = j1;
        } while (p[j0] != 0);

        // Walk the augmenting path backwards, flipping matched/unmatched along
        // the way. This increases the size of the matching by exactly one.
        do {
            const std::size_t j1 = way[j0];
            p[j0] = p[j1];
            j0    = j1;
        } while (j0 != 0);
    }

    // Read the matching out, discarding pairings with padded dummy columns.
    for (std::size_t j = 1; j <= m; ++j) {
        const std::size_t row = p[j];
        if (row == 0 || row > n_rows) {
            continue;
        }
        if (j > n_cols) {
            continue;  // matched to a dummy column: genuinely unassigned
        }
        result.row_to_col[row - 1] = static_cast<int>(j - 1);
        result.col_to_row[j - 1]   = static_cast<int>(row - 1);
        result.total_cost += cost[row - 1][j - 1];
    }

    return result;
}

Assignment solve_assignment_greedy(const std::vector<std::vector<double>>& cost) {
    Assignment result;

    const std::size_t n_rows = cost.size();
    if (n_rows == 0) {
        return result;
    }
    const std::size_t n_cols = cost[0].size();

    result.row_to_col.assign(n_rows, -1);
    result.col_to_row.assign(n_cols, -1);

    // Flatten every cell, sort by cost, take pairs whose row and column are both
    // still free. Simple, fast, and — as the header explains — wrong in exactly
    // the situations that matter most.
    struct Cell {
        double      cost;
        std::size_t row;
        std::size_t col;
    };

    std::vector<Cell> cells;
    cells.reserve(n_rows * n_cols);
    for (std::size_t i = 0; i < n_rows; ++i) {
        for (std::size_t j = 0; j < n_cols; ++j) {
            cells.push_back(Cell{cost[i][j], i, j});
        }
    }

    std::sort(cells.begin(), cells.end(),
              [](const Cell& a, const Cell& b) { return a.cost < b.cost; });

    for (const auto& c : cells) {
        if (result.row_to_col[c.row] != -1 || result.col_to_row[c.col] != -1) {
            continue;
        }
        result.row_to_col[c.row] = static_cast<int>(c.col);
        result.col_to_row[c.col] = static_cast<int>(c.row);
        result.total_cost += c.cost;
    }

    return result;
}

}  // namespace argus::track
