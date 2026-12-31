#include <stdio.h>

#include "reallm.h"
#include "reaper_version.h"

#define REAPERAPI_IMPLEMENT

#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>

#define REQUIRED_API(name) {(void**)&(name), #name, true}
#define OPTIONAL_API(name) {(void**)&(name), #name, false}

static void ShowLoadFailure(const char* reason, const char* detail)
{
    if (!ShowConsoleMsg)
        return;
    char message[512] = "";
    snprintf(message, sizeof(message), "ReaLlm did not load: %s%s.\n", reason, detail);
    ShowConsoleMsg(message);
}

static bool LoadApi(void* (*getFunc)(const char*))
{
    if (!getFunc)
        return false;

    struct ApiFunc
    {
        void** ptr;
        const char* name;
        bool required;
    };

    const ApiFunc funcs[]{
        OPTIONAL_API(ShowConsoleMsg), // first, since it reports the others
        REQUIRED_API(Audio_IsRunning),
        REQUIRED_API(GetAppVersion),
        OPTIONAL_API(GetAudioDeviceInfo),
        REQUIRED_API(GetInputOutputLatency),
        REQUIRED_API(GetGlobalAutomationOverride),
        REQUIRED_API(GetMasterTrack),
        REQUIRED_API(GetMediaTrackInfo_Value),
        REQUIRED_API(CountTracks),
        REQUIRED_API(EnumProjects),
        REQUIRED_API(FreeHeapPtr),
        REQUIRED_API(GetCurrentProjectInLoadSave),
        REQUIRED_API(GetProjExtState),
        REQUIRED_API(GetProjectStateChangeCount),
        REQUIRED_API(GetSetMediaTrackInfo),
        OPTIONAL_API(GetSetMediaTrackInfo_String),
        REQUIRED_API(GetSetObjectState2),
        REQUIRED_API(GetTrack),
        REQUIRED_API(GetTrackAutomationMode),
        REQUIRED_API(GetTrackNumSends),
        REQUIRED_API(GetTrackSendInfo_Value),
        REQUIRED_API(PreventUIRefresh),
        REQUIRED_API(SetGlobalAutomationOverride),
        REQUIRED_API(SetProjExtState),
        REQUIRED_API(SetTrackStateChunk),
        REQUIRED_API(TrackFX_GetCount),
        REQUIRED_API(TrackFX_GetEnabled),
        REQUIRED_API(TrackFX_GetFXGUID),
        REQUIRED_API(TrackFX_GetFXName),
        REQUIRED_API(TrackFX_GetNamedConfigParm),
        REQUIRED_API(TrackFX_GetParamNormalized),
        REQUIRED_API(TrackFX_GetRecCount),
        REQUIRED_API(TrackFX_SetEnabled),
        REQUIRED_API(TrackFX_SetNamedConfigParm),
        REQUIRED_API(TrackFX_SetParamNormalized),
        REQUIRED_API(Undo_BeginBlock2),
        REQUIRED_API(Undo_CanRedo2),
        REQUIRED_API(Undo_CanUndo2),
        REQUIRED_API(Undo_EndBlock2),
        REQUIRED_API(ValidatePtr2),
        REQUIRED_API(guidToString),
        REQUIRED_API(plugin_register),
        REQUIRED_API(time_precise),
    };

    for (const ApiFunc& func : funcs)
    {
        *func.ptr = getFunc(func.name);

        if (func.required && !*func.ptr)
        {
            ShowLoadFailure("this REAPER version is too old, since it has no ", func.name);
            return false;
        }
    }

    return true;
}

extern "C"
{
    REAPER_PLUGIN_DLL_EXPORT auto REAPER_PLUGIN_ENTRYPOINT(REAPER_PLUGIN_HINSTANCE hInstance,
                                                           reaper_plugin_info_t* rec) -> int
    {
        (void)hInstance;
        if (rec == nullptr) // quit
            return 0;

        // Stays loaded but idle when it can't start: REAPER 7.86 crashes on quit after an entry
        // point returned 0.
        if (!LoadApi(rec->GetFunc))
            return 1;
        if (rec->GetFunc("Llm_Do"))
            ShowLoadFailure("another copy of the plug-in is already loaded", "");
        else if (reallm::ParseReaperVersion(GetAppVersion()) < 575)
            ShowLoadFailure("it needs REAPER 5.75 or newer, but this is ", GetAppVersion());
        else
            reallm::Register();
        return 1;
    }
}
