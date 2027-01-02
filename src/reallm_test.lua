-- Integration tests that run inside REAPER. Start them with run-reaper-tests.sh,
-- which gives every test its own REAPER process and an empty project.

local REAFIR = "ReaFir"
local REAFIR_LATENCY = 4096
local LATENCY_JSFX = "JS: reallm_test"
local LATENCY_SLIDER_MAX = 65536
local DELAY_SLIDER = 2
local NO_INPUT = -1
local COMMAND = reaper.NamedCommandLookup("_AK5K_REALLM")
local AUTOMATION_OVERRIDE_NONE = -1
local NEW_PROJECT_TAB = 40859
local CLOSE_PROJECT_TAB = 40860
local NEXT_PROJECT_TAB = 40861

local tests = {}

-- Helpers --------------------------------------------------------------------

local function sleep(seconds)
  local start = reaper.time_precise()
  while reaper.time_precise() - start < seconds do coroutine.yield() end
end

-- Long enough for several complete ReaLlm cycles in a small project.
local function settle() sleep(0.8) end

local function waitFor(description, condition, timeoutSeconds)
  local start = reaper.time_precise()
  while not condition() do
    if reaper.time_precise() - start > (timeoutSeconds or 3) then
      error("timed out waiting for: " .. description, 2)
    end
    coroutine.yield()
  end
end

local function equal(actual, expected, what)
  if actual ~= expected then
    error(string.format("%s: expected %q, got %q", what, tostring(expected), tostring(actual)), 2)
  end
end

local function isOn() return reaper.GetToggleCommandState(COMMAND) == 1 end
local function toggle() reaper.Main_OnCommand(COMMAND, 0) end
local function turnOn() assert(not isOn()); toggle(); assert(isOn(), "toggle state is off") end
local function turnOff() assert(isOn()); toggle(); assert(not isOn(), "toggle state is on") end

local function addTrack(name)
  local index = reaper.CountTracks(0)
  reaper.InsertTrackAtIndex(index, false)
  local track = reaper.GetTrack(0, index)
  reaper.GetSetMediaTrackInfo_String(track, "P_NAME", name or "", true)
  return track
end

-- Adds a track whose only output is the given track, or none.
local function addTrackInto(destination, name)
  local track = addTrack(name)
  reaper.SetMediaTrackInfo_Value(track, "B_MAINSEND", 0)
  if destination then reaper.CreateTrackSend(track, destination) end
  return track
end

-- Monitored, but without a hardware input, so a live microphone never reaches the output.
local function monitor(track)
  reaper.SetMediaTrackInfo_Value(track, "I_RECINPUT", NO_INPUT)
  reaper.SetMediaTrackInfo_Value(track, "I_RECMON", 1)
  reaper.SetMediaTrackInfo_Value(track, "I_RECARM", 1)
end

local function unmonitor(track) reaper.SetMediaTrackInfo_Value(track, "I_RECARM", 0) end

local function addMonitoredTrack(name)
  local track = addTrack(name)
  monitor(track)
  return track
end

local function addFx(track, name)
  local fx = reaper.TrackFX_AddByName(track, name, false, -1)
  assert(fx >= 0, "cannot add " .. name)
  return fx
end

local function addReaFirs(track, count)
  for _ = 1, count do addFx(track, REAFIR) end
end

local function latencyOf(track, fx)
  local _, latency = reaper.TrackFX_GetNamedConfigParm(track, fx, "pdc")
  return tonumber(latency)
end

local function addLatencyFx(track, samples)
  local fx = addFx(track, LATENCY_JSFX)
  reaper.TrackFX_SetParam(track, fx, 0, samples)
  waitFor("test plugin latency", function() return latencyOf(track, fx) == samples end)
  return fx
end

local function enabled(track, fx) return reaper.TrackFX_GetEnabled(track, fx) end
local function setEnabled(track, fx, on) reaper.TrackFX_SetEnabled(track, fx, on) end

local function fxStates(track)
  local states = {}
  for fx = 0, reaper.TrackFX_GetCount(track) - 1 do
    states[#states + 1] = enabled(track, fx) and "1" or "0"
  end
  return table.concat(states)
end

local function renamedName(track, fx)
  local _, name = reaper.TrackFX_GetNamedConfigParm(track, fx, "renamed_name")
  return name
end

local function rename(track, fx, name)
  reaper.TrackFX_SetNamedConfigParm(track, fx, "renamed_name", name)
end

local function chainPdcMode(track)
  local _, mode = reaper.TrackFX_GetNamedConfigParm(track, 0, "chain_pdc_mode")
  return mode
end

local function blockSize()
  local _, size = reaper.GetAudioDeviceInfo("BSIZE")
  return math.tointeger(size)
end

local function setLimit(samples) reaper.Llm_SetPdcLimit(samples / blockSize()) end

-- One ReaFir fits, a second one does not.
local function limitToOneReaFir() setLimit(REAFIR_LATENCY) end

local function waitStates(track, expected)
  local ok = pcall(waitFor, "", function() return fxStates(track) == expected end)
  if not ok then error("fx states: expected " .. expected .. ", got " .. fxStates(track), 2) end
end

-- Saves as the project's own file, so REAPER does not ask about unsaved changes later.
local function saveProject(name)
  local SET_AS_PROJECT_FILE = 8
  local file = os.getenv("REAPER_TEST_RESULT"):match("^(.*)[\\/]") .. "/" .. name .. ".rpp"
  reaper.Main_SaveProjectEx(0, file, SET_AS_PROJECT_FILE)
  assert(reaper.IsProjectDirty(0) == 0, "project is dirty after saving")
  return file
end

-- Core behaviour -------------------------------------------------------------

function tests.disables_fx_over_limit_and_restores_on_toggle_off()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "100")
  equal(renamedName(track, 1):sub(1, 4), "llm ", "prefix of disabled fx")
  settle()
  equal(fxStates(track), "100", "stable states")
  turnOff()
  equal(fxStates(track), "111", "states after toggle off")
  for fx = 0, 2 do equal(renamedName(track, fx), "", "name after toggle off") end
end

function tests.default_limit_is_one_block()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addLatencyFx(track, 1)
  turnOn()
  waitStates(track, "10")
end

function tests.huge_limits_mean_no_limit()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "100")
  for _, factor in ipairs { math.huge, 1e300, -math.huge } do
    reaper.Llm_SetPdcLimit(factor)
    waitStates(track, "111")
    settle()
    equal(fxStates(track), "111", "states with factor " .. factor)
    limitToOneReaFir()
    waitStates(track, "100")
  end
end

function tests.a_limit_that_is_not_a_number_is_ignored()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "100")
  reaper.Llm_SetPdcLimit(0 / 0)
  settle()
  equal(fxStates(track), "100", "states")
end

function tests.parameter_values_that_are_not_finite_are_ignored()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  for _, value in ipairs { 0 / 0, math.huge, -math.huge } do
    reaper.Llm_SetParameterChange(REAFIR, 4, value, 0.25)
    reaper.Llm_SetParameterChange(REAFIR, 4, 0.75, value)
  end
  turnOn()
  waitStates(track, "10")
end

function tests.negative_limits_count_as_positive()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  setLimit(-2 * REAFIR_LATENCY)
  turnOn()
  waitStates(track, "110")
end

function tests.automation_write_modes_count_as_monitored()
  local READ, TOUCH, WRITE, LATCH = 1, 2, 3, 4
  local track = addTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  for _, mode in ipairs { TOUCH, WRITE, LATCH } do
    reaper.SetTrackAutomationMode(track, mode)
    waitStates(track, "10")
    reaper.SetTrackAutomationMode(track, READ)
    waitStates(track, "11")
  end
end

function tests.leaves_unmonitored_tracks_alone()
  local track = addTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  settle()
  equal(fxStates(track), "11", "states")
end

function tests.restores_fx_when_monitoring_ends()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  unmonitor(track)
  waitStates(track, "11")
  equal(renamedName(track, 1), "", "name after restore")
end

function tests.track_named_Llm_counts_as_monitored()
  local track = addTrack("my Llm input")
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
end

function tests.keeps_user_disabled_fx_disabled()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  setEnabled(track, 0, false)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "010")
  turnOff()
  equal(fxStates(track), "011", "states after toggle off")
end

function tests.restores_custom_fx_name()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  rename(track, 1, "My EQ")
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  equal(renamedName(track, 1), "llm My EQ", "name while disabled")
  turnOff()
  equal(renamedName(track, 1), "My EQ", "name after toggle off")
end

function tests.leaves_user_fx_with_llm_inside_its_name_alone()
  local track = addTrack()
  addReaFirs(track, 1)
  rename(track, 0, "Vellm comp")
  setEnabled(track, 0, false)
  turnOn()
  settle()
  equal(renamedName(track, 0), "Vellm comp", "name")
  equal(fxStates(track), "0", "states")
end

function tests.cleans_up_orphaned_prefix()
  local track = addTrack()
  addReaFirs(track, 1)
  rename(track, 0, "llm My EQ")
  setEnabled(track, 0, false)
  turnOn()
  waitStates(track, "1")
  equal(renamedName(track, 0), "My EQ", "name")
end

-- Signal paths ---------------------------------------------------------------

