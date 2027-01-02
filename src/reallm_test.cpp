// Tests ReaLlm in a fake REAPER, for cases that a script inside REAPER cannot reach. The other
// tests are in reallm_test.lua.
#include "reallm.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define REAPERAPI_IMPLEMENT

#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>
#include <realtime_check.h>

#include <gtest/gtest.h>

#define BLOCK_SIZE 512
#define COMMAND_ID 40000

class FakeFx
{
public:
    GUID guid{};
    std::string name;
    std::string renamedName;
    int latency{0};
    bool enabled{true};
    double parameter{1.}; // the only one
};

class FakeTrack
{
public:
    std::vector<FakeFx> fxs;
    int isArmed{0};
    int isMonitored{1};
    int isFxChainOn{1};
    bool isSentToMaster{true};
    bool isDeleted{false};
    std::string pdcMode{"1"};
    std::string savedPdcMode;
};

typedef void (*UserAction)();

// The project in the current tab, and what REAPER does while it is there
class FakeReaper
{
public:
    std::vector<std::unique_ptr<FakeTrack>> tracks;
    std::vector<std::unique_ptr<FakeTrack>> deletedTracks; // kept, so that their use can be seen
    std::unique_ptr<FakeTrack> master;
    std::unordered_map<std::string, std::string> projectState;
    int configReadCount{0};
    int undoStepCount{0};
    UserAction whileMessageBoxIsOpen{nullptr}; // for the next plugin that is enabled or disabled
    UserAction whileParameterIsRead{nullptr};  // the same, since a plugin can handle messages then
};

static FakeReaper* fake = nullptr;
static std::vector<FakeReaper*> openProjects; // by tab
static std::unordered_map<std::string, void*> registered;

static FakeTrack* GetFakeTrack(MediaTrack* handle)
{
    FakeTrack* track = (FakeTrack*)handle;
    EXPECT_FALSE(track->isDeleted) << "ReaLlm used a deleted track";
    return track;
}

static FakeFx* GetFakeFx(MediaTrack* handle, int index)
{
    FakeTrack* track = GetFakeTrack(handle);
    return index >= 0 && index < (int)track->fxs.size() ? &track->fxs[index] : nullptr;
}

static bool IsFakeProjectOpen(void* project)
{
    return std::find(openProjects.begin(), openProjects.end(), project) != openProjects.end();
}

static FakeReaper* GetFakeProject(ReaProject* handle)
{
    EXPECT_TRUE(IsFakeProjectOpen(handle)) << "ReaLlm used a closed project";
    return (FakeReaper*)handle;
}

static ReaProject* FakeEnumProjects(int index, char* /*path*/, int /*pathSize*/)
{
    if (index < 0)
    {
        return (ReaProject*)fake;
    }
    return index < (int)openProjects.size() ? (ReaProject*)openProjects[index] : nullptr;
}

static bool FakeValidatePointer(ReaProject* project, void* pointer, const char* type)
{
    if (strcmp(type, "ReaProject*") == 0)
    {
        return IsFakeProjectOpen(pointer);
    }
    GetFakeProject(project);
    EXPECT_STREQ(type, "MediaTrack*");
    return !((FakeTrack*)pointer)->isDeleted;
}

static void* FakeGetSetTrackInfo(MediaTrack* handle, const char* name, void* /*newValue*/)
{
    FakeTrack* track = GetFakeTrack(handle);
    if (strcmp(name, "I_RECARM") == 0)
    {
        return &track->isArmed;
    }
    if (strcmp(name, "I_RECMON") == 0)
    {
        return &track->isMonitored;
    }
    if (strcmp(name, "I_FXEN") == 0)
    {
        return &track->isFxChainOn;
    }
    if (strcmp(name, "B_MAINSEND") == 0)
    {
        return &track->isSentToMaster;
    }
    return nullptr;
}

static bool FakeGetSetTrackText(MediaTrack* handle, const char* /*name*/, char* text, bool isSet)
{
    FakeTrack* track = GetFakeTrack(handle);
    if (isSet)
    {
        track->savedPdcMode = text;
    }
    else
    {
        snprintf(text, 8, "%s", track->savedPdcMode.c_str());
    }
    return true;
}

