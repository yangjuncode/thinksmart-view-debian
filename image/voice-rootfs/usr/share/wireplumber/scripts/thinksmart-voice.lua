-- SPDX-License-Identifier: GPL-3.0-or-later
local links = require("linking-utils")
local cutils = require("common-utils")
local INTERNAL = {
  ["thinksmart.hw.spk"] = true,
  ["thinksmart.hw.mic"] = true,
  ["thinksmart.aec.sink"] = true,
  ["thinksmart.aec.source"] = true,
  ["thinksmart.aec.capture"] = true,
  ["thinksmart.aec.reference"] = true,
  ["thinksmart.aec.playback"] = true,
}
local function internal(item)
  if not item then return false end
  local p = item.properties
  if not p then return false end
  local n = p["node.name"]
  if n and INTERNAL[n] then return true end
  local c = p["media.class"]
  return c == "Audio/Sink/Internal" or c == "Audio/Source/Internal"
end
SimpleEventHook {
  name = "linking/thinksmart-voice",
  after = "linking/find-defined-target",
  before = "linking/find-filter-target",
  interests = {
    EventInterest { Constraint { "event.type", "=", "select-target" } },
  },
  execute = function(event)
    local _, manager, stream, props, flags, resolved = links:unwrap_select_target_event(event)
    if props["media.type"] ~= "Audio" then return end
    local name = props["node.name"]
    local target = props["target.object"]
    local target_node = props["node.target"]
    if name == "thinksmart.aec.capture" and target == "thinksmart.hw.mic" then return end
    if name == "thinksmart.aec.reference" and target == "thinksmart.aec.sink" then return end
    if name == "thinksmart.aec.playback" and target == "thinksmart.hw.spk" then return end
    local explicit_external = false
    if target and type(target) == "string" and not INTERNAL[target] then
      explicit_external = true
    elseif target_node and type(target_node) == "string" and not INTERNAL[target_node] then
      explicit_external = true
    end
    if explicit_external and resolved and not internal(resolved) then
      if not resolved.properties or resolved.properties["node.name"] ~= "thinksmart.hw.mic" then
        return
      end
    end
    local endpoint = props["item.node.direction"] == "input" and "thinksmart.aec.source" or "thinksmart.aec.sink"
    for item in manager:iterate { type = "SiLinkable", Constraint { "node.name", "=", endpoint } } do
      if links.canLink(props, item) then
        event:set_data("target", item)
        return
      end
    end
    event:stop_processing()
  end
}:register()

-- Speaker cold start: the amplifier path needs about one second of continuous playback before the
-- onset of a stream is reproduced cleanly (docs/known-issues.md). thinksmart-speaker-prewarm keeps a
-- silent stream ready, runs it as soon as an application stream appears and publishes through the
-- default metadata whether the hardware PCM has been continuously RUNNING for one second. A cold
-- stream targeting thinksmart.aec.sink is held here until then; a warm one links immediately.
-- Every error and the timeout advance the transition: linking must never stall WirePlumber.
local prewarm_log = Log.open_topic("thinksmart-prewarm")
local PREWARM_NODE = "thinksmart.speaker.prewarm"
local PREWARM_TIMEOUT_US = 4000000

local function speaker_warm()
  local metadata = cutils.get_object_manager("metadata"):lookup {
    Constraint { "metadata.name", "=", "default" },
  }
  if not metadata then
    return false
  end
  local warm = metadata:find(0, "speaker-warm")
  local stamp = metadata:find(0, "speaker-warm-updated-usec")
  local updated = tonumber(stamp)
  local now = GLib.get_monotonic_time()
  return warm == "true" and updated ~= nil and now >= updated and now - updated < 700000
end

AsyncEventHook {
  name = "linking/thinksmart-speaker-prewarm",
  after = "linking/prepare-link",
  before = "linking/link-target",
  interests = {
    EventInterest { Constraint { "event.type", "=", "select-target" } },
  },
  steps = {
    start = {
      next = "none",
      execute = function(event, transition)
        local finished = false
        local function finish_once()
          if not finished then
            finished = true
            transition:advance()
          end
        end

        local ok, err = pcall(function()
          local _, om, stream, props, _, target = links:unwrap_select_target_event(event)
          if not target then
            finish_once()
            return
          end

          local target_props = target.properties or {}
          local stream_name = props["node.name"] or ""
          if props["media.type"] ~= "Audio" or
              props["item.node.direction"] ~= "output" or
              target_props["node.name"] ~= "thinksmart.aec.sink" or
              INTERNAL[stream_name] or stream_name == PREWARM_NODE then
            finish_once()
            return
          end

          -- a cancelled or finished stream leaves the linking object manager; without this
          -- check the transition would wait for the full timeout with nothing left to link
          -- (same lookup as linking/link-target.lua)
          local stream_id = stream.id
          local function stream_alive()
            return om:lookup {
              Constraint { "id", "=", stream_id, type = "gobject" },
            } ~= nil
          end

          local started = GLib.get_monotonic_time()
          if speaker_warm() then
            prewarm_log:debug(stream, "speaker already warm; linking immediately")
            finish_once()
            return
          end

          prewarm_log:debug(stream, "speaker cold; delaying link until hardware has run for one second")
          Core.timeout_add(50, function()
            if finished then
              return false
            end
            local callback_ok, callback_err = pcall(function()
              local now = GLib.get_monotonic_time()
              if not stream_alive() then
                prewarm_log:debug(stream, "stream gone before the speaker was warm; releasing the link")
                finish_once()
              elseif speaker_warm() then
                prewarm_log:debug(stream, "speaker warm; continuing link")
                finish_once()
              elseif now - started >= PREWARM_TIMEOUT_US then
                prewarm_log:warning(stream, "speaker prewarm timeout; continuing link as safe fallback")
                finish_once()
              end
            end)
            if not callback_ok then
              prewarm_log:warning(stream, "speaker prewarm check failed; continuing link as safe fallback: " .. tostring(callback_err))
              finish_once()
            end
            return not finished
          end)
        end)
        if not ok then
          prewarm_log:warning("speaker prewarm hook failed; continuing link as safe fallback: " .. tostring(err))
          finish_once()
        end
      end,
    },
  },
}:register()
