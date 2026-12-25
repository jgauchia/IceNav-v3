/**
 * @file webserver.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Web file server functions implementation
 * @version 0.4.0
 * @date 2026-12
 */

#include "fileServer.hpp"
#include "webpage.h"
#include "PsramAllocator.hpp"
#include "logger.hpp"
#include "storage.hpp"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <string>
#include <vector>

extern Storage storage;
extern bool waitScreenRefresh;

static const char *WEB_TAG = "WebServer";

static constexpr const char *CARD_ROOT = "/sdcard";
static constexpr const char *UPLOAD_TEMP = "/sdcard/UPLOAD.TMP"; /**< Uploads are written here and renamed when they are whole */
static constexpr size_t TRANSFER_BLOCK = 32768;                  /**< Bytes read or written to the card at once */
static constexpr size_t LIST_FLUSH = 4096;                       /**< Bytes of a folder tree sent at once */
static constexpr int FILES_PER_PAGE = 25;
static constexpr int DELETE_REPORT_FILES = 20;                   /**< Deleted files between two reports */
static constexpr int MAX_RECV_TIMEOUTS = 6;                      /**< In a row: 30 s with the 5 s of HTTPD_DEFAULT_CONFIG */

static constexpr const char *NOT_SAVED = "it could not be saved";
static constexpr const char *BEING_RECORDED = "the track is being recorded";

/**
 * @brief Entry of a folder listing
 */
struct FolderEntry
{
    uint32_t name;  /**< Position of the name in the text of the listing */
    bool isFolder;
};

/**
 * @brief Content of a folder, in PSRAM: a folder can hold thousands of files
 */
struct FolderList
{
    std::vector<char, PsramAllocator<char>> names;
    std::vector<FolderEntry, PsramAllocator<FolderEntry>> entries;

    /**
     * @brief Gives the name of an entry.
     *
     * @param entry Entry of this listing.
     * @return Its name.
     */
    const char *nameOf(const FolderEntry &entry) const { return names.data() + entry.name; }
};

/**
 * @brief Compares two names the way a person sorts them, with the numbers by value
 *
 * @param a First name.
 * @param b Second name.
 * @return True when a sorts before b.
 */
static bool naturalLess(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (isdigit((uint8_t)*a) && isdigit((uint8_t)*b))
        {
            a += strspn(a, "0");
            b += strspn(b, "0");
            const size_t digitsA = strspn(a, "0123456789");
            const size_t digitsB = strspn(b, "0123456789");
            if (digitsA != digitsB)
                return digitsA < digitsB;
            const int order = strncmp(a, b, digitsA);
            if (order != 0)
                return order < 0;
            a += digitsA;
            b += digitsB;
        }
        else
        {
            const int lowerA = tolower((uint8_t)*a);
            const int lowerB = tolower((uint8_t)*b);
            if (lowerA != lowerB)
                return lowerA < lowerB;
            a++;
            b++;
        }
    }
    return !*a && *b;
}

/**
 * @brief Tells whether a folder entry is the folder itself or its parent
 *
 * @param name Name of the entry.
 * @return True for "." and "..".
 */
static bool isDotEntry(const char *name)
{
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
}

/**
 * @brief Reads a folder, sorted: folders first, then by name
 *
 * @param path Full path of the folder.
 * @param list Receives the content.
 * @return False when the folder cannot be opened.
 */
static bool readFolder(const std::string &path, FolderList &list)
{
    DIR *dir = opendir(path.c_str());
    if (!dir)
        return false;

    while (struct dirent *entry = readdir(dir))
    {
        if (isDotEntry(entry->d_name))
            continue;
        list.entries.push_back({(uint32_t)list.names.size(), entry->d_type == DT_DIR});
        list.names.insert(list.names.end(), entry->d_name, entry->d_name + strlen(entry->d_name) + 1);
    }
    closedir(dir);

    std::sort(list.entries.begin(), list.entries.end(), [&list](const FolderEntry &a, const FolderEntry &b)
    {
        if (a.isFolder != b.isFolder)
            return a.isFolder;
        return naturalLess(list.nameOf(a), list.nameOf(b));
    });
    return true;
}

