#include "LFOEditor.h"
#include "UI/StatusSink.h"
#include "Modulation/SmoothCurve.h"   // the shared Smooth curve tangents

static constexpr float kPointRadius  = 5.0f;
static constexpr float kHitRadius    = 8.0f;
static constexpr float kSegmentHitThreshold = 10.0f;

LFOEditor::LFOEditor()
{
    // Default: two endpoints
    points.push_back({ 0.0f, 0.0f, false, 0.0f, 0.0f });
    points.push_back({ 1.0f, 0.0f, false, 0.0f, 0.0f });
}

void LFOEditor::setPoints(const std::vector<ControlSequence::CurvePoint>& pts)
{
    points = pts;
    // Defensive: clamp any out-of-range anchor y (a curve persisted before range-clamping,
    // or carried across a polarity switch) into the visible range so it can't draw off-panel.
    const float yFloor = unipolar ? 0.0f : -1.0f;
    for (auto& p : points) p.y = juce::jlimit(yFloor, 1.0f, p.y);
    repaint();
}

void LFOEditor::setPlayheadPhase(float phase)
{
    // Repaint only the strips under the old and new playhead line, and only when it moved a pixel.
    const int w    = getWidth();
    const int oldX = (int) (playheadPhase * (float) w);
    const int newX = (int) (phase * (float) w);
    playheadPhase = phase;
    if (newX == oldX) return;
    repaint(oldX - 1, 0, 3, getHeight());
    repaint(newX - 1, 0, 3, getHeight());
}

const juce::Path& LFOEditor::curvePath()
{
    // Field-wise compare of the anchors the path was built from (a handful of points).
    auto samePoints = [this]
    {
        if (cachedPoints.size() != points.size()) return false;
        for (size_t i = 0; i < points.size(); ++i)
        {
            const auto& a = points[i];
            const auto& b = cachedPoints[i];
            if (a.x != b.x || a.y != b.y || a.hasBezierHandle != b.hasBezierHandle
                || a.handleX != b.handleX || a.handleY != b.handleY)
                return false;
        }
        return true;
    };

    if (isDraggingSegment)   // the bend preview changes every drag event — build it fresh
    {
        cachedCurve = buildCurvePath();
        cachedW = -1;        // invalidate so the next normal paint rebuilds
        return cachedCurve;
    }
    if (cachedW != getWidth() || cachedH != getHeight() || cachedUnipolar != unipolar || ! samePoints())
    {
        cachedCurve    = buildCurvePath();
        cachedPoints   = points;
        cachedW        = getWidth();
        cachedH        = getHeight();
        cachedUnipolar = unipolar;
    }
    return cachedCurve;
}

juce::Point<float> LFOEditor::toScreen(float x, float y) const
{
    // CurvePoint::y is canonical -1..+1 (bipolar) or 0..1 (unipolar) — the DSP
    // multiplies by 100 in ControlSequence::evaluateSmooth to reach the matrix's
    // -100..+100 range. Display must match the data range, not the matrix range.
    // The value range maps to the plot: the display less a point's radius top and bottom, so a curve at level 1 or 0 is
    // drawn whole with its points fully visible instead of half cut off by the edge.
    const float pad = plotInset();
    const float ph  = juce::jmax(1.0f, (float)getHeight() - 2.0f * pad);
    const float screenY = unipolar
        ? pad + (1.0f - y) * ph                       // 0→bottom, 1→top
        : pad + (1.0f - (y + 1.0f) * 0.5f) * ph;      // -1→bottom, +1→top
    return { x * (float)getWidth(), screenY };
}

juce::Point<float> LFOEditor::fromScreen(float sx, float sy) const
{
    const float pad = plotInset();
    const float ph  = juce::jmax(1.0f, (float)getHeight() - 2.0f * pad);
    const float norm = 1.0f - (sy - pad) / ph;   // 0 at the plot's bottom, 1 at its top
    float x = sx / (float)getWidth();
    float y = unipolar
        ? juce::jlimit(0.0f,  1.0f, norm)
        : juce::jlimit(-1.0f, 1.0f, norm * 2.0f - 1.0f);
    return { juce::jlimit(0.0f, 1.0f, x), y };
}

