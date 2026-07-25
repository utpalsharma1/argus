// ---------------------------------------------------------------------------
// argus/track/assignment.hpp
//
// The Hungarian algorithm — optimal assignment in O(n³).
//
// THE PROBLEM, in plain English:
//
// Last frame we were following 4 people. This frame the detector reports 4
// boxes. Which new box is which old person? Get it wrong and person #2's
// history gets stapled onto person #3, and you compute that somebody teleported
// four metres in 80 milliseconds — 50 m/s, which will confidently trigger every
// speed rule you own.
//
// THE OBVIOUS SOLUTION AND WHY IT IS WRONG:
//
// The greedy approach — repeatedly take the best available pair — is easy and
// often fine. It is also not optimal, and the case where it fails is exactly
// the case that matters. Two people crossing paths:
//
//              detection A   detection B
//     track 1      0.30          0.35        <- costs (lower is better)
//     track 2      0.32          0.90
//
// Greedy grabs the global minimum first: track 1 <- A (0.30). Track 2 is then
// forced onto B, for 0.90. Total 1.20.
// Optimal is track 1 <- B (0.35) and track 2 <- A (0.32). Total 0.67.
//
// Greedy just swapped two people's identities during a crossing, which is
// precisely when a security system most needs to keep them straight.
//
// THE ALGORITHM:
//
// This is the assignment problem — a classical combinatorial optimisation with
// an exact polynomial solution. The implementation below is the O(n³)
// shortest-augmenting-path formulation with dual potentials (Kuhn-Munkres /
// Jonker-Volgenant style). At our matrix sizes (rarely above 20x20) it runs in
// microseconds, so there is no reason to accept greedy's mistakes.
// ---------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <limits>
#include <vector>

namespace argus::track {

/// Result of solving an assignment problem.
struct Assignment {
    /// row_to_col[i] is the column assigned to row i, or -1 if unassigned
    /// (which happens when there are more rows than columns).
    std::vector<int> row_to_col;

    /// col_to_row[j] is the row assigned to column j, or -1.
    std::vector<int> col_to_row;

    /// Sum of the costs of all chosen pairs.
    double total_cost{0.0};
};

/// Solve the rectangular assignment problem: choose at most one cell per row
/// and per column such that the total cost is minimised.
///
/// @param cost  cost[i][j] = cost of pairing row i with column j. Must be
///              rectangular (every row the same length). Use a large finite
///              value — not infinity — to forbid a pair; infinities propagate
///              through the potentials and poison the whole solution.
///
/// Complexity: O(n²m) where n = rows, m = columns.
[[nodiscard]] Assignment solve_assignment(const std::vector<std::vector<double>>& cost);

/// Greedy assignment, kept deliberately for comparison in the tests and in the
/// benchmark harness. Being able to demonstrate the identity swap that greedy
/// causes, and that the Hungarian solver does not, is the justification for
/// the extra complexity.
[[nodiscard]] Assignment solve_assignment_greedy(
    const std::vector<std::vector<double>>& cost);

/// Sentinel used to mean "this pairing is not allowed". Large but finite.
inline constexpr double kForbidden = 1.0e9;

}  // namespace argus::track