/**
 * @brief URL decode string
 *
 * @param str Text to decode in place.
 */
static void urlDecode(char* str)
{
    char* dst = str;
    while (*str)
    {
        if ((*str == '%') && str[1] && str[2] && (isxdigit((unsigned char)str[1]) && isxdigit((unsigned char)str[2])))
        {
            unsigned char a = (unsigned char)str[1];
            unsigned char b = (unsigned char)str[2];
            if (a >= 'a')
                a -= 'a' - 'A';
            if (a >= 'A')
                a -= ('A' - 10);
            else
                a -= '0';
            if (b >= 'a')
                b -= 'a' - 'A';
            if (b >= 'A')
                b -= ('A' - 10);
            else
                b -= '0';
            *dst++ = (char)(16 * a + b);
            str += 3;
        }
        else if (*str == '+')
        {
            *dst++ = ' ';
            str++;
        }
        else
            *dst++ = *str++;
    }
    *dst = '\0';
}

/**
 * @brief Reads a parameter of the request
 *
 * @param req   HTTP request.
 * @param param Name of the parameter.
 * @return Decoded value, empty when it is missing.
 */
static std::string getParam(httpd_req_t *req, const char *param)
{
    std::string query(httpd_req_get_url_query_len(req) + 1, '\0');
    std::string value(query.size(), '\0');
    if (httpd_req_get_url_query_str(req, query.data(), query.size()) != ESP_OK ||
        httpd_query_key_value(query.c_str(), param, value.data(), value.size()) != ESP_OK)
        return "";
    urlDecode(value.data());
    value.resize(strlen(value.c_str()));
    return value;
}

/**
 * @brief Reads a path of the card from the request
 *
 * @param req   HTTP request.
 * @param param Name of the parameter, with a path that starts at the root of the card.
 * @return Full path without a final slash, or empty when it is not valid.
 */
static std::string getCardPath(httpd_req_t *req, const char *param)
{
    std::string path = getParam(req, param);
    if (path.empty() || path[0] != '/')
        return "";
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    return CARD_ROOT + path;
}

/**
 * @brief Tells whether a path is the track being recorded or a folder that holds it
 *
 * @details FATFS lets an open file be deleted, and the track would go on writing on free space.
 *
 * @param path Full path.
 * @return True when it must not be touched.
 */
static bool holdsActiveTrack(const std::string &path)
{
    if (gpxLogger.state() == LoggerState::IDLE)
        return false;
    const char *track = gpxLogger.stats().filename;
    if (strncasecmp(track, path.c_str(), path.size()) != 0)
        return false;
    return track[path.size()] == '\0' || track[path.size()] == '/';
}

/**
 * @brief Sends a short text as the whole reply
 *
 * @param req    HTTP request.
 * @param status HTTP status line, such as "404 Not Found".
 * @param text   Text of the reply.
 * @return ESP_OK, or the error of the connection.
 */
