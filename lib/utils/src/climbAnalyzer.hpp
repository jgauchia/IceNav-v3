/**
 * @file climbAnalyzer.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Climb profile analysis from loaded GPX track
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <vector>
#include "globalGpxDef.h"

static constexpr float CLIMB_MIN_DIST_M    = 500.0f;
static constexpr float CLIMB_MIN_GRADE     = 3.0f;
static constexpr float CLIMB_ANTICIPATION_M = 1000.0f;
static constexpr float CLIMB_SMOOTH_M      = 100.0f; /**< Distance averaged before and after each point */

static constexpr int TRI_ROWS   = 5;
static constexpr int TRI_GAP    = 2;
static constexpr int TRI_MARGIN = TRI_ROWS + TRI_GAP + 1;

extern const int triMask[TRI_ROWS];

struct ClimbSegment
{
    int   startIdx;
    int   endIdx;
    float totalDist;
    float totalGain;
    float avgGrade;
};

class ClimbAnalyzer
{
public:
    void analyze(const TrackVector& trackData, int startOffset = 0);
    bool hasClimbs() const { return !detectedSegments.empty(); }
    const std::vector<ClimbSegment>& segments() const { return detectedSegments; }
    void clear();

    void updatePosition(float lat, float lon, const TrackVector& track);

private:
    std::vector<ClimbSegment> detectedSegments;
    int activeSegIdx = -1;
    int lastTrackIdx      = -1;
    int prevSegIdx   = -1;
};

int      climbCategory(float totalDist, float avgGrade);
uint32_t climbSegmentColor(float avgGrade);
int      calcYTop(float ele, float minEle, float eleRange, int H);