static int FakeGetProjectState(ReaProject* project, const char* /*section*/, const char* key, char* text, int textSize)
{
    return snprintf(text, textSize, "%s", GetFakeProject(project)->projectState[key].c_str());
}

static int FakeSetProjectState(ReaProject* project, const char* /*section*/, const char* key, const char* text)
{
    GetFakeProject(project)->projectState[key] = text;
    return 0;
}

static GUID* FakeGetFxGuid(MediaTrack* track, int index)
{
    FakeFx* fx = GetFakeFx(track, index);
    return fx ? &fx->guid : nullptr;
}

static bool FakeGetFxName(MediaTrack* track, int index, char* text, int textSize)
{
    FakeFx* fx = GetFakeFx(track, index);
    snprintf(text, textSize, "%s", (fx->renamedName.empty() ? fx->name : fx->renamedName).c_str());
    return true;
}

static bool FakeGetFxConfig(MediaTrack* handle, int index, const char* name, char* text, int textSize)
{
    fake->configReadCount++;
    FakeFx* fx = GetFakeFx(handle, index);
    if (strcmp(name, "pdc") == 0)
    {
        snprintf(text, textSize, "%d", fx->latency);
    }
    else if (strcmp(name, "chain_pdc_mode") == 0)
    {
        snprintf(text, textSize, "%s", GetFakeTrack(handle)->pdcMode.c_str());
    }
    else if (strcmp(name, "renamed_name") == 0)
    {
        snprintf(text, textSize, "%s", fx->renamedName.c_str());
    }
    else if (strcmp(name, "fx_name") == 0)
    {
        snprintf(text, textSize, "%s", fx->name.c_str());
    }
    else
    {
        return false;
    }
    return true;
}

static bool FakeSetFxConfig(MediaTrack* handle, int index, const char* name, const char* text)
{
    if (strcmp(name, "chain_pdc_mode") == 0)
    {
        GetFakeTrack(handle)->pdcMode = text;
    }
    else if (strcmp(name, "renamed_name") == 0)
    {
        GetFakeFx(handle, index)->renamedName = text;
    }
    return true;
}

// The action is done once. It calls ReaLlm again, which RTSan checks too.
static void RunUserAction(UserAction* userAction)
{
    UserAction run = *userAction;
    *userAction = nullptr;
    if (run)
    {
        run();
    }
}

static void FakeSetFxEnabled(MediaTrack* handle, int index, bool enabled)
{
    GetFakeFx(handle, index)->enabled = enabled;
    RunUserAction(&fake->whileMessageBoxIsOpen);
}

static void FakeGuidToString(const GUID* guid, char* text)
{
    snprintf(text, 64, "{%08X}", (unsigned int)guid->Data1);
}

static int FakeRegister(const char* name, void* pointer)
{
    if (name[0] == '-')
    {
        EXPECT_EQ(registered[name + 1], pointer) << name;
        registered.erase(name + 1);
        return 1;
    }
    registered[name] = pointer;
    return COMMAND_ID;
}

static bool FakeGetAudioDeviceInfo(const char* /*name*/, char* text, int textSize)
{
    snprintf(text, textSize, "%d", BLOCK_SIZE);
    return true;
}

static bool IsFakeMaster(MediaTrack* track)
{
    for (FakeReaper* project : openProjects)
    {
        if ((FakeTrack*)track == project->master.get())
        {
            return true;
        }
    }
    return false;
}

