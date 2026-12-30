/**
 * @file fileServer.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief Layer-1 file server interface
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

/**
 * @class IFileServer
 * @brief Layer-1 contract for the SD file server over HTTP.
 *
 * @details Serving files is a service that rides on top of an active radio link
 *          (see IConnectivity) but is not itself a radio transport, so it lives
 *          in its own contract. start() brings up the HTTP server and stop()
 *          tears it down.
 */
class IFileServer
{
public:
    virtual ~IFileServer() = default;
    virtual void start() = 0;
    virtual void stop() = 0;
};

IFileServer &fileServer();
