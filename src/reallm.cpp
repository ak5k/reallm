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
#include <memory>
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
// What REAPER calls must not use the heap, so the constructors reserve the memory. It grows when this is not enough.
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

// What ReaLlm remembers about a project, which can be closed. So the handle is only compared.
class KnownProject
{
public:
    KnownProject()
    {
        nextRedo.reserve(RESERVED_NAME_SIZE);
    }

    ReaProject* handle{nullptr};
    bool isStarted{false};          // has had a cycle since the last toggle
    bool isRestored{false};         // all its fx were restored when ReaLlm was turned off
    int stateCount{0};              // the state change count when CheckProjectState() last ran
    std::string nextRedo;           // the step that the user could redo at that time
    bool hasPdcRestoreCount{false}; // a track got its own PDC mode back
    int pdcRestoreCount{0};         // the state change count when that last happened
};

// A PDC mode that ReaLlm replaced on a track and has not given back. The handles are only compared
// as well.
class ReplacedPdcMode
{
public:
    ReaProject* project{nullptr};
    MediaTrack* track{nullptr};
    std::string mode; // a number, so it needs no memory of its own
};

class FxParameterChange
{
public:
    FxParameterChange()
    {
        fxName.reserve(RESERVED_NAME_SIZE);
    }

    std::string fxName; // or any part of it
    ParameterChange change{};
};

// When the parameter changes of an fx were first seen
struct ChangeTime
{
    char guid[GUID_SIZE];
    double time;
};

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
    Fx()
    {
        name.reserve(RESERVED_NAME_SIZE);
        activeChanges.reserve(RESERVED_NAME_SIZE);
    }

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
    Project()
    {
        savedText.reserve(RESERVED_TEXT_SIZE);
        savedFxs.reserve(RESERVED_FX_COUNT);
        tracks.reserve(RESERVED_TRACK_COUNT);
        trackIndices.reserve(RESERVED_TRACK_COUNT);
        fxs.resize(RESERVED_FX_COUNT);
        network.reserve(RESERVED_TRACK_COUNT, RESERVED_LINK_COUNT);
        inputs.reserve(RESERVED_TRACK_COUNT);
        outputs.reserve(RESERVED_TRACK_COUNT);
        monitoredTracks.reserve(RESERVED_TRACK_COUNT);
    }

    ReaProject* handle{nullptr};
    bool hasOldState{false}; // saved by ReaLlm 0.8 or older
    bool hasFormat{false};
    std::string savedText;
    std::vector<SavedFx> savedFxs;        // by GUID
    std::vector<Track> tracks;            // the master is the last one
    std::vector<TrackIndex> trackIndices; // by track
    std::vector<Fx> fxs;                  // the first fxCount ones are in use, and the others keep their memory
    int fxCount{0};
    Network network;         // its nodes are the indices of the tracks
    std::vector<int> inputs; // these three also hold indices of tracks
    std::vector<int> outputs;
    std::vector<int> monitoredTracks;
};

// All that ReaLlm keeps between the calls from REAPER. Of the lists with a count, the first ones are in use, and the
// others keep their memory.
class State
{
public:
    State()
    {
        knownProjects.resize(RESERVED_PROJECT_COUNT);
        replacedPdcModes.reserve(RESERVED_TRACK_COUNT);
        safeFxNames.resize(RESERVED_NAME_COUNT);
        for (std::string& name : safeFxNames)
        {
            name.reserve(RESERVED_NAME_SIZE);
        }
        parameterChanges.resize(RESERVED_NAME_COUNT);
        changeTimes.reserve(RESERVED_FX_COUNT);
        projectsToRestore.reserve(RESERVED_PROJECT_COUNT);
        describedChanges.reserve(RESERVED_TEXT_SIZE);
        fxActions.reserve(RESERVED_TEXT_SIZE);
        undoneActions.reserve(RESERVED_TEXT_SIZE);
        textToSave.reserve(RESERVED_TEXT_SIZE);
        foundPaths.nodes.reserve(RESERVED_LINK_COUNT);
        foundPaths.ends.reserve(RESERVED_LINK_COUNT);
        resultText.reserve(RESERVED_TEXT_SIZE);
    }

    int commandId{0};
    int reaperVersion{0};
    int ticks{0}; // of the timer
    bool isOn{false};