function tests.accumulates_latency_along_a_send_and_the_master()
  local source = addMonitoredTrack("source")
  local bus = addTrack("bus")
  reaper.SetMediaTrackInfo_Value(source, "B_MAINSEND", 0)
  reaper.CreateTrackSend(source, bus)
  addReaFirs(source, 1)
  addReaFirs(bus, 1)
  local master = reaper.GetMasterTrack(0)
  addReaFirs(master, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(bus, "0")
  waitStates(master, "0")
  equal(fxStates(source), "1", "source")
  turnOff()
  equal(fxStates(bus) .. fxStates(master), "11", "after toggle off")
end

function tests.ignores_muted_sends()
  local source = addMonitoredTrack("source")
  local bus = addTrack("bus")
  local send = reaper.CreateTrackSend(source, bus)
  reaper.SetTrackSendInfo_Value(source, 0, send, "B_MUTE", 1)
  addReaFirs(source, 1)
  addReaFirs(bus, 1)
  limitToOneReaFir()
  turnOn()
  settle()
  equal(fxStates(bus), "1", "bus")
end

function tests.ignores_muted_hardware_outputs()
  local HARDWARE_OUTPUT = 1
  local source = addTrackInto(nil, "source")
  monitor(source)
  local output = reaper.CreateTrackSend(source, nil)
  addReaFirs(source, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(source, "10")
  equal(reaper.Llm_GetPaths(false, nil, nil), "1", "paths")
  reaper.SetTrackSendInfo_Value(source, HARDWARE_OUTPUT, output, "B_MUTE", 1)
  waitStates(source, "11")
  equal(reaper.Llm_GetPaths(false, nil, nil), "", "paths while muted")
  reaper.CreateTrackSend(source, nil)
  waitStates(source, "10")
end

function tests.fx_disabled_on_one_path_adds_no_latency_to_another()
  local slow = addMonitoredTrack("slow")
  local fast = addMonitoredTrack("fast")
  local bus = addTrack("bus")
  for _, track in ipairs { slow, fast } do
    reaper.SetMediaTrackInfo_Value(track, "B_MAINSEND", 0)
    reaper.CreateTrackSend(track, bus)
  end
  local half = blockSize() // 2
  addLatencyFx(slow, half)
  addLatencyFx(bus, 2 * half)
  addLatencyFx(bus, half)
  turnOn()
  waitStates(bus, "01")
  settle()
  equal(fxStates(bus), "01", "stable states")
end

function tests.disables_a_container_as_one_fx()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  local container = addFx(track, "Container")
  reaper.TrackFX_CopyToTrack(track, 1, track, 0x2000000 + 4 + container + 1, true)
  equal(reaper.TrackFX_GetCount(track), 2, "fx outside the container")
  waitFor("container latency", function() return latencyOf(track, 1) == REAFIR_LATENCY end)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
end

function tests.offline_fx_adds_no_latency()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  reaper.TrackFX_SetOffline(track, 0, true)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "110")
  turnOff()
  equal(fxStates(track), "111", "states after toggle off")
  equal(reaper.TrackFX_GetOffline(track, 0), true, "offline")
end

-- A folder in a folder with a monitored child, one ReaFir on each.
local function addNestedFolders()
  local outer, inner, child = addTrack("outer"), addTrack("inner"), addMonitoredTrack("child")
  reaper.SetMediaTrackInfo_Value(outer, "I_FOLDERDEPTH", 1)
  reaper.SetMediaTrackInfo_Value(inner, "I_FOLDERDEPTH", 1)
  reaper.SetMediaTrackInfo_Value(child, "I_FOLDERDEPTH", -2)
  assert(reaper.GetParentTrack(child) == inner and reaper.GetParentTrack(inner) == outer)
  for _, track in ipairs { outer, inner, child } do addReaFirs(track, 1) end
  return outer, inner, child
end

function tests.follows_nested_folders()
  local outer, inner, child = addNestedFolders()
  setLimit(2 * REAFIR_LATENCY)
  turnOn()
  waitStates(outer, "0")
  equal(fxStates(child) .. fxStates(inner), "11", "child and inner folder")
  turnOff()
  equal(fxStates(outer), "1", "outer folder after toggle off")
end

function tests.folder_without_parent_send_is_not_followed()
  local outer, inner, child = addNestedFolders()
  reaper.SetMediaTrackInfo_Value(child, "B_MAINSEND", 0)
  reaper.CreateTrackSend(child, outer)
  limitToOneReaFir()
  turnOn()
  waitStates(outer, "0")
  equal(fxStates(inner), "1", "inner folder")
end

function tests.follows_a_long_chain_of_buses()
  local buses = {}
  for i = 6, 1, -1 do buses[i] = i == 6 and addTrack() or addTrackInto(buses[i + 1]) end
  for _, bus in ipairs(buses) do addReaFirs(bus, 1) end
  monitor(buses[1])
  setLimit(3 * REAFIR_LATENCY)
  turnOn()
  waitStates(buses[6], "0")
  local states = ""
  for _, bus in ipairs(buses) do states = states .. fxStates(bus) end
  equal(states, "111000", "states along the chain")
  turnOff()
  equal(fxStates(buses[4]) .. fxStates(buses[5]) .. fxStates(buses[6]), "111", "after toggle off")
end

function tests.slowest_of_parallel_routes_decides()
  local source = addMonitoredTrack("source")
  reaper.SetMediaTrackInfo_Value(source, "B_MAINSEND", 0)
  local mix = addTrack("mix")
  local direct, slow = addTrackInto(mix, "direct"), addTrackInto(mix, "slow")
  reaper.CreateTrackSend(source, direct)
  reaper.CreateTrackSend(source, slow)
  addReaFirs(slow, 1)
  addReaFirs(mix, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(mix, "0")
  equal(fxStates(slow), "1", "slow route")
end

function tests.track_order_does_not_change_what_is_disabled()
  local bus = addTrack("bus")
  local fast, slow = addTrackInto(bus, "fast"), addTrackInto(bus, "slow")
  monitor(fast)
  monitor(slow)
  local half = blockSize() // 2
  addLatencyFx(slow, half)
  addLatencyFx(bus, 2 * half)
  addLatencyFx(bus, half)
  turnOn()
  waitStates(bus, "01")
  settle()
  equal(fxStates(bus), "01", "stable states")
end

function tests.follows_a_loop_of_three_tracks()
  local a, b, c = addMonitoredTrack("a"), addTrack("b"), addTrack("c")
  reaper.CreateTrackSend(a, b)
  reaper.CreateTrackSend(b, c)
  reaper.CreateTrackSend(c, a)
  for _, track in ipairs { a, b, c } do addReaFirs(track, 1) end
  setLimit(2 * REAFIR_LATENCY)
  turnOn()
  waitStates(c, "0")
  settle()
  equal(fxStates(a) .. fxStates(b) .. fxStates(c), "110", "stable states")
  turnOff()
  equal(fxStates(c), "1", "after toggle off")
end

function tests.feedback_bus_belongs_to_the_monitored_chain()
  local source = addMonitoredTrack("source")
  local feedback = addTrackInto(source, "feedback")
  reaper.CreateTrackSend(source, feedback)
  addReaFirs(source, 1)
  addReaFirs(feedback, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(feedback, "0")
  equal(fxStates(source), "1", "source")
end

function tests.second_input_into_a_loop_is_followed()
  local source = addMonitoredTrack("source")
  local feedback = addTrackInto(source, "feedback")
  reaper.CreateTrackSend(source, feedback)
  local second = addTrackInto(feedback, "second")
  monitor(second)
  addReaFirs(second, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(second, "10")
end

function tests.hardware_output_in_the_middle_of_a_chain()
  local deadEnd = addTrackInto(nil, "dead end")
  local bus = addTrackInto(deadEnd, "bus")
  local source = addTrackInto(bus, "source")
  monitor(source)
  for _, track in ipairs { source, bus, deadEnd } do addReaFirs(track, 1) end
  limitToOneReaFir()
  turnOn()
  settle()
  equal(fxStates(bus), "1", "bus without a hardware output")
  reaper.CreateTrackSend(bus, nil)
  waitStates(bus, "0")
  settle()
  equal(fxStates(deadEnd), "1", "track that is never heard")
end

function tests.sidechain_sends_are_followed()
  local source = addMonitoredTrack("source")
  local target = addTrack("target")
  reaper.SetMediaTrackInfo_Value(target, "I_NCHAN", 4)
  local send = reaper.CreateTrackSend(source, target)
  reaper.SetTrackSendInfo_Value(source, 0, send, "I_DSTCHAN", 2)
  addReaFirs(source, 1)
  addReaFirs(target, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(target, "0")
end

function tests.follows_routing_changes_while_on()
  local source, bus = addMonitoredTrack("source"), addTrack("bus")
  addReaFirs(source, 1)
  addReaFirs(bus, 1)
  limitToOneReaFir()
  turnOn()
  settle()
  equal(fxStates(bus), "1", "bus before the send")
  local send = reaper.CreateTrackSend(source, bus)
  waitStates(bus, "0")
  reaper.RemoveTrackSend(source, 0, send)
  waitStates(bus, "1")
end

function tests.heavily_nested_routing_stays_fast()
  local tracks = { addMonitoredTrack() }
  for i = 2, 24 do
    tracks[i] = addTrack()
    for j = 1, i - 1 do reaper.CreateTrackSend(tracks[j], tracks[i]) end
  end
  addReaFirs(tracks[1], 1)
  addReaFirs(tracks[24], 1)
  limitToOneReaFir()
  local start = reaper.time_precise()
  reaper.Llm_Do()
  local cycleSeconds = reaper.time_precise() - start
  equal(fxStates(tracks[24]), "0", "last track")
  start = reaper.time_precise()
  local paths = reaper.Llm_GetPaths(false, nil, nil)
  local pathsSeconds = reaper.time_precise() - start
  assert(#paths > 100, "paths: " .. paths)
  assert(cycleSeconds < 0.1, "one cycle took " .. cycleSeconds .. " s")
  assert(pathsSeconds < 0.1, "Llm_GetPaths took " .. pathsSeconds .. " s")
end

function tests.handles_feedback_routing()
  local a = addMonitoredTrack("a")
  local b = addTrack("b")
  reaper.CreateTrackSend(a, b)
  reaper.CreateTrackSend(b, a)
  addReaFirs(a, 1)
  addReaFirs(b, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(b, "0")
end

function tests.survives_tracks_without_fx()
  addMonitoredTrack()
  turnOn()
  settle()
  turnOff()
end

-- Chain PDC mode -------------------------------------------------------------

function tests.restores_chain_pdc_mode_on_toggle_off()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  equal(chainPdcMode(track), "1", "initial mode")
  limitToOneReaFir()
  turnOn()
  waitFor("pdc ignored", function() return chainPdcMode(track) == "2" end)
  turnOff()
  equal(chainPdcMode(track), "1", "mode after toggle off")
end

function tests.restores_users_chain_pdc_mode()
  local track = addMonitoredTrack()
  addReaFirs(track, 1)
  reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", "0")
  equal(chainPdcMode(track), "0", "initial mode")
  turnOn()
  waitFor("pdc ignored", function() return chainPdcMode(track) == "2" end)
  unmonitor(track)
  waitFor("users mode back", function() return chainPdcMode(track) ~= "2" end)
  equal(chainPdcMode(track), "0", "mode after monitoring ends")
end

function tests.sets_chain_pdc_mode_when_fx_is_added_later()
  local track = addMonitoredTrack()
  turnOn()
  settle()
  addReaFirs(track, 1)
  waitFor("pdc ignored", function() return chainPdcMode(track) == "2" end)
end

function tests.keep_pdc_leaves_chain_pdc_mode_alone()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addLatencyFx(track, 1)
  reaper.Llm_SetKeepPdc(true)
  turnOn()
  waitStates(track, "10")
  equal(chainPdcMode(track), "1", "mode")
end

function tests.keep_pdc_while_running_restores_chain_pdc_mode()
  local track = addMonitoredTrack()
  addReaFirs(track, 1)
  turnOn()
  waitFor("pdc ignored", function() return chainPdcMode(track) == "2" end)
  reaper.Llm_SetKeepPdc(true)
  waitFor("pdc mode back", function() return chainPdcMode(track) == "1" end)
end

function tests.keep_pdc_rounds_chain_latency_up_to_blocks()
  local track = addMonitoredTrack()
  local bus = addTrack("bus")
  reaper.SetMediaTrackInfo_Value(track, "B_MAINSEND", 0)
  reaper.CreateTrackSend(track, bus)
  addLatencyFx(track, 1)
  addLatencyFx(track, 1)
  addLatencyFx(bus, 1)
  reaper.Llm_SetKeepPdc(true)
  turnOn()
  waitStates(bus, "0")
  equal(fxStates(track), "11", "both share one block")
end

function tests.users_ignore_pdc_mode_is_kept()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", "2")
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  unmonitor(track)
  waitStates(track, "11")
  equal(chainPdcMode(track), "2", "mode after monitoring ends")
  turnOff()
  equal(chainPdcMode(track), "2", "mode after toggle off")
end

function tests.duplicated_track_gets_its_chain_pdc_mode_back()
  local DUPLICATE_TRACKS = 40062
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  reaper.SetOnlyTrackSelected(track)
  reaper.Main_OnCommand(DUPLICATE_TRACKS, 0)
  settle()
  local copy = reaper.GetTrack(0, 1)
  equal(fxStates(copy), "10", "states of the copy")
  turnOff()
  equal(chainPdcMode(track) .. chainPdcMode(copy), "11", "modes after toggle off")
  equal(fxStates(track) .. fxStates(copy), "1111", "states after toggle off")
end

-- ReaLlm 0.8.0 left tracks in this mode and saved only its fx state.
function tests.chain_pdc_mode_left_by_an_old_version_is_reset()
  local track = addTrack()
  addReaFirs(track, 1)
  reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", "2")
  reaper.SetProjExtState(0, "ak5k", "reallm", "")
  reaper.SetProjExtState(0, "ak5k", "reallm_sz", "0")
  turnOn()
  settle()
  monitor(track)
  settle()
  unmonitor(track)
  waitFor("default mode", function() return chainPdcMode(track) == "1" end)
end

-- Safe plugins ---------------------------------------------------------------

function tests.user_reenabled_fx_is_safe_until_disabled_again()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  equal(fxStates(track), "11", "states once safe")
  equal(reaper.Llm_GetSafed(), "1:2", "safe list")
  setEnabled(track, 1, false)
  settle()
  equal(reaper.Llm_GetSafed(), "", "safe list after disabling again")
  unmonitor(track)
  waitStates(track, "11")
end

function tests.fx_without_latency_while_bypassed_can_be_made_safe()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addLatencyFx(track, 1)
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  equal(fxStates(track), "11", "states once safe")
end

function tests.leaves_safe_fx_the_user_disabled_while_off_alone()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  turnOff()
  setEnabled(track, 1, false)
  turnOn()
  settle()
  turnOff()
  equal(fxStates(track), "10", "states")
end

-- Reopens a project that was saved while ReaLlm was on and had a safe second fx.
local function reopenWithSafeFx(name)
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  local file = saveProject(name)
  turnOff()
  reaper.Main_openProject("noprompt:" .. file)
  settle()
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states as saved")
end

function tests.leaves_safe_fx_the_user_disabled_after_reopening_alone()
  reopenWithSafeFx("safe_reopened")
  local track = reaper.GetTrack(0, 0)
  setEnabled(track, 1, false)
  turnOn()
  settle()
  turnOff()
  equal(fxStates(track), "10", "states")
  equal(renamedName(track, 1), "", "name")
end

function tests.leaves_safe_fx_the_user_disabled_in_another_tab_alone()
  reopenWithSafeFx("safe_in_a_tab")
  local track = reaper.GetTrack(0, 0)
  setEnabled(track, 1, false)
  reaper.Main_OnCommand(NEW_PROJECT_TAB, 0)
  turnOn()
  settle()
  reaper.Main_OnCommand(NEXT_PROJECT_TAB, 0)
  equal(reaper.GetTrack(0, 0), track, "track of the first tab")
  settle()
  turnOff()
  equal(fxStates(track), "10", "states")
end

function tests.safe_fx_of_a_reopened_project_can_be_handed_back()
  reopenWithSafeFx("safe_handed_back")
  local track = reaper.GetTrack(0, 0)
  turnOn()
  settle()
  equal(fxStates(track), "11", "states")
  setEnabled(track, 1, false)
  settle()
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
end

function tests.remembers_safe_fx_after_toggle_off_and_on()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  turnOff()
  equal(renamedName(track, 1), "", "name after toggle off")
  turnOn()
  settle()
  equal(fxStates(track), "11", "states after toggle off and on")
end

function tests.clear_safe_returns_fx_to_reallm()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  reaper.Llm_SetClearSafe(true)
  waitStates(track, "10")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
end

function tests.safe_name_protects_fx()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  rename(track, 1, "Keep me")
  limitToOneReaFir()
  reaper.Llm_SetSafed("Keep me", true)
  turnOn()
  settle()
  equal(fxStates(track), "11", "states")
  equal(reaper.Llm_GetSafed(), "1:2|Keep me", "safe list")
  reaper.Llm_SetSafed("Keep me", false)
  waitStates(track, "10")
end

function tests.safe_name_reenables_fx_disabled_earlier()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  rename(track, 1, "Keep me")
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  reaper.Llm_SetSafed("Keep me", true)
  waitStates(track, "11")
end

-- A script can read the name while ReaLlm has the fx disabled.
function tests.safe_name_with_the_prefix_protects_fx()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  rename(track, 1, "Keep me")
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  local _, name = reaper.TrackFX_GetFXName(track, 1)
  equal(name, "llm Keep me", "name while disabled")
  reaper.Llm_SetSafed(name, true)
  waitStates(track, "11")
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1 do
    equal(fxStates(track), "11", "stable states")
    coroutine.yield()
  end
  reaper.Llm_SetSafed(name, false)
  waitStates(track, "10")
end

function tests.names_do_not_match_the_prefix()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  rename(track, 1, "Comp")
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  reaper.Llm_SetSafed("ll", true)
  reaper.Llm_SetParameterChange("llm", 4, 0.75, 0.25)
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1 do
    equal(fxStates(track), "10", "states")
    coroutine.yield()
  end
end

-- Chains with plugins that the user bypassed ---------------------------------

function tests.mixed_chain_keeps_every_user_choice()
  local track = addMonitoredTrack()
  addReaFirs(track, 6)
  setEnabled(track, 1, false)
  setEnabled(track, 4, false)
  setLimit(2 * REAFIR_LATENCY)
  turnOn()
  waitStates(track, "101000")
  settle()
  equal(fxStates(track), "101000", "stable states")
  unmonitor(track)
  waitStates(track, "101101")
  monitor(track)
  waitStates(track, "101000")
  turnOff()
  equal(fxStates(track), "101101", "states after toggle off")
  for fx = 0, 5 do equal(renamedName(track, fx), "", "name of fx " .. fx + 1) end
end

function tests.mixed_chain_across_buses_keeps_every_user_choice()
  local source, bus = addMonitoredTrack("source"), addTrack("bus")
  local master = reaper.GetMasterTrack(0)
  reaper.SetMediaTrackInfo_Value(source, "B_MAINSEND", 0)
  reaper.CreateTrackSend(source, bus)
  for _, track in ipairs { source, bus, master } do addReaFirs(track, 3) end
  setEnabled(source, 0, false)
  setEnabled(source, 1, false)
  setEnabled(bus, 1, false)
  setEnabled(master, 2, false)
  setLimit(2 * REAFIR_LATENCY)
  turnOn()
  waitStates(master, "000")
  equal(fxStates(source) .. " " .. fxStates(bus), "001 100", "source and bus")
  turnOff()
  equal(fxStates(source) .. " " .. fxStates(bus) .. " " .. fxStates(master), "001 101 110",
    "states after toggle off")
end

function tests.bypassing_one_fx_makes_room_for_the_next()
  local track = addMonitoredTrack()
  addReaFirs(track, 3)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "100")
  setEnabled(track, 0, false)
  waitStates(track, "010")
  setEnabled(track, 0, true)
  waitStates(track, "100")
  setEnabled(track, 0, false)
  waitStates(track, "010")
  turnOff()
  equal(fxStates(track), "011", "states after toggle off")
end

function tests.fx_bypassed_on_an_unmonitored_track_stays_bypassed()
  local track = addTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  settle()
  setEnabled(track, 1, false)
  settle()
  monitor(track)
  settle()
  unmonitor(track)
  settle()
  equal(fxStates(track), "10", "states")
  turnOff()
  equal(fxStates(track), "10", "states after toggle off")
end

function tests.safe_fx_bypassed_again_stays_bypassed_when_it_fits()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  setEnabled(track, 0, false)
  settle()
  setEnabled(track, 1, false)
  settle()
  equal(fxStates(track), "00", "states")
  turnOff()
  equal(fxStates(track), "00", "states after toggle off")
  equal(renamedName(track, 1), "", "name after toggle off")
end

function tests.safe_fx_bypassed_while_unmonitored_stays_bypassed()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  unmonitor(track)
  settle()
  setEnabled(track, 1, false)
  settle()
  monitor(track)
  settle()
  unmonitor(track)
  settle()
  equal(fxStates(track), "10", "states")
end

function tests.bypassed_fx_chain_adds_no_latency()
  local source, bus = addMonitoredTrack("source"), addTrack("bus")
  reaper.SetMediaTrackInfo_Value(source, "B_MAINSEND", 0)
  reaper.CreateTrackSend(source, bus)
  addReaFirs(source, 1)
  addReaFirs(bus, 1)
  reaper.SetMediaTrackInfo_Value(source, "I_FXEN", 0)
  limitToOneReaFir()
  turnOn()
  settle()
  equal(fxStates(bus), "1", "bus while the source chain is bypassed")
  reaper.SetMediaTrackInfo_Value(source, "I_FXEN", 1)
  waitStates(bus, "0")
end

function tests.mixed_chain_with_offline_and_zero_latency_fx()
  local track = addMonitoredTrack()
  addLatencyFx(track, 0)
  addReaFirs(track, 2)
  addLatencyFx(track, 0)
  addReaFirs(track, 1)
  setEnabled(track, 1, false)
  reaper.TrackFX_SetOffline(track, 1, true)
  setEnabled(track, 3, false)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10100")
  turnOff()
  equal(fxStates(track), "10101", "states after toggle off")
  equal(reaper.TrackFX_GetOffline(track, 1), true, "offline")
end

-- The user clicks random bypass buttons. Nothing else may decide about a plugin that the user
-- bypassed, and every other plugin must be on again in the end.
function tests.random_user_bypasses_are_respected()
  math.randomseed(tonumber(os.getenv("REALLM_TEST_SEED")) or 1)
  local tracks = { addTrack("bus") }
  for i = 2, 4 do tracks[i] = addTrackInto(tracks[1], "source") end
  local userBypassed = {}
  for i, track in ipairs(tracks) do
    addReaFirs(track, 4)
    userBypassed[i] = {}
    for fx = 0, 3 do
      userBypassed[i][fx] = math.random() < 0.3
      setEnabled(track, fx, not userBypassed[i][fx])
    end
    if i > 1 then monitor(track) end
  end
  setLimit(2 * REAFIR_LATENCY)
  turnOn()
  settle()
  local log = {}
  for step = 1, 40 do
    local i, fx = math.random(#tracks), math.random(0, 3)
    local wasOn = enabled(tracks[i], fx)
    local wasSafe = (";" .. reaper.Llm_GetSafed() .. ";"):find(";" .. i .. ":" .. fx + 1 .. ";", 1, true)
    setEnabled(tracks[i], fx, not wasOn)
    log[#log + 1] = i .. ":" .. fx + 1 .. (wasOn and " off" or " on")
    sleep(0.35)
    local now = enabled(tracks[i], fx)
    local last = table.concat(log, ", ")
    if wasOn then
      assert(not now, "step " .. step .. ": a bypassed plugin came back on; " .. last)
      -- ReaLlm takes over a safe plugin again if it exceeds the limit.
      local controlled = renamedName(tracks[i], fx):sub(1, 4) == "llm "
      assert(not controlled or wasSafe, "step " .. step .. ": took over a user bypass; " .. last)
      userBypassed[i][fx] = not controlled
    else
      userBypassed[i][fx] = false
    end
  end
  turnOff()
  for i, track in ipairs(tracks) do
    for fx = 0, 3 do
      equal(enabled(track, fx), not userBypassed[i][fx],
        "fx " .. i .. ":" .. fx + 1 .. " after " .. table.concat(log, ", "))
      equal(renamedName(track, fx), "", "name")
    end
  end
end

-- Undo -----------------------------------------------------------------------

local function userEdit(description, edit)
  reaper.Undo_BeginBlock()
  edit()
  reaper.Undo_EndBlock(description, -1)
end

-- An edit that ReaLlm has no reason to react to.
local function editVolume(track, value)
  userEdit("volume", function() reaper.SetMediaTrackInfo_Value(track, "D_VOL", value) end)
  settle()
end

-- One armed track where ReaLlm disabled the second fx, with "arm" as the user's last edit.
local function armWithUndo(addSecondFx)
  userEdit("add track", function()
    local track = addTrack()
    addReaFirs(track, 1)
    if addSecondFx then addSecondFx(track) else addReaFirs(track, 1) end
  end)
  limitToOneReaFir()
  turnOn()
  settle()
  userEdit("arm", function() monitor(reaper.GetTrack(0, 0)) end)
  waitStates(reaper.GetTrack(0, 0), "10")
  settle()
end

function tests.undo_and_redo_work_across_reallms_own_step()
  armWithUndo()
  local function check(what, armed, states, redo)
    settle()
    local track = reaper.GetTrack(0, 0)
    equal(reaper.GetMediaTrackInfo_Value(track, "I_RECARM"), armed, "armed after " .. what)
    equal(fxStates(track), states, "states after " .. what)
    equal(reaper.Undo_CanRedo2(0), redo, "next redo after " .. what)
    equal(reaper.Llm_GetSafed(), "", "safe list after " .. what)
  end
  reaper.Undo_DoUndo2(0)
  check("first undo", 1, "11", "ReaLlm")
  reaper.Undo_DoUndo2(0)
  check("second undo", 0, "11", "arm")
  reaper.Undo_DoRedo2(0)
  check("first redo", 1, "11", "ReaLlm")
  reaper.Undo_DoRedo2(0)
  check("second redo", 1, "10", nil)
  turnOff()
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states after toggle off")
  equal(chainPdcMode(reaper.GetTrack(0, 0)), "1", "mode after toggle off")
end

function tests.undoing_a_disarm_keeps_the_original_chain_pdc_mode()
  armWithUndo()
  userEdit("disarm", function() unmonitor(reaper.GetTrack(0, 0)) end)
  waitStates(reaper.GetTrack(0, 0), "11")
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  local track = reaper.GetTrack(0, 0)
  equal(reaper.GetMediaTrackInfo_Value(track, "I_RECARM"), 1, "armed after undo")
  equal(fxStates(track), "10", "states after undo")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
  equal(chainPdcMode(track), "1", "mode after toggle off")
end

function tests.undo_waits_for_fx_without_latency_while_bypassed()
  armWithUndo(function(track) addLatencyFx(track, 4096) end)
  reaper.Undo_DoUndo2(0)
  settle()
  settle()
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states after undo")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
end

function tests.settings_take_effect_after_an_undo()
  armWithUndo()
  reaper.Undo_DoUndo2(0)
  settle()
  settle()
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states after undo")
  setLimit(1)
  waitStates(reaper.GetTrack(0, 0), "00")
end

function tests.continues_at_the_next_edit_after_an_undo()
  armWithUndo()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states after undo")
  userEdit("volume", function()
    reaper.SetMediaTrackInfo_Value(reaper.GetTrack(0, 0), "D_VOL", 0.5)
  end)
  waitStates(reaper.GetTrack(0, 0), "10")
end

function tests.toggling_on_works_after_an_undo()
  armWithUndo()
  turnOff()
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
  turnOn()
  waitStates(reaper.GetTrack(0, 0), "10")
end

-- Undo while ReaLlm is off ---------------------------------------------------

-- Everything that the user decides about the fx of one track.
local function userState(track)
  local names = {}
  for fx = 0, reaper.TrackFX_GetCount(track) - 1 do names[#names + 1] = renamedName(track, fx) end
  return fxStates(track) .. " " .. chainPdcMode(track) .. " " .. table.concat(names, ",")
end

-- Walks back to the given undo step and forward again. The check runs at every point.
local function walkHistory(oldestStep, check)
  local steps = {}
  while reaper.Undo_CanUndo2(0) ~= oldestStep do
    steps[#steps + 1] = reaper.Undo_CanUndo2(0)
    assert(#steps < 50, "undo is trapped: " .. table.concat(steps, ", "))
    reaper.Undo_DoUndo2(0)
    sleep(0.3)
    equal(reaper.Undo_CanRedo2(0), steps[#steps], "next redo")
    check("undo of " .. steps[#steps])
  end
  for i = #steps, 1, -1 do
    equal(reaper.Undo_CanRedo2(0), steps[i], "next redo")
    reaper.Undo_DoRedo2(0)
    sleep(0.3)
    check("redo of " .. steps[i])
  end
  equal(reaper.Undo_CanRedo2(0), nil, "redo after the last step")
end

-- Walks the whole history and compares each point with what the user's step there left behind. A step
-- of ReaLlm belongs to the user's step before it, so check from the oldest step on.
local function assertHistoryStates(expected, actual)
  local states = {}
  walkHistory("start 1", function(what)
    states[#states + 1] = { what = what, step = reaper.Undo_CanUndo2(0), state = actual() }
  end)
  assert(#states > 20, "history is too short")
  local function check(first, last, direction)
    local step
    for i = first, last, direction do
      if expected[states[i].step] then step = states[i].step end
      if step then equal(states[i].state, expected[step], "at " .. step .. ", " .. states[i].what) end
    end
  end
  check(#states // 2 + 1, #states, 1)
  check(#states // 2, 1, -1)
end

function tests.undo_of_toggle_off_keeps_fx_enabled()
  armWithUndo()
  turnOff()
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(userState(reaper.GetTrack(0, 0)), "11 1 ,", "after undo")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
end

function tests.toggle_off_after_an_undo_keeps_the_redo_steps()
  armWithUndo()
  reaper.Undo_DoUndo2(0)
  settle()
  local track = reaper.GetTrack(0, 0)
  equal(userState(track), "11 2 ,", "after undo")
  turnOff()
  settle()
  equal(userState(track), "11 1 ,", "after toggle off")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
  reaper.Undo_DoRedo2(0)
  settle()
  equal(userState(track), "11 1 ,", "after redo")
end

function tests.history_recorded_while_on_can_be_walked_while_off()
  userEdit("start", function()
    local track = addTrack()
    addReaFirs(track, 4)
    rename(track, 2, "Mine")
    setEnabled(track, 3, false)
  end)
  local track = reaper.GetTrack(0, 0)
  limitToOneReaFir()
  editVolume(track, 0.9)
  turnOn()
  userEdit("arm", function() monitor(track) end)
  waitStates(track, "1000")
  settle()
  editVolume(track, 0.8)
  editVolume(track, 0.7)
  userEdit("disarm", function() unmonitor(track) end)
  waitStates(track, "1110")
  settle()
  editVolume(track, 0.6)
  userEdit("arm again", function() monitor(track) end)
  waitStates(track, "1000")
  settle()
  turnOff()
  settle()
  editVolume(track, 0.5)
  equal(userState(track), "1110 1 ,,Mine,", "before the walk")
  for _ = 1, 2 do
    walkHistory("start", function(what)
      equal(userState(reaper.GetTrack(0, 0)), "1110 1 ,,Mine,", "after " .. what)
    end)
  end
  equal(reaper.GetMediaTrackInfo_Value(track, "D_VOL"), 0.5, "volume after the walk")
end

function tests.undo_while_off_keeps_the_users_bypasses()
  armWithUndo()
  local track = reaper.GetTrack(0, 0)
  setEnabled(track, 1, true)
  settle()
  editVolume(track, 0.9)
  unmonitor(track)
  settle()
  setEnabled(track, 1, false)
  settle()
  editVolume(track, 0.8)
  equal(fxStates(track), "10", "states while on")
  turnOff()
  settle()
  equal(userState(track), "10 1 ,", "after toggle off")
  -- The walk passes the user's bypass once on the way back and once forward.
  local seen = {}
  local log = {}
  walkHistory("arm", function(what)
    local state = userState(reaper.GetTrack(0, 0))
    if state ~= seen[#seen] then seen[#seen + 1] = state end
    log[#log + 1] = what .. ": " .. state
  end)
  equal(table.concat(seen, " | "), "10 1 , | 11 1 , | 10 1 ,", table.concat(log, "; "))
end

-- The user edits at random while ReaLlm goes on and off, then walks the whole history while it is
-- off. Every point must look as the user left it.
function tests.random_history_shows_only_the_users_choices_while_off()
  math.randomseed(tonumber(os.getenv("REALLM_TEST_SEED")) or 2)
  local bus = addTrack("bus")
  local tracks = { bus, addTrackInto(bus, "a"), addTrackInto(bus, "b") }
  local intended = {}
  for i, track in ipairs(tracks) do
    addReaFirs(track, 3)
    rename(track, 1, "Mine")
    intended[i] = { fx = { "1", "1", "1" }, mode = "1" }
  end
  local function describe()
    local texts = {}
    for i, track in ipairs(intended) do
      texts[i] = table.concat(track.fx) .. " " .. track.mode .. " ,Mine,"
    end
    return table.concat(texts, " | ")
  end
  local function actual()
    local texts = {}
    for i = 1, #tracks do texts[i] = userState(reaper.GetTrack(0, i - 1)) end
    return table.concat(texts, " | ")
  end
  local expected = {}
  local function edit(name, change)
    name = name .. " " .. #expected + 1
    userEdit(name, change)
    expected[#expected + 1] = name
    expected[name] = describe()
    sleep(0.35)
  end
  limitToOneReaFir()
  edit("start", function() end)
  for _ = 1, 22 do
    local i, fx = math.random(#tracks), math.random(3)
    local track, choice = tracks[i], math.random(6)
    local armed = reaper.GetMediaTrackInfo_Value(track, "I_RECARM") == 1
    if choice == 1 then
      toggle()
      sleep(0.35)
    elseif choice == 2 and i > 1 then
      edit(armed and "disarm" or "arm", function()
        if armed then unmonitor(track) else monitor(track) end
      end)
    elseif choice == 3 and chainPdcMode(track) == intended[i].mode then
      intended[i].mode = tostring((intended[i].mode + math.random(2)) % 3)
      edit("mode", function()
        reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", intended[i].mode)
      end)
    elseif choice == 4 then
      edit("volume", function() reaper.SetMediaTrackInfo_Value(track, "D_VOL", math.random()) end)
    elseif enabled(track, fx - 1) == (intended[i].fx[fx] == "1") then
      local on = intended[i].fx[fx] == "0"
      intended[i].fx[fx] = on and "1" or "0"
      edit("bypass", function() setEnabled(track, fx - 1, on) end)
    end
  end
  if isOn() then turnOff() end
  sleep(0.35)
  equal(actual(), describe(), "before the walk")
  assertHistoryStates(expected, actual)
end

function tests.undo_while_off_keeps_the_users_pdc_mode()
  userEdit("add track", function()
    local track = addTrack()
    addReaFirs(track, 2)
    reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", "0")
  end)
  limitToOneReaFir()
  turnOn()
  userEdit("arm", function() monitor(reaper.GetTrack(0, 0)) end)
  waitStates(reaper.GetTrack(0, 0), "10")
  settle()
  turnOff()
  settle()
  walkHistory("add track", function(what)
    equal(userState(reaper.GetTrack(0, 0)), "11 0 ,", "after " .. what)
  end)
end

function tests.undo_while_off_restores_the_master_track_and_containers()
  local master = reaper.GetMasterTrack(0)
  userEdit("add tracks", function()
    addTrack()
    addReaFirs(master, 2)
    local container = addFx(master, "Container")
    reaper.TrackFX_CopyToTrack(master, 1, master, 0x2000000 + 4 + container + 1, true)
    addReaFirs(master, 1)
  end)
  setLimit(1)
  turnOn()
  userEdit("arm", function() monitor(reaper.GetTrack(0, 0)) end)
  waitStates(master, "000")
  settle()
  turnOff()
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(userState(master), "111 1 ,,", "after undo")
  local inside = 0x2000000 + (reaper.TrackFX_GetCount(master) + 1) + 2
  equal(enabled(master, inside), true, "fx in the container")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
end

function tests.undo_while_off_keeps_the_rest_of_the_track()
  local bus = addTrack("<bus> BYPASS 1")
  local source = addTrackInto(bus, "source")
  for _, track in ipairs { bus, source } do addReaFirs(track, 2) end
  local item = reaper.AddMediaItemToTrack(bus)
  reaper.SetMediaItemInfo_Value(item, "D_LENGTH", 1)
  local take = reaper.AddTakeToMediaItem(item)
  reaper.TakeFX_AddByName(take, REAFIR, -1)
  reaper.TakeFX_SetEnabled(take, 0, false)
  local envelope = reaper.GetFXEnvelope(bus, 1, 3, true)
  reaper.InsertEnvelopePoint(envelope, 0.5, 0.25, 0, 0, false, false)
  reaper.TrackFX_Show(bus, 0, 3)
  limitToOneReaFir()
  userEdit("setup", function() end)
  turnOn()
  userEdit("arm", function() monitor(source) end)
  waitStates(source, "10")
  waitStates(bus, "00")
  settle()
  turnOff()
  settle()
  local function trackState()
    local _, state = reaper.GetTrackStateChunk(bus, "", false)
    -- When REAPER loads a state, it adds this default line and rounds values of plugins.
    -- The PDC mode that ReaLlm replaced stays, as the history has it.
    state = state:gsub("<EXT\nreallm_pdc_mode 1\n>\n", "")
    return state:gsub("LANEREC[^\n]*\n", ""):gsub("\n[%w+/=]+%f[\n]", "")
  end
  local before = trackState()
  assert(before:find("AUXRECV") and before:find("<ITEM") and before:find("<PARMENV"), before)
  reaper.Undo_DoUndo2(0)
  settle()
  equal(trackState(), before, "state of the bus")
  equal(fxStates(bus) .. fxStates(source), "1111", "states")
  equal(reaper.TrackFX_GetOpen(bus, 0), true, "open fx window")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
end

function tests.undo_while_off_restores_a_project_tab_once_it_is_current()
  armWithUndo()
  local project = reaper.EnumProjects(-1)
  local track = reaper.GetTrack(0, 0)
  reaper.Main_OnCommand(NEW_PROJECT_TAB, 0)
  settle()
  turnOff()
  reaper.Undo_DoUndo2(project)
  settle()
  reaper.Main_OnCommand(NEXT_PROJECT_TAB, 0)
  equal(reaper.EnumProjects(-1), project, "current project")
  settle()
  equal(userState(track), "11 1 ,", "after undo")
  equal(reaper.Undo_CanRedo2(project), "ReaLlm", "next redo")
end

function tests.toggling_on_in_another_tab_works_after_an_undo_while_off()
  armWithUndo()
  local track = reaper.GetTrack(0, 0)
  turnOff()
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(track), "11", "states after undo")
  reaper.Main_OnCommand(NEW_PROJECT_TAB, 0)
  turnOn()
  settle()
  reaper.Main_OnCommand(NEXT_PROJECT_TAB, 0)
  equal(reaper.GetTrack(0, 0), track, "track of the first tab")
  waitStates(track, "10")
end

function tests.undo_while_off_leaves_a_reopened_project_as_saved()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  local file = saveProject("reopened_as_saved")
  turnOff()
  settle()
  reaper.Main_openProject("noprompt:" .. file)
  settle()
  track = reaper.GetTrack(0, 0)
  editVolume(track, 0.5)
  equal(fxStates(track), "10", "states after an edit")
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(track), "10", "states after undo")
end

function tests.a_script_can_run_cycles_after_toggle_off()
  armWithUndo()
  turnOff()
  settle()
  local track = reaper.GetTrack(0, 0)
  reaper.Llm_Do()
  equal(fxStates(track), "10", "states after one cycle")
  settle()
  editVolume(track, 0.5)
  equal(fxStates(track), "10", "states after an edit")
end

-- Undo and PDC modes while ReaLlm is on --------------------------------------

local function editPdcMode(track, mode)
  userEdit("mode " .. mode, function()
    reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", mode)
  end)
  settle()
end

function tests.undo_of_arming_restores_the_chain_pdc_mode()
  userEdit("add track", function() addReaFirs(addTrack(), 1) end)
  local track = reaper.GetTrack(0, 0)
  editPdcMode(track, "0")
  limitToOneReaFir()
  turnOn()
  userEdit("arm", function() monitor(track) end)
  settle()
  equal(chainPdcMode(track), "2", "mode while armed")
  reaper.Undo_DoUndo2(0)
  settle()
  equal(chainPdcMode(track), "0", "mode after undo")
  reaper.Undo_DoRedo2(0)
  settle()
  equal(chainPdcMode(track), "2", "mode after redo")
  turnOff()
  equal(chainPdcMode(track), "0", "mode after toggle off")
end

function tests.toggle_off_right_after_an_undo_restores_the_chain_pdc_mode()
  armWithUndo()
  reaper.Undo_DoUndo2(0)
  settle()
  reaper.Undo_DoUndo2(0)
  turnOff()
  equal(userState(reaper.GetTrack(0, 0)), "11 1 ,", "after toggle off")
end

function tests.undo_keeps_the_users_ignore_pdc_mode()
  userEdit("add track", function() addReaFirs(addTrack(), 1) end)
  local track = reaper.GetTrack(0, 0)
  limitToOneReaFir()
  turnOn()
  settle()
  editPdcMode(track, "2")
  editPdcMode(track, "0")
  userEdit("arm", function() monitor(track) end)
  settle()
  local modes = {}
  walkHistory("add track", function() modes[#modes + 1] = chainPdcMode(track) end)
  equal(table.concat(modes, " "), "0 2 1 2 0 2", "modes of the walk")
end

-- Like the random history while ReaLlm is off, but ReaLlm stays on. Every point must have the
-- user's PDC modes, except on monitored tracks.
function tests.random_history_keeps_the_users_pdc_modes_while_on()
  math.randomseed(tonumber(os.getenv("REALLM_TEST_SEED")) or 1)
  local bus = addTrack("bus")
  local tracks = { bus, addTrackInto(bus, "a"), addTrackInto(bus, "b") }
  local intended, armed = { "1", "1", "1" }, { false, false, false }
  for _, track in ipairs(tracks) do addReaFirs(track, 2) end
  local function isMonitored(i) return armed[i] or (i == 1 and (armed[2] or armed[3])) end
  local function describe()
    local modes = {}
    for i = 1, #tracks do modes[i] = isMonitored(i) and "2" or intended[i] end
    return table.concat(modes, " ")
  end
  local function actual()
    local modes = {}
    for i = 1, #tracks do modes[i] = chainPdcMode(reaper.GetTrack(0, i - 1)) end
    return table.concat(modes, " ")
  end
  local expected = {}
  local function edit(name, change)
    name = name .. " " .. #expected + 1
    userEdit(name, change)
    expected[#expected + 1] = name
    expected[name] = describe()
    sleep(0.35)
  end
  limitToOneReaFir()
  edit("start", function() reaper.SetMediaTrackInfo_Value(bus, "D_VOL", 0.5) end)
  turnOn()
  for _ = 1, 12 do
    local i, choice = math.random(#tracks), math.random(4)
    local track = tracks[i]
    if choice <= 2 and i > 1 then
      armed[i] = not armed[i]
      edit(armed[i] and "arm" or "disarm", function()
        if armed[i] then monitor(track) else unmonitor(track) end
      end)
    elseif choice == 3 and not isMonitored(i) then
      intended[i] = tostring((intended[i] + math.random(2)) % 3)
      edit("mode", function()
        reaper.TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", intended[i])
      end)
    else
      edit("volume", function() reaper.SetMediaTrackInfo_Value(track, "D_VOL", math.random()) end)
    end
  end
  equal(actual(), describe(), "before the walk")
  assertHistoryStates(expected, actual)
  turnOff()
  equal(actual(), table.concat(intended, " "), "after toggle off")
end

-- Parameter changes ----------------------------------------------------------

function tests.parameter_change_replaces_bypass()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  turnOn()
  waitFor("val1", function() return reaper.TrackFX_GetParamNormalized(track, fx, 1) == 0.75 end)
  settle()
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.75, "stable value")
  equal(fxStates(track), "11", "states")
  equal(reaper.Llm_GetSafed(), "", "safe list")
  turnOff()
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after toggle off")
end

function tests.parameter_change_that_removes_latency_is_stable()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 4096)
  reaper.Llm_SetParameterChange("reallm_test", 0, 0, 4096 / LATENCY_SLIDER_MAX)
  turnOn()
  waitFor("latency removed", function() return latencyOf(track, fx) == 0 end)
  local changes = 0
  local previous = 0
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1.5 do
    local latency = latencyOf(track, fx)
    if latency ~= previous then changes = changes + 1 end
    previous = latency
    coroutine.yield()
  end
  equal(changes, 0, "latency changes while monitoring")
  turnOff()
  waitFor("latency back", function() return latencyOf(track, fx) == 4096 end)
end

function tests.applies_every_parameter_change_of_one_fx()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addFx(track, REAFIR)
  reaper.Llm_SetParameterChange(REAFIR, 3, 0.5, 0.125)
  reaper.Llm_SetParameterChange(REAFIR, 4, 0.75, 0.25)
  turnOn()
  settle()
  local function near(param, expected)
    return math.abs(reaper.TrackFX_GetParamNormalized(track, fx, param) - expected) < 0.01
  end
  assert(near(3, 0.5), "first parameter")
  assert(near(4, 0.75), "second parameter")
end

local function assertParameterChangeCleared(clear)
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addReaFirs(track, 1)
  reaper.Llm_SetParameterChange(REAFIR, 4, 0.75, 0.25)
  clear()
  turnOn()
  waitStates(track, "10")
end

function tests.equal_values_clear_one_parameter_change()
  assertParameterChangeCleared(function() reaper.Llm_SetParameterChange(REAFIR, 4, 0, 0) end)
end

function tests.index_minus_666_clears_all_parameter_changes()
  assertParameterChangeCleared(function() reaper.Llm_SetParameterChange("", -666, 0, 0) end)
end

function tests.parameter_change_that_lowers_latency_is_stable()
  local track = addMonitoredTrack()
  local low, high = 1024, 4096
  local fx = addLatencyFx(track, high)
  setLimit(2048)
  reaper.Llm_SetParameterChange("reallm_test", 0, low / LATENCY_SLIDER_MAX, high / LATENCY_SLIDER_MAX)
  turnOn()
  waitFor("lower latency", function() return latencyOf(track, fx) == low end)
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1.5 do
    equal(latencyOf(track, fx), low, "latency while monitoring")
    coroutine.yield()
  end
  turnOff()
  waitFor("latency back", function() return latencyOf(track, fx) == high end)
end

-- Adds an fx whose latency a parameter change lowers. The fx reports it after a moment.
local function addChangedFx(track, low, high)
  local fx = addLatencyFx(track, high)
  rename(track, fx, "Changed")
  reaper.TrackFX_SetParam(track, fx, DELAY_SLIDER, 0.2)
  reaper.Llm_SetParameterChange("Changed", 0, low / LATENCY_SLIDER_MAX, high / LATENCY_SLIDER_MAX)
  return fx
end

function tests.latency_left_after_a_parameter_change_counts()
  local track = addMonitoredTrack()
  addChangedFx(track, 1024, 4096)
  addLatencyFx(track, 2048)
  addLatencyFx(track, 1024)
  setLimit(2048)
  turnOn()
  waitStates(track, "101")
  settle()
  local before = reaper.GetProjectStateChangeCount(0)
  settle()
  equal(fxStates(track), "101", "stable states")
  equal(reaper.GetProjectStateChangeCount(0), before, "project state change count")
  turnOff()
  equal(fxStates(track), "111", "states after toggle off")
end

function tests.latency_left_after_a_parameter_change_counts_on_later_tracks()
  local bus = addTrack("bus")
  local source = addTrackInto(bus, "source")
  monitor(source)
  addChangedFx(source, 1024, 4096)
  addLatencyFx(bus, 2048)
  setLimit(2048)
  turnOn()
  waitStates(bus, "0")
  equal(fxStates(source), "1", "source")
end

function tests.later_fx_stay_on_while_a_parameter_change_settles()
  local bus = addTrack("bus")
  local source = addTrackInto(bus, "source")
  monitor(source)
  local changed = addChangedFx(source, 0, 4096)
  addLatencyFx(source, 1024)
  addLatencyFx(bus, 1024)
  setLimit(2048)
  turnOn()
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 2 do
    equal(fxStates(source) .. fxStates(bus), "111", "states while the latency settles")
    coroutine.yield()
  end
  equal(latencyOf(source, changed), 0, "latency")
end

function tests.undo_works_across_two_reallm_steps()
  userEdit("add track", function()
    local track = addTrack()
    addChangedFx(track, 1024, 2 * REAFIR_LATENCY)
    addReaFirs(track, 1)
  end)
  limitToOneReaFir()
  turnOn()
  settle()
  userEdit("arm", function() monitor(reaper.GetTrack(0, 0)) end)
  waitStates(reaper.GetTrack(0, 0), "10")
  settle()
  equal(reaper.Undo_CanUndo2(0), "ReaLlm", "last step")
  editVolume(reaper.GetTrack(0, 0), 0.5)
  reaper.Undo_DoUndo2(0)
  settle()
  reaper.Undo_DoUndo2(0)
  settle()
  settle()
  equal(reaper.Undo_CanUndo2(0), "ReaLlm", "step before")
  reaper.Undo_DoUndo2(0)
  settle()
  settle()
  equal(reaper.Undo_CanUndo2(0), "arm", "next undo")
  reaper.Undo_DoUndo2(0)
  settle()
  equal(reaper.GetMediaTrackInfo_Value(reaper.GetTrack(0, 0), "I_RECARM"), 0, "armed after undo")
  for _, step in ipairs { "arm", "ReaLlm", "ReaLlm", "volume" } do
    equal(reaper.Undo_CanRedo2(0), step, "next redo")
    reaper.Undo_DoRedo2(0)
    settle()
    settle()
  end
  equal(reaper.Undo_CanRedo2(0), nil, "next redo")
  equal(fxStates(reaper.GetTrack(0, 0)), "10", "states after redo")
end

function tests.safe_fx_can_be_handed_back_while_a_parameter_change_settles()
  local track = addMonitoredTrack()
  addChangedFx(track, 1024, 2 * REAFIR_LATENCY)
  addReaFirs(track, 1)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, 1, true)
  settle()
  equal(reaper.Llm_GetSafed(), "1:2", "safe list")
  reaper.Llm_SetParameterChange("Changed", 0, 1000 / LATENCY_SLIDER_MAX,
    2 * REAFIR_LATENCY / LATENCY_SLIDER_MAX)
  waitFor("new latency", function() return latencyOf(track, 0) == 1000 end)
  setEnabled(track, 1, false)
  settle()
  settle()
  equal(fxStates(track), "10", "states")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
end

local function assertActiveChangeIsReverted(clear)
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  turnOn()
  waitFor("val1", function() return reaper.TrackFX_GetParamNormalized(track, fx, 1) == 0.75 end)
  settle()
  clear()
  waitStates(track, "10")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after clearing")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after toggle off")
end

function tests.clearing_all_parameter_changes_reverts_active_ones()
  assertActiveChangeIsReverted(function() reaper.Llm_SetParameterChange("", -666, 0, 0) end)
end

function tests.clearing_one_parameter_change_reverts_it_when_active()
  assertActiveChangeIsReverted(function() reaper.Llm_SetParameterChange("reallm_test", 1, 0, 0) end)
end

function tests.replacing_an_active_parameter_change_applies_the_new_values()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  local function value() return reaper.TrackFX_GetParamNormalized(track, fx, 1) end
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  turnOn()
  waitFor("val1", function() return value() == 0.75 end)
  settle()
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.5, 0)
  waitFor("new val1", function() return value() == 0.5 end)
  turnOff()
  equal(value(), 0, "value after toggle off")
end

function tests.clearing_an_unused_parameter_change_changes_nothing()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  turnOn()
  waitFor("val1", function() return reaper.TrackFX_GetParamNormalized(track, fx, 1) == 0.75 end)
  settle()
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1 do
    reaper.Llm_SetParameterChange("reallm_test", 99, 0, 0)
    equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.75, "value")
    coroutine.yield()
  end
end

-- The script that sets the parameter changes starts after ReaLlm, and sets them one by one.
function tests.active_parameter_changes_survive_reopening_the_project()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addFx(track, REAFIR)
  reaper.TrackFX_SetParamNormalized(track, fx, 3, 0.125)
  reaper.TrackFX_SetParamNormalized(track, fx, 4, 0.25)
  local function near(param, expected)
    local value = reaper.TrackFX_GetParamNormalized(reaper.GetTrack(0, 0), fx, param)
    return math.abs(value - expected) < 0.01
  end
  local function setBoth()
    reaper.Llm_SetParameterChange(REAFIR, 3, 0.5, 0.125)
    reaper.Llm_SetParameterChange(REAFIR, 4, 0.75, 0.25)
  end
  setBoth()
  turnOn()
  waitFor("val1", function() return near(3, 0.5) and near(4, 0.75) end)
  settle()
  local file = saveProject("active_change")
  turnOff()
  reaper.Llm_SetParameterChange("", -666, 0, 0)
  reaper.Main_openProject("noprompt:" .. file)
  assert(near(3, 0.5) and near(4, 0.75), "values as saved")
  turnOn()
  settle()
  assert(near(3, 0.125) and near(4, 0.25), "original values without the script")
  setBoth()
  settle()
  unmonitor(reaper.GetTrack(0, 0))
  settle()
  assert(near(3, 0.125) and near(4, 0.25), "original values after monitoring ends")
  equal(fxStates(reaper.GetTrack(0, 0)), "11", "states after monitoring ends")
end

function tests.setting_the_same_parameter_change_again_changes_nothing()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  local function set() reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25) end
  set()
  turnOn()
  waitFor("val1", function() return reaper.TrackFX_GetParamNormalized(track, fx, 1) == 0.75 end)
  settle()
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1 do
    set()
    equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.75, "value")
    coroutine.yield()
  end
end

-- An fx that ReaLlm bypassed before the script set a parameter change for it.
local function replaceBypass(originalValue)
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  reaper.TrackFX_SetParamNormalized(track, fx, 1, originalValue or 0.25)
  turnOn()
  waitStates(track, "10")
  settle()
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  waitStates(track, "11")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.75, "value")
  settle()
  return track, fx
end

function tests.parameter_change_replaces_an_earlier_bypass()
  local track, fx = replaceBypass()
  local before = reaper.GetProjectStateChangeCount(0)
  settle()
  equal(reaper.GetProjectStateChangeCount(0), before, "project state change count")
  equal(fxStates(track), "11", "stable states")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.75, "stable value")
  equal(renamedName(track, fx):sub(1, 4), "llm ", "prefix")
  equal(reaper.Llm_GetSafed(), "", "safe list")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after toggle off")
  equal(renamedName(track, fx), "", "name after toggle off")
end

function tests.undoing_a_replaced_bypass_keeps_the_fx_restorable()
  local track, fx = replaceBypass()
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(track), "10", "states after undo")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after toggle off")
end

function tests.undoing_a_replaced_bypass_works_with_any_original_value()
  local track, fx = replaceBypass(0.6)
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(track), "10", "states after undo")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.6, "value after toggle off")
end

function tests.user_bypass_of_a_changed_fx_is_kept()
  local track, fx = replaceBypass()
  setEnabled(track, fx, false)
  settle()
  equal(fxStates(track), "10", "states")
  turnOff()
  equal(fxStates(track), "10", "states after toggle off")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0.25, "value after toggle off")
end

function tests.undo_while_off_keeps_the_users_bypass_of_a_changed_fx()
  local track, fx = replaceBypass()
  userEdit("bypass", function() setEnabled(track, fx, false) end)
  settle()
  editVolume(track, 0.5)
  turnOff()
  settle()
  equal(fxStates(track), "10", "states after toggle off")
  while reaper.Undo_CanUndo2(0) ~= "bypass" do
    reaper.Undo_DoUndo2(0)
    settle()
    equal(fxStates(track), "10", "states before " .. reaper.Undo_CanRedo2(0))
  end
  reaper.Undo_DoUndo2(0)
  settle()
  equal(fxStates(track), "11", "states before the bypass")
  equal(reaper.Undo_CanRedo2(0), "bypass", "next redo")
end

function tests.parameter_change_leaves_a_safe_fx_alone()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addLatencyFx(track, 100)
  turnOn()
  waitStates(track, "10")
  settle()
  setEnabled(track, fx, true)
  settle()
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  settle()
  equal(fxStates(track), "11", "states")
  equal(reaper.TrackFX_GetParamNormalized(track, fx, 1), 0, "value")
  equal(reaper.Llm_GetSafed(), "1:2", "safe list")
end

function tests.parameter_change_leaves_an_undone_fx_alone()
  armWithUndo(function(track) addLatencyFx(track, 4096) end)
  reaper.Undo_DoUndo2(0)
  settle()
  settle()
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  settle()
  local track = reaper.GetTrack(0, 0)
  equal(fxStates(track), "11", "states")
  equal(reaper.TrackFX_GetParamNormalized(track, 1, 1), 0, "value")
  equal(reaper.Undo_CanRedo2(0), "ReaLlm", "next redo")
end

function tests.setting_one_of_several_active_changes_again_changes_nothing()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  local fx = addFx(track, REAFIR)
  local function value() return reaper.TrackFX_GetParamNormalized(track, fx, 3) end
  local function setFirst() reaper.Llm_SetParameterChange(REAFIR, 3, 0.5, 0.125) end
  setFirst()
  reaper.Llm_SetParameterChange(REAFIR, 4, 0.75, 0.25)
  turnOn()
  waitFor("val1", function() return math.abs(value() - 0.5) < 0.01 end)
  settle()
  settle()
  local active = value()
  local before = reaper.GetProjectStateChangeCount(0)
  local start = reaper.time_precise()
  while reaper.time_precise() - start < 1.5 do
    setFirst()
    equal(value(), active, "value")
    coroutine.yield()
  end
  equal(reaper.GetProjectStateChangeCount(0), before, "project state change count")
end

function tests.parameter_change_needs_the_same_case()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addLatencyFx(track, 100)
  reaper.Llm_SetParameterChange("REALLM_TEST", 1, 0.75, 0.25)
  turnOn()
  waitStates(track, "10")
end

-- Other API ------------------------------------------------------------------

function tests.get_version()
  local major, minor, patch, _, commit = reaper.Llm_GetVersion()
  assert(major + minor + patch > 0, "version is zero")
  assert(#commit >= 7, "commit: " .. tostring(commit))
end

function tests.get_paths()
  local source = addMonitoredTrack("source")
  local bus = addTrack("bus")
  reaper.CreateTrackSend(source, bus)
  addReaFirs(source, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(source, "10")
  local function sorted(text)
    local paths = {}
    for path in text:gmatch("[^;]+") do paths[#paths + 1] = path end
    table.sort(paths)
    return table.concat(paths, ";")
  end
  equal(sorted(reaper.Llm_GetPaths(false, nil, nil)), "1,-1;1,2,-1", "all paths")
  equal(reaper.Llm_GetPaths(false, source, bus), "1,2", "between two tracks")
  equal(reaper.Llm_GetPaths(true, source, bus), "1:2,2", "with fx")
end

function tests.get_paths_lists_only_fx_that_are_disabled()
  local source = addMonitoredTrack("source")
  addReaFirs(source, 3)
  limitToOneReaFir()
  turnOn()
  waitStates(source, "100")
  settle()
  setEnabled(source, 1, true)
  settle()
  equal(fxStates(source), "110", "states")
  equal(reaper.Llm_GetPaths(true, nil, nil), "1:3,-1", "paths")
end

function tests.get_paths_lists_fx_with_an_active_parameter_change()
  local track = addMonitoredTrack()
  addLatencyFx(track, blockSize())
  addLatencyFx(track, 100)
  reaper.Llm_SetParameterChange("reallm_test", 1, 0.75, 0.25)
  turnOn()
  settle()
  equal(fxStates(track), "11", "states")
  equal(reaper.Llm_GetPaths(true, nil, nil), "1:2,-1", "paths")
end

function tests.toggling_on_and_off_restores_fx_after_a_script()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  reaper.Llm_Do()
  equal(fxStates(track), "10", "states after one cycle")
  settle()
  equal(fxStates(track), "10", "states after the script")
  turnOn()
  turnOff()
  equal(fxStates(track), "11", "states after toggling on and off")
end

function tests.get_paths_after_tracks_are_deleted()
  for _ = 1, 20 do addMonitoredTrack() end
  turnOn()
  settle()
  turnOff()
  for _ = 1, 20 do reaper.DeleteTrack(reaper.GetTrack(0, 0)) end
  sleep(0.2)
  equal(reaper.Llm_GetPaths(false, nil, nil), "", "paths")
end

function tests.monitoring_fx_follow_the_setting()
  addMonitoredTrack()
  local master = reaper.GetMasterTrack(0)
  local fx = reaper.TrackFX_AddByName(master, REAFIR, true, -1)
  assert(fx >= 0, "cannot add monitoring fx")
  fx = fx % 0x1000000 + 0x1000000
  setLimit(1)
  turnOn()
  settle()
  equal(enabled(master, fx), true, "enabled by default")
  reaper.Llm_SetMonitoringFX(true)
  waitFor("monitoring fx disabled", function() return not enabled(master, fx) end)
  reaper.Llm_SetMonitoringFX(false)
  waitFor("monitoring fx restored", function() return enabled(master, fx) end)
end

-- Robustness -----------------------------------------------------------------

function tests.toggle_off_restores_fx_while_audio_is_stopped()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  reaper.Audio_Quit()
  waitFor("audio stopped", function() return reaper.Audio_IsRunning() == 0 end)
  turnOff()
  local states = fxStates(track)
  reaper.Audio_Init()
  equal(states, "11", "states")
end

-- ReaLlm sets an override of its own while it disables or restores fx.
function tests.leaves_automation_override_alone()
  local READ = 1
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  equal(reaper.GetGlobalAutomationOverride(), AUTOMATION_OVERRIDE_NONE, "initial override")
  for _, override in ipairs { AUTOMATION_OVERRIDE_NONE, READ } do
    reaper.SetGlobalAutomationOverride(override)
    turnOn()
    waitStates(track, "10")
    equal(reaper.GetGlobalAutomationOverride(), override, "override after disabling")
    turnOff()
    equal(fxStates(track), "11", "states after toggle off")
    equal(reaper.GetGlobalAutomationOverride(), override, "override after restoring")
  end
end

function tests.does_not_dirty_an_idle_project()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  local before = reaper.GetProjectStateChangeCount(0)
  settle()
  equal(reaper.GetProjectStateChangeCount(0), before, "project state change count")
  saveProject("idle")
  settle()
  equal(reaper.IsProjectDirty(0), 0, "dirty after saving")
end

function tests.survives_deleting_tracks_while_running()
  local bus = addTrack("bus")
  for _ = 1, 60 do
    local track = addMonitoredTrack()
    reaper.CreateTrackSend(track, bus)
    addReaFirs(track, 2)
  end
  limitToOneReaFir()
  turnOn()
  for round = 1, 60 do
    reaper.DeleteTrack(reaper.GetTrack(0, round % reaper.CountTracks(0)))
    sleep(0.05)
  end
  settle()
  turnOff()
  for i = 0, reaper.CountTracks(0) - 1 do
    assert(not fxStates(reaper.GetTrack(0, i)):find("0"), "disabled fx left on track " .. i + 1)
  end
end

function tests.survives_moving_and_deleting_fx_while_running()
  local tracks = {}
  for i = 1, 20 do
    tracks[i] = addMonitoredTrack()
    addReaFirs(tracks[i], 3)
  end
  limitToOneReaFir()
  turnOn()
  for round = 0, 99 do
    local track = tracks[round % 20 + 1]
    reaper.TrackFX_CopyToTrack(track, reaper.TrackFX_GetCount(track) - 1, track, 0, true)
    if round % 5 == 0 and reaper.TrackFX_GetCount(track) > 1 then reaper.TrackFX_Delete(track, 0) end
    coroutine.yield()
  end
  settle()
  turnOff()
  for i, track in ipairs(tracks) do
    assert(not fxStates(track):find("0"), "disabled fx left on track " .. i)
  end
end

function tests.survives_a_damaged_project_state()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  for _, size in ipairs { "2147483647", "2147483646", "99999999999999999999", "-1", "x" } do
    reaper.SetProjExtState(0, "ak5k", "reallm_sz", size)
    equal(reaper.Llm_GetSafed(), "", "safe list with size " .. size)
  end
  turnOn()
  waitStates(track, "10")
  settle()
  equal(fxStates(track), "10", "stable states")
  turnOff()
  equal(fxStates(track), "11", "states after toggle off")
end

-- Project tabs ---------------------------------------------------------------

function tests.toggle_off_restores_other_project_tabs()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  reaper.Main_OnCommand(NEW_PROJECT_TAB, 0)
  addMonitoredTrack()
  settle()
  turnOff()
  equal(fxStates(track), "11", "states in the first tab")
  equal(chainPdcMode(track), "1", "mode in the first tab")
end

function tests.survives_closing_a_project_tab()
  reaper.Main_OnCommand(NEW_PROJECT_TAB, 0)
  for _ = 1, 10 do addReaFirs(addMonitoredTrack(), 2) end
  limitToOneReaFir()
  turnOn()
  settle()
  local closing = reaper.EnumProjects(-1)
  saveProject("closing")
  reaper.Main_OnCommand(CLOSE_PROJECT_TAB, 0)
  assert(reaper.EnumProjects(-1) ~= closing, "the tab is still open")
  for _ = 1, 10 do addReaFirs(addMonitoredTrack(), 2) end
  settle()
  equal(fxStates(reaper.GetTrack(0, 0)), "10", "states in the remaining tab")
  turnOff()
end

function tests.restores_fx_of_a_project_saved_while_on()
  local track = addMonitoredTrack()
  addReaFirs(track, 2)
  limitToOneReaFir()
  turnOn()
  waitStates(track, "10")
  settle()
  local file = saveProject("saved_while_on")
  turnOff()
  reaper.Main_openProject("noprompt:" .. file)
  settle()
  track = reaper.GetTrack(0, 0)
  equal(fxStates(track), "10", "states as saved")
  turnOn()
  unmonitor(track)
  waitStates(track, "11")
  waitFor("pdc mode back", function() return chainPdcMode(track) == "1" end)
end

-- Runner ---------------------------------------------------------------------

local function write(path, text)
  local file = assert(io.open(path, "w"))
  file:write(text)
  file:close()
end

local filter = os.getenv("REAPER_TEST_FILTER") or ""
local names = {}
for name in pairs(tests) do
  if name:find(filter) then names[#names + 1] = name end
end
table.sort(names)

local resultFile = os.getenv("REAPER_TEST_RESULT")
if os.getenv("REAPER_TEST_LIST") == "1" then return write(resultFile, table.concat(names, "\n")) end

local name = assert(#names == 1 and names[1], "run one test at a time, with --each")
local test = coroutine.create(function()
  assert(COMMAND ~= 0, "the ReaLlm action is not registered")
  reaper.SetMediaTrackInfo_Value(reaper.GetMasterTrack(0), "D_VOL", 0)
  reaper.Audio_Init()
  waitFor("audio device", function() return reaper.Audio_IsRunning() == 1 end, 10)
  sleep(0.3)
  tests[name]()
end)

local function run()
  local ok, message = coroutine.resume(test)
  if not ok then return write(resultFile, "FAIL " .. name .. ": " .. tostring(message)) end
  if coroutine.status(test) == "dead" then return write(resultFile, "PASS " .. name) end
  reaper.defer(run)
end
run()