static void InstallFakeApi()
{
    Audio_IsRunning = []
    {
        return 1;
    };
    GetAppVersion = []
    {
        return "7.86/x64";
    };
    GetAudioDeviceInfo = FakeGetAudioDeviceInfo;
    GetGlobalAutomationOverride = []
    {
        return -1;
    };
    GetMasterTrack = [](ReaProject* project)
    {
        return (MediaTrack*)GetFakeProject(project)->master.get();
    };
    CountTracks = [](ReaProject* project)
    {
        return (int)GetFakeProject(project)->tracks.size();
    };
    EnumProjects = FakeEnumProjects;
    GetProjExtState = WITHOUT_CHECK(FakeGetProjectState);
    GetProjectStateChangeCount = [](ReaProject* project)
    {
        return GetFakeProject(project)->undoStepCount;
    };
    GetSetMediaTrackInfo = FakeGetSetTrackInfo;
    GetSetMediaTrackInfo_String = WITHOUT_CHECK(FakeGetSetTrackText);
    GetTrack = [](ReaProject* project, int index)
    {
        return (MediaTrack*)GetFakeProject(project)->tracks[index].get();
    };
    GetTrackAutomationMode = [](MediaTrack*)
    {
        return 0;
    };
    // Only the master has a hardware output, and there are no other sends.
    GetTrackNumSends = [](MediaTrack* track, int category)
    {
        return category > 0 && IsFakeMaster(track) ? 1 : 0;
    };
    GetTrackSendInfo_Value = [](MediaTrack*, int, int, const char*)
    {
        return 0.0;
    };
    PreventUIRefresh = [](int) {};
    SetGlobalAutomationOverride = [](int) {};
    SetProjExtState = WITHOUT_CHECK(FakeSetProjectState);
    TrackFX_GetCount = [](MediaTrack* track)
    {
        return (int)GetFakeTrack(track)->fxs.size();
    };
    TrackFX_GetEnabled = [](MediaTrack* track, int index)
    {
        return GetFakeFx(track, index)->enabled;
    };
    TrackFX_GetFXGUID = FakeGetFxGuid;
    TrackFX_GetFXName = FakeGetFxName;
    TrackFX_GetNamedConfigParm = FakeGetFxConfig;
    TrackFX_GetRecCount = [](MediaTrack*)
    {
        return 0;
    };
    TrackFX_SetEnabled = FakeSetFxEnabled;
    TrackFX_SetNamedConfigParm = WITHOUT_CHECK(FakeSetFxConfig);
    TrackFX_GetParamNormalized = [](MediaTrack* track, int index, int)
    {
        RunUserAction(&fake->whileParameterIsRead);
        return GetFakeFx(track, index)->parameter;
    };
    TrackFX_SetParamNormalized = [](MediaTrack* track, int index, int, double value)
    {
        GetFakeFx(track, index)->parameter = value;
        return true;
    };
    GetMediaTrackInfo_Value = [](MediaTrack* track, const char*) // the number of the track, or -1 for the master
    {
        for (int i = 0; i < (int)fake->tracks.size(); i++)
        {
            if ((FakeTrack*)track == fake->tracks[i].get())
            {
                return i + 1.;
            }
        }
        return -1.;
    };
    Undo_BeginBlock2 = [](ReaProject* project)
    {
        GetFakeProject(project);
    };
    Undo_CanRedo2 = [](ReaProject* project) -> const char*
    {
        GetFakeProject(project);
        return nullptr;
    };
    Undo_CanUndo2 = [](ReaProject* project) -> const char*
    {
        GetFakeProject(project);
        return nullptr;
    };
    Undo_EndBlock2 = [](ReaProject* project, const char*, int)
    {
        GetFakeProject(project)->undoStepCount++;
    };
    ValidatePtr2 = FakeValidatePointer;
    guidToString = FakeGuidToString;
    plugin_register = WITHOUT_CHECK(FakeRegister);
    time_precise = []
    {
        return 0.0;
    };
}

class ReallmTest : public testing::Test
{
protected:
    void SetUp() override
    {
        reaper.master = std::make_unique<FakeTrack>();
        otherTab.master = std::make_unique<FakeTrack>();
        openProjects = {&reaper};
        fake = &reaper;
        InstallFakeApi();
        reallm::Register(); // starts with nothing of the last test
    }

    FakeReaper reaper;
    FakeReaper otherTab; // open it by adding it to openProjects
};

static FakeTrack* AddTrack(bool isArmed, const std::vector<int>& latencies)
{
    static unsigned int guidCount = 0;
    fake->tracks.push_back(std::make_unique<FakeTrack>());
    FakeTrack* track = fake->tracks.back().get();
    track->isArmed = isArmed ? 1 : 0;
    for (int latency : latencies)
    {
        FakeFx fx;
        fx.guid.Data1 = ++guidCount;
        fx.name = "fx";
        fx.latency = latency;
        track->fxs.push_back(fx);
    }
    return track;
}

static void DeleteFakeTrack(int index)
{
    ALLOW_BLOCKING_HERE(); // what the user changes, as in the next two
    fake->tracks[index]->isDeleted = true;
    fake->deletedTracks.push_back(std::move(fake->tracks[index]));
    fake->tracks.erase(fake->tracks.begin() + index);
}

