#include "reallm.h"
#include "network.h"
#include "parameter_changes.h"
#include <reascript_vararg.h>
#include <realtime_check.h>
#include "reaper_version.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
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
#define MAX_PDC_FACTOR                1e9  // audio buffers, more than any latency
#define MAX_PARAMETER_VALUE           1e10 // either sign, for the values that scripts pass
#define TEXT_SIZE                     2048
#define GUID_SIZE                     64
// Strings and containers are static and reserved at the start, so that what REAPER calls needs no heap. They grow when
// this is not enough.
#define RESERVED_PROJECT_COUNT 64
#define RESERVED_TRACK_COUNT   4096
#define RESERVED_LINK_COUNT    (4 * RESERVED_TRACK_COUNT)
#define RESERVED_FX_COUNT      4096
#define RESERVED_NAME_COUNT    256
#define RESERVED_NAME_SIZE     128
#define RESERVED_TEXT_SIZE     (64 * 1024)

#define MAX_SAVED_TEXT_SIZE (16 * 1024 * 1024) // more means that the project file is damaged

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

// What ReaLlm remembers about a project, which can be closed. So the handle is only compared.
class KnownProject
{
public:
    ReaProject* handle{nullptr};
    bool isStarted{false};  // has had a cycle since the last toggle
    bool isRestored{false}; // all its fx were restored when ReaLlm was turned off
    int stateCount{0};      // when it was last checked after that, and the redo step at that time
    std::string nextRedo;
    bool hasPdcRestoreCount{false}; // a track got its own PDC mode back
    int pdcRestoreCount{0};         // the state change count when that last happened
};

// The first knownProjectCount ones are in use. The others keep the memory of their texts.
static std::vector<KnownProject> knownProjects;
static int knownProjectCount{0};

// A PDC mode that ReaLlm replaced on a track and has not given back. The handles are only compared
// as well.
class ReplacedPdcMode
{
public:
    ReaProject* project{nullptr};
    MediaTrack* track{nullptr};
    std::string mode; // a number, so it needs no memory of its own
};

static std::vector<ReplacedPdcMode> replacedPdcModes;

static double pdcFactor{1.0};
static bool includeMonitoringFx{false};
static bool keepPdc{false};

// The first ones are in use, as above.
static std::vector<std::string> safeFxNames;
static int safeFxNameCount{0};

class FxParameterChange
{
public:
    std::string fxName; // or any part of it
    ParameterChange change{};
};

static std::vector<FxParameterChange> parameterChanges;
static int parameterChangeCount{0};

// When the parameter changes of an fx were first seen
struct ChangeTime
{
    char guid[GUID_SIZE];
    double time;
};

static std::vector<ChangeTime> changeTimes;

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
    char guid[GUID_SIZE]{};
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

class Track
{
public:
    MediaTrack* handle{nullptr};
    int firstFx{0};
    int fxCount{0};
    bool monitored{false};
    int inputLatency{0};     // of the slowest monitored route to this track
    bool isSettling{false};  // an fx on this track or on a monitored route to it is settling
    std::string lastPdcMode; // that ReaLlm had replaced, or empty. A number, as in ReplacedPdcMode.
};

struct TrackIndex
{
    MediaTrack* track;
    int index;
};

// What is saved for an fx, as parts of the text. A project can have more than one for an fx, of which the last counts.
class SavedFx
{
public:
    std::string_view guid;
    std::string_view state;
    std::string_view hasActiveChanges;
    std::string_view renamed;
    std::string_view activeChanges;
    int fieldCount{0}; // ReaLlm 0.8 and older have only the first three
};

// A project as it is during one call from REAPER. It holds REAPER's pointers, which the user can
// invalidate at any time after that. So each call reads it again, and only uses its memory again.
class Project
{
public:
    ReaProject* handle{nullptr};
    bool hasOldState{false}; // saved by ReaLlm 0.8 or older
    bool hasFormat{false};
    std::string savedText;
    std::vector<SavedFx> savedFxs;        // by GUID
    std::vector<Track> tracks;            // the master is the last one
    std::vector<TrackIndex> trackIndices; // by track
    std::vector<Fx> fxs;                  // the first fxCount ones are in use, as above
    int fxCount{0};
    Network network; // of the tracks by index, as are the next ones
    std::vector<int> inputs;
    std::vector<int> outputs;
    std::vector<int> monitoredTracks;
};

static Project updatedProject;
// Scripts can ask for paths and safe fx while the other one is being updated, for example when a plugin shows a message
// box.
static Project queriedProject;

// Used again by every call, and never across calls into REAPER that can change a plugin.
static std::string describedChanges;
static std::string fxActions;
static std::string undoneActions; // kept for UpdateRedoWait()
static std::string textToSave;
static std::string resultText;
static NetworkPaths foundPaths;
static std::vector<ReaProject*> projectsToRestore;

// Takes the next item into use. Those that were in use before still have their old content and its memory.
template <typename Type>
static Type* AddItem(std::vector<Type>* items, int* count)
{
    if (*count == (int)items->size())
    {
        items->emplace_back();
    }
    return &(*items)[(*count)++];
}

// Returns the index among the known projects.
static int FindOrAddKnownProject(ReaProject* handle)
{
    for (int i = 0; i < knownProjectCount; i++)
    {
        if (knownProjects[i].handle == handle)
        {
            return i;
        }
    }
    KnownProject* project = AddItem(&knownProjects, &knownProjectCount);
    project->handle = handle;
    project->isStarted = false;
    project->isRestored = false;
    project->hasPdcRestoreCount = false;
    return knownProjectCount - 1;
}