static esp_err_t sendText(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

/**
 * @brief Sends a file in large blocks
 *
 * @param req  HTTP request.
 * @param path Full path of the file.
 * @param type Content type.
 * @return ESP_OK, or ESP_FAIL to close the connection: it tells the browser that the file is not whole.
 */
static esp_err_t sendFile(httpd_req_t *req, const char *path, const char *type)
{
    FILE *file = storage.open(path, "r");
    if (!file)
        return sendText(req, "404 Not Found", "The file does not exist");

    uint8_t *block = (uint8_t *)heap_caps_malloc(TRANSFER_BLOCK, MALLOC_CAP_SPIRAM);
    if (!block)
    {
        storage.close(file);
        return sendText(req, "500 Internal Server Error", "The device has no memory left");
    }

    size_t remaining = storage.size(path);
    bool sent = true;
    httpd_resp_set_type(req, type);
    while (sent && remaining > 0)
    {
        const size_t got = storage.readDirect(file, block, std::min(remaining, TRANSFER_BLOCK));
        sent = got > 0 && httpd_resp_send_chunk(req, (const char *)block, got) == ESP_OK;
        remaining -= got;
    }
    heap_caps_free(block);
    storage.close(file);

    if (!sent)
    {
        ESP_LOGE(WEB_TAG, "Download cut: %s", path);
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, nullptr, 0);
}

/**
 * @brief Adds a text to a JSON string
 *
 * @param json JSON to extend.
 * @param text Text to add, escaped.
 */
static void appendJsonText(std::string &json, const char *text)
{
    json += '"';
    for (; *text; text++)
    {
        if (*text == '"' || *text == '\\')
            json += '\\';
        if ((uint8_t)*text >= ' ')
            json += *text;
    }
    json += '"';
}

/**
 * @brief Creates the folders a file needs
 *
 * @param path Full path of the file.
 * @return True when every folder of the path exists.
 */
static bool createFolders(const std::string &path)
{
    size_t slash = strlen(CARD_ROOT);
    while ((slash = path.find('/', slash + 1)) != std::string::npos)
    {
        const std::string folder = path.substr(0, slash);
        if (!storage.exists(folder.c_str()) && !storage.mkdir(folder.c_str()))
        {
            ESP_LOGE(WEB_TAG, "Folder not created: %s", folder.c_str());
            return false;
        }
    }
    return true;
}

/**
 * @brief Goes through every file under a folder
 *
 * @details Only the folders on the way to the current file are open, so the memory does not grow with their number.
 *
 * @param path         Full path of the folder; when it fails, it ends as the path that failed.
 * @param onFile       Called with path on each file; it returns false to stop.
 * @param onFolderDone Called with path on each folder, after its content; it returns false to stop.
 * @return False when a folder cannot be opened or a call returns false.
 */
template <typename FileCall, typename FolderCall>
static bool walkFolder(std::string &path, FileCall onFile, FolderCall onFolderDone)
{
    std::vector<DIR *> open;
    DIR *dir = opendir(path.c_str());
    bool going = dir != nullptr;
    if (dir)
        open.push_back(dir);

    while (going && !open.empty())
    {
        struct dirent *entry = readdir(open.back());
        if (!entry)
        {
            closedir(open.back());
            open.pop_back();
            going = onFolderDone();
        }
        else if (isDotEntry(entry->d_name))
            continue;
        else
        {
            path += '/';
            path += entry->d_name;
            if (entry->d_type == DT_DIR)
            {
                dir = opendir(path.c_str());
                going = dir != nullptr;
                if (dir)
                    open.push_back(dir);
                continue;
            }
            going = onFile();
        }
        if (going)
            path.resize(path.rfind('/'));
    }
    for (DIR *pending : open)
        closedir(pending);
    return going;
}

/**
 * @brief RAII guard that pauses the GUI task while an operation that must
 *        not race with LVGL rendering runs (e.g. screenshot or file upload).
 */
struct ScreenRefreshGuard
{
    /**
     * @brief Holds off screen refresh while the guard lives.
     */
    ScreenRefreshGuard() { waitScreenRefresh = true; }

    /**
     * @brief Allows screen refresh again.
     */
    ~ScreenRefreshGuard() { waitScreenRefresh = false; }
};

/**
 * @brief Receives part of the body of a request
 *
 * @param req    HTTP request.
 * @param buffer Receives the data.
 * @param size   Bytes to receive.
 * @return False when the connection is lost or stays silent for too long.
 */
static bool receiveBlock(httpd_req_t *req, uint8_t *buffer, size_t size)
{
    size_t received = 0;
    int timeouts = 0;
    while (received < size)
    {
        const int got = httpd_req_recv(req, (char *)buffer + received, size - received);
        if (got == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < MAX_RECV_TIMEOUTS)
            continue;
        if (got <= 0)
            return false;
        timeouts = 0;
        received += got;
    }
    return true;
}

// ============ HTTP Handlers ============

/**
 * @brief Serves the page.
 *
 * @param req HTTP request.
 * @return ESP_OK, or the error of the connection.
 */
static esp_err_t pageHandler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, index_html, sizeof(index_html) - 1);
}