// The next tab becomes the current one.
static void CloseCurrentProject()
{
    ALLOW_BLOCKING_HERE();
    for (std::unique_ptr<FakeTrack>& track : fake->tracks)
    {
        track->isDeleted = true;
    }
    fake->master->isDeleted = true;
    openProjects.erase(std::find(openProjects.begin(), openProjects.end(), fake));
    fake = openProjects[0];
}

static void MoveLastFxToStart(FakeTrack* track)
{
    ALLOW_BLOCKING_HERE();
    track->fxs.insert(track->fxs.begin(), track->fxs.back());
    track->fxs.pop_back();
}

static void* GetRegistered(const char* name)
{
    ALLOW_BLOCKING_HERE(); // only the map of the tests
    return registered[name];
}

static void RunCycle()
{
    ((void (*)())GetRegistered("API_Llm_Do"))();
}

// REAPER gives 63 for a key or a button in REAPER, and 0 when a MIDI CC button is released.
static void RunAction(int value = 63)
{
    typedef bool (*Hook)(KbdSectionInfo*, int, int, int, int, HWND);
    ((Hook)GetRegistered("hookcommand2"))(nullptr, COMMAND_ID, value, 0, 0, nullptr);
}

// The latencies of the fx that are on, and those of the others in parentheses.
static std::string DescribeFx(const FakeTrack& track)
{
    std::string text;
    for (const FakeFx& fx : track.fxs)
    {
        std::string latency = std::to_string(fx.latency);
        text += (text.empty() ? "" : " ") + (fx.enabled ? latency : "(" + latency + ")");
    }
    return text;
}

static bool HasPrefix(const FakeTrack& track)
{
    for (const FakeFx& fx : track.fxs)
    {
        if (fx.renamedName.compare(0, 4, "llm ") == 0)
        {
            return true;
        }
    }
    return false;
}

TEST_F(ReallmTest, DisablesFxOverTheLimitAndRestoresThem)
{
    FakeTrack* track = AddTrack(true, {BLOCK_SIZE, 1, 2});
    RunAction();
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "512 (1) (2)");
    EXPECT_TRUE(HasPrefix(*track));
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "512 1 2");
    EXPECT_FALSE(HasPrefix(*track));
}

TEST_F(ReallmTest, UnregistersAllThatItRegistered)
{
    EXPECT_FALSE(registered.empty());
    reallm::Unregister();
    for (const std::pair<const std::string, void*>& registration : registered)
    {
        ADD_FAILURE() << registration.first << " is still registered";
    }
    reallm::Unregister(); // nothing is left to do
}

TEST_F(ReallmTest, ReleasedMidiButtonDoesNotRunTheActionAgain)
{
    FakeTrack* track = AddTrack(true, {BLOCK_SIZE, 1, 2});
    RunAction(127);
    RunCycle();
    RunAction(0);
    EXPECT_EQ(DescribeFx(*track), "512 (1) (2)");
}

TEST_F(ReallmTest, TrackCanBeDeletedWhileFxAreDisabled)
{
    AddTrack(true, {1000, 2000});
    FakeTrack* lastTrack = AddTrack(true, {3000});
    fake->whileMessageBoxIsOpen = []
    {
        DeleteFakeTrack(0);
    };
    RunAction();
    RunCycle();
    RunCycle();
    EXPECT_EQ(DescribeFx(*lastTrack), "(3000)");
    RunAction();
    EXPECT_EQ(DescribeFx(*lastTrack), "3000");
}

TEST_F(ReallmTest, FxCanBeMovedWhileFxAreDisabled)
{
    FakeTrack* track = AddTrack(true, {1000, 2000, 512});
    fake->whileMessageBoxIsOpen = []
    {
        MoveLastFxToStart(fake->tracks[0].get());
    };
    RunAction();
    RunCycle();
    EXPECT_TRUE(track->fxs[0].enabled) << "ReaLlm disabled an fx that fits";
    EXPECT_EQ(track->fxs[0].renamedName, "");
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "512 (1000) (2000)");
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "512 1000 2000");
    EXPECT_FALSE(HasPrefix(*track));
}

