/**
 * @file gpxParser.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  GPX Parser class
 * @version 0.4.0
 * @date 2026-12
 */

#include "gpxParser.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "gpsMath.hpp"
#include "navContext.hpp"
#include <cmath>
#include <new>

static constexpr float TURN_WINDOW_M   = 20.0f;  /**< Distance looked at before and after a point to get its turn */
static constexpr float TURN_MIN_LEG_M  = 5.0f;   /**< Shortest distance that gives a heading, next to the ends of the track */
static constexpr float TURN_MIN_DEG    = 30.0f;  /**< Smallest turn: with less, the GPS noise gives turns on straight tracks */
static constexpr float TURN_REOPEN_DEG = 20.0f;  /**< The angle drops and grows again by this between two corners close together */
static constexpr float TURN_FLIP_DEG   = 300.0f; /**< Two opposite angles that add up to more than this are one U-turn */
static constexpr float DETOUR_REACH_M  = 45.0f;  /**< Where the way is looked at, before and after a turn, to know if it goes on in the same direction */
static constexpr float DETOUR_MIN_DEG  = 45.0f;  /**< A turn this far from the change of direction of the way is a detour, like the one around a roundabout */
static constexpr float DETOUR_LEAD_DEG = 20.0f;  /**< Smallest bend that starts or ends a detour */
static constexpr float CHAMFER_MAX_M   = 45.0f;  /**< Longest side of a corner cut by a chamfer */
static constexpr float CHAMFER_MIN_DEG = 75.0f;  /**< Its two turns together: with less, it is a road that bends */
static constexpr float CHAMFER_MAX_DEG = 130.0f; /**< With more, they are two corners */
static constexpr int   TURN_MAX_POINTS = 50;     /**< Points searched on each side, so that a long stop does not slow it down */

/**
 * @brief Helper function to format float values
 *
 * @param value Value to format.
 * @param precision Decimal places.
 * @return Formatted string.
 */
std::string formatFloat(float value, int precision)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

/**
 * @brief Constructs a GPXParser
 *
 * @param filePath Path to the GPX file.
 */
GPXParser::GPXParser(const char* filePath) : filePath(filePath) {}

/**
 * @brief Constructs a parser with no file path.
 */
GPXParser::GPXParser() : filePath("") {}

/**
 * @brief Destroys the parser.
 */
GPXParser::~GPXParser() {}

/**
 * @brief Walks the tags of a GPX file, wherever its lines break.
 */
class TagReader
{
    public:
        explicit TagReader(FILE* file) : file(file) {}
        bool next();
        bool is(const char* name) const;

        std::string text; /**< Raw text before the tag, with its CDATA sections */
        std::string tag;  /**< Tag with its attributes, without the angle brackets */

    private:
        bool readUntil(char stop, std::string& out);

        FILE* file;
        char block[512];
        size_t used = 0;
        size_t filled = 0;
};

/**
 * @brief Adds what comes up to a character, itself included.
 *
 * @param stop Character to look for.
 * @param out Text to add it to.
 * @return False when the file ends before.
 */
bool TagReader::readUntil(char stop, std::string& out)
{
    while (true)
    {
        if (used == filled)
        {
            used = 0;
            filled = fread(block, 1, sizeof(block), file);
            if (filled == 0)
                return false;
        }
        const char* from = block + used;
        const char* found = (const char*)memchr(from, stop, filled - used);
        const size_t length = found ? found - from + 1 : filled - used;
        out.append(from, length);
        used += length;
        if (found)
            return true;
    }
}

/**
 * @brief Goes to the next tag, skipping the comments and declarations.
 *
 * @return False at the end of the file.
 */
bool TagReader::next()
{
    text.clear();
    while (readUntil('<', text))
    {
        text.pop_back();
        tag.clear();
        if (!readUntil('>', tag))
            return false;
        if (tag.size() > 1 && tag[0] != '!' && tag[0] != '?')
        {
            tag.pop_back();
            return true;
        }

        const bool isCdata = tag.compare(0, 8, "![CDATA[") == 0;
        const std::string end = isCdata ? "]]>" : tag.compare(0, 3, "!--") == 0 ? "-->" : ">";
        while (tag.size() < end.size() || tag.compare(tag.size() - end.size(), end.size(), end) != 0)
            if (!readUntil('>', tag))
                return false;
        if (isCdata)
            text += "<" + tag;
    }
    return false;
}