float LFOEditor::plotInset() const
{
    return mu_ui::sf(kPointRadius);
}

float LFOEditor::snapX(float x) const
{
    // Snap to the nearest fixed-width step boundary (k·stepFraction). No grid when the step
    // is ≥ the loop (stepFraction ≥ 1) or unset (0). The boundaries tile the loop with a
    // partial final cell — snapping clamps to [0,1] so the trailing partial cell is honoured.
    if (stepFraction <= 0.0f || stepFraction >= 1.0f)
        return x;

    return juce::jlimit(0.0f, 1.0f, std::round(x / stepFraction) * stepFraction);
}

int LFOEditor::hitSegment(juce::Point<float> screen) const
{
    if (points.size() < 2)
        return -1;

    const float px = screen.x;
    const float py = screen.y;
    const int n = (int)points.size();

    for (int i = 0; i < n - 1; ++i)
    {
        auto a = toScreen(points[i].x, points[i].y);
        auto b = toScreen(points[i + 1].x, points[i + 1].y);

        const float segLen = a.getDistanceFrom(b);
        if (segLen < 1.0f)
            continue;

        const float ux = (b.x - a.x) / segLen;
        const float uy = (b.y - a.y) / segLen;
        const float proj = (px - a.x) * ux + (py - a.y) * uy;
        if (proj < kPointRadius || proj > segLen - kPointRadius)
            continue;

        const float closestX = a.x + ux * proj;
        const float closestY = a.y + uy * proj;
        if (std::hypot(px - closestX, py - closestY) <= kSegmentHitThreshold)
            return i;
    }
    return -1;
}

int LFOEditor::hitMidpoint(juce::Point<float> screen) const
{
    for (int i = 0; i < (int)points.size() - 1; ++i)
    {
        const auto a = toScreen(points[i].x, points[i].y);
        const auto b = toScreen(points[i + 1].x, points[i + 1].y);
        const juce::Point<float> mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        if (screen.getDistanceFrom(mid) <= kHitRadius)
            return i;
    }
    return -1;
}

int LFOEditor::hitTest(juce::Point<float> screen) const
{
    for (int i = 0; i < (int)points.size(); ++i)
    {
        auto s = toScreen(points[i].x, points[i].y);
        if (screen.getDistanceFrom(s) <= kHitRadius)
            return i;
    }
    return -1;
}

juce::Path LFOEditor::buildCurvePath() const
{
    if (points.size() < 2) return {};

    juce::Path path;
    auto first = toScreen(points[0].x, points[0].y);
    path.startNewSubPath(first.x, first.y);

    for (int i = 1; i < (int)points.size(); ++i)
    {
        const auto& prev = points[i - 1];
        const auto& curr = points[i];
        const auto prevS = toScreen(prev.x, prev.y);
        const auto currS = toScreen(curr.x, curr.y);

        if (isDraggingSegment && (i - 1) == segDragSegment)
        {
            // Quadratic Bezier through prevS (t=0), segDragLogical (t=0.5), currS (t=1).
            // Solving P(0.5) = M for the quadratic control point C:
            //   P(0.5) = 0.25*A + 0.5*C + 0.25*B = M  →  C = 2M - 0.5A - 0.5B
            const auto dragS = toScreen(segDragLogical.x, segDragLogical.y);
            const float cx = 2.0f * dragS.x - 0.5f * prevS.x - 0.5f * currS.x;
            const float cy = 2.0f * dragS.y - 0.5f * prevS.y - 0.5f * currS.y;
            path.quadraticTo(cx, cy, currS.x, currS.y);
        }
        else
        {
            // Smooth cubic through the anchors: the same control heights as ControlSequence::evaluateSmooth
            // (mu_mod::smoothControlY), so the drawing and the audio agree and the line never swings past a neighbour.
            float c1y, c2y;
            mu_mod::smoothControlY(points, i - 1, unipolar ? 0.0f : -1.0f, c1y, c2y);

            const float c1x = prevS.x + (currS.x - prevS.x) * (1.0f / 3.0f);   // exact thirds, as the audio evaluator uses
            const float c2x = prevS.x + (currS.x - prevS.x) * (2.0f / 3.0f);
            path.cubicTo(c1x, toScreen(0.0f, c1y).y, c2x, toScreen(0.0f, c2y).y, currS.x, currS.y);
        }
    }
    return path;
}