TEST_F(ReallmTest, TrackCanBeDeletedWhileFxAreRestored)
{
    AddTrack(true, {1000, 2000});
    FakeTrack* lastTrack = AddTrack(true, {3000});
    RunAction();
    RunCycle();
    fake->whileMessageBoxIsOpen = []
    {
        DeleteFakeTrack(0);
    };
    RunAction();
    EXPECT_EQ(DescribeFx(*lastTrack), "3000");
    EXPECT_FALSE(HasPrefix(*lastTrack));
}

TEST_F(ReallmTest, FxCanBeMovedWhileFxAreRestored)
{
    FakeTrack* track = AddTrack(true, {1000, 2000, 3000});
    RunAction();
    RunCycle();
    fake->whileMessageBoxIsOpen = []
    {
        MoveLastFxToStart(fake->tracks[0].get());
    };
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "3000 1000 2000");
    EXPECT_FALSE(HasPrefix(*track));
}

TEST_F(ReallmTest, ProjectCanBeClosedWhileFxAreDisabled)
{
    AddTrack(true, {1000, 2000});
    openProjects.push_back(&otherTab);
    fake->whileMessageBoxIsOpen = CloseCurrentProject;
    RunAction();
    RunCycle();
    ASSERT_EQ(fake, &otherTab);
    EXPECT_EQ(otherTab.projectState["reallm"], "");
    FakeTrack* track = AddTrack(true, {3000});
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "(3000)");
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "3000");
}

TEST_F(ReallmTest, ProjectCanBeClosedWhileFxAreRestored)
{
    AddTrack(true, {1000, 2000});
    openProjects.push_back(&otherTab);
    RunAction();
    RunCycle();
    fake = &otherTab;
    FakeTrack* otherTrack = AddTrack(true, {3000});
    RunCycle();
    EXPECT_EQ(DescribeFx(*otherTrack), "(3000)");
    fake = &reaper;
    fake->whileMessageBoxIsOpen = CloseCurrentProject;
    RunAction();
    EXPECT_EQ(DescribeFx(*otherTrack), "3000") << "ReaLlm skipped the tab after the closed one";
    EXPECT_FALSE(HasPrefix(*otherTrack));
}

// A script or another copy of the project can replace the saved text at any time.
TEST_F(ReallmTest, FollowsChangesOfTheSavedState)
{
    FakeTrack* track = AddTrack(true, {1000});
    RunAction();
    RunCycle();
    std::string disabledState = fake->projectState["reallm"];
    track->fxs[0].enabled = true;
    RunCycle();
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "1000") << "not safe";

    fake->projectState["reallm"] = "";
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "(1000)") << "still safe";
    EXPECT_EQ(fake->projectState["reallm"], disabledState);
    RunAction();
}

// A string stores a short name in itself, so only long ones show whether the heap is used.
#define LONG_FX_NAME "An fx with a name that is longer than others"

// Without a string, for use inside a callback
static void ReadSafed(char* text, int textSize)
{
    ((void (*)(char*, int))GetRegistered("API_Llm_GetSafed"))(text, textSize);
}

static std::string GetSafed()
{
    char text[256] = "";
    ReadSafed(text, sizeof(text));
    return text;
}

TEST_F(ReallmTest, FxCanBeSetAsSafeByName)
{
    void (*setSafed)(const char*, bool) = (void (*)(const char*, bool))GetRegistered("API_Llm_SetSafed");
    FakeTrack* track = AddTrack(true, {1000, 2000});
    track->fxs[0].name = LONG_FX_NAME;
    setSafed(LONG_FX_NAME, true);
    setSafed(LONG_FX_NAME, true);
    setSafed("Another fx with a long name", true);
    setSafed("Another fx with a long name", false);
    RunCycle();
    EXPECT_EQ(DescribeFx(*track), "1000 (2000)");
    EXPECT_EQ(GetSafed(), "1:1|" LONG_FX_NAME);
    ((void (*)(bool))GetRegistered("API_Llm_SetClearSafe"))(false);
    EXPECT_EQ(GetSafed(), "");
    RunAction();
    RunAction();
}

static void SetChange(const char* fxName, int parameterIndex, double val1, double val2)
{
    typedef void (*SetParameterChange)(const char*, int, double, double);
    ((SetParameterChange)GetRegistered("API_Llm_SetParameterChange"))(fxName, parameterIndex, val1, val2);
}

