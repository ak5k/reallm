#include "reallm.h"
#include "network.h"
#include "parameter_changes.h"
#include "reaper_vararg.h"
#include "reaper_version.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>

#define ACTION_ID                     "AK5K_REALLM"
#define ACTION_NAME                   "ReaLlm: REAPER Low latency monitoring"
#define STATE_SECTION                 "ak5k"
#define DISABLED_PREFIX               "llm "
#define UNDO_STEP                     "ReaLlm"
#define MONITORING_FX_OFFSET          0x1000000
#define AUTOMATION_OVERRIDE_TRIM_READ 0 // records no automation
#define CLEAR_ALL_PARAMETER_CHANGES   (-666)
#define TICKS_PER_CYCLE               3
#define UNDO_SETTLE_CYCLES            5    // until plugins report their latency after an undo
#define LATENCY_SETTLE_SECONDS        0.5  // until a plugin reports its latency after a parameter change
#define MAX_RESTORE_ATTEMPTS          3    // when the user moves fx while ReaLlm restores them
#define MAX_ROUNDING                  0.05 // of a normalized parameter value
#define TEXT_SIZE                     2048
#define MAX_SAVED_TEXT_SIZE           (16 * 1024 * 1024) // more means that the project file is damaged

// Saved states of an fx that ReaLlm disabled. Kept is a safe fx while ReaLlm is off.
#define SAVED_DISABLED "0"
#define SAVED_SAFE     "1"
#define SAVED_KEPT     "2"

// REAPER versions, as from ParseReaperVersion(), that added chain PDC, ignoring PDC, and reading a
// track's PDC mode.
#define VERSION_CHAIN_PDC     620
#define VERSION_IGNORE_PDC    672
#define VERSION_READ_PDC_MODE 706

// Track data that holds the PDC mode which ReaLlm replaced. It follows the track through undo,
// redo, and duplication, just like the mode itself.
#define TRACK_PDC_MODE "P_EXT:reallm_pdc_mode"

// Values of REAPER's chain_pdc_mode.
#define CHAIN_PDC_CLASSIC "0"
#define CHAIN_PDC_DEFAULT "1"
#define CHAIN_PDC_IGNORE  "2"

// Static containers may only throw when memory runs out while REAPER loads the plugin.
// NOLINTBEGIN(bugprone-throwing-static-initialization)
namespace reallm
{

static custom_action_register_t action = {0, ACTION_ID, ACTION_NAME, nullptr};
static int commandId{0};
static bool isOn{false};

// A call into REAPER can call ReaLlm again, for example when a plugin shows a message box. Such a
// call must not change the same fx, so what it asks for is done when the outer call ends.
static bool isBusy{false};
static bool isRestoreDue{false};
static bool isClearSafeDue{false};
static int reaperVersion{0};

// Projects that have had a cycle since the last toggle. Only compared, since they can be closed.
static std::unordered_set<ReaProject*> startedProjects;

class RestoredProject
{
public:
    int stateCount{0};
    std::string nextRedo;
};

// Projects whose fx were all restored when ReaLlm was turned off, as they were when last checked.
// The handles are only compared as well.
static std::unordered_map<ReaProject*, RestoredProject> restoredProjects;

// The PDC modes that ReaLlm replaced on tracks and has not given back. The handles are only
// compared as well.
static std::unordered_map<ReaProject*, std::unordered_map<MediaTrack*, std::string>> replacedPdcModes;

// State change counts of projects when a track last got its own PDC mode back.
static std::unordered_map<ReaProject*, int> pdcRestoreCounts;

static double pdcFactor{1.0};
static bool includeMonitoringFx{false};
static bool keepPdc{false};
static std::unordered_set<std::string> safeFxNames;

static std::vector<ParameterChange> parameterChanges;

enum FxAction : unsigned char
{
    FX_KEEP,
    FX_DISABLE,
    FX_RESTORE,
    FX_ADD_PREFIX,
    FX_REMOVE_PREFIX,
};

class Fx
{
public:
    ReaProject* project{nullptr};
    MediaTrack* track{nullptr};
    int index{0};
    std::string guid;
    std::string name;
    bool enabled{false};
    bool safeByName{false};
    bool overLimit{false};
    bool isSettling{false};  // may not report the latency after its parameter change yet
    bool isUndecided{false}; // comes after an fx that is settling

    FxAction action{FX_KEEP};

