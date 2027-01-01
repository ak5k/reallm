#include <stdio.h>
#include <string.h>

#include "reallm.h"
#include "reaper_version.h"

// The build generates this list of the REAPER API functions that the sources use.
#include "reaper_api_wants.h"
#define REAPERAPI_MINIMAL
#define REAPERAPI_IMPLEMENT

#include <WDL/wdltypes.h>
#include <reaper_plugin_functions.h>

// The sources check for these before they call them.
static bool IsOptional(const char* name)
{
    return !strcmp(name, "ShowConsoleMsg") || !strcmp(name, "GetAudioDeviceInfo") ||
           !strcmp(name, "GetSetMediaTrackInfo_String");
}

// Globals, since REAPERAPI_LoadAPI passes only a name to its callback and returns only the number
// of failures.
static void* (*getReaperFunction)(const char*) = nullptr;
static const char* missingFunction = nullptr;

static void* ImportFunction(const char* name)
{
    void* function = getReaperFunction(name);
    if (!function && !missingFunction && !IsOptional(name))
        missingFunction = name;
    return function;
}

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

    getReaperFunction = getFunc;
    missingFunction = nullptr;
    REAPERAPI_LoadAPI(ImportFunction);
    if (missingFunction)
    {
        ShowLoadFailure("this REAPER version is too old, since it has no ", missingFunction);
        return false;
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