/**
 * @brief Tells whether the tag has a name.
 *
 * @param name Name, with a leading slash for a closing tag.
 * @return True for that tag, whatever its attributes.
 */
bool TagReader::is(const char* name) const
{
    const size_t length = strlen(name);
    return tag.compare(0, length, name) == 0 && (tag.size() == length || strchr(" \t\r\n/", tag[length]) != nullptr);
}

/**
 * @brief Decodes the XML entities and CDATA of a raw element text.
 *
 * @details The list is built from the raw file, while waypoints are searched with
 *          tinyxml2, so both must see the same name.
 *
 * @param raw Text found between the opening and closing tags.
 * @return Decoded text, or the raw text when it is not valid XML.
 */
static std::string decodeXmlText(const std::string& raw)
{
    if (raw.find('&') == std::string::npos && raw.find("<![CDATA[") == std::string::npos)
        return raw;
    tinyxml2::XMLDocument doc;
    const std::string wrapped = "<t>" + raw + "</t>";
    if (doc.Parse(wrapped.c_str()) != tinyxml2::XML_SUCCESS)
        return raw;
    const char* text = doc.RootElement()->GetText();
    return text ? text : "";
}

/**
 * @brief Retrieve tag elements value list from all GPX files in a folder.
 *
 * @param tag XML tag (e.g., "wpt").
 * @param element XML element (e.g., "name").
 * @param folderPath Folder path.
 * @return Map of filename to vector of values.
 */
std::map<std::string, std::vector<std::string>> GPXParser::getTagElementList(const char* tag, const char* element, const std::string& folderPath)
{
    std::map<std::string, std::vector<std::string>> elementsByFile;
    DIR* dir = opendir(folderPath.c_str());
    if (!dir)
    {
        ESP_LOGE(TAGGPX, "Failed to open folder: %s", folderPath.c_str());
        return elementsByFile;
    }

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr)
    {
        if (entry->d_type == DT_REG)
        {
            std::string fileName = entry->d_name;
            if (fileName.size() >= 4 && fileName.substr(fileName.size() - 4) == ".gpx")
            {
                std::string filePath = folderPath + "/" + fileName;
                std::vector<std::string> elementValue;

                FILE* file = fopen(filePath.c_str(), "r");
                if (file)
                {
                    const std::string endElement = "/" + std::string(element);
                    TagReader reader(file);
                    int depth = 0;
                    while (reader.next())
                    {
                        const bool selfClosed = reader.tag.back() == '/';
                        if (depth == 0)
                            depth = (reader.is(tag) && !selfClosed) ? 1 : 0;
                        else if (selfClosed)
                        {
                            if (depth == 1 && reader.is(element))
                            {
                                elementValue.push_back("");
                                depth = 0;
                            }
                        }
                        else if (reader.tag[0] != '/')
                            depth++;
                        else if (depth == 2 && reader.is(endElement.c_str()))
                        {
                            elementValue.push_back(decodeXmlText(reader.text));
                            depth = 0;
                        }
                        else
                            depth--;
                    }
                    fclose(file);
                }
                elementsByFile[fileName] = elementValue;
            }
        }
    }
    closedir(dir);
    return elementsByFile;
}

/**
 * @brief Delete a tag from the GPX file by name.
 *
 * @param tag XML tag.
 * @param name Name to match.
 * @param repeat How many tags with that name to skip.
 * @return true if successful.
 */
