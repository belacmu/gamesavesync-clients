// A one-line description of how far a save has got ("Espresso, Winter, day 6, year 1, 32.3 h") and a number to compare, read from
// a game's own save files as the recipe says. Used to show which side of a conflict looks further along. Never blocks anything.
#pragma once
#include "gss/adapters.hpp"
#include "gss/recipe.hpp"

#include <string>
#include <vector>

namespace gss
{
    struct Summary
    {
        std::string text;       // for people; empty if the recipe has no summary or the file was not found
        double progress{-1};    // for comparing two saves of the same game, -1 if unknown
        bool empty() const { return text.empty(); }
    };

    /// Reads the files of `paths` (relative to `root`) that match the recipe's summary file pattern and describes the one that has got furthest.
    Summary summarize_files(const SummarySpec &spec, FileAccess &files, const std::string &root, const std::vector<std::string> &paths);

    /// True if `a` is clearly further along than `b` (more than 5 percent and a minimum step), false if either is unknown.
    bool clearly_ahead(double a, double b);
    /// True when time a (seconds) is later than time b by at least `gap` seconds. Both must be known (> 0). Clocks on different devices can differ,
    /// so a smaller gap says nothing.
    bool clearly_later(double a, double b, double gap = 300);
} // namespace gss
