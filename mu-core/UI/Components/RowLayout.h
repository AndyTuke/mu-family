#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

// Width sharing for a row of boxes in a resizable window (docs/design-ui-family.md §5, "Resizable
// window: scale plus stretch"): each box gets its natural width plus an equal share of the spare,
// and the controls inside a box stay at their natural size, centred as one block.
namespace mu_ui
{
    // Lays boxes of the given natural (already scaled) widths left to right across `row`, `gap`
    // apart; the width left over is shared equally and the integer remainder goes to the last box.
    // A row narrower than the boxes need keeps their natural widths.
    inline std::vector<juce::Rectangle<int>> shareRowWidth(juce::Rectangle<int> row,
                                                           const std::vector<int>& naturalWidths, int gap)
    {
        std::vector<juce::Rectangle<int>> boxes;
        const int n = (int) naturalWidths.size();
        if (n == 0) return boxes;

        int total = gap * (n - 1);
        for (int w : naturalWidths) total += w;
        const int spare = juce::jmax(0, row.getWidth() - total);
        const int share = spare / n;

        // Place each box at its natural width plus its share; the last also takes the remainder.
        int x = row.getX();
        for (int i = 0; i < n; ++i)
        {
            const int w = naturalWidths[(size_t) i] + share + (i == n - 1 ? spare - share * n : 0);
            boxes.push_back({ x, row.getY(), w, row.getHeight() });
            x += w + gap;
        }
        return boxes;
    }

    // A block of `blockWidth` centred across `box`, the box's full height (left-aligned if it does not fit).
    inline juce::Rectangle<int> centreBlock(juce::Rectangle<int> box, int blockWidth)
    {
        return box.withX(box.getX() + juce::jmax(0, (box.getWidth() - blockWidth) / 2)).withWidth(blockWidth);
    }
}