bool GPXParser::deleteTagByName(const char* tag, const char* name, int repeat)
{
    tinyxml2::XMLDocument doc;
    if (doc.LoadFile(filePath.c_str()) != tinyxml2::XML_SUCCESS)
    {
        ESP_LOGE(TAGGPX, "Failed to load file: %s", filePath.c_str());
        return false;
    }
    tinyxml2::XMLElement* root = doc.RootElement();
    if (!root)
    {
        ESP_LOGE(TAGGPX, "Failed to get root element in file: %s", filePath.c_str());
        return false;
    }
    for (tinyxml2::XMLElement* Tag = root->FirstChildElement(tag); Tag != nullptr; Tag = Tag->NextSiblingElement(tag))
    {
        tinyxml2::XMLElement* nameElement = Tag->FirstChildElement(gpxNameElem);
        if (!nameElement)
            continue;
        const char* text = nameElement->GetText() ? nameElement->GetText() : "";
        if (strcmp(text, name) == 0 && repeat-- == 0)
        {
            root->DeleteChild(Tag);
            if (doc.SaveFile(filePath.c_str()) != tinyxml2::XML_SUCCESS)
            {
                ESP_LOGE(TAGGPX, "Failed to save file: %s", filePath.c_str());
                return false;
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief Duplicates the text of an XML element.
 *
 * @details Empty elements have no text node, so GetText() returns nullptr.
 *
 * @param element Element to read, may be nullptr.
 * @return Heap copy of the text, or nullptr when there is none.
 */
static char* copyElementText(const tinyxml2::XMLElement* element)
{
    if (!element || !element->GetText())
        return nullptr;
    return strdup(element->GetText());
}

/**
 * @brief Frees the strings of a waypoint filled by getWaypointInfo().
 *
 * @details Not for waypoints whose strings point to memory owned elsewhere.
 *
 * @param wp Waypoint to release, its string pointers are left null.
 */
void releaseWaypoint(wayPoint& wp)
{
    char** strings[] = {&wp.time, &wp.name, &wp.desc, &wp.src, &wp.sym, &wp.type};
    for (char** text : strings)
    {
        free(*text);
        *text = nullptr;
    }
}

/**
 * @brief Retrieve waypoint details for a given name.
 *
 * @param name Waypoint name.
 * @param repeat How many waypoints with that name to skip.
 * @return wayPoint structure.
 */
wayPoint GPXParser::getWaypointInfo(const char* name, int repeat)
{
    wayPoint wp = {0};
    tinyxml2::XMLDocument doc;
    if (doc.LoadFile(filePath.c_str()) != tinyxml2::XML_SUCCESS)
        return wp;
    tinyxml2::XMLElement* root = doc.RootElement();
    if (!root)
        return wp;
    tinyxml2::XMLElement* wpt = nullptr;
    for (wpt = root->FirstChildElement(gpxWaypointTag); wpt != nullptr; wpt = wpt->NextSiblingElement(gpxWaypointTag))
    {
        tinyxml2::XMLElement* nameElement = wpt->FirstChildElement(gpxNameElem);
        if (!nameElement)
            continue;
        const char* text = nameElement->GetText() ? nameElement->GetText() : "";
        if (strcmp(text, name) == 0 && repeat-- == 0)
        {
            wp.name = strdup(text);
            break;
        }
    }
    if (wpt)
    {
        wpt->QueryFloatAttribute(gpxLatElem, &wp.lat);
        wpt->QueryFloatAttribute(gpxLonElem, &wp.lon);
        tinyxml2::XMLElement* element = nullptr;
        element = wpt->FirstChildElement(gpxEleElem);
        if (element) 
            wp.ele = static_cast<float>(element->DoubleText());
        wp.time = copyElementText(wpt->FirstChildElement(gpxTimeElem));
        wp.desc = copyElementText(wpt->FirstChildElement(gpxDescElem));
        wp.src = copyElementText(wpt->FirstChildElement(gpxSrcElem));
        wp.sym = copyElementText(wpt->FirstChildElement(gpxSymElem));
        wp.type = copyElementText(wpt->FirstChildElement(gpxTypeElem));
        element = wpt->FirstChildElement(gpxSatElem);
        if (element) 
            wp.sat = static_cast<uint8_t>(element->UnsignedText());
        element = wpt->FirstChildElement(gpxHdopElem);
        if (element) 
            wp.hdop = static_cast<float>(element->DoubleText());
        element = wpt->FirstChildElement(gpxVdopElem);
        if (element) 
            wp.vdop = static_cast<float>(element->DoubleText());
        element = wpt->FirstChildElement(gpxPdopElem);
        if (element) 
            wp.pdop = static_cast<float>(element->DoubleText());
    }
    return wp;
}

/**
 * @brief Add a new waypoint to the GPX file
 *
 * @param wp Waypoint structure.
 * @return true if successful.
 */
bool GPXParser::addWaypoint(const wayPoint& wp)
{
    time_t tUTCwpt = time(NULL);
    struct tm UTCwpt_tm;
    struct tm *tmUTCwpt = gmtime_r(&tUTCwpt, &UTCwpt_tm);
    char textFmt[30];
    strftime(textFmt, sizeof(textFmt), "%Y-%m-%dT%H:%M:%SZ", tmUTCwpt);
    tinyxml2::XMLDocument doc;
    if (doc.LoadFile(filePath.c_str()) != tinyxml2::XML_SUCCESS)
        return false;
    tinyxml2::XMLElement* root = doc.RootElement();
    if (!root)
        return false;
    tinyxml2::XMLElement* newWpt = doc.NewElement(gpxWaypointTag);
    newWpt->SetAttribute(gpxLatElem, formatFloat(wp.lat, 6).c_str());
    newWpt->SetAttribute(gpxLonElem, formatFloat(wp.lon, 6).c_str());
    tinyxml2::XMLElement* element = nullptr;
    const bool measured = !std::isnan(wp.ele);
    if (measured)
    {
        element = doc.NewElement(gpxEleElem);
        element->SetText(wp.ele);
        newWpt->InsertEndChild(element);
    }
    element = doc.NewElement(gpxTimeElem);
    element->SetText(textFmt);
    newWpt->InsertEndChild(element);
    element = doc.NewElement(gpxNameElem);
    element->SetText(wp.name ? wp.name : "");
    newWpt->InsertEndChild(element);
    element = doc.NewElement(gpxSrcElem);
    element->SetText(wp.src ? wp.src : "IceNav");
    newWpt->InsertEndChild(element);
    if (measured)
    {
        element = doc.NewElement(gpxSatElem);
        element->SetText(wp.sat);
        newWpt->InsertEndChild(element);
        element = doc.NewElement(gpxHdopElem);
        element->SetText(wp.hdop);
        newWpt->InsertEndChild(element);
        element = doc.NewElement(gpxVdopElem);
        element->SetText(wp.vdop);
        newWpt->InsertEndChild(element);
        element = doc.NewElement(gpxPdopElem);
        element->SetText(wp.pdop);
        newWpt->InsertEndChild(element);
    }
    tinyxml2::XMLElement* lastWpt = root->LastChildElement(gpxWaypointTag);
    if (lastWpt) 
        root->InsertAfterChild(lastWpt, newWpt);
    else 
        root->InsertFirstChild(newWpt);
    return doc.SaveFile(filePath.c_str()) == tinyxml2::XML_SUCCESS;
}

/**
 * @brief Updates the bounding box of a TrackSegment to include the given point.
 *
 * @param seg   TrackSegment whose bounds are updated.
 * @param point wayPoint to include in the bounding box.
 */
static void updateBounds(TrackSegment& seg, const wayPoint& point)
{
    if (point.lat < seg.minLat)
        seg.minLat = point.lat;
    if (point.lat > seg.maxLat)
        seg.maxLat = point.lat;
    if (point.lon < seg.minLon)
        seg.minLon = point.lon;
    if (point.lon > seg.maxLon)
        seg.maxLon = point.lon;
}

/**
* @brief Rebuilds the spatial segment index of a track vector into navCtx.trackIndex.
*
* @details Used by the global search of findClosestTrackPoint. Call it again whenever the
*          point vector is rebuilt, since every point index shifts.
*
* @param trackData Vector of track points to index.
*/
void buildTrackIndex(TrackVector& trackData)
{
    navCtx.trackIndex.clear();
    if (trackData.empty())
        return;

    const int SEGMENT_SIZE = 100;
    TrackSegment currentSeg;
    currentSeg.startIdx = 0;
    currentSeg.minLat = 90.0f; currentSeg.maxLat = -90.0f;
    currentSeg.minLon = 180.0f; currentSeg.maxLon = -180.0f;
    for (size_t i = 0; i < trackData.size(); ++i)
    {
        updateBounds(currentSeg, trackData[i]);
        if ((i + 1) % SEGMENT_SIZE == 0 || i == trackData.size() - 1)
        {
            currentSeg.endIdx = i;
            const float BUFFER = 0.0005f; 
            currentSeg.minLat -= BUFFER; currentSeg.maxLat += BUFFER;
            currentSeg.minLon -= BUFFER; currentSeg.maxLon += BUFFER;
            navCtx.trackIndex.push_back(currentSeg);
            if (i < trackData.size() - 1)
            {
                currentSeg.startIdx = i + 1;
                currentSeg.minLat = 90.0f; currentSeg.maxLat = -90.0f;
                currentSeg.minLon = 180.0f; currentSeg.maxLon = -180.0f;
            }
        }
    }
}

/**
* @brief Load GPX track data using stream-based parsing.
*
* @param trackData Vector to store points.
* @return true if successful.
*/
bool GPXParser::loadTrack(TrackVector& trackData)
{
    try
    {
        return loadTrackImpl(trackData);
    }
    catch (const std::bad_alloc&)
    {
        ESP_LOGE(TAGGPX, "Not enough memory to load this track; load aborted");
        trackData.clear();
        return false;
    }
}

/**
 * @brief Parses the track points of the GPX file tag by tag.
 *
 * @param trackData Vector to store points.
 * @return true if successful.
 */
bool GPXParser::loadTrackImpl(TrackVector& trackData)
{
    FILE* file = fopen(filePath.c_str(), "r");
    if (!file)
        return false;
    fseek(file, 0, SEEK_END);
    long fileSize = ftell(file);
    rewind(file);

    static constexpr size_t MAX_RESERVED_POINTS = 16384;
    size_t estimatedPoints = (fileSize > 0) ? ((size_t)fileSize / 200 + 64) : 64;
    if (estimatedPoints > MAX_RESERVED_POINTS)
        estimatedPoints = MAX_RESERVED_POINTS;
    trackData.reserve(estimatedPoints);
    TagReader reader(file);
    auto readCoord = [&](const char* attribute, float& value)
    {
        const char* found = strstr(reader.tag.c_str(), attribute);
        if (found)
            value = strtof(found + strlen(attribute) + 1, nullptr);
        return found != nullptr;
    };
    bool inPoint = false;
    while (reader.next())
    {
        if (reader.is("trkpt"))
        {
            wayPoint point = {0};
            inPoint = readCoord("lat=", point.lat) && readCoord("lon=", point.lon);
            if (inPoint)
                trackData.push_back(point);
        }
        else if (reader.is("/trkpt"))
            inPoint = false;
        else if (inPoint && reader.is("/ele"))
            trackData.back().ele = strtof(reader.text.c_str(), nullptr);
    }
    fclose(file);
    if (!trackData.empty())
    {
        float totalDist = 0;
        trackData[0].accumDist = 0;
        for (size_t i = 0; i < trackData.size(); ++i)
        {
            if (i > 0)
            {
                // Use inline Haversine without LVC cache to avoid race conditions
                // with mapRenderTask calling calcDist() concurrently on Core 0.
                float lat1r = DEG2RAD(trackData[i-1].lat);
                float lon1r = DEG2RAD(trackData[i-1].lon);
                float lat2r = DEG2RAD(trackData[i].lat);
                float lon2r = DEG2RAD(trackData[i].lon);
                float dlat  = lat2r - lat1r;
                float dlon  = lon2r - lon1r;
                float a = sinf(dlat * 0.5f) * sinf(dlat * 0.5f) +
                          cosf(lat1r) * cosf(lat2r) *
                          sinf(dlon * 0.5f) * sinf(dlon * 0.5f);
                float d = 6378137.0f * 2.0f * atan2f(sqrtf(a), sqrtf(1.0f - a));
                totalDist += d;
                trackData[i].accumDist = totalDist;
            }
        }
        buildTrackIndex(trackData);
        ESP_LOGI(TAGGPX, "Index built. Segments: %d, Total Dist: %.1f m", (int)navCtx.trackIndex.size(), totalDist);
    }
    return true;
}

/**
 * @brief Gets the way from a track point to the place TURN_WINDOW_M away from it.
 *
 * @details Measured in a straight line, not along the track: the points of a stop, piled up by the GPS noise, do not fill it.
 *
 * @param trackData Track data.
 * @param from      Index of the track point.
 * @param step      1 to look forwards, -1 to look backwards.
 * @param east      Output, metres to the east.
 * @param north     Output, metres to the north.
 * @return false if the track ends before giving a heading.
 */
static bool getTurnLeg(const TrackVector& trackData, int from, int step, float& east, float& north)
{
    const float latToMeters = DEG2RAD(1.0f) * EARTH_RADIUS;
    const float lonToMeters = latToMeters * cosf(DEG2RAD(trackData[from].lat));
    const int last = std::min((int)trackData.size() - 1, from + TURN_MAX_POINTS);
    const int first = std::max(0, from - TURN_MAX_POINTS);
    float reached = 0.0f;
    east = 0.0f;
    north = 0.0f;
    for (int i = from + step; i >= first && i <= last; i += step)
    {
        const float pointEast = (trackData[i].lon - trackData[from].lon) * lonToMeters;
        const float pointNorth = (trackData[i].lat - trackData[from].lat) * latToMeters;
        const float dist = sqrtf(pointEast * pointEast + pointNorth * pointNorth);
        const bool isEnough = dist >= TURN_WINDOW_M;
        const float part = isEnough ? (TURN_WINDOW_M - reached) / (dist - reached) : 1.0f;
        east += (pointEast - east) * part;
        north += (pointNorth - north) * part;
        if (isEnough)
            return true;
        reached = dist;
    }
    return reached >= TURN_MIN_LEG_M;
}

/**
 * @brief Gets the angle between two ways, positive to the right.
 */
static float getTurnAngle(float fromEast, float fromNorth, float toEast, float toNorth)
{
    return RAD2DEG(atan2f(fromNorth * toEast - fromEast * toNorth, fromEast * toEast + fromNorth * toNorth));
}

/**
 * @brief Checks if a turn is part of a detour: the way goes on in the same direction after it.
 *
 * @details To cross a roundabout the way opens little by little to one side and comes back with a clear turn to the other.
 *          That turn alone would send the user to the wrong side.
 *
 * @param trackData Track data.
 * @param turn      Turn to look at.
 * @param start     Output, the bend that starts the detour.
 * @return true if it is a detour.
 */
static bool getDetourStart(const TrackVector& trackData, const TurnPoint& turn, TurnPoint& start)
{
    const int last = (int)trackData.size() - 1;
    int before = turn.idx;
    while (before > 0 && turn.distance - trackData[before].accumDist < DETOUR_REACH_M)
        --before;
    int after = turn.idx;
    while (after < last && trackData[after].accumDist - turn.distance < DETOUR_REACH_M)
        ++after;

    float startEast;
    float startNorth;
    float inEast;
    float inNorth;
    float endEast;
    float endNorth;
    if (!getTurnLeg(trackData, before, 1, startEast, startNorth) || !getTurnLeg(trackData, turn.idx, -1, inEast, inNorth) ||
        !getTurnLeg(trackData, after, -1, endEast, endNorth))
        return false;

    const float lead = getTurnAngle(startEast, startNorth, -inEast, -inNorth);
    const float change = getTurnAngle(startEast, startNorth, -endEast, -endNorth);
    start = {before + 1, lead, trackData[before + 1].accumDist};
    return fabsf(lead) >= DETOUR_LEAD_DEG && lead * turn.angle < 0.0f && fabsf(change - turn.angle) >= DETOUR_MIN_DEG;
}

/**
 * @brief Gets the bend that ends a detour, to the other side of its last turn.
 *
 * @details Only the slight ones: the rest are already in the list of turns.
 *
 * @param trackData Track data.
 * @param turn      Last turn of the detour.
 * @param end       Output, the bend that ends it.
 * @return false if there is none.
 */
static bool getDetourEnd(const TrackVector& trackData, const TurnPoint& turn, TurnPoint& end)
{
    end = {turn.idx, 0.0f, turn.distance};
    for (int i = turn.idx + 1; i < (int)trackData.size() - 1 && trackData[i].accumDist - turn.distance <= DETOUR_REACH_M; ++i)
    {
        float backEast;
        float backNorth;
        float aheadEast;
        float aheadNorth;
        if (!getTurnLeg(trackData, i, -1, backEast, backNorth) || !getTurnLeg(trackData, i, 1, aheadEast, aheadNorth))
            continue;
        const float angle = getTurnAngle(-backEast, -backNorth, aheadEast, aheadNorth);
        if (angle * turn.angle < 0.0f && fabsf(angle) > fabsf(end.angle))
            end = {i, angle, trackData[i].accumDist};
    }
    return fabsf(end.angle) >= DETOUR_LEAD_DEG && fabsf(end.angle) < TURN_MIN_DEG;
}

/**
 * @brief Joins the two turns of a corner cut by a chamfer into one, and completes the detours with their start and their end.
 *
 * @details The turns around a roundabout can look like a chamfer, but there they are kept apart.
 *
 * @param trackData  Track data.
 * @param turnPoints Turns of the track, in order.
 */
static void groupTurns(const TrackVector& trackData, std::vector<TurnPoint>& turnPoints)
{
    std::vector<TurnPoint> grouped;
    grouped.reserve(turnPoints.size());
    for (size_t i = 0; i < turnPoints.size(); ++i)
    {
        TurnPoint turn = turnPoints[i];
        bool isChamfer = false;
        if (i + 1 < turnPoints.size() && turn.angle * turnPoints[i + 1].angle > 0.0f)
        {
            const float angle = turn.angle + turnPoints[i + 1].angle;
            isChamfer = turnPoints[i + 1].distance - turn.distance <= CHAMFER_MAX_M && fabsf(angle) >= CHAMFER_MIN_DEG && fabsf(angle) <= CHAMFER_MAX_DEG;
            if (isChamfer)
                turn.angle = angle;
        }

        TurnPoint start;
        if (!getDetourStart(trackData, turn, start))
        {
            grouped.push_back(turn);
            if (isChamfer)
                ++i;
            continue;
        }

        // A turn close to the start or to the end already announces it
        if (grouped.empty() || start.distance - grouped.back().distance > DETOUR_REACH_M)
            grouped.push_back(start);
        grouped.push_back(turnPoints[i]);
        if (isChamfer)
            grouped.push_back(turnPoints[++i]);
        TurnPoint end;
        if (getDetourEnd(trackData, turnPoints[i], end) && (i + 1 == turnPoints.size() || turnPoints[i + 1].distance - end.distance > DETOUR_REACH_M))
            grouped.push_back(end);
    }
    turnPoints.swap(grouped);
}

/**
 * @brief Detects the turns of a track, comparing the heading before and after each point.
 *
 * @details The window is in metres, because the points of a route can be 100 m apart. Each corner gives one turn, at its sharpest point.
 *
 * @param trackData Track data, with accumDist filled in.
 * @return Vector of TurnPoints.
 */
std::vector<TurnPoint> GPXParser::getTurnPointsSlidingWindow(const TrackVector& trackData)
{
    std::vector<TurnPoint> turnPoints;
    turnPoints.reserve(trackData.size() / 20);
    bool inTurn = false;
    float lastAngle = 0.0f;
    float lastDist = 0.0f;
    float lowestAngle = 0.0f; // Since the sharpest point: if it opens and closes again, there are two corners together
    for (int i = 1; i < (int)trackData.size() - 1; ++i)
    {
        float backEast;
        float backNorth;
        float aheadEast;
        float aheadNorth;
        float angle = 0.0f;
        if (getTurnLeg(trackData, i, -1, backEast, backNorth) && getTurnLeg(trackData, i, 1, aheadEast, aheadNorth))
            angle = getTurnAngle(-backEast, -backNorth, aheadEast, aheadNorth);
        if (fabsf(angle) < TURN_MIN_DEG)
        {
            inTurn = false;
            continue;
        }

        const TurnPoint turn = {i, angle, trackData[i].accumDist};
        // Around a U-turn the angle jumps from 180 to -180, and it is still the same turn
        const bool isSameSide = angle * lastAngle > 0.0f || fabsf(angle) + fabsf(lastAngle) > TURN_FLIP_DEG;
        const bool isSecondCorner = inTurn && turn.distance - turnPoints.back().distance > TURN_WINDOW_M &&
                                    fabsf(angle) - lowestAngle >= TURN_REOPEN_DEG;
        lowestAngle = std::min(lowestAngle, fabsf(angle));
        if (!inTurn || !isSameSide || isSecondCorner || turn.distance - lastDist > TURN_WINDOW_M)
        {
            turnPoints.push_back(turn);
            lowestAngle = fabsf(angle);
        }
        else if (fabsf(angle) > fabsf(turnPoints.back().angle))
        {
            turnPoints.back() = turn;
            lowestAngle = fabsf(angle);
        }
        inTurn = true;
        lastAngle = angle;
        lastDist = turn.distance;
    }
    groupTurns(trackData, turnPoints);
    return turnPoints;
}