/**
 * @brief Serves the logo.
 *
 * @param req HTTP request.
 * @return ESP_OK, or ESP_FAIL on error.
 */
static esp_err_t logoHandler(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return sendFile(req, "/spiffs/gfx/LOGO_LARGE.png", "image/png");
}

/**
 * @brief Serves the JSZip script.
 *
 * @param req HTTP request.
 * @return ESP_OK, or ESP_FAIL on error.
 */
static esp_err_t jszipHandler(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return sendFile(req, "/spiffs/utils/jszip.min.js", "application/javascript");
}

/**
 * @brief Lists one page of a folder, with the space of the card, in JSON
 *
 * @param req HTTP request, with the parameters dir and page.
 * @return ESP_OK, or the error of the connection.
 */
static esp_err_t listHandler(httpd_req_t *req)
{
    const std::string folder = getCardPath(req, "dir");
    FolderList list;
    if (folder.empty() || (storage.getSdLoaded() && !readFolder(folder, list)))
        return sendText(req, "404 Not Found", "The folder does not exist");

    const SDCardInfo card = storage.getSDCardInfo();
    const int count = list.entries.size();
    const int pages = std::max(1, (count + FILES_PER_PAGE - 1) / FILES_PER_PAGE);
    const int page = std::clamp(atoi(getParam(req, "page").c_str()), 0, pages - 1);
    const int last = std::min(count, (page + 1) * FILES_PER_PAGE);

    std::string json;
    json.reserve(8192);
    json += "{\"firmware\":\"v" VERSION "\",\"card\":\"";
    json += card.cardType;
    json += "\",\"total\":" + std::to_string(card.totalBytes);
    json += ",\"free\":" + std::to_string(card.freeBytes);
    json += ",\"page\":" + std::to_string(page);
    json += ",\"pages\":" + std::to_string(pages);
    json += ",\"files\":[";
    for (int i = page * FILES_PER_PAGE; i < last; i++)
    {
        const FolderEntry &entry = list.entries[i];
        const char *name = list.nameOf(entry);
        json += i > page * FILES_PER_PAGE ? ",{\"name\":" : "{\"name\":";
        appendJsonText(json, name);
        if (entry.isFolder)
            json += ",\"dir\":true}";
        else
            json += ",\"size\":" + std::to_string(storage.size((folder + "/" + name).c_str())) + "}";
    }
    json += "]}";

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json.c_str(), json.size());
}

/**
 * @brief Lists every file under a folder, one "path|size" per line
 *
 * @param req HTTP request, with the parameter dir.
 * @return ESP_OK, or ESP_FAIL when the connection is lost.
 */
static esp_err_t treeHandler(httpd_req_t *req)
{
    std::string path = getCardPath(req, "dir");
    const size_t rootSize = path.size() + 1;
    if (path.empty() || !storage.exists(path.c_str()))
        return sendText(req, "404 Not Found", "The folder does not exist");

    std::string lines;
    lines.reserve(2 * LIST_FLUSH);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    const bool whole = walkFolder(path, [&]()
    {
        lines += path.substr(rootSize) + "|" + std::to_string(storage.size(path.c_str())) + "\n";
        if (lines.size() < LIST_FLUSH)
            return true;
        const bool sent = httpd_resp_send_chunk(req, lines.c_str(), lines.size()) == ESP_OK;
        lines.clear();
        return sent;
    }, []() { return true; });
    if (!whole)
        return ESP_FAIL;
    if (!lines.empty() && httpd_resp_send_chunk(req, lines.c_str(), lines.size()) != ESP_OK)
        return ESP_FAIL;
    return httpd_resp_send_chunk(req, nullptr, 0);
}