static bool StartsWith(const char* text, const char* prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

// Scripts can read the name of an fx, and set it as safe, while ReaLlm has the fx disabled.
static const char* SkipPrefix(const char* name)
{
    size_t prefixSize = strlen(DISABLED_PREFIX);
    return StartsWith(name, DISABLED_PREFIX) && name[prefixSize] ? name + prefixSize : name;
}

// Returns the text before the separator, and removes both from the rest.
static std::string_view TakePart(std::string_view* rest, char separator)
{
    size_t size = std::min(rest->find(separator), rest->size());
    std::string_view part = rest->substr(0, size);
    rest->remove_prefix(std::min(size + 1, rest->size()));
    return part;
}

static void CopyText(const char* text, char* buffer, int bufferSize)
{
    if (buffer && bufferSize > 0)
    {
        snprintf(buffer, bufferSize, "%s", text);
    }
}

// The text needs room for TEXT_SIZE.
static void GetFxConfig(MediaTrack* track, int fxIndex, const char* name, char* text)
{
    text[0] = '\0'; // REAPER may leave it untouched when it has no such value
    TrackFX_GetNamedConfigParm(track, fxIndex, name, text, TEXT_SIZE);
}

// The text needs room for GUID_SIZE.
static void GetFxGuid(MediaTrack* track, int fxIndex, char* text)
{
    text[0] = '\0';
    GUID* guid = TrackFX_GetFXGUID(track, fxIndex);
    if (guid)
    {
        guidToString(guid, text);
    }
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
    if (!IsInProject(fx.project, fx.track))
    {
        return false;
    }
    char guid[GUID_SIZE] = "";
    GetFxGuid(fx.track, fx.index, guid);
    return strcmp(guid, fx.guid) == 0;
}

// Project state ---------------------------------------------------------------------------------

static void LoadSavedText(Project* project)
{
    project->savedText.clear();
    char sizeText[64] = "";
    GetProjExtState(project->handle, STATE_SECTION, "reallm_sz", sizeText, sizeof(sizeText));
    int size = (int)strtol(sizeText, nullptr, 10);
    if (size <= 0 || size > MAX_SAVED_TEXT_SIZE)
    {
        return;
    }
    project->savedText.resize(size + 1);
    GetProjExtState(project->handle, STATE_SECTION, "reallm", &project->savedText[0], size + 1);
    project->savedText.resize(strlen(project->savedText.c_str()));
}

// The text is only valid until the next call.
static const std::string& DescribeParameterChanges(const std::string& fxName)
{
    describedChanges.clear();
    const char* name = SkipPrefix(fxName.c_str());
    for (int i = 0; i < parameterChangeCount; i++)
    {
        if (strstr(name, parameterChanges[i].fxName.c_str()))
        {
            AppendParameterChange(parameterChanges[i].change, &describedChanges);
        }
    }
    return describedChanges;
}

// Plugins may round the values.
static bool HasOriginalValues(const Fx& fx)
{
    const char* position = fx.activeChanges.c_str();
    ParameterChange change = {};
    while (ReadParameterChange(&position, &change))
    {
        double value = TrackFX_GetParamNormalized(fx.track, fx.index, change.parameterIndex);
        if (std::abs(value - change.val1) < std::min(std::abs(value - change.val2), MAX_ROUNDING))
        {
            return false;
        }
    }
    return true;
}

// Expects an fx that is not controlled and has no active changes.
static void LoadFxEntry(const SavedFx& saved, bool isStarted, Fx* fx)
{
    bool hasPrefix = StartsWith(fx->name.c_str(), DISABLED_PREFIX);
    std::string_view state = saved.state;
    // A safe fx has no prefix, so an undo brought back the time before the user made it safe.
    bool wasRenamed = saved.fieldCount <= 3 || saved.renamed == "1";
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

    // While it is disabled, the prefix shows whether the user can have removed it.
    bool renamed = saved.fieldCount > 3 && fx->enabled ? saved.renamed == "1" : hasPrefix;
    if (state == SAVED_DISABLED && fx->enabled && renamed && !hasPrefix)
    {
        return; // an undo enabled it, since the user's bypass button keeps the prefix
    }

    if (saved.hasActiveChanges == "1")
    {
        if (saved.fieldCount > 4)
        {
            fx->activeChanges = saved.activeChanges;
        }
        else
        {
            fx->activeChanges = DescribeParameterChanges(fx->name);
        }
        if (fx->activeChanges.empty())
        {
            return; // an older version did not save the original values
        }
        if (!fx->enabled && HasOriginalValues(*fx))
        {
            fx->activeChanges.clear(); // an undo brought back the bypass that they had replaced
        }
    }

    fx->controlled = true;
    fx->renamed = renamed;
    fx->safe = state != SAVED_DISABLED || (fx->enabled && fx->activeChanges.empty());
}

static bool IsBefore(const SavedFx& first, const SavedFx& second)
{
    int order = first.guid.compare(second.guid);
    return order != 0 ? order < 0 : first.guid.data() < second.guid.data(); // as in the text
}

static bool IsGuidBefore(std::string_view guid, const SavedFx& saved)
{
    return guid < saved.guid;
}

// Format: "guid,state,hasActiveChanges,renamed,activeChanges;...". ReaLlm 0.8 and older have only
// the first three fields.
static void ReadSavedFxs(Project* project)
{
    project->savedFxs.clear();
    std::string_view rest = project->savedText;
    while (!rest.empty())
    {
        std::string_view entry = TakePart(&rest, ';');
        SavedFx saved;
        for (std::string_view* field :
             {&saved.guid, &saved.state, &saved.hasActiveChanges, &saved.renamed, &saved.activeChanges})
        {
            if (!entry.empty())
            {
                *field = TakePart(&entry, ',');
                saved.fieldCount++;
            }
        }
        if (saved.fieldCount >= 3)
        {
            project->savedFxs.push_back(saved);
        }
    }
    std::sort(project->savedFxs.begin(), project->savedFxs.end(), IsBefore);
}

static void LoadFxState(Project* project)
{
    char buffer[64] = "";
    GetProjExtState(project->handle, STATE_SECTION, "reallm_format", buffer, sizeof(buffer));
    project->hasFormat = buffer[0] != '\0';
    GetProjExtState(project->handle, STATE_SECTION, "reallm_sz", buffer, sizeof(buffer));
    project->hasOldState = !project->hasFormat && buffer[0] != '\0';
    LoadSavedText(project);
    ReadSavedFxs(project);

    bool isStarted = knownProjects[FindOrAddKnownProject(project->handle)].isStarted;
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx* fx = &project->fxs[i];
        std::string_view guid = fx->guid;
        std::vector<SavedFx>::iterator next =
            std::upper_bound(project->savedFxs.begin(), project->savedFxs.end(), guid, IsGuidBefore);
        if (next != project->savedFxs.begin() && (next - 1)->guid == guid)
        {
            LoadFxEntry(*(next - 1), isStarted, fx);
        }
        else if (StartsWith(fx->name.c_str(), DISABLED_PREFIX))
        {
            // ReaLlm disabled it, but a copy or a redo is not in the saved state.
            fx->activeChanges = DescribeParameterChanges(fx->name);
            if (!fx->enabled && HasOriginalValues(*fx))
            {
                fx->activeChanges.clear();
            }
            fx->controlled = !fx->enabled || !fx->activeChanges.empty();
            fx->renamed = true;
        }
    }
}

