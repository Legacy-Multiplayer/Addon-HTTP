-- Add "http" to setup.json's scripts array, then use /http in game.
local pending = {}
local sessions = {}

addEventHandler("onScriptInit", function()
    print("[HTTP example] Use /http to fetch the Discord gateway address.")
end)

addEventHandler("onPlayerConnect", function(playerId)
    sessions[playerId] = {}
end)

addEventHandler("onPlayerDisconnect", function(playerId)
    if pending[playerId] then
        cancelHttpRequest(pending[playerId])
    end

    pending[playerId] = nil
    sessions[playerId] = nil
end)

addEventHandler("onPlayerCommandText", function(playerId, text)
    if not text:lower():match("^/http%s*$") then
        return 0
    end

    if pending[playerId] then
        sendMessage(playerId, 0xFFFFFFFF, "Your request is still running.")
        return 1
    end

    local session = sessions[playerId] or {}
    sessions[playerId] = session

    local requestId, problem = httpGet("https://discord.com/api/v10/gateway", function(ok, response, requestError)
        -- A disconnected player's ID may already belong to someone else.
        if sessions[playerId] ~= session or not doesPlayerExist(playerId) then
            return
        end

        pending[playerId] = nil

        if not ok then
            sendMessage(playerId, 0xFFFFFFFF, "Request failed: " .. requestError)
        elseif response.status == 200 and response.json and response.json.url then
            sendMessage(playerId, 0xFFFFFFFF, "Discord gateway: " .. response.json.url)
        else
            sendMessage(playerId, 0xFFFFFFFF, "The endpoint returned HTTP " .. response.status .. ".")
        end
    end)

    if requestId then
        pending[playerId] = requestId
        sendMessage(playerId, 0xFFFFFFFF, "Fetching the gateway address...")
    else
        sendMessage(playerId, 0xFFFFFFFF, "Request refused: " .. problem)
    end

    return 1
end)

addEventHandler("onScriptExit", function()
    for _, requestId in pairs(pending) do
        cancelHttpRequest(requestId)
    end

    pending = {}
    sessions = {}
end)
