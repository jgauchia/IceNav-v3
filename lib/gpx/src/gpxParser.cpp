/**
 * @file gpxParser.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  GPX Parser class
 * @version 0.3.3
 * @date 2026-10
 */

#include "gpxParser.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "gpsMath.hpp"
#include "navContext.hpp"
#include <new>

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
 * @brief Decodes the XML entities and CDATA of a raw element text.
 *
 * @details The list is built line by line, while waypoints are searched with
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
                    char line[256];
                    std::string startTag = "<" + std::string(tag);
                    std::string searchElement = "<" + std::string(element) + ">";
                    std::string endElement = "</" + std::string(element) + ">";
                    std::string emptyElement = "<" + std::string(element) + "/>";
                    bool inTargetTag = false;

                    while (fgets(line, sizeof(line), file))
                    {
                        const char* hit = strstr(line, startTag.c_str());
                        if (hit)
                        {
                            char next = hit[startTag.length()];
                            if (next == '>' || next == ' ' || next == '\t' || next == '\r' || next == '\n')
                                inTargetTag = true;
                        }

                        if (inTargetTag && strstr(line, emptyElement.c_str()))
                        {
                            elementValue.push_back("");
                            inTargetTag = false;
                        }

                        if (inTargetTag)
                        {
                            char* s = strstr(line, searchElement.c_str());
                            if (s)
                            {
                                s += searchElement.length();
                                char* e = strstr(s, endElement.c_str());
                                if (e)
                                {
                                    elementValue.push_back(decodeXmlText(std::string(s, e - s)));
                                    inTargetTag = false; // Reset for next tag occurrence
                                }
                            }
                        }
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
 * @return true if successful.
 */
bool GPXParser::deleteTagByName(const char* tag, const char* name)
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
        if (strcmp(text, name) == 0)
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
 * @return wayPoint structure.
 */
wayPoint GPXParser::getWaypointInfo(const char* name)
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
        if (strcmp(text, name) == 0)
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
    element = doc.NewElement(gpxEleElem);
    element->SetText(wp.ele);
    newWpt->InsertEndChild(element);
    element = doc.NewElement(gpxTimeElem);
    element->SetText(textFmt);
    newWpt->InsertEndChild(element);
    element = doc.NewElement(gpxNameElem);
    element->SetText(wp.name ? wp.name : "");
    newWpt->InsertEndChild(element);
    element = doc.NewElement(gpxSrcElem);
    element->SetText(wp.src ? wp.src : "IceNav");
    newWpt->InsertEndChild(element);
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
 * @brief Parses the track points of the GPX file line by line.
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
    char line[256];
    while (fgets(line, sizeof(line), file))
    {
        if (strstr(line, "<trkpt"))
        {
            wayPoint point = {0};
            bool latFound = false;
            bool lonFound = false;
            auto parseAttrs = [&](char* str) {
                char* pLat = strstr(str, "lat=\"");
                if (!pLat)
                    pLat = strstr(str, "lat='");
                if (pLat)
                {
                    point.lat = strtof(pLat + 5, nullptr);
                    latFound = true;
                }
                char* pLon = strstr(str, "lon=\"");
                if (!pLon)
                    pLon = strstr(str, "lon='");
                if (pLon)
                {
                    point.lon = strtof(pLon + 5, nullptr);
                    lonFound = true;
                }
            };
            parseAttrs(line);
            while ((!latFound || !lonFound) && fgets(line, sizeof(line), file))
            {
                if (strstr(line, ">"))
                    break;
                parseAttrs(line);
            }
            if (latFound && lonFound)
            {
                // Child elements may share the line with the opening tag
                const char* content = strstr(line, "<trkpt");
                if (!content)
                    content = line;
                const char* tagEnd = strchr(content, '>');
                const bool selfClosed = tagEnd && tagEnd > line && tagEnd[-1] == '/';
                while (!selfClosed)
                {
                    const char* eleStart = strstr(content, "<ele>");
                    if (eleStart)
                        point.ele = strtof(eleStart + 5, nullptr);
                    if (strstr(content, "</trkpt>") || !fgets(line, sizeof(line), file))
                        break;
                    content = line;
                }
                trackData.push_back(point);
            }
        }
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
 * @brief Detects turn points using sliding window
 *
 * @param thresholdDeg Min angle.
 * @param minDist Min distance.
 * @param sharpTurnDeg Sharp turn threshold.
 * @param windowSize Window size.
 * @param trackData Track data.
 * @return Vector of TurnPoints.
 */
std::vector<TurnPoint> GPXParser::getTurnPointsSlidingWindow(
    float thresholdDeg, float minDist, float sharpTurnDeg,
    int windowSize, const TrackVector& trackData)
{
    std::vector<TurnPoint> turnPoints;
    if (trackData.size() < 2 * windowSize + 1)
        return turnPoints;
    turnPoints.reserve(trackData.size() / 20);
    for (size_t i = windowSize; i < trackData.size() - windowSize; ++i)
    {
        float distWindow = 0.0f;
        bool skipWindow = false;
        for (int j = int(i - windowSize); j < int(i + windowSize); ++j)
        {
            float d = calcDist(trackData[j].lat, trackData[j].lon, trackData[j + 1].lat, trackData[j + 1].lon);
            if (d > 200.0f)
            {
                skipWindow = true;
                break;
            }
            distWindow += d;
        }
        if (skipWindow)
            continue;
        float brgStart = calcCourse(trackData[i - windowSize].lat, trackData[i - windowSize].lon, trackData[i].lat, trackData[i].lon);
        float brgEnd   = calcCourse(trackData[i].lat, trackData[i].lon, trackData[i + windowSize].lat, trackData[i + windowSize].lon);
        float diff = calcAngleDiff(brgEnd, brgStart);
        if (std::fabs(diff) > sharpTurnDeg)
        {
            turnPoints.push_back({static_cast<int>(i), diff, trackData[i].accumDist});
            continue;
        }
        if (distWindow < minDist)
            continue;
        if (std::fabs(diff) > thresholdDeg)
            turnPoints.push_back({static_cast<int>(i), diff, trackData[i].accumDist});
    }
    return turnPoints;
}