    // A call into REAPER can call ReaLlm again, for example when a plugin shows a message box. Such a
    // call must not change the same fx, so what it asks for is done when the outer call ends.
    bool isBusy{false};
    bool isRestoreDue{false};
    bool isClearSafeDue{false};

    // What scripts set
    double pdcFactor{1.0};
    bool includeMonitoringFx{false};
    bool keepPdc{false};
    std::vector<std::string> safeFxNames;
    int safeFxNameCount{0};
    std::vector<FxParameterChange> parameterChanges;
    int parameterChangeCount{0};

    std::vector<KnownProject> knownProjects;
    int knownProjectCount{0};
    std::vector<ReplacedPdcMode> replacedPdcModes;
    std::vector<ChangeTime> changeTimes;

    // For UpdateRedoWait()
    ReaProject* waitingProject{nullptr}; // only compared, since it can be closed
    int waitingStateCount{0};            // changes with every undo, but not without an undo step
    int waitingCycles{0};
    std::string undoneActions;

    // Only for the outer call, while isBusy is set
    Project updatedProject;
    std::vector<ReaProject*> projectsToRestore;
    std::string fxActions;
    std::string textToSave;

    // For scripts that ask for paths or safe fx, also during the outer call
    Project queriedProject;
    bool isQuerying{false};
    NetworkPaths foundPaths;
    std::string resultText;

    std::string describedChanges; // only until the next call of DescribeParameterChanges()
};

// Register() makes it, before REAPER can call anything else.
static std::unique_ptr<State> state;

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
    for (int i = 0; i < state->knownProjectCount; i++)
    {
        if (state->knownProjects[i].handle == handle)
        {
            return i;
        }
    }
    AddItem(&state->knownProjects, &state->knownProjectCount)->handle = handle;
    return state->knownProjectCount - 1;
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
    state->describedChanges.clear();
    const char* name = SkipPrefix(fxName.c_str());
    for (int i = 0; i < state->parameterChangeCount; i++)
    {
        if (strstr(name, state->parameterChanges[i].fxName.c_str()))
        {
            AppendParameterChange(state->parameterChanges[i].change, &state->describedChanges);
        }
    }
    return state->describedChanges;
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
    std::string_view savedState = saved.state;
    // A safe fx has no prefix, so an undo brought back the time before the user made it safe.
    bool wasRenamed = saved.fieldCount <= 3 || saved.renamed == "1";
    if (savedState != SAVED_DISABLED && !fx->enabled && hasPrefix && !wasRenamed)
    {
        savedState = SAVED_DISABLED;
    }

    // A project that was saved while ReaLlm was on can be opened again while it is off.
    bool isKept = savedState == SAVED_KEPT || (savedState == SAVED_SAFE && !isStarted);
    if (isKept && !fx->enabled)
    {
        return; // the user disabled it while ReaLlm was off
    }

    // While it is disabled, the prefix shows whether the user can have removed it.
    bool renamed = saved.fieldCount > 3 && fx->enabled ? saved.renamed == "1" : hasPrefix;
    if (savedState == SAVED_DISABLED && fx->enabled && renamed && !hasPrefix)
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
    fx->safe = savedState != SAVED_DISABLED || (fx->enabled && fx->activeChanges.empty());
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

    bool isStarted = state->knownProjects[FindOrAddKnownProject(project->handle)].isStarted;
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
    state->textToSave.clear();
    for (int i = 0; i < project->fxCount; i++)
    {
        const Fx& fx = project->fxs[i];
        if (!fx.controlled || (!monitoring && !fx.enabled))
        {
            continue;
        }
        if (!state->textToSave.empty())
        {
            state->textToSave += ';';
        }
        const char* savedState = fx.safe ? SAVED_SAFE : SAVED_DISABLED;
        if (!monitoring)
        {
            savedState = SAVED_KEPT;
        }
        state->textToSave += fx.guid;
        state->textToSave += ',';
        state->textToSave += savedState;
        state->textToSave += fx.activeChanges.empty() ? ",0" : ",1";
        state->textToSave += fx.renamed ? ",1," : ",0,";
        state->textToSave += fx.activeChanges;
    }
    if (state->textToSave != project->savedText)
    {
        SetProjExtState(project->handle, STATE_SECTION, "reallm", state->textToSave.c_str());
        SetProjExtState(project->handle, STATE_SECTION, "reallm_sz", std::to_string(state->textToSave.size()).c_str());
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
    for (int i = 0; i < state->safeFxNameCount; i++)
    {
        if (strstr(SkipPrefix(name), state->safeFxNames[i].c_str()))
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
    return state->keepPdc || state->reaperVersion < VERSION_IGNORE_PDC;
}

// A PDC mode is a number, so its string needs no heap.
static std::string GetChainPdcMode(MediaTrack* track)
{
    if (state->reaperVersion < VERSION_CHAIN_PDC)
    {
        return CHAIN_PDC_CLASSIC;
    }
    char mode[TEXT_SIZE] = "";
    if (state->reaperVersion >= VERSION_READ_PDC_MODE)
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
        while (index < (int)state->changeTimes.size() && strcmp(fx.guid, state->changeTimes[index].guid) != 0)
        {
            index++;
        }
        bool isKnown = index < (int)state->changeTimes.size();
        if (!fx.enabled || fx.activeChanges.empty())
        {
            if (isKnown)
            {
                state->changeTimes[index] = state->changeTimes.back();
                state->changeTimes.pop_back();
            }
            continue;
        }
        if (!isKnown)
        {
            ChangeTime changeTime = {"", now};
            CopyText(fx.guid, changeTime.guid, sizeof(changeTime.guid));
            state->changeTimes.push_back(changeTime);
        }
        fx.isSettling = now - state->changeTimes[index].time < LATENCY_SETTLE_SECONDS;
    }
}