/**
 * @brief Downloads a file.
 *
 * @param req HTTP request, with the parameter path.
 * @return ESP_OK, or ESP_FAIL on error.
 */
static esp_err_t downloadHandler(httpd_req_t *req)
{
    // The page gives the browser the name of the file
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment");
    return sendFile(req, getCardPath(req, "path").c_str(), "application/octet-stream");
}

/**
 * @brief Uploads a file: the body of the request is its content
 *
 * @details It is written aside and takes its name when it is whole, so a cut upload leaves the previous file as it was.
 *          With an error the body is still read to its end, or the browser would not get the reply.
 *
 * @param req HTTP request, with the parameter path.
 * @return ESP_OK, or ESP_FAIL when the connection is lost.
 */
static esp_err_t uploadHandler(httpd_req_t *req)
{
    ScreenRefreshGuard refreshGuard;

    const std::string path = getCardPath(req, "path");
    const char *status = "500 Internal Server Error";
    const char *error = nullptr;
    FILE *file = nullptr;

    uint8_t *block = (uint8_t *)heap_caps_malloc(TRANSFER_BLOCK, MALLOC_CAP_SPIRAM);
    if (!block)
        return ESP_FAIL;

    if (path.size() <= strlen(CARD_ROOT) || path.find_first_of("\\:*?\"<>|") != std::string::npos)
    {
        status = "400 Bad Request";
        error = "the name is not valid";
    }
    else if (holdsActiveTrack(path))
    {
        status = "409 Conflict";
        error = BEING_RECORDED;
    }
    else if (!(file = storage.open(UPLOAD_TEMP, "w")))
        error = NOT_SAVED;

    size_t remaining = req->content_len;
    bool connected = true;
    while (connected && remaining > 0)
    {
        const size_t size = std::min(remaining, TRANSFER_BLOCK);
        connected = receiveBlock(req, block, size);
        if (connected && !error && storage.writeDirect(file, block, size) != size)
            error = NOT_SAVED;
        remaining -= size;
    }
    heap_caps_free(block);

    // Closing writes what is still pending, so it can fail too
    if (file && storage.close(file) != 0)
        error = NOT_SAVED;
    if (connected && !error)
    {
        const bool replaced = createFolders(path) && (!storage.exists(path.c_str()) || storage.remove(path.c_str()));
        if (!replaced || !storage.rename(UPLOAD_TEMP, path.c_str()))
            error = NOT_SAVED;
    }
    if (file && (!connected || error))
        storage.remove(UPLOAD_TEMP);

    if (!connected)
    {
        ESP_LOGE(WEB_TAG, "Upload interrupted: %s", path.c_str());
        return ESP_FAIL;
    }
    if (error)
    {
        ESP_LOGE(WEB_TAG, "Upload failed, %s: %s", error, path.c_str());
        return sendText(req, status, error);
    }
    return sendText(req, "200 OK", "ok");
}

/**
 * @brief Deletes a file or a folder
 *
 * @details For a folder, the reply is a line with the number of deleted files from time to time, and a last one with "ok" or what failed.
 *
 * @param req HTTP request, with the parameter path.
 * @return ESP_OK, or the error of the connection.
 */
