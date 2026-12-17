-- SPDX-License-Identifier: GPL-3.0-or-later
local links = require("linking-utils")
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