static void SaveFxState(Project* project, bool monitoring)
{
    textToSave.clear();
    for (int i = 0; i < project->fxCount; i++)
    {
        const Fx& fx = project->fxs[i];
        if (!fx.controlled || (!monitoring && !fx.enabled))
        {
            continue;
        }
        if (!textToSave.empty())
        {
            textToSave += ';';
        }
        const char* state = fx.safe ? SAVED_SAFE : SAVED_DISABLED;
        if (!monitoring)
        {
            state = SAVED_KEPT;
        }
        textToSave += fx.guid;
        textToSave += ',';
        textToSave += state;
        textToSave += fx.activeChanges.empty() ? ",0" : ",1";
        textToSave += fx.renamed ? ",1," : ",0,";
        textToSave += fx.activeChanges;
    }
    if (textToSave != project->savedText)
    {
        SetProjExtState(project->handle, STATE_SECTION, "reallm", textToSave.c_str());
        SetProjExtState(project->handle, STATE_SECTION, "reallm_sz", std::to_string(textToSave.size()).c_str());
    }
    if (!project->hasOldState && !project->hasFormat)
    {
        SetProjExtState(project->handle, STATE_SECTION, "reallm_format", "2");
    }
}

// Reading a project -----------------------------------------------------------------------------

static bool IsTrackBefore(const TrackIndex& first, const TrackIndex& second)
{
    return (UINT_PTR)first.track < (UINT_PTR)second.track;
}

// Returns -1 when the track is not in the project.
static int FindTrack(const Project& project, MediaTrack* track)
{
    TrackIndex wanted = {track, 0};
    std::vector<TrackIndex>::const_iterator found =
        std::lower_bound(project.trackIndices.begin(), project.trackIndices.end(), wanted, IsTrackBefore);
    return found != project.trackIndices.end() && found->track == track ? found->index : -1;
}

static void AddLink(int fromTrack, MediaTrack* toTrack, Project* project)
{
    int toIndex = FindTrack(*project, toTrack);
    if (toIndex >= 0)
    {
        project->network.addLink(fromTrack, toIndex);
    }
}