static esp_err_t deleteHandler(httpd_req_t *req)
{
    std::string path = getCardPath(req, "path");
    struct stat info;
    if (path.size() <= strlen(CARD_ROOT) || stat(path.c_str(), &info) != 0)
        return sendText(req, "404 Not Found", "it does not exist");
    if (holdsActiveTrack(path))
        return sendText(req, "409 Conflict", BEING_RECORDED);
    if (!S_ISDIR(info.st_mode))
        return sendText(req, "200 OK", storage.remove(path.c_str()) ? "ok\n" : "the card did not allow it\n");

    int deleted = 0;
    bool listening = true;
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    const bool whole = walkFolder(path, [&]()
    {
        if (!storage.remove(path.c_str()))
            return false;
        if (++deleted % DELETE_REPORT_FILES == 0)
        {
            // With the page gone, each report would wait for the timeout of the connection
            if (listening)
                listening = httpd_resp_sendstr_chunk(req, (std::to_string(deleted) + "\n").c_str()) == ESP_OK;
            vTaskDelay(1);
        }
        return true;
    }, [&]() { return storage.rmdir(path.c_str()); });
    if (!whole)
        ESP_LOGE(WEB_TAG, "Not deleted: %s", path.c_str());
    const std::string ending = whole ? "ok\n" : path.substr(strlen(CARD_ROOT)) + "\n";
    httpd_resp_sendstr_chunk(req, ending.c_str());
    return httpd_resp_send_chunk(req, nullptr, 0);
}

/**
 * @brief Reboots the device.
 *
 * @param req HTTP request.
 * @return ESP_OK.
 */
static esp_err_t rebootHandler(httpd_req_t *req)
{
    sendText(req, "200 OK", "ok");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
    return ESP_OK;
}

/**
 * @brief Prepares a new connection
 *
 * @details The headers and the body go in separate packets, and by default the second waits until the browser confirms the first.
 *
 * @param server HTTP server.
 * @param socket Socket of the connection.
 * @return ESP_OK.
 */
static esp_err_t openConnection(httpd_handle_t server, int socket)
{
    const int noDelay = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
    return ESP_OK;
}

// PUT and DELETE also keep other web pages out: the browser asks for permission first, and nobody gives it
static const httpd_uri_t ROUTES[] =
{
    {.uri = "/", .method = HTTP_GET, .handler = pageHandler},
    {.uri = "/logo", .method = HTTP_GET, .handler = logoHandler},
    {.uri = "/jszip", .method = HTTP_GET, .handler = jszipHandler},
    {.uri = "/list", .method = HTTP_GET, .handler = listHandler},
    {.uri = "/tree", .method = HTTP_GET, .handler = treeHandler},
    {.uri = "/file", .method = HTTP_GET, .handler = downloadHandler},
    {.uri = "/file", .method = HTTP_PUT, .handler = uploadHandler},
    {.uri = "/file", .method = HTTP_DELETE, .handler = deleteHandler},
    {.uri = "/reboot", .method = HTTP_PUT, .handler = rebootHandler},
};

/**
 * @class FileServerHttpd
 * @brief Layer-0 file server implementation over the IDF HTTP server.
 */
class FileServerHttpd : public IFileServer
{
public:
    /**
     * @brief Starts the web server.
     */
    void start() override
    {
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.max_uri_handlers = std::size(ROUTES);
        config.stack_size = 8192;
        config.lru_purge_enable = true;
        config.open_fn = openConnection;

        if (httpd_start(&server, &config) != ESP_OK)
        {
            ESP_LOGE(WEB_TAG, "Failed to start web server");
            return;
        }
        for (const httpd_uri_t &route : ROUTES)
            httpd_register_uri_handler(server, &route);
        ESP_LOGI(WEB_TAG, "Web server started on port %d", config.server_port);
    }

    /**
     * @brief Stops the web server.
     */
    void stop() override
    {
        if (!server)
            return;
        httpd_stop(server);
        server = nullptr;
        ESP_LOGI(WEB_TAG, "Web server stopped");
    }

private:
    httpd_handle_t server = nullptr;
};

/**
 * @brief Provides the HTTP file server implementation as the Layer-1 .
 *
 * @return The file server.
 */
IFileServer &fileServer()
{
    static FileServerHttpd instance;
    return instance;
}
