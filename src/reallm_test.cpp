// Tests ReaLlm in a fake REAPER, for cases that a script inside REAPER cannot reach. The other
// tests are in reallm_test.lua.
#include "reallm.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define REAPERAPI_IMPLEMENT

#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>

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
};

static FakeReaper* fake = nullptr;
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

static ReaProject* GetProject()
{
    return (ReaProject*)fake;
}

static bool FakeValidatePointer(ReaProject* project, void* pointer, const char* type)
{
    EXPECT_EQ(project, GetProject());
    EXPECT_STREQ(type, "MediaTrack*");
    return !((FakeTrack*)pointer)->isDeleted;
}

static void* FakeGetSetTrackInfo(MediaTrack* handle, const char* name, void* /*newValue*/)
{
    FakeTrack* track = GetFakeTrack(handle);
    if (strcmp(name, "I_RECARM") == 0)
        return &track->isArmed;
    if (strcmp(name, "I_RECMON") == 0)
        return &track->isMonitored;
    if (strcmp(name, "I_FXEN") == 0)
        return &track->isFxChainOn;
    if (strcmp(name, "B_MAINSEND") == 0)
        return &track->isSentToMaster;
    return nullptr;
}

static bool FakeGetSetTrackText(MediaTrack* handle, const char* /*name*/, char* text, bool isSet)
{
    FakeTrack* track = GetFakeTrack(handle);
    if (isSet)
        track->savedPdcMode = text;
    else
        snprintf(text, 8, "%s", track->savedPdcMode.c_str());
    return true;
}

static int FakeGetProjectState(ReaProject* /*project*/, const char* /*section*/, const char* key,
                               char* text, int textSize)
{
    return snprintf(text, textSize, "%s", fake->projectState[key].c_str());
}