static void ReadSends(int trackIndex, Project* project)
{
    MediaTrack* track = project->tracks[trackIndex].handle;
    for (int i = 0; i < GetTrackNumSends(track, 0); i++)
    {
        if (GetTrackSendInfo_Value(track, 0, i, "B_MUTE") != 0)
        {
            continue;
        }
        // REAPER returns the pointer as a number.
        UINT_PTR destination = (UINT_PTR)GetTrackSendInfo_Value(track, 0, i, "P_DESTTRACK");
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        AddLink(trackIndex, (MediaTrack*)destination, project);
    }

    MediaTrack* master = GetMasterTrack(project->handle);
    if (track == master || !*(bool*)GetSetMediaTrackInfo(track, "B_MAINSEND", nullptr))
    {
        return;
    }
    MediaTrack* parent = (MediaTrack*)GetSetMediaTrackInfo(track, "P_PARTRACK", nullptr);
    AddLink(trackIndex, parent ? parent : master, project);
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

// Sets every field, since the memory can have another fx from an earlier call.
static void ReadFx(MediaTrack* track, int index, Project* project)
{
    Fx* fx = AddItem(&project->fxs, &project->fxCount);
    fx->project = project->handle;
    fx->track = track;
    fx->index = index;
    GetFxGuid(track, index, fx->guid);

    char name[TEXT_SIZE] = "";
    TrackFX_GetFXName(track, index, name, TEXT_SIZE);
    fx->name = name;

    fx->enabled = TrackFX_GetEnabled(track, index);
    fx->safeByName = false;
    for (int i = 0; i < safeFxNameCount; i++)
    {
        if (strstr(SkipPrefix(name), safeFxNames[i].c_str()))
        {
            fx->safeByName = true;
        }
    }
    fx->overLimit = false;
    fx->isSettling = false;
    fx->isUndecided = false;
    fx->action = FX_KEEP;
    fx->controlled = false;
    fx->safe = false;
    fx->renamed = false;
    fx->activeChanges.clear();
}

static void AddTrack(MediaTrack* handle, Project* project)
{
    int index = (int)project->tracks.size();
    project->tracks.emplace_back();
    project->tracks[index].handle = handle;
    project->trackIndices.push_back({handle, index});
}

static void ReadTrack(int index, Project* project)
{
    Track* track = &project->tracks[index];
    track->firstFx = project->fxCount;
    for (int i = 0; i < TrackFX_GetCount(track->handle); i++)
    {
        ReadFx(track->handle, i, project);
    }
    if (track->handle == GetMasterTrack(project->handle))
    {
        for (int i = 0; i < TrackFX_GetRecCount(track->handle); i++)
        {
            ReadFx(track->handle, i + MONITORING_FX_OFFSET, project);
        }
    }
    track->fxCount = project->fxCount - track->firstFx;

    ReadSends(index, project);
    if (IsInput(track->handle))
    {
        project->inputs.push_back(index);
    }
    if (HasHardwareOutput(track->handle))
    {
        project->outputs.push_back(index);
    }
}

static void ReadProject(ReaProject* handle, Project* project)
{
    project->handle = handle;
    project->tracks.clear();
    project->trackIndices.clear();
    project->fxCount = 0;
    project->inputs.clear();
    project->outputs.clear();
    for (int i = 0; i < CountTracks(handle); i++)
    {
        AddTrack(GetTrack(handle, i), project);
    }
    AddTrack(GetMasterTrack(handle), project);
    std::sort(project->trackIndices.begin(), project->trackIndices.end(), IsTrackBefore);

    project->network.reset((int)project->tracks.size());
    for (int i = 0; i < (int)project->tracks.size(); i++)
    {
        ReadTrack(i, project);
    }
    LoadFxState(project);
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

// A PDC mode is a number, so its string needs no heap.
static std::string GetChainPdcMode(MediaTrack* track)
{
    if (reaperVersion < VERSION_CHAIN_PDC)
    {
        return CHAIN_PDC_CLASSIC;
    }
    char mode[TEXT_SIZE] = "";
    if (reaperVersion >= VERSION_READ_PDC_MODE)
    {
        GetFxConfig(track, 0, "chain_pdc_mode", mode);
    }
    return mode[0] ? mode : CHAIN_PDC_DEFAULT;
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
    CopyText(mode.c_str(), buffer, TEXT_SIZE);
    GetSetMediaTrackInfo_String(track, TRACK_PDC_MODE, buffer, true);
}

static void FindSettlingFx(Project* project)
{
    double now = time_precise();
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        int index = 0;
        while (index < (int)changeTimes.size() && strcmp(fx.guid, changeTimes[index].guid) != 0)
        {
            index++;
        }
        bool isKnown = index < (int)changeTimes.size();
        if (!fx.enabled || fx.activeChanges.empty())
        {
            if (isKnown)
            {
                changeTimes[index] = changeTimes.back();
                changeTimes.pop_back();
            }
            continue;
        }
        if (!isKnown)
        {
            ChangeTime changeTime = {"", now};
            CopyText(fx.guid, changeTime.guid, sizeof(changeTime.guid));
            changeTimes.push_back(changeTime);
        }
        fx.isSettling = now - changeTimes[index].time < LATENCY_SETTLE_SECONDS;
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

        char latencyText[TEXT_SIZE] = "";
        GetFxConfig(fx.track, fx.index, "pdc", latencyText);
        int fxLatency = (int)strtol(latencyText, nullptr, 10);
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

    for (int i = (int)replacedPdcModes.size() - 1; i >= 0; i--)
    {
        if (replacedPdcModes[i].project == project->handle)
        {
            int trackIndex = FindTrack(*project, replacedPdcModes[i].track);
            if (trackIndex >= 0)
            {
                project->tracks[trackIndex].lastPdcMode = replacedPdcModes[i].mode;
            }
            std::swap(replacedPdcModes[i], replacedPdcModes.back());
            replacedPdcModes.pop_back();
        }
    }
    for (const Track& track : project->tracks)
    {
        if (TrackFX_GetCount(track.handle) == 0)
        {
            continue; // the mode belongs to the fx chain
        }

        std::string replacedMode = GetReplacedPdcMode(track.handle);
        if (!track.monitored && replacedMode.empty() && track.lastPdcMode.empty())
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
        if (isIgnored && replacedMode.empty() && !track.lastPdcMode.empty())
        {
            replacedMode = track.lastPdcMode;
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
                replacedPdcModes.emplace_back();
                replacedPdcModes.back().project = project->handle;
                replacedPdcModes.back().track = track.handle;
                replacedPdcModes.back().mode = replacedMode;
            }
        }
        else if (!replacedMode.empty())
        {
            if (isIgnored)
            {
                SetChainPdcMode(track.handle, replacedMode);
            }
            SetReplacedPdcMode(track.handle, "");
            KnownProject& known = knownProjects[FindOrAddKnownProject(project->handle)];
            known.hasPdcRestoreCount = true;
            known.pdcRestoreCount = GetProjectStateChangeCount(project->handle);
        }
    }
}

// Disabling and restoring fx --------------------------------------------------------------------

// The prefix marks the fx that ReaLlm disabled, also in the undo history. Renaming adds no undo
// step.
static void AddPrefix(Fx* fx)
{
    char name[TEXT_SIZE] = "";
    GetFxConfig(fx->track, fx->index, "renamed_name", name);
    if (!name[0])
    {
        GetFxConfig(fx->track, fx->index, "fx_name", name);
    }
    if (!StartsWith(name, DISABLED_PREFIX))
    {
        char newName[sizeof(DISABLED_PREFIX) + TEXT_SIZE] = "";
        snprintf(newName, sizeof(newName), DISABLED_PREFIX "%s", name);
        TrackFX_SetNamedConfigParm(fx->track, fx->index, "renamed_name", newName);
    }
    // REAPER before 6.79 cannot rename fx.
    GetFxConfig(fx->track, fx->index, "renamed_name", name);
    fx->renamed = StartsWith(name, DISABLED_PREFIX);
}

static void RemovePrefix(Fx* fx)
{
    fx->renamed = false;
    char name[TEXT_SIZE] = "";
    GetFxConfig(fx->track, fx->index, "renamed_name", name);
    if (!StartsWith(name, DISABLED_PREFIX))
    {
        return;
    }
    const char* ownName = name + strlen(DISABLED_PREFIX);
    char originalName[TEXT_SIZE] = "";
    GetFxConfig(fx->track, fx->index, "fx_name", originalName);
    bool isOriginal = strcmp(ownName, originalName) == 0;
    TrackFX_SetNamedConfigParm(fx->track, fx->index, "renamed_name", isOriginal ? "" : ownName);
}

static void ApplyParameterChanges(Fx* fx, bool disable)
{
    const char* position = fx->activeChanges.c_str();
    ParameterChange change = {};
    while (ReadParameterChange(&position, &change))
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
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        bool hasPrefix = StartsWith(fx.name.c_str(), DISABLED_PREFIX);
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
static void DescribeFxActions(const Project& project, std::string* text)
{
    text->clear();
    for (int i = 0; i < project.fxCount; i++)
    {
        const Fx& fx = project.fxs[i];
        if (fx.action == FX_DISABLE || fx.action == FX_RESTORE)
        {
            *text += fx.guid;
            *text += std::to_string(fx.action);
        }
    }
}

// Returns false when an fx was deleted or moved, or the project closed, meanwhile.
static bool ApplyFxActions(Project* project, bool needsUndoStep)
{
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        if (fx.action == FX_ADD_PREFIX)
        {
            AddPrefix(&fx);
        }
        else if (fx.action == FX_REMOVE_PREFIX)
        {
            RemovePrefix(&fx);
        }
    }
    DescribeFxActions(*project, &fxActions);
    if (fxActions.empty() && !needsUndoStep)
    {
        return true;
    }

    Undo_BeginBlock2(project->handle);
    PreventUIRefresh(1);
    int automationOverride = GetGlobalAutomationOverride();
    SetGlobalAutomationOverride(AUTOMATION_OVERRIDE_TRIM_READ);
    bool areAllInPlace = true;
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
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
    static int cycles = 0;

    const char* nextRedo = Undo_CanRedo2(project.handle);
    bool isStarted = knownProjects[FindOrAddKnownProject(project.handle)].isStarted;
    if (!isStarted || !nextRedo || strcmp(nextRedo, UNDO_STEP) != 0)
    {
        waitingProject = nullptr;
        return false;
    }

    DescribeFxActions(project, &fxActions);
    int newStateCount = GetProjectStateChangeCount(project.handle);
    if (waitingProject != project.handle || stateCount != newStateCount)
    {
        waitingProject = project.handle;
        stateCount = newStateCount;
        cycles = 0;
    }
    for (int i = 0; i < project.fxCount; i++)
    {
        if (project.fxs[i].isSettling)
        {
            cycles = 0;
        }
    }
    cycles++;
    if (cycles <= UNDO_SETTLE_CYCLES)
    {
        undoneActions = fxActions;
    }
    return fxActions == undoneActions;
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

    Project* project = &updatedProject;
    ReadProject(GetCurrentProject(), project);
    FindSettlingFx(project);
    project->network.sortBetween(project->inputs, project->outputs, &project->monitoredTracks);
    const NetworkLinks& links = project->network.linksFrom;
    for (int trackIndex : project->monitoredTracks)
    {
        Track& track = project->tracks[trackIndex];
        track.monitored = true;
        int latency = MarkFxOverLimit(&track, blockSize, project);
        for (int i = links.firstLinks[trackIndex]; i >= 0; i = links.links[i].next)
        {
            Track& nextTrack = project->tracks[links.links[i].node];
            nextTrack.inputLatency = std::max(nextTrack.inputLatency, latency);
            nextTrack.isSettling = nextTrack.isSettling || track.isSettling;
        }
    }
    UpdateChainPdcModes(project);
    ChooseFxActions(project, true);
    if (UpdateRedoWait(*project))
    {
        return;
    }
    ApplyFxActions(project, false);
    if (!IsOpen(project->handle))
    {
        return;
    }
    SaveFxState(project, true);
    KnownProject& known = knownProjects[FindOrAddKnownProject(project->handle)];
    known.isStarted = true;
    known.isRestored = false;
}

// Returns true when the last change was an undo or a redo. A new step leaves nothing to redo.
static bool CheckProjectState(ReaProject* handle, KnownProject* project)
{
    const char* undoStep = Undo_CanUndo2(handle);
    const char* redoStep = Undo_CanRedo2(handle);
    bool isRedone = undoStep && project->isRestored && project->nextRedo == undoStep;
    project->isRestored = true;
    project->stateCount = GetProjectStateChangeCount(handle);
    project->nextRedo = redoStep ? redoStep : "";
    return redoStep || isRedone;
}

// Returns false when an fx was deleted or moved, or the project closed, meanwhile.
static bool RestoreProject(ReaProject* handle)
{
    ReadProject(handle, &updatedProject);
    UpdateChainPdcModes(&updatedProject);
    ChooseFxActions(&updatedProject, false);
    // The last undo step must not have PDC modes that ReaLlm set. Keep steps that can be redone.
    const KnownProject& known = knownProjects[FindOrAddKnownProject(handle)];
    bool needsUndoStep = !Undo_CanRedo2(handle)
                      && known.hasPdcRestoreCount
                      && known.pdcRestoreCount == GetProjectStateChangeCount(handle);
    if (!ApplyFxActions(&updatedProject, needsUndoStep))
    {
        return false; // the saved state still tells which fx to restore
    }
    SaveFxState(&updatedProject, false);
    return true;
}

// Needs no audio device, since the user can turn ReaLlm off while audio is stopped.
static void RestoreAllProjects()
{
    // Listed first, since closing a tab moves the ones after it.
    projectsToRestore.clear();
    for (int i = 0; ReaProject* handle = EnumProjects(i, nullptr, 0); i++)
    {
        projectsToRestore.push_back(handle);
    }
    for (ReaProject* handle : projectsToRestore)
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
            CheckProjectState(handle, &knownProjects[FindOrAddKnownProject(handle)]);
        }
    }
}