void LFOEditor::paint(juce::Graphics& g)
{
    using Id = MuLookAndFeel::ColourIds;

    // Metal style: the rhythm rings' lamp display — dark lamp base, the area under the curve
    // dimly lit, the curve itself a lit line with a soft glow.
    const bool lamps = MuLookAndFeel::isMetal(*this);
    const auto& L    = MuLookAndFeel::lighting();
    const auto curveClr = MuLookAndFeel::colour(Id::lfoEditorCurve);

    g.setColour(lamps ? MuLookAndFeel::lampBase() : MuLookAndFeel::colour(Id::lfoEditorBackground));
    g.fillAll();

    // The plot's baseline (the curve's zero) and its top and bottom, inside the point-radius margin.
    const float zeroY = unipolar ? (float)getHeight() - plotInset() : toScreen(0.0f, 0.0f).y;
    const float plotTop = plotInset();
    const float plotH   = juce::jmax(1.0f, (float)getHeight() - 2.0f * plotInset());
    const bool  haveCurve = points.size() >= 2;
    const juce::Path* curve = haveCurve ? &curvePath() : nullptr;

    // Layer 1: the lit area under the curve (curve to baseline), dim.
    if (haveCurve)
    {
        juce::Path fill = *curve;
        fill.lineTo((float)getWidth(), zeroY);
        fill.lineTo(0.0f, zeroY);
        fill.closeSubPath();
        g.setColour(lamps ? MuLookAndFeel::lampColour(curveClr, L.lampDim) : MuLookAndFeel::colour(Id::lfoEditorCurveFill));
        g.fillPath(fill);
    }

    // Layer 2: grid and level lines over the fill, so they also show inside the lit area. Time lines at each step or
    // loop unit; level lines at 25, 50 and 75 percent of the plot; the baseline last, in its own colour.
    g.setColour(MuLookAndFeel::colour(Id::stepEditorGridLine));
    if (haveCurve && stepFraction > 0.0f && stepFraction < 1.0f)
    {
        // Tile the loop with fixed-width steps: a line at each k·stepFraction below 1.0,
        // so a step that doesn't divide the loop leaves a narrower final cell (e.g. 3/16
        // in a 16/16 loop → lines at 3,6,9,12,15 sixteenths → 5 full cells + a 1/16 cell).
        const float w = (float)getWidth();
        for (int k = 1; k * stepFraction < 0.9995f; ++k)
            g.drawVerticalLine((int)(k * stepFraction * w), 0.0f, (float)getHeight());
    }
    for (const float level : { 0.25f, 0.5f, 0.75f })
        g.drawHorizontalLine((int)(plotTop + (1.0f - level) * plotH), 0.0f, (float)getWidth());
    g.setColour(MuLookAndFeel::colour(Id::lfoEditorZeroLine));
    g.drawHorizontalLine((int)zeroY, 0.0f, (float)getWidth());

    // Layer 3: the curve itself. Metal style: a soft glow round a lit line; otherwise a plain line.
    if (haveCurve)
    {
        if (lamps)
        {
            g.setColour(curveClr.withAlpha(L.highlight(L.ringHitGlow)));
            g.strokePath(*curve, juce::PathStrokeType(mu_ui::sf(MuLookAndFeel::kLampCurveGlowW)));
            g.setColour(MuLookAndFeel::lampColour(curveClr, L.lampOn).brighter(L.highlight(L.lampHot)));
            g.strokePath(*curve, juce::PathStrokeType(mu_ui::sf(MuLookAndFeel::kLampCurveW)));
        }
        else
        {
            g.setColour(curveClr);
            g.strokePath(*curve, juce::PathStrokeType(mu_ui::sf(1.5f)));
        }
    }

    // Control points
    const float pointR = mu_ui::sf(kPointRadius);
    for (int i = 0; i < (int)points.size(); ++i)
    {
        auto s = toScreen(points[i].x, points[i].y);
        bool hovered = (i == dragIndex);
        g.setColour(hovered ? MuLookAndFeel::colour(Id::lfoEditorPointHover)
                            : MuLookAndFeel::colour(Id::lfoEditorPoint));
        g.fillEllipse(s.x - pointR, s.y - pointR, pointR * 2, pointR * 2);
    }

    if (isDraggingSegment && segDragSegment >= 0)
    {
        // Show the drag position as a filled handle during a segment bend drag.
        const auto dragS = toScreen(segDragLogical.x, segDragLogical.y);
        g.setColour(MuLookAndFeel::colour(Id::lfoEditorPointHover));
        g.fillEllipse(dragS.x - pointR, dragS.y - pointR, pointR * 2, pointR * 2);
    }
    else if (hoverSegment >= 0 && hoverSegment < (int)points.size() - 1)
    {
        const auto a = toScreen(points[hoverSegment].x, points[hoverSegment].y);
        const auto b = toScreen(points[hoverSegment + 1].x, points[hoverSegment + 1].y);
        const auto mid = juce::Point<float>((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        g.setColour(MuLookAndFeel::colour(Id::lfoEditorHandle));
        g.drawEllipse(mid.x - pointR, mid.y - pointR, pointR * 2, pointR * 2, mu_ui::sf(1.5f));
    }

    // Playhead
    const float phX = playheadPhase * getWidth();
    g.setColour(MuLookAndFeel::colour(Id::lfoEditorPlayhead));
    g.drawVerticalLine((int)phX, 0.0f, (float)getHeight());
}

void LFOEditor::mouseDown(const juce::MouseEvent& e)
{
    auto pos = e.position;

    if (e.mods.isRightButtonDown())
    {
        int idx = hitTest(pos);
        // Don't remove the two boundary anchors (first/last)
        if (idx > 0 && idx < (int)points.size() - 1)
        {
            points.erase(points.begin() + idx);
            notifyChanged();
        }
        return;
    }

    dragIndex = hitTest(pos);
    const int midpointHit      = (dragIndex < 0) ? hitMidpoint(pos) : -1;

    if (dragIndex < 0 && midpointHit >= 0)
    {
        // Drag the midpoint handle to bend the segment — no snap, commit on mouseUp.
        const auto& pa = points[(size_t)midpointHit];
        const auto& pb = points[(size_t)midpointHit + 1];
        segDragSegment    = midpointHit;
        segDragLogical    = { (pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f };
        isDraggingSegment = true;
        return;
    }

    if (dragIndex < 0)
    {
        // Add a new point — on empty space or on the hovered segment alike — at the click
        // (x snapped to the grid unless Shift is held), kept in x order between the fixed ends.
        auto logPos = fromScreen(pos.x, pos.y);
        if (!e.mods.isShiftDown())
            logPos.x = snapX(logPos.x);

        ControlSequence::CurvePoint newPt;
        newPt.x = logPos.x;
        newPt.y = logPos.y;
        newPt.hasBezierHandle = true;
        newPt.handleY = 0.0f;

        auto it = std::lower_bound(points.begin(), points.end(), newPt,
            [](const ControlSequence::CurvePoint& a, const ControlSequence::CurvePoint& b)
            { return a.x < b.x; });
        const int insertPos = juce::jlimit(1, (int)points.size() - 1, (int)(it - points.begin()));
        points.insert(points.begin() + insertPos, newPt);
        dragIndex = insertPos;
        notifyChanged();
    }
}

void LFOEditor::mouseDrag(const juce::MouseEvent& e)
{
    // A drag whose segment vanished (the points were replaced by a dice roll or a mode switch mid-gesture) is dropped.
    if (isDraggingSegment && (segDragSegment < 0 || segDragSegment + 1 >= (int) points.size()))
    {
        isDraggingSegment = false;
        segDragSegment = -1;
        return;
    }
    if (isDraggingSegment)
    {
        // Free drag — no snap. Clamp X to stay between the two flanking points.
        auto logPos = fromScreen(e.position.x, e.position.y);
        const float xMin = points[(size_t)segDragSegment].x + 0.001f;
        const float xMax = juce::jmax(xMin, points[(size_t)segDragSegment + 1].x - 0.001f);
        logPos.x = juce::jlimit(xMin, xMax, logPos.x);
        segDragLogical = logPos;
        repaint();
        return;
    }

    if (dragIndex < 0 || dragIndex >= (int)points.size()) return;

    auto logPos = fromScreen(e.position.x, e.position.y);
    if (!e.mods.isShiftDown())
        logPos.x = snapX(logPos.x);

    // Clamp x between neighbours (first/last anchors are pinned to 0/1)
    if (dragIndex == 0)
        logPos.x = 0.0f;
    else if (dragIndex == (int)points.size() - 1)
        logPos.x = 1.0f;
    else
    {
        // Neighbours closer than the margin (snapped points share a column) would make the range empty.
        const float xMin = points[(size_t)(dragIndex - 1)].x + 0.001f;
        const float xMax = juce::jmax(xMin, points[(size_t)(dragIndex + 1)].x - 0.001f);
        logPos.x = juce::jlimit(xMin, xMax, logPos.x);
    }

    points[(size_t)dragIndex].x = logPos.x;
    points[(size_t)dragIndex].y = logPos.y;
    repaint();
}

void LFOEditor::mouseUp(const juce::MouseEvent&)
{
    if (isDraggingSegment && (segDragSegment < 0 || segDragSegment + 1 >= (int) points.size()))
    {
        isDraggingSegment = false;
        segDragSegment = -1;
        return;
    }
    if (isDraggingSegment)
    {
        // Bake the bend into bezier handles on the flanking points.
        // Cubic at t=0.5 = midY + (3/4)*handleOffset → handleOffset = (4/3)*(dragY - midY).
        auto& pa = points[(size_t)segDragSegment];
        auto& pb = points[(size_t)segDragSegment + 1];
        const float midY         = (pa.y + pb.y) * 0.5f;
        const float handleOffset = (4.0f / 3.0f) * (segDragLogical.y - midY);
        pa.hasBezierHandle = true;
        pa.handleY         = handleOffset;
        pb.hasBezierHandle = true;
        pb.handleY         = handleOffset;

        isDraggingSegment = false;
        segDragSegment    = -1;
        notifyChanged();
        return;
    }

    if (dragIndex >= 0)
        notifyChanged();
    dragIndex = -1;
}

void LFOEditor::mouseDoubleClick(const juce::MouseEvent& e)
{
    // Double-click an existing interior node to delete it (same as right-click, a more
    // discoverable gesture). The two boundary anchors (first/last, pinned to x=0/x=1) stay.
    // The first click of the double already landed on the node (hitTest > 0 → no add), so
    // there's nothing spurious to undo. Reset dragIndex so the trailing mouseUp — which the
    // second click's mouseDown set — doesn't re-notify against the now-shifted indices.
    const int idx = hitTest(e.position);
    if (idx > 0 && idx < (int) points.size() - 1)
    {
        points.erase(points.begin() + idx);
        dragIndex = -1;
        notifyChanged();
    }
}

void LFOEditor::mouseMove(const juce::MouseEvent& e)
{
    const int segment = hitSegment(e.position);
    if (segment != hoverSegment)
    {
        hoverSegment = segment;
        repaint();
    }
}

void LFOEditor::mouseExit(const juce::MouseEvent&)
{
    if (hoverSegment != -1)
    {
        hoverSegment = -1;
        repaint();
    }
}

void LFOEditor::notifyChanged()
{
    repaint();
    if (onChange) onChange(points);
    // The status bar shows the curve being drawn (a name from setStatusName if the owner gave one).
    const auto named = mu_ui::statusNameOf(*this);
    mu_ui::reportStatus(*this, named.isNotEmpty() ? named : juce::String("Curve"), juce::String((int) points.size()) + " points");
}