static int FakeSetProjectState(ReaProject* /*project*/, const char* /*section*/, const char* key,
                               const char* text)
{
    fake->projectState[key] = text;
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

static bool FakeGetFxConfig(MediaTrack* handle, int index, const char* name, char* text,
                            int textSize)
{
    fake->configReadCount++;
    FakeFx* fx = GetFakeFx(handle, index);
    if (strcmp(name, "pdc") == 0)
        snprintf(text, textSize, "%d", fx->latency);
    else if (strcmp(name, "chain_pdc_mode") == 0)
        snprintf(text, textSize, "%s", GetFakeTrack(handle)->pdcMode.c_str());
    else if (strcmp(name, "renamed_name") == 0)
        snprintf(text, textSize, "%s", fx->renamedName.c_str());
    else if (strcmp(name, "fx_name") == 0)
        snprintf(text, textSize, "%s", fx->name.c_str());
    else
        return false;
    return true;
}

static bool FakeSetFxConfig(MediaTrack* handle, int index, const char* name, const char* text)
{
    if (strcmp(name, "chain_pdc_mode") == 0)
        GetFakeTrack(handle)->pdcMode = text;
    else if (strcmp(name, "renamed_name") == 0)
        GetFakeFx(handle, index)->renamedName = text;
    return true;
}

static void FakeSetFxEnabled(MediaTrack* handle, int index, bool enabled)
{
    GetFakeFx(handle, index)->enabled = enabled;
    UserAction userAction = fake->whileMessageBoxIsOpen;
    fake->whileMessageBoxIsOpen = nullptr;
    if (userAction)
        userAction();
}

static void FakeGuidToString(const GUID* guid, char* text)
{
    snprintf(text, 64, "{%08X}", (unsigned int)guid->Data1);
}

static int FakeRegister(const char* name, void* pointer)
{
    registered[name] = pointer;
    return COMMAND_ID;
}

static bool FakeGetAudioDeviceInfo(const char* /*name*/, char* text, int textSize)
{
    snprintf(text, textSize, "%d", BLOCK_SIZE);
    return true;
}

static void InstallFakeApi()
{
    Audio_IsRunning = []() { return 1; };
    GetAppVersion = []() { return "7.86/x64"; };
    GetAudioDeviceInfo = FakeGetAudioDeviceInfo;
    GetGlobalAutomationOverride = []() { return -1; };
    GetMasterTrack = [](ReaProject*) { return (MediaTrack*)fake->master.get(); };
    CountTracks = [](ReaProject*) { return (int)fake->tracks.size(); };
    EnumProjects = [](int index, char*, int) { return index < 1 ? GetProject() : nullptr; };
    GetProjExtState = FakeGetProjectState;
    GetProjectStateChangeCount = [](ReaProject*) { return fake->undoStepCount; };
    GetSetMediaTrackInfo = FakeGetSetTrackInfo;
    GetSetMediaTrackInfo_String = FakeGetSetTrackText;
    GetTrack = [](ReaProject*, int index) { return (MediaTrack*)fake->tracks[index].get(); };
    GetTrackAutomationMode = [](MediaTrack*) { return 0; };
    // Only the master has a hardware output, and there are no other sends.
    GetTrackNumSends = [](MediaTrack* track, int category)
    { return category > 0 && (FakeTrack*)track == fake->master.get() ? 1 : 0; };
    GetTrackSendInfo_Value = [](MediaTrack*, int, int, const char*) { return 0.0; };
    PreventUIRefresh = [](int) {};
    SetGlobalAutomationOverride = [](int) {};
    SetProjExtState = FakeSetProjectState;
    TrackFX_GetCount = [](MediaTrack* track) { return (int)GetFakeTrack(track)->fxs.size(); };
    TrackFX_GetEnabled = [](MediaTrack* track, int index)
    { return GetFakeFx(track, index)->enabled; };
    TrackFX_GetFXGUID = FakeGetFxGuid;
    TrackFX_GetFXName = FakeGetFxName;
    TrackFX_GetNamedConfigParm = FakeGetFxConfig;
    TrackFX_GetRecCount = [](MediaTrack*) { return 0; };
    TrackFX_SetEnabled = FakeSetFxEnabled;
    TrackFX_SetNamedConfigParm = FakeSetFxConfig;
    Undo_BeginBlock2 = [](ReaProject*) {};
    Undo_CanRedo2 = [](ReaProject*) -> const char* { return nullptr; };
    Undo_CanUndo2 = [](ReaProject*) -> const char* { return nullptr; };
    Undo_EndBlock2 = [](ReaProject*, const char*, int) { fake->undoStepCount++; };
    ValidatePtr2 = FakeValidatePointer;
    guidToString = FakeGuidToString;
    plugin_register = FakeRegister;
    time_precise = []() { return 0.0; };
}

class ReallmTest : public testing::Test
{
protected:
    void SetUp() override
    {
        reaper.master = std::make_unique<FakeTrack>();
        fake = &reaper;
        InstallFakeApi();
        if (registered.empty())
            reallm::Register();
    }

    FakeReaper reaper;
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
    fake->tracks[index]->isDeleted = true;
    fake->deletedTracks.push_back(std::move(fake->tracks[index]));
    fake->tracks.erase(fake->tracks.begin() + index);
}

static void MoveLastFxToStart(FakeTrack* track)
{
    track->fxs.insert(track->fxs.begin(), track->fxs.back());
    track->fxs.pop_back();
}

static void RunCycle()
{
    ((void (*)())registered["API_Llm_Do"])();
}

static void RunAction()
{
    typedef bool (*Hook)(KbdSectionInfo*, int, int, int, int, HWND);
    ((Hook)registered["hookcommand2"])(nullptr, COMMAND_ID, 0, 0, 0, nullptr);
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
        if (fx.renamedName.compare(0, 4, "llm ") == 0)
            return true;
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

TEST_F(ReallmTest, TrackCanBeDeletedWhileFxAreDisabled)
{
    AddTrack(true, {1000, 2000});
    FakeTrack* lastTrack = AddTrack(true, {3000});
    fake->whileMessageBoxIsOpen = []() { DeleteFakeTrack(0); };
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
    fake->whileMessageBoxIsOpen = []() { MoveLastFxToStart(fake->tracks[0].get()); };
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
    fake->whileMessageBoxIsOpen = []() { DeleteFakeTrack(0); };
    RunAction();
    EXPECT_EQ(DescribeFx(*lastTrack), "3000");
    EXPECT_FALSE(HasPrefix(*lastTrack));
}

TEST_F(ReallmTest, FxCanBeMovedWhileFxAreRestored)
{
    FakeTrack* track = AddTrack(true, {1000, 2000, 3000});
    RunAction();
    RunCycle();
    fake->whileMessageBoxIsOpen = []() { MoveLastFxToStart(fake->tracks[0].get()); };
    RunAction();
    EXPECT_EQ(DescribeFx(*track), "3000 1000 2000");
    EXPECT_FALSE(HasPrefix(*track));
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

// Each of these reads takes time in every cycle, and most tracks of a project are not monitored.
TEST_F(ReallmTest, ReadsNoFxSettingsOfUnmonitoredTracks)
{
    for (int i = 0; i < 100; i++)
        AddTrack(false, {1000, 2000, 3000});
    AddTrack(true, {});
    RunAction();
    RunCycle();
    fake->configReadCount = 0;
    RunCycle();
    EXPECT_EQ(fake->configReadCount, 0);
    RunAction();
}