static bool IsEnabledByTrackState(const Fx& fx)
{
    bool hasUndo = fx.index < MONITORING_FX_OFFSET;
    return hasUndo && fx.controlled && !fx.enabled && fx.activeChanges.empty();
}

// Every other way to enable an fx adds an undo step, and discards the steps that the user can redo.
// The state of a track can be many megabytes long, so this changes it in place.
static void EnableFxInTrackState(const Track& track, const Project& project)
{
    char* state = GetSetObjectState2(track.handle, nullptr, false);
    if (!state)
    {
        return;
    }
    int depth = 0;
    int fxIndex = 0;
    bool isInFxChain = false;
    for (char* line = state; *line;)
    {
        char* start = line + strspn(line, " ");
        if (*start == '<')
        {
            depth++;
            if (depth == 2)
            {
                isInFxChain = strncmp(start, "<FXCHAIN", 8) == 0 && (start[8] == ' ' || start[8] == '\n' || !start[8]);
            }
        }
        else if (*start == '>')
        {
            depth--;
        }
        else if (depth == 2 && isInFxChain && strncmp(start, "BYPASS ", 7) == 0)
        {
            if (fxIndex < track.fxCount
                && IsEnabledByTrackState(project.fxs[track.firstFx + fxIndex])
                && start[7]
                && start[7] != '\n')
            {
                start[7] = '0';
            }
            fxIndex++;
        }
        line = start + strcspn(start, "\n");
        line += *line ? 1 : 0;
    }
    SetTrackStateChunk(track.handle, state, true);
    FreeHeapPtr(state);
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
    ReaProject* handle = GetCurrentProject();
    int knownIndex = FindOrAddKnownProject(handle);
    if (!knownProjects[knownIndex].isRestored
        || knownProjects[knownIndex].stateCount == GetProjectStateChangeCount(handle))
    {
        return;
    }
    bool isUndoOrRedo = CheckProjectState(handle, &knownProjects[knownIndex]);

    Project* project = &updatedProject;
    ReadProject(handle, project);
    for (const Track& track : project->tracks)
    {
        bool mustEnable = false;
        for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
        {
            mustEnable = mustEnable || IsEnabledByTrackState(project->fxs[i]);
        }
        if (mustEnable && IsInProject(handle, track.handle))
        {
            EnableFxInTrackState(track, *project);
        }
    }
    // Restoring a parameter value adds an undo step. The prefix stays as a sign of a changed value.
    for (int i = 0; i < project->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        if (StartsWith(fx.name.c_str(), DISABLED_PREFIX) && fx.activeChanges.empty() && IsInPlace(fx))
        {
            RemovePrefix(&fx);
        }
    }
    RestorePdcModesAfterUndo(*project, isUndoOrRedo);
}

