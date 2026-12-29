/**
 * @file wifiRadio.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief WiFi radio switch-off, the same for every board with WiFi
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_wifi.h>
#include "connectivity.hpp"
#include "gpsMath.hpp"

/**
 * @class WifiRadio
 * @brief Layer-0 base that turns the WiFi radio off when it is not wanted.
 *
 * @details The current of the radio deflects the compass, and a saved network that is not there is searched for ever.
 */
class WifiRadio : public IConnectivity
{
public:
    /**
     * @brief Stops the radio, if it was on.
     *
     * @details Only the radio: the driver, mDNS and the open servers stay, and resume() finds them as they were.
     */
    void pause() override
    {
        paused = WiFi.getMode() != WIFI_OFF && esp_wifi_stop() == ESP_OK;
    }

    /**
     * @brief Starts the radio that pause() stopped, and connects to the same network.
     */
    void resume() override
    {
        if (paused)
        {
            reconnect();
            resuming = true;
        }
        paused = false;
    }

    /**
     * @brief Turns the radio off after SEARCH_TIME without a network, and helps resume() to get it back.
     *
     * @details resume() tries only once, which is not enough with a weak signal: here it is tried again every RETRY_TIME.
     *          Call it from the task that runs the WiFi commands, so it never comes in the middle of one.
     */
    void update() override
    {
        uint32_t now = millisIDF();
        bool connected = isConnected();
        if (connected)
            resuming = false;

        if (paused || connected)
        {
            lastLink = now;
            lastTry = now;
        }
        else if (now - lastLink > SEARCH_TIME)
        {
            lastLink = now;
            resuming = false;
            if (WiFi.getMode() != WIFI_OFF)
            {
                MDNS.end();
                WiFi.mode(WIFI_OFF);
            }
        }
        else if (resuming && now - lastTry > RETRY_TIME)
        {
            lastTry = now;
            // Linked and still without an address: a new attempt would drop the link
            if (!WiFi.STA.connected())
                reconnect();
        }
    }

private:
    /**
     * @brief Connects to the same network, and starts the radio first if it is stopped.
     */
    void reconnect()
    {
        if (esp_wifi_connect() == ESP_ERR_WIFI_NOT_STARTED && esp_wifi_start() == ESP_OK)
            esp_wifi_connect();
    }

    static constexpr uint32_t SEARCH_TIME = 120000; /**< Milliseconds without a network before turning the radio off. */
    static constexpr uint32_t RETRY_TIME = 10000;   /**< Milliseconds without a network between two attempts to connect. */
    volatile bool paused = false;                   /**< The radio was on and pause() stopped it. */
    volatile bool resuming = false;                 /**< resume() started the radio and there is no network yet. */
    uint32_t lastLink = 0;                          /**< Last time with a network. */
    uint32_t lastTry = 0;                           /**< Last attempt to connect, or last time with a network. */
};
