#include "UI/Components/RowLayout.h"

#include <juce_core/juce_core.h>

// The width sharing behind the resizable layouts (UI/Components/RowLayout.h): boxes in a row get their
// natural width plus an equal share of the spare, the integer remainder goes to the last box, a row too
// narrow keeps the natural widths, and a block of controls is centred in its box or left-aligned when
// it does not fit. Pure geometry, no components.
struct RowLayoutTests : juce::UnitTest
{
    RowLayoutTests() : juce::UnitTest("RowLayout width sharing", "mu-core") {}

    using R = juce::Rectangle<int>;

    void runTest() override
    {
        beginTest("shareRowWidth: equal share of the spare, the remainder to the last box, the row filled");
        {
            const R row { 10, 5, 300, 40 };
            const auto boxes = mu_ui::shareRowWidth(row, { 50, 50, 50 }, 10);   // spare 130: 43 each, 1 left over
            expectEquals((int) boxes.size(), 3);
            if (boxes.size() == 3)
            {
                expect(boxes[0] == R(10, 5, 93, 40), "first box");
                expect(boxes[1] == R(113, 5, 93, 40), "second box, one gap on");
                expect(boxes[2] == R(216, 5, 94, 40), "last box takes the remainder");
                expectEquals(boxes[2].getRight(), row.getRight());
            }
        }

        beginTest("shareRowWidth: unequal natural widths each gain the same share");
        {
            const auto boxes = mu_ui::shareRowWidth({ 0, 0, 200, 30 }, { 40, 80 }, 0);   // spare 80: 40 each
            expectEquals((int) boxes.size(), 2);
            if (boxes.size() == 2)
            {
                expect(boxes[0] == R(0, 0, 80, 30), "first box");
                expect(boxes[1] == R(80, 0, 120, 30), "second box");
            }
        }

        beginTest("shareRowWidth: an exact fit keeps the natural widths");
        {
            const auto boxes = mu_ui::shareRowWidth({ 0, 0, 170, 30 }, { 50, 50, 50 }, 10);
            expectEquals((int) boxes.size(), 3);
            for (size_t i = 0; i < boxes.size(); ++i)
            {
                expectEquals(boxes[i].getWidth(), 50);
                expectEquals(boxes[i].getX(), (int) i * 60);
            }
        }

        beginTest("shareRowWidth: a row too narrow keeps the natural widths and gaps");
        {
            const auto boxes = mu_ui::shareRowWidth({ 10, 0, 100, 30 }, { 50, 50, 50 }, 10);
            expectEquals((int) boxes.size(), 3);
            for (size_t i = 0; i < boxes.size(); ++i)
            {
                expectEquals(boxes[i].getWidth(), 50);
                expectEquals(boxes[i].getX(), 10 + (int) i * 60);
            }
        }

        beginTest("shareRowWidth: one box fills the row; no boxes gives none");
        {
            const auto one = mu_ui::shareRowWidth({ 7, 3, 250, 20 }, { 60 }, 10);
            expectEquals((int) one.size(), 1);
            if (one.size() == 1) expect(one[0] == R(7, 3, 250, 20), "the whole row");
            expect(mu_ui::shareRowWidth({ 0, 0, 100, 10 }, {}, 4).empty(), "empty in, empty out");
        }

        beginTest("centreBlock: centred in the box at its full height");
        {
            expect(mu_ui::centreBlock({ 100, 20, 200, 50 }, 80) == R(160, 20, 80, 50), "even spare");
            expect(mu_ui::centreBlock({ 100, 20, 201, 50 }, 80) == R(160, 20, 80, 50), "odd spare rounds left");
            expect(mu_ui::centreBlock({ 100, 20, 80, 50 }, 80) == R(100, 20, 80, 50), "exact fit");
        }

        beginTest("centreBlock: a block wider than the box is left-aligned at its own width");
        {
            expect(mu_ui::centreBlock({ 100, 20, 200, 50 }, 250) == R(100, 20, 250, 50), "left-aligned");
        }
    }
};

static RowLayoutTests rowLayoutTests;