    // Saved in the project.
    bool controlled{false};    // ReaLlm disabled it, also when the user made it safe later
    bool safe{false};          // the user enabled it again
    bool renamed{false};       // ReaLlm added the prefix
    std::string activeChanges; // parameter changes that replace the bypass
};

struct Track
{
    MediaTrack* handle;
    int firstFx;
    int fxCount;
    bool monitored;
    int inputLatency; // of the slowest monitored route to this track
    bool isSettling;  // an fx on this track or on a monitored route to it is settling
};

// A project as it is during one call from REAPER. It holds REAPER's pointers, which the user can
// invalidate at any time after that, so never keep it for a later call.
// Moving its containers may only throw when memory runs out.
// NOLINTNEXTLINE(bugprone-exception-escape)
class Project
{
public:
    ReaProject* handle{nullptr};
    bool hasOldState{false}; // saved by ReaLlm 0.8 or older
    bool hasFormat{false};
    std::string savedFxs;
    std::vector<Track> tracks;
    std::unordered_map<MediaTrack*, int> trackIndices;
    std::vector<Fx> fxs;
    Network<MediaTrack*> network;
    std::vector<MediaTrack*> inputs;
    std::vector<MediaTrack*> outputs;
};

static bool StartsWith(const std::string& text, const char* prefix)
{
    return text.compare(0, strlen(prefix), prefix) == 0;
}

// Scripts can read the name of an fx, and set it as safe, while ReaLlm has the fx disabled.
static std::string RemovePrefixFromName(const std::string& name)
{
    size_t prefixSize = strlen(DISABLED_PREFIX);
    if (!StartsWith(name, DISABLED_PREFIX) || name.size() == prefixSize)
    {
        return name;
    }
    return name.substr(prefixSize);
}

static std::vector<std::string> Split(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = std::min(text.find(separator, start), text.size());
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

static void CopyText(const std::string& text, char* buffer, int bufferSize)
{
    if (buffer && bufferSize > 0)
    {
        snprintf(buffer, bufferSize, "%s", text.c_str());
    }
}

static std::string GetFxConfig(MediaTrack* track, int fxIndex, const char* name)
{
    // REAPER may leave the buffer untouched when it has no such value.
    char buffer[TEXT_SIZE] = "";
    TrackFX_GetNamedConfigParm(track, fxIndex, name, buffer, TEXT_SIZE);
    return buffer;
}

static std::string GetFxGuid(MediaTrack* track, int fxIndex)
{
    GUID* guid = TrackFX_GetFXGUID(track, fxIndex);
    char buffer[64] = "";
    if (guid)
    {
        guidToString(guid, buffer);
    }
    return buffer;
}

// A plugin can show a message box when it is changed. Until that call returns, the user can delete
// or move any fx, delete its track, and close the project.
static bool IsOpen(ReaProject* project)
{
    return ValidatePtr2(nullptr, project, "ReaProject*");
}

static bool IsInProject(ReaProject* project, MediaTrack* track)
{
    return IsOpen(project) && ValidatePtr2(project, track, "MediaTrack*");
}

static bool IsInPlace(const Fx& fx)
{
    return IsInProject(fx.project, fx.track) && GetFxGuid(fx.track, fx.index) == fx.guid;
}

// Project state ---------------------------------------------------------------------------------

static std::string LoadText(ReaProject* project, const char* key)
{
    char sizeText[64] = "";
    GetProjExtState(project, STATE_SECTION, (std::string(key) + "_sz").c_str(), sizeText, sizeof(sizeText));
    int size = (int)strtol(sizeText, nullptr, 10);
    if (size <= 0 || size > MAX_SAVED_TEXT_SIZE)
    {
        return "";
    }

    std::vector<char> buffer(size + 1, '\0');
    GetProjExtState(project, STATE_SECTION, key, buffer.data(), (int)buffer.size());
    return buffer.data();
}

static void SaveText(ReaProject* project, const char* key, const std::string& text)
{
    SetProjExtState(project, STATE_SECTION, key, text.c_str());
    SetProjExtState(project, STATE_SECTION, (std::string(key) + "_sz").c_str(), std::to_string(text.size()).c_str());
}

static std::string DescribeParameterChanges(const std::string& fxName)
{
    std::string name = RemovePrefixFromName(fxName);
    std::vector<ParameterChange> changes;
    for (const ParameterChange& change : parameterChanges)
    {
        if (name.find(change.fxName) != std::string::npos)
        {
            changes.push_back(change);
        }
    }
    return FormatParameterChanges(changes);
}

// Plugins may round the values.
static bool HasOriginalValues(const Fx& fx, const std::string& activeChanges)
{
    for (const ParameterChange& change : ParseParameterChanges(activeChanges))
    {
        double value = TrackFX_GetParamNormalized(fx.track, fx.index, change.parameterIndex);
        if (std::abs(value - change.val1) < std::min(std::abs(value - change.val2), MAX_ROUNDING))
        {
            return false;
        }
    }
    return true;
}

static void LoadFxEntry(const std::vector<std::string>& fields, bool isStarted, Fx* fx)
{
    bool hasPrefix = StartsWith(fx->name, DISABLED_PREFIX);
    std::string state = fields[1];
    // A safe fx has no prefix, so an undo brought back the time before the user made it safe.
    bool wasRenamed = fields.size() <= 3 || fields[3] == "1";
    if (state != SAVED_DISABLED && !fx->enabled && hasPrefix && !wasRenamed)
    {
        state = SAVED_DISABLED;
    }

    // A project that was saved while ReaLlm was on can be opened again while it is off.
    bool isKept = state == SAVED_KEPT || (state == SAVED_SAFE && !isStarted);
    if (isKept && !fx->enabled)
    {
        return; // the user disabled it while ReaLlm was off
    }

    std::string activeChanges;
    if (fields[2] == "1")
    {
        activeChanges = fields.size() > 4 ? fields[4] : DescribeParameterChanges(fx->name);
        if (activeChanges.empty())
        {
            return; // an older version did not save the original values
        }
        if (!fx->enabled && HasOriginalValues(*fx, activeChanges))
        {
            activeChanges.clear(); // an undo brought back the bypass that they had replaced
        }
    }

    // While it is disabled, the prefix shows whether the user can have removed it.
    bool renamed = fields.size() > 3 && fx->enabled ? fields[3] == "1" : hasPrefix;
    if (state == SAVED_DISABLED && fx->enabled && renamed && !hasPrefix)
    {
        return; // an undo enabled it, since the user's bypass button keeps the prefix
    }

    fx->controlled = true;
    fx->renamed = renamed;
    fx->activeChanges = activeChanges;
    fx->safe = state != SAVED_DISABLED || (fx->enabled && activeChanges.empty());
}

// Format: "guid,state,hasActiveChanges,renamed,activeChanges;...". ReaLlm 0.8 and older have only
// the first three fields.
static void LoadFxState(Project* project)
{
    char buffer[64] = "";
    GetProjExtState(project->handle, STATE_SECTION, "reallm_format", buffer, sizeof(buffer));
    project->hasFormat = buffer[0] != '\0';
    GetProjExtState(project->handle, STATE_SECTION, "reallm_sz", buffer, sizeof(buffer));
    project->hasOldState = !project->hasFormat && buffer[0] != '\0';

    // The fields by GUID, kept while the text stays the same.
    static std::string parsedText;
    static std::unordered_map<std::string, std::vector<std::string>> entries;
    project->savedFxs = LoadText(project->handle, "reallm");
    if (parsedText != project->savedFxs)
    {
        parsedText = project->savedFxs;
        entries.clear();
        for (const std::string& entry : Split(parsedText, ';'))
        {
            std::vector<std::string> fields = Split(entry, ',');
            if (fields.size() < 3)
            {
                continue;
            }
            std::string guid = fields[0];
            entries[guid] = std::move(fields);
        }
    }

    bool isStarted = startedProjects.count(project->handle) > 0;
    for (Fx& fx : project->fxs)
    {
        auto entry = entries.find(fx.guid);
        if (entry != entries.end())
        {
            // A copy, since reading a parameter can run another cycle, which replaces the entries.
            std::vector<std::string> fields = entry->second;
            LoadFxEntry(fields, isStarted, &fx);
        }
        else if (StartsWith(fx.name, DISABLED_PREFIX))
        {
            // ReaLlm disabled it, but a copy or a redo is not in the saved state.
            std::string changes = DescribeParameterChanges(fx.name);
            if (fx.enabled || !HasOriginalValues(fx, changes))
            {
                fx.activeChanges = changes;
            }
            fx.controlled = !fx.enabled || !fx.activeChanges.empty();
            fx.renamed = true;
        }
    }
}

static void SaveFxState(Project* project, bool monitoring)
{
    std::string text;
    for (const Fx& fx : project->fxs)
    {
        if (!fx.controlled || (!monitoring && !fx.enabled))
        {
            continue;
        }
        if (!text.empty())
        {
            text += ';';
        }
        const char* state = fx.safe ? SAVED_SAFE : SAVED_DISABLED;
        if (!monitoring)
        {
            state = SAVED_KEPT;
        }
        text += fx.guid
              + ","
              + state
              + ","
              + (fx.activeChanges.empty() ? "0," : "1,")
              + (fx.renamed ? "1," : "0,")
              + fx.activeChanges;
    }
    if (text != project->savedFxs)
    {
        SaveText(project->handle, "reallm", text);
    }
    if (!project->hasOldState && !project->hasFormat)
    {
        SetProjExtState(project->handle, STATE_SECTION, "reallm_format", "2");
    }
}

// Reading a project -----------------------------------------------------------------------------

static void ReadSends(MediaTrack* track, Project* project)
{
    for (int i = 0; i < GetTrackNumSends(track, 0); i++)
    {
        if (GetTrackSendInfo_Value(track, 0, i, "B_MUTE") != 0)
        {
            continue;
        }
        // REAPER returns the pointer as a number.
        UINT_PTR destination = (UINT_PTR)GetTrackSendInfo_Value(track, 0, i, "P_DESTTRACK");
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        project->network.addLink(track, (MediaTrack*)destination);
    }

    MediaTrack* master = GetMasterTrack(project->handle);
    if (track == master || !*(bool*)GetSetMediaTrackInfo(track, "B_MAINSEND", nullptr))
    {
        return;
    }
    MediaTrack* parent = (MediaTrack*)GetSetMediaTrackInfo(track, "P_PARTRACK", nullptr);
    project->network.addLink(track, parent ? parent : master);
}

static bool IsInput(MediaTrack* track)
{
    int isArmed = *(int*)GetSetMediaTrackInfo(track, "I_RECARM", nullptr);
    int monitorMode = *(int*)GetSetMediaTrackInfo(track, "I_RECMON", nullptr);
    if (isArmed != 0 && monitorMode != 0)
    {
        return true;
    }

    // Touch, write, latch, and latch preview.
    int automationMode = GetTrackAutomationMode(track);
    if (automationMode > 1 && automationMode < 6)
    {
        return true;
    }

    const char* trackName = (const char*)GetSetMediaTrackInfo(track, "P_NAME", nullptr);
    return trackName && strstr(trackName, "Llm");
}

static bool HasHardwareOutput(MediaTrack* track)
{
    for (int i = 0; i < GetTrackNumSends(track, 1); i++)
    {
        if (GetTrackSendInfo_Value(track, 1, i, "B_MUTE") == 0)
        {
            return true;
        }
    }
    return false;
}

static void ReadFx(MediaTrack* track, int index, Project* project)
{
    Fx fx;
    fx.project = project->handle;
    fx.track = track;
    fx.index = index;
    fx.guid = GetFxGuid(track, index);

    char buffer[TEXT_SIZE] = "";
    TrackFX_GetFXName(track, index, buffer, TEXT_SIZE);
    fx.name = buffer;

    fx.enabled = TrackFX_GetEnabled(track, index);
    std::string name = RemovePrefixFromName(fx.name);
    for (const std::string& safeName : safeFxNames)
    {
        if (name.find(safeName) != std::string::npos)
        {
            fx.safeByName = true;
        }
    }
    project->fxs.push_back(std::move(fx));
}

static void ReadTrack(MediaTrack* mediaTrack, Project* project)
{
    Track track = {};
    track.handle = mediaTrack;
    track.firstFx = (int)project->fxs.size();
    for (int i = 0; i < TrackFX_GetCount(mediaTrack); i++)
    {
        ReadFx(mediaTrack, i, project);
    }
    if (mediaTrack == GetMasterTrack(project->handle))
    {
        for (int i = 0; i < TrackFX_GetRecCount(mediaTrack); i++)
        {
            ReadFx(mediaTrack, i + MONITORING_FX_OFFSET, project);
        }
    }
    track.fxCount = (int)project->fxs.size() - track.firstFx;

    project->trackIndices[mediaTrack] = (int)project->tracks.size();
    project->tracks.push_back(track);

    ReadSends(mediaTrack, project);
    if (IsInput(mediaTrack))
    {
        project->inputs.push_back(mediaTrack);
    }
    if (HasHardwareOutput(mediaTrack))
    {
        project->outputs.push_back(mediaTrack);
    }
}

static Project ReadProject(ReaProject* handle)
{
    Project project;
    project.handle = handle;
    for (int i = 0; i < CountTracks(handle); i++)
    {
        ReadTrack(GetTrack(handle, i), &project);
    }
    ReadTrack(GetMasterTrack(handle), &project);
    LoadFxState(&project);
    return project;
}

static ReaProject* GetCurrentProject()
{
    return EnumProjects(-1, nullptr, 0);
}

// Latency ---------------------------------------------------------------------------------------

// Buffer size of the audio device in samples, or 0 without a device.
static int GetBlockSize()
{
    char bufferSize[64] = "";
    if (GetAudioDeviceInfo && GetAudioDeviceInfo("BSIZE", bufferSize, sizeof(bufferSize)))
    {
        int size = (int)strtol(bufferSize, nullptr, 10);
        if (size > 0)
        {
            return size;
        }
    }

    // Older REAPER versions and some devices do not tell it. Take the largest power of two that
    // fits in the latency, which can hold several buffers.
    int input = 0;
    int output = 0;
    GetInputOutputLatency(&input, &output);
    int latency = std::max(input, output);
    if (latency <= 0)
    {
        return 0;
    }
    int size = 1;
    while (size <= latency / 2)
    {
        size *= 2;
    }
    return size;
}

static int RoundUpToBlock(int samples, int blockSize)
{
    return (samples + blockSize - 1) / blockSize * blockSize;
}

static bool KeepsPdc()
{
    return keepPdc || reaperVersion < VERSION_IGNORE_PDC;
}

static std::string GetChainPdcMode(MediaTrack* track)
{
    if (reaperVersion < VERSION_CHAIN_PDC)
    {
        return CHAIN_PDC_CLASSIC;
    }
    std::string mode;
    if (reaperVersion >= VERSION_READ_PDC_MODE)
    {
        mode = GetFxConfig(track, 0, "chain_pdc_mode");
    }
    return mode.empty() ? CHAIN_PDC_DEFAULT : mode;
}

static void SetChainPdcMode(MediaTrack* track, const std::string& mode)
{
    TrackFX_SetNamedConfigParm(track, 0, "chain_pdc_mode", mode.c_str());
}

// Empty when ReaLlm did not replace the track's own mode.
static std::string GetReplacedPdcMode(MediaTrack* track)
{
    char mode[TEXT_SIZE] = "";
    GetSetMediaTrackInfo_String(track, TRACK_PDC_MODE, mode, false);
    return mode;
}

static void SetReplacedPdcMode(MediaTrack* track, const std::string& mode)
{
    char buffer[TEXT_SIZE] = "";
    CopyText(mode, buffer, TEXT_SIZE);
    GetSetMediaTrackInfo_String(track, TRACK_PDC_MODE, buffer, true);
}

static void FindSettlingFx(Project* project)
{
    static std::unordered_map<std::string, double> changeTimes; // by GUID
    double now = time_precise();
    for (Fx& fx : project->fxs)
    {
        if (!fx.enabled || fx.activeChanges.empty())
        {
            changeTimes.erase(fx.guid);
            continue;
        }
        changeTimes.emplace(fx.guid, now); // keeps the first time
        fx.isSettling = now - changeTimes[fx.guid] < LATENCY_SETTLE_SECONDS;
    }
}

// Returns the latency after this track.
static int MarkFxOverLimit(Track* track, int blockSize, Project* project)
{
    double limit = blockSize * pdcFactor; // can be larger than any int
    std::string mode = KeepsPdc() ? GetChainPdcMode(track->handle) : CHAIN_PDC_IGNORE;
    bool isChainBypassed = *(int*)GetSetMediaTrackInfo(track->handle, "I_FXEN", nullptr) == 0;
    int chainLatency = 0;

    for (int i = track->firstFx; i < track->firstFx + track->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        if (fx.index >= MONITORING_FX_OFFSET && !includeMonitoringFx)
        {
            continue;
        }
        if (!fx.controlled && !fx.enabled)
        {
            continue;
        }
        if (!fx.activeChanges.empty() && fx.activeChanges != DescribeParameterChanges(fx.name))
        {
            continue; // restore the original values first, then decide again
        }
        if ((isChainBypassed && fx.index < MONITORING_FX_OFFSET) || track->isSettling)
        {
            fx.overLimit = fx.controlled && !fx.safe; // keep it as it is
            fx.isUndecided = track->isSettling;
            continue;
        }

        int fxLatency = (int)strtol(GetFxConfig(fx.track, fx.index, "pdc").c_str(), nullptr, 10);
        int newChainLatency = chainLatency + fxLatency;
        if (mode == CHAIN_PDC_CLASSIC)
        {
            newChainLatency = chainLatency + RoundUpToBlock(fxLatency, blockSize);
        }
        int addedLatency = newChainLatency;
        if (mode != CHAIN_PDC_IGNORE)
        {
            addedLatency = RoundUpToBlock(newChainLatency, blockSize);
        }

        // The original latency is unknown while a parameter change is active, and for plugins that
        // report none while bypassed. Keep those disabled for as long as they are monitored.
        bool isDisabledAgain = fx.safe && !fx.enabled;
        bool isSafe = fx.safeByName || (fx.safe && !isDisabledAgain);
        if (fx.controlled && !isSafe && (!fx.activeChanges.empty() || fxLatency == 0))
        {
            fx.overLimit = true;
            fx.safe = false;
            track->isSettling = fx.isSettling;
            if (fx.enabled)
            {
                chainLatency = newChainLatency;
            }
            continue;
        }

        if (fxLatency > 0 && !isSafe && track->inputLatency + addedLatency > limit)
        {
            fx.overLimit = true;
            fx.safe = false;
            // A parameter change that replaces the bypass can leave some latency.
            track->isSettling = !DescribeParameterChanges(fx.name).empty();
        }
        else if (!isDisabledAgain)
        {
            chainLatency = newChainLatency;
        }
    }

    if (mode != CHAIN_PDC_IGNORE)
    {
        chainLatency = RoundUpToBlock(chainLatency, blockSize);
    }
    return track->inputLatency + chainLatency;
}

// Monitored tracks ignore PDC unless keepPdc is set. All others get their own mode back.
static void UpdateChainPdcModes(Project* project)
{
    if (reaperVersion < VERSION_IGNORE_PDC || !GetSetMediaTrackInfo_String)
    {
        return;
    }

    std::unordered_map<MediaTrack*, std::string> lastModes;
    std::unordered_map<MediaTrack*, std::string>& modes = replacedPdcModes[project->handle];
    lastModes.swap(modes);
    for (const Track& track : project->tracks)
    {
        if (TrackFX_GetCount(track.handle) == 0)
        {
            continue; // the mode belongs to the fx chain
        }

        std::string replacedMode = GetReplacedPdcMode(track.handle);
        auto lastMode = lastModes.find(track.handle);
        if (!track.monitored && replacedMode.empty() && lastMode == lastModes.end())
        {
            continue; // ReaLlm did not change it
        }

        std::string mode = GetChainPdcMode(track.handle);
        bool isIgnored = mode == CHAIN_PDC_IGNORE;
        if (reaperVersion < VERSION_READ_PDC_MODE)
        {
            isIgnored = !replacedMode.empty();
        }

        // An undo can take back the track data alone, since REAPER leaves an fx chain as it is when
        // both points of the history have the same one.
        if (isIgnored && replacedMode.empty() && lastMode != lastModes.end())
        {
            replacedMode = lastMode->second;
            SetReplacedPdcMode(track.handle, replacedMode);
        }

        // ReaLlm 0.8 left tracks in this mode without saving the one they had.
        if (track.monitored && isIgnored && replacedMode.empty() && project->hasOldState)
        {
            replacedMode = CHAIN_PDC_DEFAULT;
            SetReplacedPdcMode(track.handle, replacedMode);
        }

        if (track.monitored && !KeepsPdc())
        {
            if (!isIgnored)
            {
                SetChainPdcMode(track.handle, CHAIN_PDC_IGNORE);
                replacedMode = mode;
                SetReplacedPdcMode(track.handle, replacedMode);
            }
            if (!replacedMode.empty())
            {
                modes[track.handle] = replacedMode;
            }
        }
        else if (!replacedMode.empty())
        {
            if (isIgnored)
            {
                SetChainPdcMode(track.handle, replacedMode);
            }
            SetReplacedPdcMode(track.handle, "");
            pdcRestoreCounts[project->handle] = GetProjectStateChangeCount(project->handle);
        }
    }
}

// Disabling and restoring fx --------------------------------------------------------------------

// The prefix marks the fx that ReaLlm disabled, also in the undo history. Renaming adds no undo
// step.
static void AddPrefix(Fx* fx)
{
    std::string name = GetFxConfig(fx->track, fx->index, "renamed_name");
    if (name.empty())
    {
        name = GetFxConfig(fx->track, fx->index, "fx_name");
    }
    if (!StartsWith(name, DISABLED_PREFIX))
    {
        TrackFX_SetNamedConfigParm(fx->track, fx->index, "renamed_name", (DISABLED_PREFIX + name).c_str());
    }
    // REAPER before 6.79 cannot rename fx.
    fx->renamed = StartsWith(GetFxConfig(fx->track, fx->index, "renamed_name"), DISABLED_PREFIX);
}

static void RemovePrefix(Fx* fx)
{
    fx->renamed = false;
    std::string name = GetFxConfig(fx->track, fx->index, "renamed_name");
    if (!StartsWith(name, DISABLED_PREFIX))
    {
        return;
    }
    name.erase(0, strlen(DISABLED_PREFIX));
    if (name == GetFxConfig(fx->track, fx->index, "fx_name"))
    {
        name.clear();
    }
    TrackFX_SetNamedConfigParm(fx->track, fx->index, "renamed_name", name.c_str());
}

static void ApplyParameterChanges(Fx* fx, bool disable)
{
    for (const ParameterChange& change : ParseParameterChanges(fx->activeChanges))
    {
        if (IsInPlace(*fx))
        {
            TrackFX_SetParamNormalized(
                fx->track,
                fx->index,
                change.parameterIndex,
                disable ? change.val1 : change.val2
            );
        }
    }
}

static void DisableFx(Fx* fx)
{
    fx->controlled = true;
    fx->activeChanges = DescribeParameterChanges(fx->name);
    if (fx->activeChanges.empty())
    {
        TrackFX_SetEnabled(fx->track, fx->index, false);
    }
    else
    {
        ApplyParameterChanges(fx, true);
        if (!fx->enabled && IsInPlace(*fx)) // the changes replace an earlier bypass
        {
            TrackFX_SetEnabled(fx->track, fx->index, true);
        }
    }
    if (IsInPlace(*fx))
    {
        AddPrefix(fx);
    }
}

static void RestoreFx(Fx* fx)
{
    if (fx->activeChanges.empty())
    {
        TrackFX_SetEnabled(fx->track, fx->index, true);
    }
    else
    {
        ApplyParameterChanges(fx, false);
    }
    fx->controlled = false;
    if (IsInPlace(*fx))
    {
        RemovePrefix(fx);
    }
}

static void ChooseFxActions(Project* project, bool monitoring)
{
    for (Fx& fx : project->fxs)
    {
        bool hasPrefix = StartsWith(fx.name, DISABLED_PREFIX);
        if (fx.controlled && fx.safe && !fx.enabled)
        {
            if (fx.isUndecided)
            {
                continue; // it may exceed the limit
            }
            // The user disabled a safe fx that ReaLlm has no reason to disable.
            fx.controlled = false;
            fx.safe = false;
            if (hasPrefix)
            {
                fx.action = FX_REMOVE_PREFIX;
            }
            continue;
        }
        bool canReplaceBypass =
            fx.controlled && !fx.enabled && fx.activeChanges.empty() && !DescribeParameterChanges(fx.name).empty();
        if (fx.overLimit && (!fx.controlled || canReplaceBypass))
        {
            fx.action = FX_DISABLE;
        }
        else if (fx.controlled && !fx.safe && !fx.overLimit)
        {
            fx.action = FX_RESTORE;
        }
        else if (hasPrefix && (!fx.controlled || fx.safe || !monitoring))
        {
            fx.action = FX_REMOVE_PREFIX;
        }
        else if (!hasPrefix && fx.overLimit)
        {
            fx.action = FX_ADD_PREFIX; // the user disabled a safe fx again
        }
    }
}

// Leaves out the names, which need no undo step.
static std::string DescribeFxActions(const Project& project)
{
    std::string text;
    for (const Fx& fx : project.fxs)
    {
        if (fx.action == FX_DISABLE || fx.action == FX_RESTORE)
        {
            text += fx.guid + std::to_string(fx.action);
        }
    }
    return text;
}

// Returns false when an fx was deleted or moved, or the project closed, meanwhile.
static bool ApplyFxActions(Project* project, bool needsUndoStep)
{
    for (Fx& fx : project->fxs)
    {
        if (fx.action == FX_ADD_PREFIX)
        {
            AddPrefix(&fx);
        }
        else if (fx.action == FX_REMOVE_PREFIX)
        {
            RemovePrefix(&fx);
        }
    }
    if (DescribeFxActions(*project).empty() && !needsUndoStep)
    {
        return true;
    }

    Undo_BeginBlock2(project->handle);
    PreventUIRefresh(1);
    int automationOverride = GetGlobalAutomationOverride();
    SetGlobalAutomationOverride(AUTOMATION_OVERRIDE_TRIM_READ);
    bool areAllInPlace = true;
    for (Fx& fx : project->fxs)
    {
        if (fx.action != FX_DISABLE && fx.action != FX_RESTORE)
        {
            continue;
        }
        if (IsInPlace(fx))
        {
            if (fx.action == FX_DISABLE)
            {
                DisableFx(&fx);
            }
            else
            {
                RestoreFx(&fx);
            }
        }
        areAllInPlace = areAllInPlace && IsInPlace(fx);
    }
    SetGlobalAutomationOverride(automationOverride);
    PreventUIRefresh(-1);
    if (IsOpen(project->handle))
    {
        Undo_EndBlock2(project->handle, UNDO_STEP, UNDO_STATE_FX);
    }
    return areAllInPlace;
}

// Call once per cycle. True when the user went back in the undo history to just before one of
// ReaLlm's own steps. Doing the same again would discard the steps that the user can redo, so wait
// until something else has to be done.
static bool UpdateRedoWait(const Project& project)
{
    static ReaProject* waitingProject = nullptr; // only compared, since it can be closed
    static int stateCount = 0;                   // changes with every undo, but not without an undo step
    static std::string undoneActions;
    static int cycles = 0;

    const char* nextRedo = Undo_CanRedo2(project.handle);
    bool isStarted = startedProjects.count(project.handle) > 0;
    if (!isStarted || !nextRedo || strcmp(nextRedo, UNDO_STEP) != 0)
    {
        waitingProject = nullptr;
        return false;
    }

    std::string actions = DescribeFxActions(project);
    int newStateCount = GetProjectStateChangeCount(project.handle);
    if (waitingProject != project.handle || stateCount != newStateCount)
    {
        waitingProject = project.handle;
        stateCount = newStateCount;
        cycles = 0;
    }
    for (const Fx& fx : project.fxs)
    {
        if (fx.isSettling)
        {
            cycles = 0;
        }
    }
    cycles++;
    if (cycles <= UNDO_SETTLE_CYCLES)
    {
        undoneActions = actions;
    }
    return actions == undoneActions;
}

static void UpdateCurrentProject()
{
    if (!Audio_IsRunning())
    {
        return;
    }
    int blockSize = GetBlockSize();
    if (blockSize == 0)
    {
        return;
    }

    Project project = ReadProject(GetCurrentProject());
    FindSettlingFx(&project);
    for (MediaTrack* mediaTrack : project.network.sortBetween(project.inputs, project.outputs))
    {
        Track& track = project.tracks[project.trackIndices[mediaTrack]];
        track.monitored = true;
        int latency = MarkFxOverLimit(&track, blockSize, &project);
        for (MediaTrack* next : project.network.getLinks(mediaTrack))
        {
            Track& nextTrack = project.tracks[project.trackIndices[next]];
            nextTrack.inputLatency = std::max(nextTrack.inputLatency, latency);
            nextTrack.isSettling = nextTrack.isSettling || track.isSettling;
        }
    }
    UpdateChainPdcModes(&project);
    ChooseFxActions(&project, true);
    if (UpdateRedoWait(project))
    {
        return;
    }
    ApplyFxActions(&project, false);
    if (!IsOpen(project.handle))
    {
        return;
    }
    SaveFxState(&project, true);
    startedProjects.insert(project.handle);
    restoredProjects.erase(project.handle);
}

// Returns true when the last change was an undo or a redo. A new step leaves nothing to redo.
static bool CheckProjectState(ReaProject* handle, RestoredProject* project)
{
    const char* undoStep = Undo_CanUndo2(handle);
    const char* redoStep = Undo_CanRedo2(handle);
    bool isRedone = undoStep && project->nextRedo == undoStep;
    project->stateCount = GetProjectStateChangeCount(handle);
    project->nextRedo = redoStep ? redoStep : "";
    return redoStep || isRedone;
}

// Returns false when an fx was deleted or moved, or the project closed, meanwhile.
static bool RestoreProject(ReaProject* handle)
{
    Project project = ReadProject(handle);
    UpdateChainPdcModes(&project);
    ChooseFxActions(&project, false);
    // The last undo step must not have PDC modes that ReaLlm set. Keep steps that can be redone.
    auto pdcRestoreCount = pdcRestoreCounts.find(handle);
    bool needsUndoStep = !Undo_CanRedo2(handle)
                      && pdcRestoreCount != pdcRestoreCounts.end()
                      && pdcRestoreCount->second == GetProjectStateChangeCount(handle);
    if (!ApplyFxActions(&project, needsUndoStep))
    {
        return false; // the saved state still tells which fx to restore
    }
    SaveFxState(&project, false);
    return true;
}

// Needs no audio device, since the user can turn ReaLlm off while audio is stopped.
static void RestoreAllProjects()
{
    // Listed first, since closing a tab moves the ones after it.
    std::vector<ReaProject*> handles;
    for (int i = 0; ReaProject* handle = EnumProjects(i, nullptr, 0); i++)
    {
        handles.push_back(handle);
    }
    for (ReaProject* handle : handles)
    {
        for (int attempt = 0; attempt < MAX_RESTORE_ATTEMPTS && IsOpen(handle); attempt++)
        {
            if (RestoreProject(handle))
            {
                break;
            }
        }
        if (IsOpen(handle))
        {
            CheckProjectState(handle, &restoredProjects[handle]);
        }
    }
}

// Every other way to enable an fx adds an undo step, and discards the steps that the user can redo.
static void EnableFxInTrackState(const Track& track, const std::vector<bool>& mustEnable)
{
    char* oldState = GetSetObjectState2(track.handle, nullptr, false);
    if (!oldState)
    {
        return;
    }
    std::string state;
    int depth = 0;
    int fxIndex = 0;
    bool isInFxChain = false;
    for (std::string& line : Split(oldState, '\n'))
    {
        size_t start = std::min(line.find_first_not_of(' '), line.size());
        if (line[start] == '<')
        {
            depth++;
            if (depth == 2)
            {
                isInFxChain = StartsWith(line.substr(start) + " ", "<FXCHAIN ");
            }
        }
        else if (line[start] == '>')
        {
            depth--;
        }
        else if (depth == 2 && isInFxChain && line.compare(start, 7, "BYPASS ") == 0)
        {
            if (fxIndex < (int)mustEnable.size() && mustEnable[fxIndex])
            {
                line[start + 7] = '0';
            }
            fxIndex++;
        }
        state += line + '\n';
    }
    FreeHeapPtr(oldState);
    SetTrackStateChunk(track.handle, state.c_str(), true);
}

// REAPER applies only what differs between two points of the history, so the track data has to stay
// as the history has it. Without it, a mode that ReaLlm set looks like the user's own.
static void RestorePdcModesAfterUndo(const Project& project, bool isUndoOrRedo)
{
    if (reaperVersion < VERSION_IGNORE_PDC || !GetSetMediaTrackInfo_String)
    {
        return;
    }
    bool canReadMode = reaperVersion >= VERSION_READ_PDC_MODE;
    for (const Track& track : project.tracks)
    {
        if (!IsInProject(project.handle, track.handle) || TrackFX_GetCount(track.handle) == 0)
        {
            continue;
        }
        std::string replacedMode = GetReplacedPdcMode(track.handle);
        if (replacedMode.empty() || (canReadMode && GetChainPdcMode(track.handle) != CHAIN_PDC_IGNORE))
        {
            continue;
        }
        if (isUndoOrRedo)
        {
            SetChainPdcMode(track.handle, replacedMode);
        }
        if (!isUndoOrRedo || !canReadMode)
        {
            SetReplacedPdcMode(track.handle, ""); // from now on, the mode is the user's choice
        }
    }
}

// An undo or a redo while ReaLlm is off can bring back a time when it was on. After other changes,
// there is nothing to restore.
static void RestoreAfterUndo()
{
    if (restoredProjects.empty())
    {
        return;
    }
    ReaProject* handle = GetCurrentProject();
    auto restored = restoredProjects.find(handle);
    if (restored == restoredProjects.end() || restored->second.stateCount == GetProjectStateChangeCount(handle))
    {
        return;
    }
    bool isUndoOrRedo = CheckProjectState(handle, &restored->second);

    Project project = ReadProject(handle);
    for (const Track& track : project.tracks)
    {
        std::vector<bool> mustEnable;
        for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
        {
            const Fx& fx = project.fxs[i];
            if (fx.index < MONITORING_FX_OFFSET) // the others have no undo
            {
                mustEnable.push_back(fx.controlled && !fx.enabled && fx.activeChanges.empty());
            }
        }
        if (std::find(mustEnable.begin(), mustEnable.end(), true) != mustEnable.end()
            && IsInProject(handle, track.handle))
        {
            EnableFxInTrackState(track, mustEnable);
        }
    }
    // Restoring a parameter value adds an undo step. The prefix stays as a sign of a changed value.
    for (Fx& fx : project.fxs)
    {
        if (StartsWith(fx.name, DISABLED_PREFIX) && fx.activeChanges.empty() && IsInPlace(fx))
        {
            RemovePrefix(&fx);
        }
    }
    RestorePdcModesAfterUndo(project, isUndoOrRedo);
}

// A project that is opened can get the handle of an earlier one. It keeps its fx as saved.
static void OnLoadProjectState(bool isUndo, project_config_extension_t* /*extension*/)
{
    if (isUndo)
    {
        return;
    }
    startedProjects.erase(GetCurrentProjectInLoadSave());
    restoredProjects.erase(GetCurrentProjectInLoadSave());
    pdcRestoreCounts.erase(GetCurrentProjectInLoadSave());
    replacedPdcModes.erase(GetCurrentProjectInLoadSave());
}

// REAPER requires the next two.
static bool OnLoadProjectLine(
    const char* /*line*/,
    ProjectStateContext* /*context*/,
    bool /*isUndo*/,
    project_config_extension_t* /*extension*/
)
{
    return false;
}

static void OnSaveProject(ProjectStateContext* /*context*/, bool /*isUndo*/, project_config_extension_t* /*extension*/)
{
}

static project_config_extension_t projectExtension = {
    OnLoadProjectLine,
    OnSaveProject,
    OnLoadProjectState,
    nullptr,
};

static void ClearSafeFx()
{
    Project project = ReadProject(GetCurrentProject());
    for (Fx& fx : project.fxs)
    {
        if (fx.safe)
        {
            fx.controlled = false;
        }
    }
    SaveFxState(&project, true);
}

static bool BeginCall()
{
    if (isBusy)
    {
        return false;
    }
    isBusy = true;
    return true;
}

// Also does what was asked for during the call.
static void EndCall()
{
    while (isClearSafeDue || isRestoreDue)
    {
        if (isClearSafeDue)
        {
            isClearSafeDue = false;
            ClearSafeFx();
        }
        else
        {
            isRestoreDue = false;
            RestoreAllProjects();
        }
    }
    isBusy = false;
}

static void RunCycle()
{
    if (!BeginCall())
    {
        return;
    }
    UpdateCurrentProject();
    EndCall();
}

static void OnTimer()
{
    static int ticks = 0;
    ticks++;
    if (ticks % TICKS_PER_CYCLE != 0)
    {
        return;
    }
    if (isOn)
    {
        RunCycle();
    }
    else if (BeginCall())
    {
        RestoreAfterUndo();
        EndCall();
    }
}

static int OnToggleActionState(int command)
{
    if (command != commandId)
    {
        return -1;
    }
    return isOn ? 1 : 0;
}

static bool OnAction(KbdSectionInfo* /*section*/, int command, int val, int /*valhw*/, int /*relmode*/, HWND /*hwnd*/)
{
    if (command != commandId)
    {
        return false;
    }

    // REAPER runs the action again with 0 when a MIDI button is released.
    if (val == 0)
    {
        return true;
    }

    isOn = !isOn;
    startedProjects.clear();
    if (isOn)
    {
        restoredProjects.clear();
    }
    else
    {
        isRestoreDue = true;
        if (BeginCall())
        {
            EndCall();
        }
    }
    return true;
}

// ReaScript API ---------------------------------------------------------------------------------

static const char* defstring_Do =
    "void\0\0\0"
    "Do. Call this function to run one ReaLlm cycle. Use this function to run "
    "ReaLlm on arbitrary time intervals e.g. from a deferred script. While the ReaLlm action is "
    "off, nothing restores the fx when the script ends. To restore them, run the action twice "
    "(on, off).";

static void Do()
{
    RunCycle();
}

static const char* defstring_SetPdcLimit =
    "void\0double\0pdc_factor\0"
    "Set pdc limit as factor of audio buffer size. Applies to all projects until REAPER quits.";

static void SetPdcLimit(double limit)
{
    if (std::isnan(limit))
    {
        return;
    }
    pdcFactor = std::abs(limit);
}

static const char* defstring_SetMonitoringFX =
    "void\0bool\0enable\0Set to include MonitoringFX. In REAPER land this "
    "means "
    "the fx on the master track record fx chain. Indexed as fx# + 0x1000000, "
    "0-based. Applies to all projects until REAPER quits.";

static void SetMonitoringFX(bool enable)
{
    includeMonitoringFx = enable;
}

static const char* defstring_SetClearSafe =
    "void\0bool\0clear_manually_safed_fx\0"
    "Set clear safe. Set clear_manually_safed_fx = true to clear manually safed fx in the current "
    "project, or false to clear the fx names set with Llm_SetSafed.";

static void SetClearSafe(bool clearManuallySafedFx)
{
    if (!clearManuallySafedFx)
    {
        safeFxNames.clear();
        return;
    }
    isClearSafeDue = true;
    if (BeginCall())
    {
        EndCall();
    }
}

static const char* defstring_SetParameterChange =
    "void\0"
    "const char*,int,double,double\0"
    "fx_name,parameter_index,val1,val2\0"
    "Set parameter change. Set val1 = val2 to clear change. Set "
    "parameter_index "
    "= -666 to clear all changes. Instead of disabling an fx, ReaLlm sets the parameter to val1, "
    "and to val2 when it restores the fx. Values are normalized (0-1). fx_name matches any part of "
    "the fx name and is case-sensitive. Use custom fx names to identify individual fx. Applies to "
    "all projects until REAPER quits.";

static void SetParameterChange(const char* fxName, int parameterIndex, double val1, double val2)
{
    if (parameterIndex == CLEAR_ALL_PARAMETER_CHANGES)
    {
        parameterChanges.clear();
        return;
    }
    if (!fxName || !std::isfinite(val1) || !std::isfinite(val2))
    {
        return;
    }

    std::string name = RemovePrefixFromName(fxName);
    for (int i = 0; i < (int)parameterChanges.size(); i++)
    {
        ParameterChange& change = parameterChanges[i];
        if (change.fxName != name || change.parameterIndex != parameterIndex)
        {
            continue;
        }
        // Keep its place, since fx whose changes read differently get the original values first.
        change.val1 = val1;
        change.val2 = val2;
        if (val1 == val2)
        {
            parameterChanges.erase(parameterChanges.begin() + i);
        }
        return;
    }
    if (val1 != val2)
    {
        parameterChanges.push_back(ParameterChange{name, parameterIndex, val1, val2});
    }
}

static const char* defstring_SetKeepPdc =
    "void\0bool\0enable\0"
    "Set keep pdc. By default, tracks with fx ignore PDC while they are on a monitored route. Set "
    "enable = true to leave their PDC mode alone. The limit then counts latency in whole audio "
    "buffers, as REAPER does. Applies to all projects until REAPER quits.";

static void SetKeepPdc(bool enable)
{
    keepPdc = enable;
}

static const char* defstring_GetPaths =
    "void\0bool,MediaTrack*,MediaTrack*,char*,int\0"
    "includeFx,startInOptional,endInOptional,pathStringOut,"
    "pathStringOut_sz"
    "\0"
    "Get paths. Returns a string of the form "
    "\"start:fx#1.fx#2...,track:fxs,...,end:fxs;...\" where track is the track "
    "number and fx is the index of an fx that ReaLlm disabled, or that has an active parameter "
    "change. Paths are separated by semicolons. The string is truncated to pathStringOut_sz. "
    "1-based indexing is used. If no MediaTrack* start is provided, all "
    "monitored input tracks are used. If no MediaTrack* end is provided, all "
    "tracks with an unmuted hardware output are used. If includeFx is true, the fx indices are "
    "included.";

static std::string FormatDisabledFx(const Track& track, const Project& project)
{
    std::string text;
    for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
    {
        const Fx& fx = project.fxs[i];
        if (fx.index >= MONITORING_FX_OFFSET && !includeMonitoringFx)
        {
            continue;
        }
        if (fx.controlled && !fx.safe)
        {
            text += (text.empty() ? ":" : ".") + std::to_string(fx.index + 1);
        }
    }
    return text;
}

static void GetPaths(
    bool includeFx,
    MediaTrack* startInOptional,
    MediaTrack* endInOptional,
    char* pathStringOut,
    int pathStringOut_sz
)
{
    Project project = ReadProject(GetCurrentProject());
    if (startInOptional)
    {
        project.inputs = {startInOptional};
    }
    if (endInOptional)
    {
        project.outputs = {endInOptional};
    }

    // Every path takes at least two characters, so more paths would not fit.
    size_t maxPaths = (std::max(pathStringOut_sz, 0) / 2) + 1;
    std::vector<std::vector<MediaTrack*>> paths;
    for (MediaTrack* input : project.inputs)
    {
        for (MediaTrack* output : project.outputs)
        {
            project.network.findPaths(input, output, maxPaths, &paths);
        }
    }

    std::string result;
    for (const std::vector<MediaTrack*>& path : paths)
    {
        if (!result.empty())
        {
            result += ';';
        }
        for (int i = 0; i < (int)path.size(); i++)
        {
            if (i > 0)
            {
                result += ',';
            }
            result += std::to_string((int)GetMediaTrackInfo_Value(path[i], "IP_TRACKNUMBER"));
            if (includeFx)
            {
                result += FormatDisabledFx(project.tracks[project.trackIndices[path[i]]], project);
            }
        }
    }
    CopyText(result, pathStringOut, pathStringOut_sz);
}

static const char* defstring_GetSafed =
    "void\0char*,int\0"
    "safeStringOut,safeStringOut_sz"
    "\0"
    "Get safed. Returns a string of the form \"track:fx;track:fx;...\" where "
    "track is the track number and fx is the fx index. The string is truncated "
    "to safeStringOut_sz. 1-based indexing is used. The string is followed by "
    "a "
    "| delimited list of fx names that have been set safed.";

static void GetSafed(char* safeStringOut, int safeStringOut_sz)
{
    std::string result;
    Project project = ReadProject(GetCurrentProject());
    for (const Fx& fx : project.fxs)
    {
        if (!fx.safe && !fx.safeByName)
        {
            continue;
        }
        if (!result.empty())
        {
            result += ';';
        }
        result += std::to_string((int)GetMediaTrackInfo_Value(fx.track, "IP_TRACKNUMBER"))
                + ":"
                + std::to_string(fx.index + 1);
    }
    for (const std::string& name : safeFxNames)
    {
        result += "|" + name;
    }
    CopyText(result, safeStringOut, safeStringOut_sz);
}

static const char* defstring_SetSafed =
    "void\0const char*,bool\0"
    "fx_name,isSet"
    "\0"
    "Set safed. Set isSet = true to safe fx name. Set isSet = false to unsafe fx name. fx_name "
    "matches any part of the fx name and is case-sensitive. Applies to all projects until REAPER "
    "quits.";

static void SetSafed(const char* fxName, bool isSet)
{
    if (!fxName)
    {
        return;
    }
    if (isSet)
    {
        safeFxNames.insert(RemovePrefixFromName(fxName));
    }
    else
    {
        safeFxNames.erase(RemovePrefixFromName(fxName));
    }
}

static const char* defstring_GetVersion =
    "void\0int*,int*,int*,int*,char*,int\0"
    "majorOut,minorOut,patchOut,buildOut,commitOut,commitOut_sz"
    "\0"
    "Get version. Returns the version of the plugin as integers and the commit "
    "hash as a string. The string is truncated to commitOut_sz.";

static void GetVersion(int* majorOut, int* minorOut, int* patchOut, int* buildOut, char* commitOut, int commitOut_sz)
{
    if (majorOut)
    {
        *majorOut = REALLM_VERSION_MAJOR;
    }
    if (minorOut)
    {
        *minorOut = REALLM_VERSION_MINOR;
    }
    if (patchOut)
    {
        *patchOut = REALLM_VERSION_PATCH;
    }
    if (buildOut)
    {
        *buildOut = REALLM_VERSION_BUILD;
    }
    CopyText(REALLM_VERSION_COMMIT, commitOut, commitOut_sz);
}

#define REGISTER_API(name)                                                                              \
    do                                                                                                  \
    {                                                                                                   \
        plugin_register("API_Llm_" #name, (void*)(name));                                               \
        plugin_register("APIdef_Llm_" #name, (void*)defstring_##name);                                  \
        plugin_register("APIvararg_Llm_" #name, reinterpret_cast<void*>(&InvokeReaScriptAPI<&(name)>)); \
    } while (0)

void Register()
{
    reaperVersion = ParseReaperVersion(GetAppVersion());

    commandId = plugin_register("custom_action", &action);
    plugin_register("toggleaction", (void*)OnToggleActionState);
    plugin_register("hookcommand2", (void*)OnAction);
    plugin_register("projectconfig", &projectExtension);
    plugin_register("timer", (void*)OnTimer);

    REGISTER_API(Do);
    REGISTER_API(GetVersion);
    REGISTER_API(SetSafed);
    REGISTER_API(GetSafed);
    REGISTER_API(GetPaths);
    REGISTER_API(SetKeepPdc);
    REGISTER_API(SetParameterChange);
    REGISTER_API(SetClearSafe);
    REGISTER_API(SetMonitoringFX);
    REGISTER_API(SetPdcLimit);
}
} // namespace reallm

// NOLINTEND(bugprone-throwing-static-initialization)