TEST_F(ReallmTest, ParameterChangeReplacesTheBypass)
{
    FakeTrack* track = AddTrack(true, {1000});
    track->fxs[0].name = LONG_FX_NAME;
    SetChange("Another fx with a long name", 1, 0.5, 1.);
    SetChange(LONG_FX_NAME, 2, 0.25, 0.75);
    SetChange("Another fx with a long name", 1, 1., 1.);
    RunAction();
    RunCycle();
    EXPECT_TRUE(track->fxs[0].enabled);
    EXPECT_EQ(track->fxs[0].parameter, 0.25);
    RunAction();
    EXPECT_EQ(track->fxs[0].parameter, 0.75);
    SetChange(nullptr, -666, 0., 0.);
}

static void ReadPaths(char* text, int textSize)
{
    typedef void (*GetPaths)(bool, MediaTrack*, MediaTrack*, char*, int);
    ((GetPaths)GetRegistered("API_Llm_GetPaths"))(true, nullptr, nullptr, text, textSize);
}

static std::string GetPaths()
{
    char text[256] = "";
    ReadPaths(text, sizeof(text));
    return text;
}

TEST_F(ReallmTest, PathsNameTheDisabledFx)
{
    AddTrack(true, {1000, 1, 2000});
    AddTrack(false, {});
    AddTrack(true, {});
    RunAction();
    RunCycle();
    EXPECT_EQ(GetPaths(), "1:1.3,-1;3,-1");
    RunAction();
}

TEST_F(ReallmTest, ScriptCanReadAnotherTabWhileFxAreDisabled)
{
    static char paths[256];
    static char safed[256];
    openProjects.push_back(&otherTab);
    fake = &otherTab;
    AddTrack(true, {});
    fake = &reaper;
    FakeTrack* track = AddTrack(true, {1000, 2000});
    FakeTrack* lastTrack = AddTrack(true, {3000, 1});
    fake->whileMessageBoxIsOpen = []
    {
        FakeReaper* current = fake;
        fake = openProjects[1];
        ReadPaths(paths, sizeof(paths));
        ReadSafed(safed, sizeof(safed));
        fake = current;
    };
    RunAction();
    RunCycle();
    EXPECT_STREQ(paths, "1,-1");
    EXPECT_STREQ(safed, "");
    EXPECT_EQ(DescribeFx(*track), "(1000) (2000)");
    EXPECT_EQ(DescribeFx(*lastTrack), "(3000) 1");
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "1000 2000");
    EXPECT_EQ(DescribeFx(*lastTrack), "3000 1");
}

TEST_F(ReallmTest, ScriptCanReadAnotherTabWhileAParameterIsRead)
{
    static char safed[256] = "not read";
    openProjects.push_back(&otherTab);
    fake = &otherTab;
    AddTrack(false, {1, 2, 3});
    AddTrack(false, {1, 2, 3});
    fake = &reaper;
    AddTrack(false, {});
    FakeTrack* track = AddTrack(true, {1000, 2000});
    track->fxs[1].name = LONG_FX_NAME;
    SetChange(LONG_FX_NAME, 2, 0.25, 0.75);
    RunAction();
    RunCycle();
    EXPECT_EQ(GetPaths(), "2:1.2,-1");

    track->fxs[1].enabled = false; // only then, the value tells what ReaLlm did
    fake->whileParameterIsRead = []
    {
        FakeReaper* current = fake;
        fake = openProjects[1];
        ReadSafed(safed, sizeof(safed));
        fake = current;
    };
    EXPECT_EQ(GetPaths(), "2:1.2,-1");
    EXPECT_STREQ(safed, "") << "only one script at a time can read a project";
}

// Each of these reads takes time in every cycle, and most tracks of a project are not monitored.
TEST_F(ReallmTest, ReadsNoFxSettingsOfUnmonitoredTracks)
{
    for (int i = 0; i < 100; i++)
    {
        AddTrack(false, {1000, 2000, 3000});
    }
    AddTrack(true, {});
    RunAction();
    RunCycle();
    fake->configReadCount = 0;
    RunCycle();
    EXPECT_EQ(fake->configReadCount, 0);
    RunAction();
}