// Returns the latency after this track.
static int MarkFxOverLimit(Track* track, int blockSize, Project* project)
{
    double limit = blockSize * state->pdcFactor; // can be larger than any int
    std::string mode = KeepsPdc() ? GetChainPdcMode(track->handle) : CHAIN_PDC_IGNORE;
    bool isChainBypassed = *(int*)GetSetMediaTrackInfo(track->handle, "I_FXEN", nullptr) == 0;
    int chainLatency = 0;

    for (int i = track->firstFx; i < track->firstFx + track->fxCount; i++)
    {
        Fx& fx = project->fxs[i];
        if (fx.index >= MONITORING_FX_OFFSET && !state->includeMonitoringFx)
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
    if (state->reaperVersion < VERSION_IGNORE_PDC || !GetSetMediaTrackInfo_String)
    {
        return;
    }

    for (int i = (int)state->replacedPdcModes.size() - 1; i >= 0; i--)
    {
        if (state->replacedPdcModes[i].project == project->handle)
        {
            int trackIndex = FindTrack(*project, state->replacedPdcModes[i].track);
            if (trackIndex >= 0)
            {
                project->tracks[trackIndex].lastPdcMode = state->replacedPdcModes[i].mode;
            }
            std::swap(state->replacedPdcModes[i], state->replacedPdcModes.back());
            state->replacedPdcModes.pop_back();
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
        if (state->reaperVersion < VERSION_READ_PDC_MODE)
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
                state->replacedPdcModes.emplace_back();
                state->replacedPdcModes.back().project = project->handle;
                state->replacedPdcModes.back().track = track.handle;
                state->replacedPdcModes.back().mode = replacedMode;
            }
        }
        else if (!replacedMode.empty())
        {
            if (isIgnored)
            {
                SetChainPdcMode(track.handle, replacedMode);
            }
            SetReplacedPdcMode(track.handle, "");
            KnownProject& known = state->knownProjects[FindOrAddKnownProject(project->handle)];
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
    DescribeFxActions(*project, &state->fxActions);
    if (state->fxActions.empty() && !needsUndoStep)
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
    const char* nextRedo = Undo_CanRedo2(project.handle);
    bool isStarted = state->knownProjects[FindOrAddKnownProject(project.handle)].isStarted;
    if (!isStarted || !nextRedo || strcmp(nextRedo, UNDO_STEP) != 0)
    {
        state->waitingProject = nullptr;
        return false;
    }

    DescribeFxActions(project, &state->fxActions);
    int newStateCount = GetProjectStateChangeCount(project.handle);
    if (state->waitingProject != project.handle || state->waitingStateCount != newStateCount)
    {
        state->waitingProject = project.handle;
        state->waitingStateCount = newStateCount;
        state->waitingCycles = 0;
    }
    for (int i = 0; i < project.fxCount; i++)
    {
        if (project.fxs[i].isSettling)
        {
            state->waitingCycles = 0;
        }
    }
    state->waitingCycles++;
    if (state->waitingCycles <= UNDO_SETTLE_CYCLES)
    {
        state->undoneActions = state->fxActions;
    }
    return state->fxActions == state->undoneActions;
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

    Project* project = &state->updatedProject;
    ReadProject(GetCurrentProject(), project);
    FindSettlingFx(project);
    project->network.sortBetween(project->inputs, project->outputs, &project->monitoredTracks);
    const NetworkLinks& links = project->network.linksFrom;
    for (int trackIndex : project->monitoredTracks)
    {
        Track& track = project->tracks[trackIndex];
        track.monitored = true;
        int latency = MarkFxOverLimit(&track, blockSize, project);
        for (int i = links.firstLinks[trackIndex]; i >= 0; i = links.items[i].next)
        {
            Track& nextTrack = project->tracks[links.items[i].node];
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
    KnownProject& known = state->knownProjects[FindOrAddKnownProject(project->handle)];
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
    ReadProject(handle, &state->updatedProject);
    UpdateChainPdcModes(&state->updatedProject);
    ChooseFxActions(&state->updatedProject, false);
    // The last undo step must not have PDC modes that ReaLlm set. Keep steps that can be redone.
    const KnownProject& known = state->knownProjects[FindOrAddKnownProject(handle)];
    bool needsUndoStep = !Undo_CanRedo2(handle)
                      && known.hasPdcRestoreCount
                      && known.pdcRestoreCount == GetProjectStateChangeCount(handle);
    if (!ApplyFxActions(&state->updatedProject, needsUndoStep))
    {
        return false; // the saved state still tells which fx to restore
    }
    SaveFxState(&state->updatedProject, false);
    return true;
}

// Needs no audio device, since the user can turn ReaLlm off while audio is stopped.
static void RestoreAllProjects()
{
    // Listed first, since closing a tab moves the ones after it.
    state->projectsToRestore.clear();
    for (int i = 0; ReaProject* handle = EnumProjects(i, nullptr, 0); i++)
    {
        state->projectsToRestore.push_back(handle);
    }
    for (ReaProject* handle : state->projectsToRestore)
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
            CheckProjectState(handle, &state->knownProjects[FindOrAddKnownProject(handle)]);
        }
    }
}

static bool NeedsEnableInTrackState(const Fx& fx)
{
    bool hasUndo = fx.index < MONITORING_FX_OFFSET;
    return hasUndo && fx.controlled && !fx.enabled && fx.activeChanges.empty();
}

// Every other way to enable an fx adds an undo step, and discards the steps that the user can redo.
// The state of a track can be many megabytes long, so this changes it in place.
static void EnableFxInTrackState(const Track& track, const Project& project)
{
    char* trackState = GetSetObjectState2(track.handle, nullptr, false);
    if (!trackState)
    {
        return;
    }
    int depth = 0;
    int fxIndex = 0;
    bool isInFxChain = false;
    for (char* line = trackState; *line;)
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
                && NeedsEnableInTrackState(project.fxs[track.firstFx + fxIndex])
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
    SetTrackStateChunk(track.handle, trackState, true);
    FreeHeapPtr(trackState);
}

// REAPER applies only what differs between two points of the history, so the track data has to stay
// as the history has it. Without it, a mode that ReaLlm set looks like the user's own.
static void RestorePdcModesAfterUndo(const Project& project, bool isUndoOrRedo)
{
    if (state->reaperVersion < VERSION_IGNORE_PDC || !GetSetMediaTrackInfo_String)
    {
        return;
    }
    bool canReadMode = state->reaperVersion >= VERSION_READ_PDC_MODE;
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
    if (!state->knownProjects[knownIndex].isRestored
        || state->knownProjects[knownIndex].stateCount == GetProjectStateChangeCount(handle))
    {
        return;
    }
    bool isUndoOrRedo = CheckProjectState(handle, &state->knownProjects[knownIndex]);

    Project* project = &state->updatedProject;
    ReadProject(handle, project);
    for (const Track& track : project->tracks)
    {
        bool mustEnable = false;
        for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
        {
            mustEnable = mustEnable || NeedsEnableInTrackState(project->fxs[i]);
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
    KnownProject& known = state->knownProjects[FindOrAddKnownProject(handle)];
    known.isStarted = false;
    known.isRestored = false;
    known.hasPdcRestoreCount = false;
    for (int i = (int)state->replacedPdcModes.size() - 1; i >= 0; i--)
    {
        if (state->replacedPdcModes[i].project == handle)
        {
            std::swap(state->replacedPdcModes[i], state->replacedPdcModes.back());
            state->replacedPdcModes.pop_back();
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
    ReadProject(GetCurrentProject(), &state->updatedProject);
    for (int i = 0; i < state->updatedProject.fxCount; i++)
    {
        if (state->updatedProject.fxs[i].safe)
        {
            state->updatedProject.fxs[i].controlled = false;
        }
    }
    SaveFxState(&state->updatedProject, true);
}

static bool BeginCall()
{
    if (state->isBusy)
    {
        return false;
    }
    state->isBusy = true;
    return true;
}

// Also does what was asked for during the call.
static void EndCall()
{
    while (state->isClearSafeDue || state->isRestoreDue)
    {
        if (state->isClearSafeDue)
        {
            state->isClearSafeDue = false;
            ClearSafeFx();
        }
        else
        {
            state->isRestoreDue = false;
            RestoreAllProjects();
        }
    }
    state->isBusy = false;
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
    state->ticks++;
    if (state->ticks % TICKS_PER_CYCLE != 0)
    {
        return;
    }
    if (state->isOn)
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
    if (command != state->commandId)
    {
        return -1;
    }
    return state->isOn ? 1 : 0;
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
    if (command != state->commandId)
    {
        return false;
    }

    // REAPER runs the action again with 0 when a MIDI button is released.
    if (val == 0)
    {
        return true;
    }

    state->isOn = !state->isOn;
    for (int i = 0; i < state->knownProjectCount; i++)
    {
        state->knownProjects[i].isStarted = false;
        state->knownProjects[i].isRestored = state->knownProjects[i].isRestored && !state->isOn;
    }
    if (!state->isOn)
    {
        state->isRestoreDue = true;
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
        state->pdcFactor = std::min(factor, MAX_PDC_FACTOR);
    }
}

static const char* defstring_SetMonitoringFX =
    "void\0bool\0enable\0Set to include MonitoringFX. In REAPER land this "
    "means "
    "the fx on the master track record fx chain. Indexed as fx# + 0x1000000, "
    "0-based. Applies to all projects until REAPER quits.";

static void SetMonitoringFX(bool enable) REALTIME_CHECKED
{
    state->includeMonitoringFx = enable;
}

static const char* defstring_SetClearSafe =
    "void\0bool\0clear_manually_safed_fx\0"
    "Set clear safe. Set clear_manually_safed_fx = true to clear manually safed fx in the current "
    "project, or false to clear the fx names set with Llm_SetSafed.";

static void SetClearSafe(bool clearManuallySafedFx) REALTIME_CHECKED
{
    if (!clearManuallySafedFx)
    {
        state->safeFxNameCount = 0;
        return;
    }
    state->isClearSafeDue = true;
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
        state->parameterChangeCount = 0;
        return;
    }
    bool isInRange = std::abs(val1) <= MAX_PARAMETER_VALUE && std::abs(val2) <= MAX_PARAMETER_VALUE;
    if (!fxName || !isInRange)
    {
        return;
    }

    const char* name = SkipPrefix(fxName);
    for (int i = 0; i < state->parameterChangeCount; i++)
    {
        ParameterChange& change = state->parameterChanges[i].change;
        if (state->parameterChanges[i].fxName != name || change.parameterIndex != parameterIndex)
        {
            continue;
        }
        // Keep its place, since fx whose changes read differently get the original values first.
        change.val1 = val1;
        change.val2 = val2;
        if (val1 == val2)
        {
            state->parameterChangeCount--;
            for (int j = i; j < state->parameterChangeCount; j++)
            {
                std::swap(state->parameterChanges[j], state->parameterChanges[j + 1]);
            }
        }
        return;
    }
    if (val1 != val2)
    {
        FxParameterChange* added = AddItem(&state->parameterChanges, &state->parameterChangeCount);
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
    state->keepPdc = enable;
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

// Reading the value of a parameter can run another script, which must not use the same project. Returns false for that
// script, which gets an empty text.
static bool ReadQueriedProject()
{
    if (state->isQuerying)
    {
        return false;
    }
    state->isQuerying = true;
    ReadProject(GetCurrentProject(), &state->queriedProject);
    state->isQuerying = false;
    return true;
}

static void AppendDisabledFx(const Track& track, const Project& project, std::string* text)
{
    char separator = ':';
    for (int i = track.firstFx; i < track.firstFx + track.fxCount; i++)
    {
        const Fx& fx = project.fxs[i];
        if (fx.index >= MONITORING_FX_OFFSET && !state->includeMonitoringFx)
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
    CopyText("", pathStringOut, pathStringSize);
    if (!ReadQueriedProject())
    {
        return;
    }
    Project* project = &state->queriedProject;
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
    state->foundPaths.nodes.clear();
    state->foundPaths.ends.clear();
    for (int input : project->inputs)
    {
        for (int output : project->outputs)
        {
            project->network.findPaths(input, output, maxPathCount, &state->foundPaths);
        }
    }

    state->resultText.clear();
    int position = 0;
    for (int end : state->foundPaths.ends)
    {
        const char* separator = state->resultText.empty() ? "" : ";";
        for (; position < end; position++)
        {
            const Track& track = project->tracks[state->foundPaths.nodes[position]];
            state->resultText += separator;
            state->resultText += std::to_string((int)GetMediaTrackInfo_Value(track.handle, "IP_TRACKNUMBER"));
            if (includeFx)
            {
                AppendDisabledFx(track, *project, &state->resultText);
            }
            separator = ",";
        }
    }
    CopyText(state->resultText.c_str(), pathStringOut, pathStringSize);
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
    CopyText("", safeStringOut, safeStringSize);
    if (!ReadQueriedProject())
    {
        return;
    }
    state->resultText.clear();
    for (int i = 0; i < state->queriedProject.fxCount; i++)
    {
        const Fx& fx = state->queriedProject.fxs[i];
        if (!fx.safe && !fx.safeByName)
        {
            continue;
        }
        if (!state->resultText.empty())
        {
            state->resultText += ';';
        }
        state->resultText += std::to_string((int)GetMediaTrackInfo_Value(fx.track, "IP_TRACKNUMBER"));
        state->resultText += ':';
        state->resultText += std::to_string(fx.index + 1);
    }
    for (int i = 0; i < state->safeFxNameCount; i++)
    {
        state->resultText += '|';
        state->resultText += state->safeFxNames[i];
    }
    CopyText(state->resultText.c_str(), safeStringOut, safeStringSize);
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
    while (index < state->safeFxNameCount && state->safeFxNames[index] != name)
    {
        index++;
    }
    bool wasSet = index < state->safeFxNameCount;
    if (isSet && !wasSet)
    {
        *AddItem(&state->safeFxNames, &state->safeFxNameCount) = name;
    }
    else if (!isSet && wasSet)
    {
        std::swap(state->safeFxNames[index], state->safeFxNames[--state->safeFxNameCount]);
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

struct Registration
{
    const char* type;
    void* pointer;
};

#define API_FUNCTION(name)                                                             \
    {"API_Llm_" #name, (void*)(name)}, {"APIdef_Llm_" #name, (void*)defstring_##name}, \
    {                                                                                  \
        "APIvararg_Llm_" #name, (void*)REASCRIPT_CALL(name)                            \
    }

static const Registration REGISTRATIONS[] = {
    { "toggleaction", (void*)OnToggleActionState},
    { "hookcommand2",            (void*)OnAction},
    {"projectconfig",          &projectExtension},
    {        "timer",             (void*)OnTimer},
    API_FUNCTION(Do),
    API_FUNCTION(GetVersion),
    API_FUNCTION(SetSafed),
    API_FUNCTION(GetSafed),
    API_FUNCTION(GetPaths),
    API_FUNCTION(SetKeepPdc),
    API_FUNCTION(SetParameterChange),
    API_FUNCTION(SetClearSafe),
    API_FUNCTION(SetMonitoringFX),
    API_FUNCTION(SetPdcLimit),
};

void Register()
{
    state = std::make_unique<State>();
    state->reaperVersion = ParseReaperVersion(GetAppVersion());
    state->commandId = plugin_register("custom_action", &action);
    for (const Registration& registration : REGISTRATIONS)
    {
        plugin_register(registration.type, registration.pointer);
    }
}

void Unregister()
{
    if (!state)
    {
        return; // it did not start
    }
    for (const Registration& registration : REGISTRATIONS)
    {
        char type[64] = "";
        snprintf(type, sizeof(type), "-%s", registration.type);
        plugin_register(type, registration.pointer);
    }
    plugin_register("-custom_action", &action);
    state.reset();
}
} // namespace reallm

// NOLINTEND(bugprone-throwing-static-initialization)