// A project that is opened can get the handle of an earlier one. It keeps its fx as saved.
static void OnLoadProjectState(bool isUndo, project_config_extension_t* /*extension*/) REALTIME_CHECKED
{
    if (isUndo)
    {
        return;
    }
    ReaProject* handle = GetCurrentProjectInLoadSave();
    KnownProject& known = knownProjects[FindOrAddKnownProject(handle)];
    known.isStarted = false;
    known.isRestored = false;
    known.hasPdcRestoreCount = false;
    for (int i = (int)replacedPdcModes.size() - 1; i >= 0; i--)
    {
        if (replacedPdcModes[i].project == handle)
        {
            std::swap(replacedPdcModes[i], replacedPdcModes.back());
            replacedPdcModes.pop_back();
        }
    }
}

// REAPER requires the next two.
static bool OnLoadProjectLine(
    const char* /*line*/,
    ProjectStateContext* /*context*/,
    bool /*isUndo*/,
    project_config_extension_t* /*extension*/
) REALTIME_CHECKED
{
    return false;
}

static void OnSaveProject(
    ProjectStateContext* /*context*/,
    bool /*isUndo*/,
    project_config_extension_t* /*extension*/
) REALTIME_CHECKED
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
    ReadProject(GetCurrentProject(), &updatedProject);
    for (int i = 0; i < updatedProject.fxCount; i++)
    {
        if (updatedProject.fxs[i].safe)
        {
            updatedProject.fxs[i].controlled = false;
        }
    }
    SaveFxState(&updatedProject, true);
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

static void OnTimer() REALTIME_CHECKED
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

static int OnToggleActionState(int command) REALTIME_CHECKED
{
    if (command != commandId)
    {
        return -1;
    }
    return isOn ? 1 : 0;
}

static bool OnAction(
    KbdSectionInfo* /*section*/,
    int command,
    int val,
    int /*valhw*/,
    int /*relmode*/,
    HWND /*hwnd*/
) REALTIME_CHECKED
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
    for (int i = 0; i < knownProjectCount; i++)
    {
        knownProjects[i].isStarted = false;
        knownProjects[i].isRestored = knownProjects[i].isRestored && !isOn;
    }
    if (!isOn)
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

static void Do() REALTIME_CHECKED
{
    RunCycle();
}

static const char* defstring_SetPdcLimit =
    "void\0double\0pdc_factor\0"
    "Set pdc limit as factor of audio buffer size. Applies to all projects until REAPER quits.";

static void SetPdcLimit(double limit) REALTIME_CHECKED
{
    double factor = std::abs(limit);
    if (factor >= 0.) // a script can also pass something that is not a number
    {
        pdcFactor = std::min(factor, MAX_PDC_FACTOR);
    }
}

static const char* defstring_SetMonitoringFX =
    "void\0bool\0enable\0Set to include MonitoringFX. In REAPER land this "
    "means "
    "the fx on the master track record fx chain. Indexed as fx# + 0x1000000, "
    "0-based. Applies to all projects until REAPER quits.";

static void SetMonitoringFX(bool enable) REALTIME_CHECKED
{
    includeMonitoringFx = enable;
}

static const char* defstring_SetClearSafe =
    "void\0bool\0clear_manually_safed_fx\0"
    "Set clear safe. Set clear_manually_safed_fx = true to clear manually safed fx in the current "
    "project, or false to clear the fx names set with Llm_SetSafed.";

static void SetClearSafe(bool clearManuallySafedFx) REALTIME_CHECKED
{
    if (!clearManuallySafedFx)
    {
        safeFxNameCount = 0;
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

static void SetParameterChange(const char* fxName, int parameterIndex, double val1, double val2) REALTIME_CHECKED
{
    if (parameterIndex == CLEAR_ALL_PARAMETER_CHANGES)
    {
        parameterChangeCount = 0;
        return;
    }
    bool isInRange = std::abs(val1) <= MAX_PARAMETER_VALUE && std::abs(val2) <= MAX_PARAMETER_VALUE;
    if (!fxName || !isInRange)
    {
        return;
    }

    const char* name = SkipPrefix(fxName);
    for (int i = 0; i < parameterChangeCount; i++)
    {
        ParameterChange& change = parameterChanges[i].change;
        if (parameterChanges[i].fxName != name || change.parameterIndex != parameterIndex)
        {
            continue;
        }
        // Keep its place, since fx whose changes read differently get the original values first.
        change.val1 = val1;
        change.val2 = val2;
        if (val1 == val2)
        {
            parameterChangeCount--;
            for (int j = i; j < parameterChangeCount; j++)
            {
                std::swap(parameterChanges[j], parameterChanges[j + 1]);
            }
        }
        return;
    }
    if (val1 != val2)
    {
        FxParameterChange* added = AddItem(&parameterChanges, &parameterChangeCount);
        added->fxName = name;
        added->change = {parameterIndex, val1, val2};
    }
}

static const char* defstring_SetKeepPdc =
    "void\0bool\0enable\0"
    "Set keep pdc. By default, tracks with fx ignore PDC while they are on a monitored route. Set "
    "enable = true to leave their PDC mode alone. The limit then counts latency in whole audio "
    "buffers, as REAPER does. Applies to all projects until REAPER quits.";

static void SetKeepPdc(bool enable) REALTIME_CHECKED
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

static void AppendDisabledFx(const Track& track, const Project& project, std::string* text)
{
    char separator = ':';
    for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
    {
        const Fx& fx = project.fxs[i];
        if (fx.index >= MONITORING_FX_OFFSET && !includeMonitoringFx)
        {
            continue;
        }
        if (fx.controlled && !fx.safe)
        {
            *text += separator;
            *text += std::to_string(fx.index + 1);
            separator = '.';
        }
    }
}

// Scripts can pass any track, also one of another project.
static void ReplaceTracks(MediaTrack* track, const Project& project, std::vector<int>* tracks)
{
    tracks->clear();
    int index = FindTrack(project, track);
    if (index >= 0)
    {
        tracks->push_back(index);
    }
}

static void GetPaths(
    bool includeFx,
    MediaTrack* startInOptional,
    MediaTrack* endInOptional,
    char* pathStringOut,
    int pathStringSize
) REALTIME_CHECKED
{
    Project* project = &queriedProject;
    ReadProject(GetCurrentProject(), project);
    if (startInOptional)
    {
        ReplaceTracks(startInOptional, *project, &project->inputs);
    }
    if (endInOptional)
    {
        ReplaceTracks(endInOptional, *project, &project->outputs);
    }

    // Every path takes at least two characters, so more paths would not fit.
    int maxPathCount = (std::max(pathStringSize, 0) / 2) + 1;
    foundPaths.nodes.clear();
    foundPaths.ends.clear();
    for (int input : project->inputs)
    {
        for (int output : project->outputs)
        {
            project->network.findPaths(input, output, maxPathCount, &foundPaths);
        }
    }

    resultText.clear();
    int position = 0;
    for (int end : foundPaths.ends)
    {
        const char* separator = resultText.empty() ? "" : ";";
        for (; position < end; position++)
        {
            const Track& track = project->tracks[foundPaths.nodes[position]];
            resultText += separator;
            resultText += std::to_string((int)GetMediaTrackInfo_Value(track.handle, "IP_TRACKNUMBER"));
            if (includeFx)
            {
                AppendDisabledFx(track, *project, &resultText);
            }
            separator = ",";
        }
    }
    CopyText(resultText.c_str(), pathStringOut, pathStringSize);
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

static void GetSafed(char* safeStringOut, int safeStringSize) REALTIME_CHECKED
{
    ReadProject(GetCurrentProject(), &queriedProject);
    resultText.clear();
    for (int i = 0; i < queriedProject.fxCount; i++)
    {
        const Fx& fx = queriedProject.fxs[i];
        if (!fx.safe && !fx.safeByName)
        {
            continue;
        }
        if (!resultText.empty())
        {
            resultText += ';';
        }
        resultText += std::to_string((int)GetMediaTrackInfo_Value(fx.track, "IP_TRACKNUMBER"));
        resultText += ':';
        resultText += std::to_string(fx.index + 1);
    }
    for (int i = 0; i < safeFxNameCount; i++)
    {
        resultText += '|';
        resultText += safeFxNames[i];
    }
    CopyText(resultText.c_str(), safeStringOut, safeStringSize);
}

static const char* defstring_SetSafed =
    "void\0const char*,bool\0"
    "fx_name,isSet"
    "\0"
    "Set safed. Set isSet = true to safe fx name. Set isSet = false to unsafe fx name. fx_name "
    "matches any part of the fx name and is case-sensitive. Applies to all projects until REAPER "
    "quits.";

static void SetSafed(const char* fxName, bool isSet) REALTIME_CHECKED
{
    if (!fxName)
    {
        return;
    }
    const char* name = SkipPrefix(fxName);
    int index = 0;
    while (index < safeFxNameCount && safeFxNames[index] != name)
    {
        index++;
    }
    bool wasSet = index < safeFxNameCount;
    if (isSet && !wasSet)
    {
        *AddItem(&safeFxNames, &safeFxNameCount) = name;
    }
    else if (!isSet && wasSet)
    {
        std::swap(safeFxNames[index], safeFxNames[--safeFxNameCount]);
    }
}

static const char* defstring_GetVersion =
    "void\0int*,int*,int*,int*,char*,int\0"
    "majorOut,minorOut,patchOut,buildOut,commitOut,commitOut_sz"
    "\0"
    "Get version. Returns the version of the plugin as integers and the commit "
    "hash as a string. The string is truncated to commitOut_sz.";

static void
GetVersion(int* majorOut, int* minorOut, int* patchOut, int* buildOut, char* commitOut, int commitSize) REALTIME_CHECKED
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
    CopyText(REALLM_VERSION_COMMIT, commitOut, commitSize);
}

#define REGISTER_API(name)                                                    \
    do                                                                        \
    {                                                                         \
        plugin_register("API_Llm_" #name, (void*)(name));                     \
        plugin_register("APIdef_Llm_" #name, (void*)defstring_##name);        \
        plugin_register("APIvararg_Llm_" #name, (void*)REASCRIPT_CALL(name)); \
    } while (0)

static void ReserveProject(Project* project)
{
    project->savedText.reserve(RESERVED_TEXT_SIZE);
    project->savedFxs.reserve(RESERVED_FX_COUNT);
    project->tracks.reserve(RESERVED_TRACK_COUNT);
    project->trackIndices.reserve(RESERVED_TRACK_COUNT);
    project->fxs.resize(RESERVED_FX_COUNT);
    for (Fx& fx : project->fxs)
    {
        fx.name.reserve(RESERVED_NAME_SIZE);
        fx.activeChanges.reserve(RESERVED_NAME_SIZE);
    }
    project->network.reserve(RESERVED_TRACK_COUNT, RESERVED_LINK_COUNT);
    project->inputs.reserve(RESERVED_TRACK_COUNT);
    project->outputs.reserve(RESERVED_TRACK_COUNT);
    project->monitoredTracks.reserve(RESERVED_TRACK_COUNT);
}

// What REAPER calls must not use the heap.
static void ReserveMemory()
{
    ReserveProject(&updatedProject);
    ReserveProject(&queriedProject);
    knownProjects.resize(RESERVED_PROJECT_COUNT);
    for (KnownProject& project : knownProjects)
    {
        project.nextRedo.reserve(RESERVED_NAME_SIZE);
    }
    safeFxNames.resize(RESERVED_NAME_COUNT);
    for (std::string& name : safeFxNames)
    {
        name.reserve(RESERVED_NAME_SIZE);
    }
    parameterChanges.resize(RESERVED_NAME_COUNT);
    for (FxParameterChange& change : parameterChanges)
    {
        change.fxName.reserve(RESERVED_NAME_SIZE);
    }
    replacedPdcModes.reserve(RESERVED_TRACK_COUNT);
    changeTimes.reserve(RESERVED_FX_COUNT);
    describedChanges.reserve(RESERVED_TEXT_SIZE);
    fxActions.reserve(RESERVED_TEXT_SIZE);
    undoneActions.reserve(RESERVED_TEXT_SIZE);
    textToSave.reserve(RESERVED_TEXT_SIZE);
    resultText.reserve(RESERVED_TEXT_SIZE);
    foundPaths.nodes.reserve(RESERVED_LINK_COUNT);
    foundPaths.ends.reserve(RESERVED_LINK_COUNT);
    projectsToRestore.reserve(RESERVED_PROJECT_COUNT);
}

void Register()
{
    ReserveMemory();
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
